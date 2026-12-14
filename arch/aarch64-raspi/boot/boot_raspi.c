/*
    Copyright (C) 2013-2026, The AROS Development Team. All rights reserved.

    Desc: boot_raspi.c - Raspberry Pi hooks of the AArch64 bootstrap
*/

#include <exec/types.h>
#include <aros/macros.h>
#include <inttypes.h>
#include <aros/kernel.h>
#include <string.h>
#include <stdint.h>

#include <hardware/bcm2708.h>
#include <hardware/videocore.h>

#include "boot.h"
#include "bootmem.h"
#include "mmu.h"
#include "vc_mb.h"
#include "vc_fb.h"
#include "devicetree.h"
#include "io.h"

#undef ARM_PERIIOBASE
#define ARM_PERIIOBASE (__arm_periiobase)

uintptr_t __arm_periiobase = 0;
unsigned int __arm_socid = 0;
uintptr_t __vcmb_base = 0;
uintptr_t __rp1_base = 0;

/* The firmware reads this at the end of the file: DTOK asks for a device tree */
static uint32_t raspi_trailer[] __attribute__((section(".trailer"), used, aligned(8))) =
{
    0, 0, 0, 0,
    0x00000001, 0x00000004, 0x4b4f5444,     /* DTOK = 1 */
    0x00000020, 0x00000004, 0x4c545052      /* RPTL */
};

static void query_vmem()
{
    volatile unsigned int *vc_msg = (unsigned int *) BOOTMEMADDR(bm_mboxmsg);

    kprintf("[BOOT] Query VC memory\n");
    vc_msg[0] = AROS_LONG2LE(8 * 4);
    vc_msg[1] = AROS_LONG2LE(VCTAG_REQ);
    vc_msg[2] = AROS_LONG2LE(VCTAG_GETVCRAM);
    vc_msg[3] = AROS_LONG2LE(8);
    vc_msg[4] = 0;
    vc_msg[5] = 0;
    vc_msg[6] = 0;
    vc_msg[7] = 0;

    vcmb_write(__vcmb_base, VCMB_PROPCHAN, (void *)vc_msg);
    vc_msg = vcmb_read(__vcmb_base, VCMB_PROPCHAN);

    if (!vc_msg)
    {
        kprintf("[BOOT] GETVCRAM mailbox request failed, skipping VC memory setup\n");
        return;
    }

    kprintf("[BOOT] VC Base = %08x, Size = %08x\n", AROS_LE2LONG(vc_msg[5]), AROS_LE2LONG(vc_msg[6]));

    boot_tag(KRN_VMEMLower, AROS_LE2LONG(vc_msg[5]));
    boot_tag(KRN_VMEMUpper, AROS_LE2LONG(vc_msg[5]) + AROS_LE2LONG(vc_msg[6]));

    /* Normal Non-Cacheable (normal=1, cacheable=0). The GPU pool and
     * framebuffer live here; NC lets CPU/NEON writes write-combine into
     * bursts instead of one Device access per store. Still uncached, so it
     * stays coherent with the GPU/DMA/HVS uncached-alias reads; the write
     * buffer is drained by the dsb already issued at every GPU submit /
     * DMA kick before the engine reads.
     *
     * Clip at __arm_periiobase: firmware reports the VC region running up to
     * 0x40000000, which would otherwise overwrite the Device-nGnRnE mapping
     * of the peripheral window (0x3F000000-0x3FFFFFFF) with Normal-NC and
     * corrupt MMIO register accesses on real hardware. */
    uint32_t vc_base = AROS_LE2LONG(vc_msg[5]);
    uint32_t vc_len  = AROS_LE2LONG(vc_msg[6]);

    if (vc_base + vc_len > __arm_periiobase)
        vc_len = __arm_periiobase - vc_base;

    mmu_map_section(vc_base, vc_base, vc_len, 1, 0, 3, 0);
}

/* The firmware boots the ARM core in a temporary turbo window (e.g.
 * 1400 MHz on Pi 3B+) and drops it to the 600 MHz setpoint some tens of
 * seconds later; without an OS cpufreq governor it stays there. Request
 * the max rate once — the firmware still enforces its thermal and
 * undervolt limits on top of the setpoint. */
