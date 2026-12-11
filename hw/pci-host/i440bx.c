/*
 * Intel 82443BX host bridge (with its AGP aperture) and PCI-to-AGP bridge
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The 440BX is the i440FX's successor: the same PAM and SMRAM registers,
 * plus an AGP port. Its host bridge (8086:7190) has the AGP aperture in
 * BAR0 (APBASE) and the GART that translates it: the graphics aperture
 * translation table (GATT) at ATTBASE, one 32-bit entry per 4 KiB page of
 * the aperture, each the address of a page of RAM. Its PCI-to-AGP bridge
 * (8086:7191) has the AGP slot on its secondary bus.
 *
 * The aperture is an IOMMU memory region in the PCI memory space, so CPUs
 * and bus masters (a card in the AGP slot fetching through AGP_BASE) both
 * reach the RAM pages the GATT names. The real chip caches entries in its
 * GTLB until software flushes it by clearing and setting AGPCTRL bit 7, as
 * Linux's agpgart does; here TCG's TLB caches the CPU's translations, and
 * any write to the AGP registers drops them all.
 *
 * Intel 440BX AGPset: 82443BX Host Bridge/Controller Datasheet (290633).
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/range.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bridge.h"
#include "hw/pci/pci_ids.h"
#include "hw/pci-host/i440fx.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "qom/object.h"

#define PCI_DEVICE_ID_INTEL_82443BX_0   0x7190
#define PCI_DEVICE_ID_INTEL_82443BX_1   0x7191
#define I440BX_REVISION                 0x03    /* B1 stepping */

#define I440BX_NBXCFG       0x50    /* NBX configuration, 32 bit */
#define I440BX_DRAMC        0x57    /* DRAM control */
#define I440BX_DRB          0x60    /* DRAM row boundaries, 8 x 8 bit */
#define I440BX_DRB_COUNT    8
#define I440BX_AGP_CAP      0xa0    /* AGP capability */
#define I440BX_AGPCTRL      0xb0    /* AGP control, 32 bit */
#define I440BX_AGPCTRL_GTLB 0x80    /* GTLB enable; toggling it flushes */
#define I440BX_APSIZE       0xb4    /* aperture size, 8 bit */
#define I440BX_ATTBASE      0xb8    /* aperture translation table base */

#define I440BX_GART_PAGE    4096
#define I440BX_APERTURE_MIN (4 * MiB)
#define I440BX_APERTURE_MAX (256 * MiB)

#define TYPE_I440BX_GART_MEMORY_REGION "i440BX-gart-memory-region"

OBJECT_DECLARE_TYPE(I440BXState, I440BXClass, I440BX_PCI_DEVICE)

struct I440BXState {
    PCII440FXState parent_obj;

    IOMMUMemoryRegion gart;
    uint64_t aperture_size;
};

struct I440BXClass {
    PCIDeviceClass parent_class;

    PCIConfigWriteFunc *parent_config_write;
    void (*parent_realize)(PCIDevice *dev, Error **errp);
};

/* Where page addr of the aperture goes, through its GATT entry */
static IOMMUTLBEntry i440bx_gart_translate(IOMMUMemoryRegion *iommu,
                                           hwaddr addr,
                                           IOMMUAccessFlags flag,
                                           int iommu_idx)
{
    I440BXState *s = container_of(iommu, I440BXState, gart);
    PCIDevice *d = PCI_DEVICE(s);
    uint32_t attbase = pci_get_long(d->config + I440BX_ATTBASE) &
                       ~(I440BX_GART_PAGE - 1);
    IOMMUTLBEntry ret = {
        .target_as = &address_space_memory,
        .iova = addr & ~(hwaddr)(I440BX_GART_PAGE - 1),
        .translated_addr = 0,
        .addr_mask = I440BX_GART_PAGE - 1,
        .perm = IOMMU_NONE,
    };
    pcibus_t apbase;
    MemTxResult res;
    uint32_t ent;
    hwaddr page;

    /* No table yet: nothing behind the aperture */
    if (!attbase) {
        return ret;
    }
    ent = address_space_ldl_le(&address_space_memory,
                               attbase + (addr / I440BX_GART_PAGE) * 4,
                               MEMTXATTRS_UNSPECIFIED, &res);
    if (res != MEMTX_OK) {
        return ret;
    }
    page = ent & ~(I440BX_GART_PAGE - 1);
    /* An entry that points back into the aperture goes nowhere */
    apbase = pci_get_bar_addr(d, 0);
    if (apbase != PCI_BAR_UNMAPPED && page >= apbase &&
        page - apbase < s->aperture_size) {
        return ret;
    }
    ret.translated_addr = page;
    ret.perm = IOMMU_RW;
    return ret;
}

