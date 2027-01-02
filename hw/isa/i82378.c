/*
 * QEMU Intel i82378 emulation (PCI to ISA bridge)
 *
 * Copyright (c) 2010-2011 Hervé Poussineau
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "qemu/range.h"
#include "qemu/timer.h"
#include "hw/pci/pci_device.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/intc/i8259.h"
#include "hw/isa/isa.h"
#include "hw/timer/i8254.h"
#include "migration/vmstate.h"
#include "hw/audio/pcspk.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_I82378 "i82378"
OBJECT_DECLARE_SIMPLE_TYPE(I82378State, I82378)

/*
 * The BIOS timer is a 16 bit down counter at I/O 0x78-0x7B. A write
 * loads the count and starts it, it counts down at 1.04 MHz (the
 * 8.33 MHz ISA clock divided by 8) and it stops at zero.
 */
#define I82378_BIOS_TIMER_BASE  0x78
#define I82378_BIOS_TIMER_HZ    1040000

#define I82378_PIRQ_ROUTE_BASE  0x60
#define I82378_NUM_PIRQS        4
#define I82378_PIRQ_DISABLED    0x80

struct I82378State {
    PCIDevice parent_obj;

    qemu_irq cpu_intr;
    qemu_irq *isa_irqs_in;

    MemoryRegion bios_timer;
    uint16_t bios_timer_count;
    int64_t bios_timer_start;
    bool bios_timer_running;

    /* End the acknowledged request, for boards whose ack line does it */
    bool ack_eoi;

    /* Optional PIRQ route registers, used by boards that wire the PCI
     * host interrupt outputs to the SIO's PIRQ inputs. */
    bool pirq_routing;
    uint16_t direct_irq_levels;
    uint16_t pic_irq_levels;
    uint8_t pirq_levels[I82378_NUM_PIRQS];
};

static uint16_t i82378_bios_timer_value(I82378State *s)
{
    int64_t elapsed, ticks;

    if (!s->bios_timer_running) {
        return 0;
    }
    elapsed = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->bios_timer_start;
    ticks = muldiv64(elapsed, I82378_BIOS_TIMER_HZ, NANOSECONDS_PER_SECOND);
    if (ticks >= s->bios_timer_count) {
        return 0;
    }
    return s->bios_timer_count - ticks;
}

static uint64_t i82378_bios_timer_read(void *opaque, hwaddr addr, unsigned size)
{
    I82378State *s = opaque;

    return extract64(i82378_bios_timer_value(s), addr * 8, size * 8);
}

static void i82378_bios_timer_write(void *opaque, hwaddr addr, uint64_t val,
                                    unsigned size)
{
    I82378State *s = opaque;
    uint16_t count = i82378_bios_timer_value(s);

    s->bios_timer_count = deposit64(count, addr * 8, size * 8, val);
    s->bios_timer_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->bios_timer_running = true;
}

static const MemoryRegionOps i82378_bios_timer_ops = {
    .read = i82378_bios_timer_read,
    .write = i82378_bios_timer_write,
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static bool i82378_bios_timer_needed(void *opaque)
{
    I82378State *s = opaque;

    return s->bios_timer_running || s->bios_timer_count != 0;
}

/*
 * Optional subsection, so snapshots of machines without the BIOS timer
 * (40p, BeBox) stay at version 0 and load both ways. ack-eoi is a
 * property and is not saved.
 */
static const VMStateDescription vmstate_i82378_bios_timer = {
    .name = "pci-i82378/bios-timer",
    .version_id = 0,
    .minimum_version_id = 0,
    .needed = i82378_bios_timer_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(bios_timer_count, I82378State),
        VMSTATE_INT64(bios_timer_start, I82378State),
        VMSTATE_BOOL(bios_timer_running, I82378State),
        VMSTATE_END_OF_LIST()
    },
};

static bool i82378_pirq_needed(void *opaque)
{
    I82378State *s = opaque;

    return s->pirq_routing;
}

static const VMStateDescription vmstate_i82378_pirq = {
    .name = "pci-i82378/pirq",
    .version_id = 0,
    .minimum_version_id = 0,
    .needed = i82378_pirq_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(direct_irq_levels, I82378State),
        VMSTATE_UINT16(pic_irq_levels, I82378State),
        VMSTATE_UINT8_ARRAY(pirq_levels, I82378State, I82378_NUM_PIRQS),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_i82378 = {
    .name = "pci-i82378",
    .version_id = 0,
    .minimum_version_id = 0,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, I82378State),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_i82378_bios_timer,
        &vmstate_i82378_pirq,
        NULL
    },
};