static void setup_arm_clock()
{
    volatile unsigned int *vc_msg = (unsigned int *) BOOTMEMADDR(bm_mboxmsg);
    uint32_t arm_cur, arm_max;

    vc_msg[0] = AROS_LONG2LE(8 * 4);
    vc_msg[1] = AROS_LONG2LE(VCTAG_REQ);
    vc_msg[2] = AROS_LONG2LE(VCTAG_GETCLKRATE);
    vc_msg[3] = AROS_LONG2LE(8);
    vc_msg[4] = AROS_LONG2LE(4);
    vc_msg[5] = AROS_LONG2LE(3);            /* clock id 3 = ARM */
    vc_msg[6] = 0;
    vc_msg[7] = 0;
    vcmb_write(__vcmb_base, VCMB_PROPCHAN, (void *)vc_msg);
    vc_msg = vcmb_read(__vcmb_base, VCMB_PROPCHAN);
    if (!vc_msg)
        return;
    arm_cur = AROS_LE2LONG(vc_msg[6]);

    vc_msg[0] = AROS_LONG2LE(8 * 4);
    vc_msg[1] = AROS_LONG2LE(VCTAG_REQ);
    vc_msg[2] = AROS_LONG2LE(VCTAG_GETCLKMAX);
    vc_msg[3] = AROS_LONG2LE(8);
    vc_msg[4] = AROS_LONG2LE(4);
    vc_msg[5] = AROS_LONG2LE(3);
    vc_msg[6] = 0;
    vc_msg[7] = 0;
    vcmb_write(__vcmb_base, VCMB_PROPCHAN, (void *)vc_msg);
    vc_msg = vcmb_read(__vcmb_base, VCMB_PROPCHAN);
    if (!vc_msg)
        return;
    arm_max = AROS_LE2LONG(vc_msg[6]);

    kprintf("[BOOT] ARM clock: setpoint %u Hz, max %u Hz\n", arm_cur, arm_max);

    if (arm_max && arm_cur < arm_max)
    {
        vc_msg[0] = AROS_LONG2LE(9 * 4);
        vc_msg[1] = AROS_LONG2LE(VCTAG_REQ);
        vc_msg[2] = AROS_LONG2LE(VCTAG_SETCLKRATE);
        vc_msg[3] = AROS_LONG2LE(12);
        vc_msg[4] = AROS_LONG2LE(12);
        vc_msg[5] = AROS_LONG2LE(3);
        vc_msg[6] = AROS_LONG2LE(arm_max);
        vc_msg[7] = 0;                      /* skip_setting_turbo = 0 */
        vc_msg[8] = 0;
        vcmb_write(__vcmb_base, VCMB_PROPCHAN, (void *)vc_msg);
        vc_msg = vcmb_read(__vcmb_base, VCMB_PROPCHAN);
        if (vc_msg)
            kprintf("[BOOT] ARM clock set to %u Hz\n", AROS_LE2LONG(vc_msg[6]));
    }
}

/*
 * The RP1 southbridge hangs off one of the BCM2712 PCIe host bridges.
 * The CPU address of that window is not fixed across board and firmware revisions
 * (0x1f_0000_0000 and 0x1c_0000_0000 both occur)
 */
static void query_rp1(void)
{
    of_node_t *axi = dt_find_node("/axi");
    of_node_t *bridge;
    of_property_t *p;
    uint32_t parent_ac;

    if (!axi)
        return;

    p = dt_find_property(axi, "#address-cells");
    parent_ac = p ? AROS_BE2LONG(*(uint32_t *)p->op_value) : 2;

    ForeachNode(&axi->on_children, bridge)
    {
        of_node_t *child;
        uint32_t child_ac, child_sc, entry_cells;
        volatile uint32_t *ranges;
        int32_t cells;
        int has_rp1 = 0;
        uintptr_t win32 = 0, win64 = 0;

        if (strncmp(bridge->on_name, "pcie", 4))
            continue;

        ForeachNode(&bridge->on_children, child)
        {
            if (!strncmp(child->on_name, "rp1", 4))
                has_rp1 = 1;
        }
        if (!has_rp1)
            continue;

        p = dt_find_property(bridge, "#address-cells");
        child_ac = p ? AROS_BE2LONG(*(uint32_t *)p->op_value) : 3;
        p = dt_find_property(bridge, "#size-cells");
        child_sc = p ? AROS_BE2LONG(*(uint32_t *)p->op_value) : 2;
        entry_cells = child_ac + parent_ac + child_sc;

        p = dt_find_property(bridge, "ranges");
        if (!p)
            return;

        ranges = p->op_value;
        cells = p->op_length / 4;

        while (cells >= (int32_t)entry_cells)
        {
            /* The first child cell is the PCI space code, not an address. */
            uint32_t space = AROS_BE2LONG(ranges[0]);
            uint64_t addr_cpu = 0, addr_len = 0;
            uint32_t i;

            ranges += child_ac;
            for (i = 0; i < parent_ac; i++)
                addr_cpu = (addr_cpu << 32) | AROS_BE2LONG(*ranges++);
            for (i = 0; i < child_sc; i++)
                addr_len = (addr_len << 32) | AROS_BE2LONG(*ranges++);

            kprintf("[BOOT] RP1 window: space %08x -> %p, %p bytes\n",
                    space, addr_cpu, addr_len);

            mmu_map_section(addr_cpu, addr_cpu, addr_len, 0, 0, 3, 0);

            if (!win32 && ((space >> 24) & 0x03) == 0x02)
                win32 = (uintptr_t)addr_cpu;
            if (!win64 && ((space >> 24) & 0x03) == 0x03)
                win64 = (uintptr_t)addr_cpu;

            cells -= entry_cells;
        }
        /*
            * Take the prefetchable window: the firmware allocates RP1's BAR1
            * from it (UART0 answers at win64 + 0x30000), while the MEM32 entry
            * describes where Linux will move RP1 once it re-enumerates PCIe.
            * Both windows are the same on C1 and D0 - the d0 overlay does not
            * touch them - so this is stepping-independent.
            */
        __rp1_base = win64;
        kprintf("[BOOT] RP1 windows: mem32 %p, mem64 %p\n", win32, win64);
        return;
    }
}

