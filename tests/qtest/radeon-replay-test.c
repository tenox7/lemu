/*
 * QTest: replay a guest driver's register accesses on the radeon device
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A trace of a real guest on another emulation (QEMU's -d trace:ati_mm_*
 * or trace:radeon_mm_* output, one access per line: "<event> <size>
 * <offset> [name] <- or -> <value>") is played back on radeon: writes are
 * written, reads are read and compared with what the guest got then. It
 * prints every read that differs, so a guest that can only be tried on a
 * long boot (HP-UX takes 10 minutes) can be checked first. It runs only
 * when RADEON_REPLAY_TRACE names the trace; RADEON_REPLAY_MODEL and
 * RADEON_REPLAY_ARGS give the model and extra device properties.
 *
 * The trace has the values as the chip saw them: where the guest turned on
 * APER_REG_ENDIAN (CONFIG_CNTL bits 5:4: 1 both halves of the register
 * aperture, 2 the upper one, 3 the lower one; the CSQ apertures never) the
 * replay swaps them as the guest's CPU did.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "libqos/pci.h"
#include "pci-boot.h"
#include "qemu/bswap.h"

#define CONFIG_CNTL         0x00e0

static bool replay_swapped(uint32_t config_cntl, uint64_t off)
{
    unsigned int mode = (config_cntl >> 4) & 3;
    bool upper = off & 0x8000;

    off &= 0x7fff;
    if ((off >= 0x1000 && off < 0x1200) || (off >= 0x1300 && off < 0x1400)) {
        return false;   /* the CSQ PIO apertures */
    }
    return mode == 1 || (mode == 2 && upper) || (mode == 3 && !upper);
}


static void test_replay(void)
{
    const char *path = getenv("RADEON_REPLAY_TRACE");
    const char *model = getenv("RADEON_REPLAY_MODEL") ?: "rv200";
    const char *extra = getenv("RADEON_REPLAY_ARGS") ?: "";
    unsigned long reads = 0, writes = 0, diffs = 0, lineno = 0;
    uint32_t config_cntl = 0;
    char line[512];
    QOSState *qs;
    QPCIDevice *dev;
    QPCIBar mmio;
    FILE *f;

    if (!path) {
        g_test_skip("RADEON_REPLAY_TRACE is not set");
        return;
    }
    f = fopen(path, "r");
    g_assert(f);
    qs = pci_boot("-vga none -device radeon,model=%s,addr=04.0%s", model,
                  extra);
    dev = qpci_device_find(qs->pcibus, QPCI_DEVFN(4, 0));
    g_assert(dev);
    qpci_device_enable(dev);
    mmio = qpci_iomap(dev, 2, NULL);

    while (fgets(line, sizeof(line), f)) {
        char ev[64], dir[8];
        unsigned size;
        uint64_t off, val;
        char *p;
        int n;

        lineno++;
        /* the register name may be empty: take the arrow as the anchor */
        p = strstr(line, "<-");
        if (!p) {
            p = strstr(line, "->");
        }
        if (!p || sscanf(line, "%63s %u %" SCNx64, ev, &size, &off) != 3 ||
            sscanf(p, "%7s %" SCNx64 "%n", dir, &val, &n) != 2 ||
            size != 4 || off >= 0x10000) {
            continue;
        }
        if (!strcmp(dir, "<-")) {
            uint32_t v = val;

            qpci_io_writel(dev, mmio, off,
                           replay_swapped(config_cntl, off) ? bswap32(v) : v);
            if ((off & 0x7fff) == CONFIG_CNTL) {
                config_cntl = v;
            }
            writes++;
        } else {
            uint32_t got = qpci_io_readl(dev, mmio, off);

            if (replay_swapped(config_cntl, off)) {
                got = bswap32(got);
            }

            reads++;
            if (got != (uint32_t)val) {
                diffs++;
                if (diffs <= 400) {
                    g_test_message("line %lu: read 0x%04" PRIx64
                                   " got 0x%08x, guest saw 0x%08" PRIx64,
                                   lineno, off, got, val);
                }
            }
        }
    }
    fclose(f);
    g_test_message("%lu writes, %lu reads, %lu reads differ", writes, reads,
                   diffs);
    g_free(dev);
    qtest_shutdown(qs);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/radeon/replay", test_replay);
    return g_test_run();
}