static void i82378_request_out0_irq(void *opaque, int irq, int level)
{
    I82378State *s = opaque;
    qemu_set_irq(s->cpu_intr, level);
}

/*
 * Interrupt acknowledge. The CPU pulses this line when it takes the
 * external interrupt, and the 8259s move the request to their in-service
 * register, as they do on an INTA cycle.
 */
static void i82378_ext_int_ack(void *opaque, int irq, int level)
{
    I82378State *s = opaque;
    int intno;

    if (!level || !isa_pic) {
        return;
    }
    intno = pic_read_irq(isa_pic);
    /* The following processor INTACK read reports this same acknowledge. */
    pic_latch_intack(isa_pic, intno);
    trace_i82378_ext_int_ack(intno, pic_last_ack_spurious(isa_pic),
                             s->ack_eoi);
    if (s->ack_eoi && !pic_last_ack_spurious(isa_pic)) {
        /* Only auto-EOI real interrupts.  A spurious acknowledge set no
         * ISR bit; clearing one here would corrupt an unrelated
         * in-service interrupt. */
        i8259_end_of_interrupt(isa_pic, intno);
    }
}

static int i82378_pirq_route_irq(I82378State *s, int pirq)
{
    static const int8_t route_to_irq[16] = {
        -1, -1, -1, 3, 4, 5, 6, 7, -1, 9, 10, 11, 12, -1, 14, 15
    };
    uint8_t route = s->parent_obj.config[I82378_PIRQ_ROUTE_BASE + pirq];

    if (route & I82378_PIRQ_DISABLED) {
        return -1;
    }
    return route_to_irq[route & 0x0f];
}

static void i82378_update_pic_irq(I82378State *s, int irq)
{
    int level = !!(s->direct_irq_levels & (1U << irq));
    int old_level = !!(s->pic_irq_levels & (1U << irq));
    int pirq;

    for (pirq = 0; pirq < I82378_NUM_PIRQS; pirq++) {
        if (s->pirq_levels[pirq] &&
            i82378_pirq_route_irq(s, pirq) == irq) {
            level = 1;
            break;
        }
    }

    if (level == old_level) {
        return;
    }
    if (level) {
        s->pic_irq_levels |= 1U << irq;
    } else {
        s->pic_irq_levels &= ~(1U << irq);
    }
    qemu_set_irq(s->isa_irqs_in[irq], level);
}

static void i82378_update_pic_irqs(I82378State *s)
{
    int irq;

    if (!s->isa_irqs_in) {
        return;
    }
    for (irq = 0; irq < ISA_NUM_IRQS; irq++) {
        i82378_update_pic_irq(s, irq);
    }
}

static void i82378_request_pic_irq(void *opaque, int irq, int level)
{
    DeviceState *dev = opaque;
    I82378State *s = I82378(dev);

    if (!s->pirq_routing) {
        qemu_set_irq(s->isa_irqs_in[irq], level);
        return;
    }

    if (level) {
        s->direct_irq_levels |= 1U << irq;
    } else {
        s->direct_irq_levels &= ~(1U << irq);
    }
    i82378_update_pic_irq(s, irq);
}

static void i82378_request_pirq_irq(void *opaque, int pirq, int level)
{
    I82378State *s = opaque;

    if (!s->pirq_routing) {
        return;
    }
    s->pirq_levels[pirq] = !!level;
    i82378_update_pic_irqs(s);
}

static void i82378_write_config(PCIDevice *dev, uint32_t address,
                                uint32_t val, int len)
{
    I82378State *s = I82378(dev);
    int pirq;

    pci_default_write_config(dev, address, val, len);
    if (!s->pirq_routing ||
        !ranges_overlap(address, len, I82378_PIRQ_ROUTE_BASE,
                        I82378_NUM_PIRQS)) {
        return;
    }

    /* Bits 6:4 are reserved and read as zero. */
    for (pirq = 0; pirq < I82378_NUM_PIRQS; pirq++) {
        s->parent_obj.config[I82378_PIRQ_ROUTE_BASE + pirq] &= 0x8f;
    }
    i82378_update_pic_irqs(s);
}