void platform_early(void *dtb)
{
    /*
     * The SoC id gates the UART and mailbox register offsets, so it has to
     * be known before serInit(). The tag itself is emitted further down.
     */
    {
        of_node_t *r = dt_find_node("/");
        of_property_t *compat = r ? dt_find_property(r, "compatible") : NULL;
        IPTR plat = 0xc43; /* default: BCM2836/2837 (Raspberry Pi 2/3) */
        if (compat)
        {
            const char *s = (const char *)compat->op_value;
            int n = (int)compat->op_length, i;
            for (i = 0; i + 7 <= n; i++)
            {
                if (s[i] == 'b' && s[i+1] == 'c' && s[i+2] == 'm' &&
                    s[i+3] == '2' && s[i+4] == '7' && s[i+5] == '1' &&
                    s[i+6] == '2')
                {
                    plat = 0x2712; /* BCM2712 (Raspberry Pi 5) */
                    break;
                }
                if (s[i] == 'b' && s[i+1] == 'c' && s[i+2] == 'm' &&
                    s[i+3] == '2' && s[i+4] == '7' && s[i+5] == '1' &&
                    s[i+6] == '1')
                {
                    plat = 0xc44; /* BCM2711 (Raspberry Pi 4) */
                    break;
                }
            }
        }
        __arm_socid = plat;
    }

    /* Prepare mapping for peripherals. Use the data from device tree here */
    of_node_t *e = dt_find_node("/soc");
    if (e)
    {
        of_property_t *p = dt_find_property(e, "ranges");
        if (p == NULL)
            while(1) asm volatile("wfe");

        /* Each ranges entry is <child-address, parent-address, size>. The
           child and size widths come from /soc, the parent width from the
           root. On the Pi 4 the root uses 2 address cells (the peripheral
           window sits above 4 GB in the bus map), so an entry is 4 cells
           rather than the 3 of the Pi 2/3. Reading it with the wrong widths
           mis-maps the MMIO window and serial dies the moment the MMU loads. */
        of_node_t *rootn = dt_find_node("/");
        of_property_t *cacp = dt_find_property(e, "#address-cells");
        of_property_t *cscp = dt_find_property(e, "#size-cells");
        of_property_t *pacp = dt_find_property(rootn, "#address-cells");
        uint32_t child_ac = cacp ? AROS_BE2LONG(*(uint32_t *)cacp->op_value) : 1;
        uint32_t child_sc = cscp ? AROS_BE2LONG(*(uint32_t *)cscp->op_value) : 1;
        uint32_t parent_ac = pacp ? AROS_BE2LONG(*(uint32_t *)pacp->op_value) : 1;
        uint32_t entry_cells = child_ac + parent_ac + child_sc;

        volatile uint32_t *ranges = p->op_value;
        int32_t cells = p->op_length / 4;

        while (cells >= (int32_t)entry_cells)
        {
            uint64_t addr_bus = 0, addr_cpu = 0, addr_len = 0;

            for (uint32_t i = 0; i < child_ac; i++)
                addr_bus = (addr_bus << 32) | AROS_BE2LONG(*ranges++);
            for (uint32_t i = 0; i < parent_ac; i++)
                addr_cpu = (addr_cpu << 32) | AROS_BE2LONG(*ranges++);
            for (uint32_t i = 0; i < child_sc; i++)
                addr_len = (addr_len << 32) | AROS_BE2LONG(*ranges++);

            (void)addr_bus;

            /* If periiobase was not set yet, do it now */
            if (__arm_periiobase == 0) {
                __arm_periiobase = (uintptr_t)addr_cpu;
            }

            /* Prepare mapping - device type (MMIO must be Device-nGnRnE,
             * not Normal-NC, or write-gathering/reordering corrupts register
             * accesses on real hardware) */
            mmu_map_section(addr_cpu, addr_cpu, addr_len, 0, 0, 3, 0);

            cells -= entry_cells;
        }
    }
    else
        while(1) asm volatile("wfe");

    __vcmb_base = __arm_periiobase + (__arm_socid == 0x2712 ? 0x7C013880 : 0xB880);

    /*
     * The Pi 4 describes additional MMIO windows on the /scb bus: the full
     * 0xFC000000 peripheral block (which contains the PCIe host bridge
     * registers at 0xFD500000) and the 1GB PCIe outbound window at
     * 0x6_0000_0000. Map the MMIO entries as device memory and skip the
     * RAM alias. Pi 2/3 device trees have no /scb node.
     */
    e = dt_find_node("/scb");
    if (e)
    {
        of_property_t *p = dt_find_property(e, "ranges");
        if (p)
        {
            of_node_t *rootn = dt_find_node("/");
            of_property_t *cacp = dt_find_property(e, "#address-cells");
            of_property_t *cscp = dt_find_property(e, "#size-cells");
            of_property_t *pacp = dt_find_property(rootn, "#address-cells");
            uint32_t child_ac = cacp ? AROS_BE2LONG(*(uint32_t *)cacp->op_value) : 1;
            uint32_t child_sc = cscp ? AROS_BE2LONG(*(uint32_t *)cscp->op_value) : 1;
            uint32_t parent_ac = pacp ? AROS_BE2LONG(*(uint32_t *)pacp->op_value) : 1;
            uint32_t entry_cells = child_ac + parent_ac + child_sc;

            volatile uint32_t *ranges = p->op_value;
            int32_t cells = p->op_length / 4;

            while (cells >= (int32_t)entry_cells)
            {
                uint64_t addr_bus = 0, addr_cpu = 0, addr_len = 0;

                for (uint32_t i = 0; i < child_ac; i++)
                    addr_bus = (addr_bus << 32) | AROS_BE2LONG(*ranges++);
                for (uint32_t i = 0; i < parent_ac; i++)
                    addr_cpu = (addr_cpu << 32) | AROS_BE2LONG(*ranges++);
                for (uint32_t i = 0; i < child_sc; i++)
                    addr_len = (addr_len << 32) | AROS_BE2LONG(*ranges++);

                (void)addr_bus;

                if (addr_cpu >= 0xFC000000UL)
                    mmu_map_section(addr_cpu, addr_cpu, addr_len, 0, 0, 3, 0);

                cells -= entry_cells;
            }
        }
    }

    /*
     * Both RP1 windows (BCM2712 D0 and C1) are mapped up front: the boot
     * UART lives behind them, and serialdebug falls back to the D0 address
     * if query_rp1() finds nothing.
     */
    if (__arm_socid == 0x2712)
    {
        mmu_map_section(0x1C00000000UL, 0x1C00000000UL, 1UL << 30, 0, 0, 3, 0);
        mmu_map_section(0x1F00000000UL, 0x1F00000000UL, 1UL << 30, 0, 0, 3, 0);
    }

    query_rp1();
}