/* Drop every translation anyone cached: a GTLB flush */
static void i440bx_gart_flush(I440BXState *s)
{
    IOMMUTLBEvent event = {
        .type = IOMMU_NOTIFIER_UNMAP,
        .entry = {
            .target_as = &address_space_memory,
            .iova = 0,
            .translated_addr = 0,
            .addr_mask = s->aperture_size - 1,
            .perm = IOMMU_NONE,
        },
    };

    memory_region_notify_iommu(&s->gart, 0, event);
}

static void i440bx_write_config(PCIDevice *dev, uint32_t address,
                                uint32_t val, int len)
{
    I440BXState *s = I440BX_PCI_DEVICE(dev);
    I440BXClass *bc = I440BX_PCI_DEVICE_GET_CLASS(dev);

    /* PAM and SMRAM are the i440FX's */
    bc->parent_config_write(dev, address, val, len);

    if (ranges_overlap(address, len, I440BX_NBXCFG, 4) ||
        ranges_overlap(address, len, I440BX_AGPCTRL, 12) ||
        ranges_overlap(address, len, PCI_BASE_ADDRESS_0, 4) ||
        ranges_overlap(address, len, PCI_COMMAND, 2)) {
        i440bx_gart_flush(s);
    }
}

static void i440bx_realize(PCIDevice *dev, Error **errp)
{
    ERRP_GUARD();
    I440BXState *s = I440BX_PCI_DEVICE(dev);
    I440BXClass *bc = I440BX_PCI_DEVICE_GET_CLASS(dev);
    MachineState *ms = MACHINE(qdev_get_machine());
    uint64_t rows;
    int cap, i;

    bc->parent_realize(dev, errp);
    if (*errp) {
        return;
    }

    if (!is_power_of_2(s->aperture_size) ||
        s->aperture_size < I440BX_APERTURE_MIN ||
        s->aperture_size > I440BX_APERTURE_MAX) {
        error_setg(errp, "aperture-size must be a power of two from 4 MiB "
                   "to 256 MiB");
        return;
    }

    /* APBASE: the AGP aperture, prefetchable, below 4 GiB */
    memory_region_init_iommu(&s->gart, sizeof(s->gart),
                             TYPE_I440BX_GART_MEMORY_REGION, OBJECT(dev),
                             "i440bx-agp-aperture", s->aperture_size);
    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY |
                     PCI_BASE_ADDRESS_MEM_PREFETCH, MEMORY_REGION(&s->gart));

    /* AGP 1.0 target: 1x and 2x, side band addressing, 32 requests */
    cap = pci_add_capability(dev, PCI_CAP_ID_AGP, I440BX_AGP_CAP,
                             PCI_AGP_SIZEOF, errp);
    if (cap < 0) {
        return;
    }
    dev->config[cap + PCI_AGP_VERSION] = 0x10;
    pci_set_long(dev->config + cap + PCI_AGP_STATUS,
                 (31u << 24) | PCI_AGP_STATUS_SBA | PCI_AGP_STATUS_RATE2 |
                 PCI_AGP_STATUS_RATE1);
    pci_set_long(dev->wmask + cap + PCI_AGP_COMMAND,
                 PCI_AGP_COMMAND_SBA | PCI_AGP_COMMAND_AGP |
                 PCI_AGP_COMMAND_RATE2 | PCI_AGP_COMMAND_RATE1);

    /*
     * APSIZE: the BIOS's choice of aperture size, which BAR0 sizes to.
     * The aperture is the size of the property, so the register is
     * read-only here.
     */
    dev->config[I440BX_APSIZE] =
        ~((s->aperture_size / I440BX_APERTURE_MIN) - 1) & 0x3f;
    dev->wmask[I440BX_APSIZE] = 0;
    pci_set_long(dev->wmask + I440BX_ATTBASE,
                 ~(uint32_t)(I440BX_GART_PAGE - 1));
    pci_set_long(dev->wmask + I440BX_AGPCTRL, I440BX_AGPCTRL_GTLB);

    /* DRAM row boundaries in 8 MiB units: all memory in the first row */
    rows = MIN(ms->ram_size / (8 * MiB), 0xff);
    for (i = 0; i < I440BX_DRB_COUNT; i++) {
        dev->config[I440BX_DRB + i] = rows;
    }
}