static void i82378_realize(PCIDevice *pci, Error **errp)
{
    DeviceState *dev = DEVICE(pci);
    I82378State *s = I82378(dev);
    uint8_t *pci_conf;
    ISABus *isabus;
    ISADevice *pit;
    ISADevice *pcspk;
    int i;

    pci_conf = pci->config;
    pci_set_word(pci_conf + PCI_COMMAND,
                 PCI_COMMAND_IO | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    pci_set_word(pci_conf + PCI_STATUS,
                 PCI_STATUS_DEVSEL_MEDIUM);

    pci_config_set_interrupt_pin(pci_conf, 1); /* interrupt pin 0 */

    if (s->pirq_routing) {
        /* PIRQ route registers default to disabled (82378ZB 3.1.25). */
        for (i = 0; i < I82378_NUM_PIRQS; i++) {
            pci_conf[I82378_PIRQ_ROUTE_BASE + i] = I82378_PIRQ_DISABLED;
        }
    }

    isabus = isa_bus_new(dev, get_system_memory(),
                         pci_address_space_io(pci), errp);
    if (!isabus) {
        return;
    }

    /* This device has:
       2 82C59 (irq)
       1 82C54 (pit)
       2 82C37 (dma)
       NMI
       Utility Bus Support Registers

       All devices accept byte access only, except timer
     */

    /* 2 82C59 (irq) */
    s->isa_irqs_in = i8259_init(isabus,
                                qemu_allocate_irq(i82378_request_out0_irq,
                                                  s, 0));
    if (s->ack_eoi) {
        /*
         * The acknowledge ends the request, so the slave may raise its
         * cascade line again before its handler clears the source. Do
         * not keep that short pulse latched in the master.
         */
        i8259_set_cascade_drop(isa_pic, true);
    }
    isa_bus_register_input_irqs(isabus, s->isa_irqs_in);

    /* 1 82C54 (pit) */
    pit = i8254_pit_init(isabus, 0x40, 0, NULL);

    /* speaker */
    pcspk = isa_new(TYPE_PC_SPEAKER);
    object_property_set_link(OBJECT(pcspk), "pit", OBJECT(pit), &error_fatal);
    if (!isa_realize_and_unref(pcspk, isabus, errp)) {
        return;
    }

    /* 2 82C37 (dma) */
    isa_create_simple(isabus, "i82374");

    /*
     * BIOS timer. The base address register at PCI configuration offset
     * 0x80 defaults to 0x78 and its enable bit is not modelled: the
     * timer always answers at 0x78.
     */
    memory_region_init_io(&s->bios_timer, OBJECT(dev),
                          &i82378_bios_timer_ops, s, "i82378-bios-timer", 4);
    memory_region_add_subregion(pci_address_space_io(pci),
                                I82378_BIOS_TIMER_BASE, &s->bios_timer);
}

static void i82378_reset(DeviceState *dev)
{
    I82378State *s = I82378(dev);
    int pirq;

    s->direct_irq_levels = 0;
    memset(s->pirq_levels, 0, sizeof(s->pirq_levels));
    if (s->pirq_routing) {
        for (pirq = 0; pirq < I82378_NUM_PIRQS; pirq++) {
            s->parent_obj.config[I82378_PIRQ_ROUTE_BASE + pirq] =
                I82378_PIRQ_DISABLED;
        }
    }
    i82378_update_pic_irqs(s);
}

static void i82378_init(Object *obj)
{
    DeviceState *dev = DEVICE(obj);
    I82378State *s = I82378(obj);

    qdev_init_gpio_out(dev, &s->cpu_intr, 1);
    qdev_init_gpio_in(dev, i82378_request_pic_irq, 16);
    qdev_init_gpio_in_named(dev, i82378_request_pirq_irq, "pirq",
                            I82378_NUM_PIRQS);
    qdev_init_gpio_in_named(dev, i82378_ext_int_ack, "ext-ack", 1);
}

static const Property i82378_properties[] = {
    /*
     * Some boards take the acknowledge cycle as the end of interrupt
     * too, because their firmware never writes one to the 8259s.
     */
    DEFINE_PROP_BOOL("ack-eoi", I82378State, ack_eoi, false),
    DEFINE_PROP_BOOL("pirq-routing", I82378State, pirq_routing, false),
};

static void i82378_class_init(ObjectClass *klass, const void *data)
{
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    DeviceClass *dc = DEVICE_CLASS(klass);

    k->realize = i82378_realize;
    k->config_write = i82378_write_config;
    k->vendor_id = PCI_VENDOR_ID_INTEL;
    k->device_id = PCI_DEVICE_ID_INTEL_82378;
    k->revision = 0x03;
    k->class_id = PCI_CLASS_BRIDGE_ISA;
    dc->vmsd = &vmstate_i82378;
    device_class_set_legacy_reset(dc, i82378_reset);
    device_class_set_props(dc, i82378_properties);
    set_bit(DEVICE_CATEGORY_BRIDGE, dc->categories);
}

static const TypeInfo i82378_type_info = {
    .name = TYPE_I82378,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(I82378State),
    .instance_init = i82378_init,
    .class_init = i82378_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void i82378_register_types(void)
{
    type_register_static(&i82378_type_info);
}

type_init(i82378_register_types)