void platform_init(void)
{
    of_node_t *e;
    uint64_t tmp;

    /*
     * Store the SoC id for the kernel's platform probe. The peripheral base
     * itself is taken from the device tree (/soc ranges) above, so it is
     * already correct; this only tells the kernel which interrupt controller
     * and timer family to expect.
     */
    boot_tag(KRN_Platform, __arm_socid);

    kprintf("[BOOT] SoC platform id 0x%x\n", __arm_socid);

    /* BCM2712 keeps the legacy block at bus 0x7C000000 into the window */
    boot_tag(KRN_PeripheralBase, __arm_periiobase +
                                 (__arm_socid == 0x2712 ? 0x7C000000 : 0));

    /*
        Check if device tree contains /soc/local_intc entry. In this case assume RasPi 2 or 3 with smp setup.
    */
    e = dt_find_node("/__symbols__");
    if (e)
    {
        of_property_t *p = dt_find_property(e, "local_intc");

        if (p)
        {
            kprintf("[BOOT] local_intc points to %s\n", p->op_value);

            e = dt_find_node(p->op_value);
            if (e)
                p = dt_find_property(e, "reg");
            else
                p = NULL;

            if (p)
            {
                uint32_t *reg = p->op_value;

                kprintf("[BOOT] Mapping local interrupt area at %p-%p\n", AROS_BE2LONG(reg[0]), AROS_BE2LONG(reg[0]) + AROS_BE2LONG(reg[1]) - 1);

                /* Prepare mapping - device type */
                uintptr_t local_base = AROS_BE2LONG(reg[0]);
                uintptr_t local_size = AROS_BE2LONG(reg[1]);
                if (local_size < 0x200000) local_size = 0x200000; /* Align to 2MB minimum */
                mmu_map_section(local_base, local_base, local_size, 0, 0, 3, 0);
            }
        }
    }

    /* Init LED(s) */
    e = dt_find_node("/leds");
    if (e)
    {
        of_node_t *led;
        kprintf("[BOOT] Configuring LEDs\n");
        ForeachNode(&e->on_children, led)
        {
            /* BCM2712 has no BCM283x GPIO block: the ACT LED sits on a
             * brcmstb controller and the PWR LED behind RP1. The GPFSEL
             * pokes below would land blindly in the /soc window. */
            if (__arm_socid == 0x2712)
                continue;

            of_property_t *p = dt_find_property(led, "gpios");
            of_property_t *st = dt_find_property(led, "status");
            int32_t gpio = 0;

            /* The Pi 400 keeps a led-act node for a light it does not have
             * and marks it disabled; driving its pin would clamp ID_SDA. */
            if (st && !strncmp(st->op_value, "disabled", 9))
                continue;

            if (p && p->op_length >= 8) {
                uint32_t *data = p->op_value;
                uint32_t phandle = AROS_BE2LONG(data[0]);
                gpio = AROS_BE2LONG(data[1]);
                of_node_t *bus = dt_find_node_by_phandle(phandle);

                kprintf("[BOOT] %s: GPIO%d (%08x %08x %08x)\n", led->on_name, gpio,
                    AROS_BE2LONG(data[0]), AROS_BE2LONG(data[1]), AROS_BE2LONG(data[2]));
                if (bus)
                {
                    kprintf("[BOOT] LED attached to %s\n", bus->on_name);

                    if (strncmp(bus->on_name, "gpio", 4) == 0)
                    {
                        int gpio_sel = gpio / 10;
                        int gpio_soff = 3 * (gpio - 10 * gpio_sel);
                        of_property_t *trg = dt_find_property(led, "linux,default-trigger");
                        int on = trg && !strncmp(trg->op_value, "default-on", 11);
                        int low = (p->op_length >= 12) && (AROS_BE2LONG(data[2]) & 1);

                        kprintf("[BOOT] GPFSEL=%x, bit=%d\n", gpio_sel * 4, gpio_soff);

                        /* Configure GPIO as output */
                        tmp = rd32le(GPFSEL0 + 4*gpio_sel);
                        tmp &= ~(7 << gpio_soff);
                        tmp |= (1 << gpio_soff);
                        wr32le(GPFSEL0 + 4*gpio_sel, tmp);

                        /* Turn LED off, leave PWR-LED on */
                        wr32le((on != low ? GPSET0 : GPCLR0) + 4 * (gpio / 32),
                               1 << (gpio % 32));
                    }
                }
            }
        }
    }

    /* Only picks the framebuffer default; drivers ask the firmware themselves */
    int emulated = !vcmb_firmware_present(__vcmb_base,
                                          (unsigned int *)BOOTMEMADDR(bm_mboxmsg));

    if (emulated)
        kprintf("[BOOT] no VideoCore firmware - running emulated\n");

    if (vcfb_init(emulated))
    {
        boot_tag(KRN_FuncPutC, (IPTR)fb_Putc);

        /* Hand the linear framebuffer to the kernel/graphics HIDD. The
           surface lives in the VideoCore region, which query_vmem() maps. */
        boot_tag(KRN_FBAddr, (IPTR)vcfb_base);
        boot_tag(KRN_FrameBufferWidth, vcfb_width);
        boot_tag(KRN_FrameBufferHeight, vcfb_height);
        boot_tag(KRN_FrameBufferDepth, vcfb_depth);
        boot_tag(KRN_FrameBufferPitch, vcfb_pitch);
    }
}

void platform_late(uint64_t first_mem_size)
{
    /* Only the range the kernel is placed in has to be sizeable. */
    if (first_mem_size && ((first_mem_size >> 20) < 256))
    {
        kprintf("[BOOT] MISMATCHED FILES: start.elf and fixup.dat do not fit to each other!\n");
        while(1) asm volatile("wfi");
    }

    query_vmem();
    setup_arm_clock();
}