static void i440bx_reset(DeviceState *ds)
{
    PCIDevice *d = PCI_DEVICE(ds);
    I440BXState *s = I440BX_PCI_DEVICE(ds);

    pci_set_long(d->config + I440BX_NBXCFG, 0x0000000c);
    d->config[I440BX_DRAMC] = 0x08;     /* SDRAM */
    pci_set_long(d->config + I440BX_AGPCTRL, 0);
    pci_set_long(d->config + I440BX_ATTBASE, 0);
    pci_set_long(d->config + I440BX_AGP_CAP + PCI_AGP_COMMAND, 0);
    i440bx_gart_flush(s);
}

static const Property i440bx_props[] = {
    DEFINE_PROP_SIZE("aperture-size", I440BXState, aperture_size, 64 * MiB),
};

static void i440bx_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    I440BXClass *bc = I440BX_PCI_DEVICE_CLASS(klass);

    bc->parent_realize = k->realize;
    bc->parent_config_write = k->config_write;
    k->realize = i440bx_realize;
    k->config_write = i440bx_write_config;
    k->device_id = PCI_DEVICE_ID_INTEL_82443BX_0;
    k->revision = I440BX_REVISION;
    dc->desc = "Intel 82443BX host bridge with AGP";
    device_class_set_legacy_reset(dc, i440bx_reset);
    device_class_set_props(dc, i440bx_props);
}

static const TypeInfo i440bx_info = {
    .name          = TYPE_I440BX_PCI_DEVICE,
    .parent        = TYPE_I440FX_PCI_DEVICE,
    .instance_size = sizeof(I440BXState),
    .class_size    = sizeof(I440BXClass),
    .class_init    = i440bx_class_init,
};

/* One translation for every access: TCG asks for its index */
static int i440bx_gart_attrs_to_index(IOMMUMemoryRegion *iommu,
                                      MemTxAttrs attrs)
{
    return 0;
}

static void i440bx_gart_class_init(ObjectClass *klass, const void *data)
{
    IOMMUMemoryRegionClass *imrc = IOMMU_MEMORY_REGION_CLASS(klass);

    imrc->translate = i440bx_gart_translate;
    imrc->attrs_to_index = i440bx_gart_attrs_to_index;
}

static const TypeInfo i440bx_gart_info = {
    .name       = TYPE_I440BX_GART_MEMORY_REGION,
    .parent     = TYPE_IOMMU_MEMORY_REGION,
    .class_init = i440bx_gart_class_init,
};

/*
 * The PCI-to-AGP bridge: a plain PCI-to-PCI bridge whose secondary bus,
 * "agp.0", is the AGP slot.
 */
static void i440bx_agp_realize(PCIDevice *d, Error **errp)
{
    pci_bridge_initfn(d, TYPE_PCI_BUS);
    pci_set_word(d->config + PCI_STATUS, PCI_STATUS_66MHZ |
                 PCI_STATUS_DEVSEL_MEDIUM);
}

static void i440bx_agp_init(Object *obj)
{
    pci_bridge_map_irq(PCI_BRIDGE(obj), I440BX_AGP_BUS, NULL);
}

static const VMStateDescription i440bx_agp_vmstate = {
    .name = "i440BX-agp",
    .priority = MIG_PRI_PCI_BUS,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, PCIBridge),
        VMSTATE_END_OF_LIST()
    }
};

static void i440bx_agp_class_init(ObjectClass *klass, const void *data)
{
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    DeviceClass *dc = DEVICE_CLASS(klass);

    k->vendor_id = PCI_VENDOR_ID_INTEL;
    k->device_id = PCI_DEVICE_ID_INTEL_82443BX_1;
    k->revision = I440BX_REVISION;
    k->realize = i440bx_agp_realize;
    k->exit = pci_bridge_exitfn;
    k->config_write = pci_bridge_write_config;
    dc->desc = "Intel 82443BX PCI-to-AGP bridge";
    dc->vmsd = &i440bx_agp_vmstate;
    device_class_set_legacy_reset(dc, pci_bridge_reset);
    set_bit(DEVICE_CATEGORY_BRIDGE, dc->categories);
    /* Part of the 440BX machine, which makes the one AGP bus */
    dc->user_creatable = false;
    dc->hotpluggable = false;
}

static const TypeInfo i440bx_agp_info = {
    .name          = TYPE_I440BX_AGP_BRIDGE,
    .parent        = TYPE_PCI_BRIDGE,
    .instance_size = sizeof(PCIBridge),
    .instance_init = i440bx_agp_init,
    .class_init    = i440bx_agp_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void i440bx_register_types(void)
{
    type_register_static(&i440bx_info);
    type_register_static(&i440bx_gart_info);
    type_register_static(&i440bx_agp_info);
}

type_init(i440bx_register_types)
