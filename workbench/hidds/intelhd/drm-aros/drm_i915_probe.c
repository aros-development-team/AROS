/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    Minimal IntelHD GPU probe for AROS.
    Detects the GPU chipset from the PCI device ID and maps MMIO.
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <asm/io.h>

#include <drm-compat/drm_compat_types.h>
#include <drm-compat/drm_compat_pci.h>
#include <drm-compat/drm_compat_funcs.h>
#include <drm-aros/drm_aros_pci.h>
#include <libdrm/arosdrm.h>
#include <uapi/drm/drm_mode.h>

#include "../intelhd_intern.h"

/*
 * Maximum GTT aperture mapping size. The scanout framebuffer only needs
 * pitch*height bytes; 16 MB covers every supported mode with headroom.
 */
#define I915_GTT_MAP_MAX    (16UL * 1024 * 1024)
/* SNB/IVB: keep the BIOS scanout at GTT offset 0 untouched and place the
 * write-back scanout in a second, reserved window.  The BAR2 mapping must
 * cover both windows. */
#define I915_SCANOUT_GTT_OFFSET (16UL * 1024 * 1024)
#define I915_GTT_WINDOW_MAX     (32UL * 1024 * 1024)

#ifndef INTELHD_EDP_DOUBLE
#define INTELHD_EDP_DOUBLE 0
#endif

/*
 * Write-back scanout backing store. Allocate it from exec, like the known-good
 * fix11 build, and keep the pointer out of the module BSS: a 16 MB BSS array
 * can overlap the library base/carddata in some loader layouts, and the seed
 * copy then turns carddata fields into screen pixels (the Haswell garbage
 * pitch/mode + white-screen regression).
 */
static UBYTE *intelhd_wb_scanout = NULL;
static UBYTE *intelhd_wb_scanout2 = NULL;

struct gpu_info {
    UWORD device_id;
    ULONG generation;
    const char *name;
};

static const struct gpu_info intel_gpu_table[] = {
    /* Gen 2/3 (i8xx/i9xx) */
    { 0x3577, 20, "i830M" },
    { 0x2562, 20, "i845G" },
    { 0x3582, 30, "i852GM/i855GM" },
    { 0x2572, 30, "i865G" },
    { 0x2582, 30, "i915G" },
    { 0x2592, 30, "i915GM" },
    { 0x2772, 30, "i945G" },
    { 0x27A2, 30, "i945GM" },
    { 0x27AE, 30, "i945GME" },
    { 0x2972, 30, "i946GZ" },
    { 0x2982, 30, "G35" },
    { 0x2992, 30, "Q965" },
    { 0x29A2, 30, "G965" },
    { 0x29B2, 30, "Q35" },
    { 0x29C2, 30, "G33" },
    { 0x29D2, 30, "Q33" },
    { 0x2A02, 30, "GM965" },
    { 0x2A12, 30, "GME965" },
    { 0x2A42, 30, "GM45" },
    { 0x2E02, 30, "G41" },
    { 0x2E12, 30, "B43" },
    { 0x2E22, 30, "G45" },
    { 0x2E32, 30, "Q45" },
    { 0x2E42, 30, "G43" },
    { 0x2E92, 30, "B43" },
    /* Gen 4 (Ironlake) */
    { 0x0042, 40, "Ironlake Desktop" },
    { 0x0046, 40, "Ironlake Mobile" },
    /* Gen 5 (Sandy Bridge) */
    { 0x0102, 50, "Sandy Bridge GT1" },
    { 0x0112, 50, "Sandy Bridge GT2" },
    { 0x0122, 50, "Sandy Bridge GT2+" },
    { 0x0106, 50, "Sandy Bridge GT1 Mobile" },
    { 0x0116, 50, "Sandy Bridge GT2 Mobile" },
    { 0x0126, 50, "Sandy Bridge GT2+ Mobile" },
    { 0x010A, 50, "Sandy Bridge Server" },
    /* Gen 6 (Ivy Bridge) */
    { 0x0152, 60, "Ivy Bridge GT1" },
    { 0x0162, 60, "Ivy Bridge GT2" },
    { 0x0156, 60, "Ivy Bridge GT1 Mobile" },
    { 0x0166, 60, "Ivy Bridge GT2 Mobile" },
    { 0x015A, 60, "Ivy Bridge Server" },
    /* Gen 7 (Haswell) */
    { 0x0402, 70, "Haswell GT1" },
    { 0x0412, 70, "Haswell GT2" },
    { 0x0422, 70, "Haswell GT3" },
    { 0x0406, 70, "Haswell GT1 Mobile" },
    { 0x0416, 70, "Haswell GT2 Mobile" },
    { 0x0426, 70, "Haswell GT3 Mobile" },
    { 0x040A, 70, "Haswell Server" },
    { 0x041A, 70, "Haswell Server" },
    { 0x042A, 70, "Haswell Server" },
    { 0x040B, 70, "Haswell" },
    { 0x041B, 70, "Haswell" },
    { 0x042B, 70, "Haswell" },
    { 0x040E, 70, "Haswell ULT" },
    { 0x041E, 70, "Haswell ULT" },
    { 0x042E, 70, "Haswell ULT" },
    { 0x0C02, 70, "Haswell SDV" },
    { 0x0C12, 70, "Haswell SDV" },
    { 0x0C22, 70, "Haswell SDV" },
    { 0x0C06, 70, "Haswell SDV Mobile" },
    { 0x0C16, 70, "Haswell SDV Mobile" },
    { 0x0C26, 70, "Haswell SDV Mobile" },
    { 0x0A02, 70, "Haswell ULT SDV" },
    { 0x0A12, 70, "Haswell ULT SDV" },
    { 0x0A22, 70, "Haswell ULT SDV" },
    { 0x0A06, 70, "Haswell ULT SDV Mobile" },
    { 0x0A16, 70, "Haswell ULT SDV Mobile" },
    { 0x0A26, 70, "Haswell ULT SDV Mobile" },
    { 0x0D02, 70, "Haswell CRW" },
    { 0x0D12, 70, "Haswell CRW" },
    { 0x0D22, 70, "Haswell CRW" },
    { 0x0D06, 70, "Haswell CRW Mobile" },
    { 0x0D16, 70, "Haswell CRW Mobile" },
    { 0x0D26, 70, "Haswell CRW Mobile" },
    /* Gen 7.5 (Broadwell) */
    { 0x1602, 75, "Broadwell GT1" },
    { 0x1606, 75, "Broadwell GT1 ULT" },
    { 0x160B, 75, "Broadwell GT1 Iris" },
    { 0x160E, 75, "Broadwell GT1 ULX" },
    { 0x1612, 75, "Broadwell GT2" },
    { 0x1616, 75, "Broadwell GT2 ULT" },
    { 0x161B, 75, "Broadwell GT2 Iris" },
    { 0x161E, 75, "Broadwell GT2 ULX" },
    { 0x1622, 75, "Broadwell GT3" },
    { 0x1626, 75, "Broadwell GT3 ULT" },
    { 0x162B, 75, "Broadwell GT3 Iris 6100" },
    { 0x162E, 75, "Broadwell GT3 ULX" },
    { 0x1632, 75, "Broadwell GT3" },
    { 0x1636, 75, "Broadwell GT3 ULT" },
    { 0x163B, 75, "Broadwell GT3 Iris Pro P6300" },
    { 0x163E, 75, "Broadwell GT3 ULX" },
    /* Gen 8 (Broadwell DT) */
    { 0x22B0, 80, "Cherryview" },
    { 0x22B1, 80, "Cherryview" },
    { 0x22B2, 80, "Cherryview" },
    { 0x22B3, 80, "Cherryview" },
    /* Gen 9 (Skylake) */
    { 0x1902, 90, "Skylake GT1" },
    { 0x1906, 90, "Skylake GT1 ULT" },
    { 0x190B, 90, "Skylake GT1" },
    { 0x190E, 90, "Skylake GT1 ULX" },
    { 0x1912, 90, "Skylake GT2" },
    { 0x1916, 90, "Skylake GT2 ULT" },
    { 0x191B, 90, "Skylake GT2f" },
    { 0x191E, 90, "Skylake GT2 ULX" },
    { 0x1922, 90, "Skylake GT3" },
    { 0x1926, 90, "Skylake GT3 ULT" },
    { 0x192B, 90, "Skylake GT3e" },
    { 0x192E, 90, "Skylake GT3 ULX" },
    { 0x1932, 90, "Skylake GT4" },
    { 0x1936, 90, "Skylake GT4 ULT" },
    { 0x193B, 90, "Skylake GT4e" },
    { 0x193E, 90, "Skylake GT4 ULX" },
    { 0x190D, 90, "Skylake" },
    { 0x191D, 90, "Skylake" },
    { 0x192D, 90, "Skylake" },
    { 0x193D, 90, "Skylake" },
    /* Gen 9 (Broxton) */
    { 0x0A84, 90, "Broxton" },
    { 0x1A84, 90, "Broxton" },
    { 0x1A85, 90, "Broxton" },
    { 0x5A84, 90, "Broxton" },
    { 0x5A85, 90, "Broxton" },
    /* Gen 9 (Kabylake) */
    { 0x5902, 90, "Kabylake GT1" },
    { 0x5906, 90, "Kabylake GT1 ULT" },
    { 0x590B, 90, "Kabylake GT1" },
    { 0x590E, 90, "Kabylake GT1 ULX" },
    { 0x5912, 90, "Kabylake GT2" },
    { 0x5916, 90, "Kabylake GT2 ULT" },
    { 0x591B, 90, "Kabylake GT2" },
    { 0x591E, 90, "Kabylake GT2 ULX" },
    { 0x5922, 90, "Kabylake GT3" },
    { 0x5926, 90, "Kabylake GT3 ULT" },
    { 0x592B, 90, "Kabylake GT3" },
    { 0x592E, 90, "Kabylake GT3 ULX" },
    { 0x591D, 90, "Kabylake" },
    { 0x593D, 90, "Kabylake" },
    /* Gen 9.5 (Coffeelake) */
    { 0x3E90, 95, "Coffeelake GT1" },
    { 0x3E93, 95, "Coffeelake GT1" },
    { 0x3E91, 95, "Coffeelake GT2" },
    { 0x3E92, 95, "Coffeelake GT2" },
    { 0x3E96, 95, "Coffeelake GT2" },
    { 0x3E94, 95, "Coffeelake GT3" },
    { 0x3E99, 95, "Coffeelake" },
    { 0x3E9C, 95, "Coffeelake" },
    { 0x3EA0, 95, "Coffeelake" },
    { 0x3EA4, 95, "Coffeelake" },
    { 0x3EA1, 95, "Coffeelake" },
    { 0x3EA8, 95, "Coffeelake" },
    { 0x3E9A, 95, "Coffeelake" },
    /* Gen 10 (Cannonlake) */
    { 0x5A52, 100, "Cannonlake GT2" },
    { 0x5A51, 100, "Cannonlake" },
    { 0x5A59, 100, "Cannonlake" },
    { 0x5A5C, 100, "Cannonlake" },
    { 0x5A50, 100, "Cannonlake" },
    /* Gen 11 (Icelake) */
    { 0x8A56, 110, "Icelake GT1" },
    { 0x8A52, 110, "Icelake GT2" },
    { 0x8A5A, 110, "Icelake GT3" },
    { 0x8A54, 110, "Icelake" },
    { 0x8A58, 110, "Icelake" },
    { 0x8A5C, 110, "Icelake" },
    { 0x8A50, 110, "Icelake" },
    /* Gen 12 (Tigerlake) */
    { 0x9A60, 120, "Tigerlake" },
    { 0x9A68, 120, "Tigerlake" },
    { 0x9A70, 120, "Tigerlake" },
    { 0x9A40, 120, "Tigerlake" },
    { 0x9A49, 120, "Tigerlake" },
    { 0x9A59, 120, "Tigerlake" },
    { 0x9A78, 120, "Tigerlake" },
    /* Sentinel */
    { 0x0000,   0, NULL }
};

static const struct gpu_info *find_gpu(UWORD device_id)
{
    const struct gpu_info *gpu = intel_gpu_table;
    while (gpu->device_id != 0)
    {
        if (gpu->device_id == device_id)
            return gpu;
        gpu++;
    }
    return NULL;
}

/*
 * Whether the AROS IntelHD display path currently supports this GPU.
 *
 * The Gen 9+ code drives the SKL display engine (PLANE_CTL, shared DPLLs, DDI).
 * Haswell/Broadwell (70/75) use the DDI engine with DSPCNTR planes, and
 * Sandy/Ivy Bridge (50/60) use the pre-DDI legacy engine (DSPCNTR + CPU pipe
 * timing + FDI/PCH or CPU DP-A eDP). Both older families are handled by the
 * generation-aware paths in intelhd_modeset.c and the probe.
 *
 * Gen <= 4x (Ironlake and older: Gen 2-5) is a totally different display
 * engine (analog PLLs, no FDI/DDI) and is still disarmed so the machine falls
 * back to another monitor driver (e.g. VESA).
 */
#ifndef INTELHD_EDP_STRETCH
#define INTELHD_EDP_STRETCH 0
#endif
#ifndef INTELHD_EDP_ASPECT
#define INTELHD_EDP_ASPECT 0
#endif

BOOL intelhd_edp_experiment(struct IntelHDCardData *carddata)
{
#if !INTELHD_EDP_STRETCH && !INTELHD_EDP_ASPECT
    (void)carddata;
    return FALSE;   /* release/default: stable 1:1 centered path */
#endif

    if (!carddata || !carddata->pdev)
        return FALSE;

    /*
     * Device IDs are shared by many OEM laptops (0x0a16 is both the Dell
     * E7440 and the HP Envy 15). The experiment is Dell-only, so check the
     * PCI subsystem vendor as well.
     */
    /* HP Envy 15 (HSW ULT eDP) is the other allowlisted test machine. */
    if (carddata->pdev->subsystem_vendor == 0x103c &&
        carddata->pdev->device == 0x0a16)
        return TRUE;

    if (carddata->pdev->subsystem_vendor != 0x1028)   /* Dell */
        return FALSE;

    switch (carddata->pdev->device)
    {
    case 0x0a16:   /* Dell E7440 HSW ULT eDP */
    case 0x0416:   /* Dell E6540 HSW eDP */
        return TRUE;
    default:
        return FALSE;
    }
}

BOOL i915_display_supported(UWORD device_id)
{
    const struct gpu_info *gpu = find_gpu(device_id);
    if (!gpu)
        return FALSE;

    /* Gen 9+ use PLANE_CTL + the SKL scaler (fully supported). Haswell(70) and
     * Broadwell(75) use DDI + DSPCNTR. Sandy(50)/Ivy(60) use DSPCNTR + CPU
     * pipe timing with FDI/PCH external ports and CPU DP-A eDP (Phase D).
     * i8xx/9xx/G4x/Ironlake (20..49) still use the legacy engine (Phase E) and
     * stay disarmed (VESA fallback). */
    return gpu->generation >= 90 ||
           gpu->generation == 70 ||
           gpu->generation == 75 ||
           gpu->generation == 50 ||
           gpu->generation == 60;
}

/*
 * Reserve a physical address range so the AROS memory allocator never hands
 * it out again. On some machines (e.g. the Skylake PC) the BIOS e820 map
 * wrongly reports the IntelHD GPU apertures as usable RAM. The driver maps and
 * writes them as device memory (MMIO registers + the BAR2 GTT scanout
 * framebuffer); if AROS also owns that RAM, the GPU writes silently corrupt
 * the heap and surface as random crashes in unrelated modules.
 *
 * AllocAbs() carves the range out of the system pool using the allocator's own
 * splitting logic (works for both the TLSF and the standard allocator). The
 * allocation is deliberately never freed so the range stays reserved. This
 * makes the IntelHD driver self-contained: no GRUB memlimit= workaround needed.
 *
 * Returns TRUE if the whole range is now reserved by us.
 */
static BOOL i915_reserve_range(resource_size_t base, unsigned long size,
                               const char *what)
{
    APTR res;

    if (!base || !size)
        return FALSE;

    res = AllocAbs((IPTR)size, (APTR)(IPTR)base);
    if (res)
    {
        IBUG("[i915] Reserved %s: 0x%08lx..0x%08lx (%lu bytes)\n",
            what, (unsigned long)base,
            (unsigned long)(base + size - 1), size);
        return TRUE;
    }

    IBUG("[i915] %s 0x%08lx..0x%08lx (%lu bytes) not free in AROS pool - "
        "left as-is (no overlap to protect)\n",
        what, (unsigned long)base,
        (unsigned long)(base + size - 1), size);
    return FALSE;
}

/* Diagnostic: dump the system memory headers so we can see where the GPU
 * aperture (0xd0000000) sits and whether the kernel capped RAM below it. */
static void i915_dump_memlist(void)
{
    struct MemHeader *mh;
    int i = 0;

    IBUG("[i915] --- AROS MemList dump ---\n");
    for (mh = (struct MemHeader *)SysBase->MemList.lh_Head;
         mh && mh->mh_Node.ln_Succ;
         mh = (struct MemHeader *)mh->mh_Node.ln_Succ)
    {
        IBUG("[i915] MH[%d] %s: 0x%p..0x%p free=0x%p\n", i++,
            mh->mh_Node.ln_Name ? (char *)mh->mh_Node.ln_Name : (char *)"?",
            mh->mh_Lower, mh->mh_Upper, (APTR)(IPTR)mh->mh_Free);
    }
}

/* Diagnostic: raw legacy PCI config-space access, same method the kernel scan
 * uses. Confirms whether the GPU is reachable via ports 0xCF8/0xCFC and prints
 * its class + BARs, so we can compare against what the kernel scan should see. */
#define I915_PCI_CFG_ADDR   0xcf8
#define I915_PCI_CFG_DATA   0xcfc

static ULONG i915_raw_cfg_read(ULONG bus, ULONG dev, ULONG fn, ULONG reg)
{
    ULONG addr = 0x80000000UL | (bus << 16) | (dev << 11) | (fn << 8) |
                 (reg & 0xfc) | ((reg & 0xf0) << 24);
    outl(addr, I915_PCI_CFG_ADDR);
    return inl(I915_PCI_CFG_DATA);
}

static void i915_dump_raw_pci(void)
{
    ULONG bus, dev, fn;

    IBUG("[i915] --- raw PCI config scan ---\n");
    for (bus = 0; bus < 256; bus++)
    {
        for (dev = 0; dev < 32; dev++)
        {
            for (fn = 0; fn < 8; fn++)
            {
                ULONG vendor = i915_raw_cfg_read(bus, dev, fn, 0x00) & 0xffff;
                ULONG class;

                if (vendor == 0xffff || vendor == 0x0000)
                {
                    if (fn == 0)
                        break;
                    continue;
                }

                class = (i915_raw_cfg_read(bus, dev, fn, 0x08) >> 16) & 0xffff;

                if ((class >> 8) == 0x03)
                {
                    IBUG("[i915] PCI %02lx:%02lx.%lx vendor=0x%04lx class=0x%04lx "
                        "BAR0=0x%08lx BAR2=0x%08lx\n",
                        bus, dev, fn, vendor, class,
                        i915_raw_cfg_read(bus, dev, fn, 0x10),
                        i915_raw_cfg_read(bus, dev, fn, 0x18));
                }

                if (!(i915_raw_cfg_read(bus, dev, fn, 0x0c) & 0x00800000))
                    break;
            }
        }
    }
}

/* Tiny MMIO-round-trip delay (mirrors intelhd_modeset.c intelhd_delay). */
static void intelhd_delay_probe(struct IntelHDCardData *carddata, ULONG count)
{
    ULONG i;
    for (i = 0; i < count; i++)
        INTEL_READ(carddata, 0);
}

/*
 * Classify a DP/DP++/LSPCON sink over the DP AUX channel.
 *
 * A PASSIVE DP++ (dual-mode level-shifter) adapter has NO DPCD: AUX reads time
 * out. A real DP sink or an active LSPCON bridge answers DPCD (rev at 0x00,
 * LSPCON mode/device at 0x02/0x0a). This tells us whether the Linux LSPCON
 * quirks (intelhd_lspcon.c) are worth porting.
 *
 * Returns: 0 = no DPCD (passive adapter), 1 = DPCD present, -1 = AUX failed.
 */
static int i915_probe_dpcd(struct IntelHDCardData *carddata, ULONG dport)
{
    ULONG aux_ctl  = 0x64010 + (dport & 0x7) * 0x100;
    ULONG aux_data = 0x64014 + (dport & 0x7) * 0x100;
    ULONG status, v;
    int try;

    /* DP AUX native read, address 0x00: header 0x9, addr 0x00, size-1 = 0. */
    INTEL_WRITE(carddata, aux_data, 0x90000000UL);   /* 0x9 | addr 0x00 | len 0 */
    INTEL_WRITE(carddata, aux_ctl, 0xFE0003FFUL | (4UL << 20));

    status = 0;
    for (try = 0; try < 100; try++)
    {
        status = INTEL_READ(carddata, aux_ctl);
        if (!(status & (1UL << 31)))     /* SEND_BUSY */
            break;
        intelhd_delay_probe(carddata, 100);
    }

    if (status & ((1UL << 28) | (1UL << 25)))   /* TIME_OUT | RECEIVE_ERROR */
    {
        bug("[i915] DPCD probe port %lu: no DPCD (AUX timeout) -> passive DP++ adapter\n",
            dport);
        return 0;
    }

    v = INTEL_READ(carddata, aux_data);
    if (((v >> 28) & 0xf) != 0)
    {
        bug("[i915] DPCD probe port %lu: non-ACK reply 0x%08lx -> no clear DPCD\n", dport, v);
        return 0;
    }

    /*
     * Valid DPCD revision is 0x10..0x14. A 0x00/0xff reply means the adapter
     * ACKed but has no real DPCD - passive DP++ (level shifter) / HDMI sink,
     * NOT an LSPCON or real DP device.
     */
    {
        ULONG rev = (v >> 24) & 0xff;
        if (rev < 0x10 || rev > 0x14)
        {
            bug("[i915] DPCD probe port %lu: DPCD rev = 0x%02lx (invalid) -> passive DP++ adapter, not LSPCON\n",
                dport, rev);
            return 0;
        }
        bug("[i915] DPCD probe port %lu: DPCD rev = 0x%02lx (active DP/PCON path)\n",
            dport, rev);
        return 1;
    }
}

/*
 * Decode a fully-programmed pipe/transcoder timing block (HTOTAL..VSYNC) into
 * a DRM mode. Register layout (i915_reg.h / Linux intel_get_pipe_timings):
 *   HTOTAL/VTOTAL : [15:0] = display-1, [31:16] = total-1
 *   HSYNC/VSYNC   : [15:0] = sync start-1, [31:16] = sync end-1
 * Used on pre-DDI generations to rebuild the exact BIOS mode, so the desktop
 * boots at the timing the BIOS already drove through FDI/PCH (or the fixed
 * eDP panel) instead of an arbitrary DMT default that would desync it.
 */
static BOOL i915_read_pipe_mode(struct IntelHDCardData *carddata, ULONG base,
                                struct drm_mode_modeinfo *m)
{
    ULONG htotal = INTEL_READ(carddata, base + 0x00);
    ULONG hsync  = INTEL_READ(carddata, base + 0x08);
    ULONG vtotal = INTEL_READ(carddata, base + 0x0c);
    ULONG vsync  = INTEL_READ(carddata, base + 0x14);
    ULONG hd = (htotal & 0xffff) + 1;
    ULONG ht = ((htotal >> 16) & 0xffff) + 1;
    ULONG vd = (vtotal & 0xffff) + 1;
    ULONG vt = ((vtotal >> 16) & 0xffff) + 1;

    if (hd < 64 || hd > 8192 || vd < 64 || vd > 8192 ||
        ht < hd || vt < vd)
        return FALSE;

    m->clock       = (ht * vt * 60) / 1000;   /* just informational */
    m->hdisplay    = hd;
    m->hsync_start = (hsync & 0xffff) + 1;
    m->hsync_end   = ((hsync >> 16) & 0xffff) + 1;
    m->htotal      = ht;
    m->hskew       = 0;
    m->vdisplay    = vd;
    m->vsync_start = (vsync & 0xffff) + 1;
    m->vsync_end   = ((vsync >> 16) & 0xffff) + 1;
    m->vtotal      = vt;
    m->vscan       = 0;
    m->vrefresh    = 60;
    m->flags       = 0;
    m->type        = DRM_MODE_TYPE_PREFERRED | DRM_MODE_TYPE_DRIVER;
    m->name[0]     = '\0';

    if (m->hsync_start < hd || m->hsync_end <= m->hsync_start ||
        m->hsync_end > ht || m->vsync_start < vd ||
        m->vsync_end <= m->vsync_start || m->vsync_end > vt)
        return FALSE;

    return TRUE;
}

/*
 * EDID failed on an external output: the BIOS-established transcoder timing is
 * then the only hint of what the sink accepts (e.g. a passive DP->HDMI adapter
 * leaves the port pre-programmed at the monitor's 1920x1080). Prefer the static
 * mode that matches it, so the compositor does not default to 1024x768, which
 * such a sink may not support.
 *
 * For pre-DDI external outputs (Sandy/Ivy) there is no DP AUX path: external
 * sinks are reached through the PCH (HDMI/DVI/VGA) and EDID needs GMBUS, which
 * is not wired up yet. Those generations MUST boot at the exact BIOS timing,
 * because the FDI link to the PCH and the PCH transcoder were trained by the
 * BIOS for that timing and the driver deliberately does not reprogram them.
 * Pre-DDI eDP is different: it lives on the CPU DP port A and does have an AUX
 * channel, but if EDID fails its CPU-pipe timing is still the BIOS mode to keep.
 */
static void i915_prefer_bios_mode(struct IntelHDCardData *carddata)
{
    ULONG trans = (carddata->display_trans != 0xFFFFFFFF) ? carddata->display_trans : 0;
    ULONG htotal = INTEL_READ(carddata, 0x60000 + trans * 0x1000);
    ULONG vtotal = INTEL_READ(carddata, 0x6000c + trans * 0x1000);
    ULONG bh = (htotal & 0xffff) + 1;    /* HTOTAL[15:0] = hdisplay-1 */
    ULONG bv = (vtotal & 0xffff) + 1;    /* VTOTAL[15:0] = vdisplay-1 */

    if (carddata->output_type == INTEL_OUTPUT_LEGACY)
    {
        ULONG pipe = (carddata->display_pipe != 0xFFFFFFFF) ?
                     carddata->display_pipe : 0;
        /*
         * Pre-DDI eDP (Sandy/Ivy CPU DP port A) and the CPU pipe that feeds
         * FDI to the PCH both use the regular CPU transcoder timing block at
         * 0x60000 + pipe*0x1000. There is no separate TRANSCODER_EDP timing
         * block on these generations, so never read 0x6f000 here.
         */
        ULONG base = 0x60000 + pipe * 0x1000;
        struct drm_mode_modeinfo m;

        /* The desktop resolution the BIOS actually scans out is the pipe
         * SOURCE size (PIPESRC), which the panel fitter may scale up to the
         * larger output timing in HTOTAL/VTOTAL. Offer the SOURCE as the
         * preferred mode: on the first mode set the driver then finds the
         * hardware already scanning that source and leaves the BIOS-trained
         * pipe/FDI/PCH programming untouched (signal preserved). */
        {
            ULONG src = INTEL_READ(carddata, 0x6001c + pipe * 0x1000);
            ULONG sw = ((src >> 16) & 0xffff) + 1;
            ULONG sh = (src & 0xffff) + 1;

            if (i915_read_pipe_mode(carddata, base, &m))
            {
                /* Output/sink timing (what FDI/PCH drives) is fixed. */
                carddata->bios_hdisplay = m.hdisplay;
                carddata->bios_vdisplay = m.vdisplay;

                /* The CPU pipe timing is the panel's fixed timing on pre-DDI
                 * eDP: use it as the panel-native size for the mode filter. */
                if (carddata->is_edp)
                {
                    carddata->panel_width  = m.hdisplay;
                    carddata->panel_height = m.vdisplay;
                }

                if (sw >= 64 && sh >= 64 &&
                    sw <= m.htotal && sh <= m.vtotal)
                {
                    m.hdisplay = sw;
                    m.vdisplay = sh;
                    if (m.hsync_start < sw)
                        m.hsync_start = sw;
                    if (m.vsync_start < sh)
                        m.vsync_start = sh;
                }

                bug("[i915] BIOS legacy mode: %ux%u source (output %lux%lu, "
                    "htotal=%u vtotal=%u, %s) used as preferred\n",
                    (unsigned)m.hdisplay, (unsigned)m.vdisplay,
                    (unsigned long)carddata->bios_hdisplay,
                    (unsigned long)carddata->bios_vdisplay,
                    (unsigned)m.htotal, (unsigned)m.vtotal,
                    carddata->is_edp ? "eDP panel" : "FDI/PCH output");
                {
                    ULONG pl = 0x70180 + pipe * 0x1000;
                    bug("[i915] legacy regs: DSPCNTR=0x%08lx STRIDE=0x%08lx "
                        "POS=0x%08lx SIZE=0x%08lx SURF=0x%08lx LINOFF=0x%08lx "
                        "TILEOFF=0x%08lx PF_CTL=0x%08lx PF_WIN_SZ=0x%08lx "
                        "PIPECONF=0x%08lx\n",
                        INTEL_READ(carddata, pl),
                        INTEL_READ(carddata, pl + 0x08),
                        INTEL_READ(carddata, pl + 0x0c),
                        INTEL_READ(carddata, pl + 0x10),
                        INTEL_READ(carddata, pl + 0x1c),
                        INTEL_READ(carddata, pl + 0x04),
                        INTEL_READ(carddata, pl + 0x24),
                        INTEL_READ(carddata, 0x68080 + pipe * 0x800),
                        INTEL_READ(carddata, 0x68074 + pipe * 0x800),
                        INTEL_READ(carddata, 0x70008 + pipe * 0x1000));
                }
                arosdrm_set_edid_mode(&m);
            }
            else
            {
                /* No usable output timing: fall back to the pipe source so
                 * the desktop at least starts at the resolution the BIOS
                 * framebuffer already uses. */
                if (sw >= 64 && sh >= 64)
                    arosdrm_set_preferred_mode(sw, sh);
                bug("[i915] BIOS legacy timing unreadable - using PIPESRC %lux%lu\n",
                    (unsigned long)sw, (unsigned long)sh);
            }
        }
        return;
    }

    if (!carddata->is_edp &&
        (carddata->output_type == INTEL_OUTPUT_HDMI ||
         carddata->output_type == INTEL_OUTPUT_DVI ||
         carddata->output_type == INTEL_OUTPUT_DP) &&
        bh >= 640 && bh <= 4096 && bv >= 480 && bv <= 4096)
    {
        /* Remember the BIOS output timing FIRST: the HDMI mode-set keeps the
         * transcoder at this (sink-native) timing and scales other modes up to
         * it with the pipe scaler, exactly as the BIOS did. This must stay the
         * sink timing (e.g. 1920x1080) regardless of what we boot at. */
        carddata->bios_hdisplay = bh;
        carddata->bios_vdisplay = bv;
        bug("[i915] BIOS sink timing: %lux%lu (trans=%lu, EDID-less)\n",
            (unsigned long)bh, (unsigned long)bv,
            (unsigned long)trans);

        /*
         * EXPERIMENT (compile-time, default off): boot the EDID-less external
         * output at 1024x768 instead of the BIOS sink timing. The sink timing
         * (bios_hdisplay/vdisplay above) is unchanged, so 1024x768 is scaled up
         * to 1080p exactly as the BIOS did at POST. Rationale: cold-boot
         * 1920x1080 (1:1) intermittently does not fill the screen, whereas a
         * 1024x768 boot (BIOS-scaled) and a later switch back to 1920x1080 are
         * the two transitions that reliably work (HANDOFF section 42).
 * DEFAULT ENABLED: booting at 1024x768 (scaled to the sink) is stable, and a
 * later switch to 1920x1080 works reliably, whereas a cold 1:1 1920x1080 boot
 * intermittently does not fill the screen. Build with
 * -DINTEL_EDIDLESS_BOOT_1024X768=0 to disable.
 */
#ifndef INTEL_EDIDLESS_BOOT_1024X768
#define INTEL_EDIDLESS_BOOT_1024X768 1
#endif
        if (INTEL_EDIDLESS_BOOT_1024X768)
        {
            IBUG("[i915] EDID unavailable - boot at 1024x768 (scaled to sink %lux%lu)\n",
                bh, bv);
            arosdrm_set_preferred_mode(1024, 768);
        }
        else
        {
            IBUG("[i915] EDID unavailable - BIOS timing %lux%lu used as preferred\n", bh, bv);
            arosdrm_set_preferred_mode(bh, bv);
        }
    }
}

/*
 * An EDID-less output whose BIOS link is already valid must not have that link
 * torn down and re-trained. This covers the HP ProOne AiO internal DP panel
 * (AUX answers but has no DPCD) and the ASUS H81M-K DVI output (DVI/HDMI DDC is
 * not on AUX, so EDID fails). Mark it as a fixed panel: the mode set keeps the
 * BIOS DDI/PLL/transcoder timing and only reprograms PIPESRC, the panel fitter
 * and the plane. Re-programming the Haswell WRPLL/DDI here is what left the
 * ASUS on a white screen even though the BIOS-driven DVI link worked.
 */
static void i915_check_fixed_panel(struct IntelHDCardData *carddata)
{
    if (carddata->Generation < 90 &&
        !carddata->is_edp &&
        carddata->output_type != INTEL_OUTPUT_LEGACY &&
        carddata->output_type != INTEL_OUTPUT_UNKNOWN &&
        carddata->display_port != 0xFFFFFFFF &&
        carddata->bios_hdisplay >= 640 && carddata->bios_vdisplay >= 480 &&
        (carddata->output_type != INTEL_OUTPUT_DP || carddata->sink_no_dpcd))
    {
        carddata->fixed_panel = TRUE;
        bug("[i915] EDID-less output (type %d) - fixed panel, keeping the "
            "BIOS-trained link\n", carddata->output_type);
    }
}

int i915_aros_probe(struct IntelHDCardData *carddata)
{
    struct pci_dev *pdev;
    const struct gpu_info *gpu;

    pdev = drm_aros_pci_find_supported_video_card();
    if (!pdev)
    {
        bug("[i915] No IntelHD GPU found\n");
        return -1;
    }

    gpu = find_gpu(pdev->device);
    if (!gpu)
    {
        bug("[i915] Unknown IntelHD GPU: 0x%04x\n", pdev->device);
        return -1;
    }

    bug("[i915] Detected %s (Gen %ld, device 0x%04x)\n",
        gpu->name, gpu->generation, pdev->device);

    /* BUILD DATE: proves the freshly-built intel.hidd is the one being loaded
     * (distinguish from a stale ISO/disk copy). Always printed (one-shot, and
     * needed to verify which module is actually running). */
    bug("[i915] BUILD DATE %s %s\n", __DATE__, __TIME__);

    carddata->Generation = gpu->generation;
    carddata->IsPCIE = pdev->isPCIE;
    carddata->pdev = pdev;

    /* Expose the real chipset to the i915 uAPI (Stage 4 / Mesa iris GETPARAM). */
    arosdrm_set_device_id((int)pdev->device, (int)(gpu->generation / 10));

    /*
     * Carve the GPU's memory BARs out of the AROS system memory pool before we
     * map or write them (see i915_reserve_range() above). Done as early as
     * possible, while the pool is still unlikely to have allocated inside the
     * aperture. On machines where the BIOS correctly reserves these ranges this
     * is a harmless no-op.
     */
    {
        resource_size_t rbase;
        unsigned long rsize;

        rbase = pci_resource_start(pdev, 0);
        rsize = pci_resource_len(pdev, 0);
        if (!rbase || !rsize)
        {
            rbase = pci_resource_start(pdev, 1);
            rsize = pci_resource_len(pdev, 1);
        }
        i915_reserve_range(rbase, rsize, "MMIO BAR");

        rbase = pci_resource_start(pdev, 2);
        rsize = pci_resource_len(pdev, 2);
        {
            unsigned long reserve_max = (carddata->Generation >= 50 &&
                                         carddata->Generation <= 60) ?
                                        I915_GTT_WINDOW_MAX : I915_GTT_MAP_MAX;
            if (rsize > reserve_max)
                rsize = reserve_max;
        }
        i915_reserve_range(rbase, rsize, "GTT aperture (BAR2)");

        i915_dump_memlist();
        i915_dump_raw_pci();
    }

    /* Map MMIO BAR */
    {
        resource_size_t mmio_base;
        unsigned long mmio_size;

        /* Gen3+: BAR0 is the MMIO register space.
         * Gen3-4: 512KB, Gen5+: 2MB */
        mmio_base = pci_resource_start(pdev, 0);
        mmio_size = pci_resource_len(pdev, 0);

        if (!mmio_base || !mmio_size)
        {
            /* Try BAR1 for older GPUs (Gen2) */
            mmio_base = pci_resource_start(pdev, 1);
            mmio_size = pci_resource_len(pdev, 1);
        }

        if (mmio_base && mmio_size)
        {
            carddata->mmio = ioremap(mmio_base, mmio_size);
            carddata->mmio_size = mmio_size;
        }

        if (!carddata->mmio)
        {
            bug("[i915] Failed to map MMIO (base=0x%lx, size=%lu)\n",
                (unsigned long)mmio_base, mmio_size);
            return -1;
        }

        IBUG("[i915] MMIO mapped: base=0x%lx -> %p, size=%lu\n",
            (unsigned long)mmio_base, carddata->mmio, carddata->mmio_size);
    }

    /*
     * Point 3 (GPU-visible surfaces): set up the GTT page table so the GEM
     * allocator can give every buffer a real aperture window. On Gen7.5+ the
     * GTT page table lives in the UPPER HALF of the MMIO BAR (Linux
     * ggtt_probe_common: phys = BAR0 + BAR0_size/2), while the GMADR aperture
     * (where those mappings become visible to the GPU) is BAR2. Both are
     * already mapped here (carddata->mmio is the whole BAR0; BAR2 is mapped by
     * i915_fb_test). Sandy/Ivy/Haswell (Gen 50/60/70) use the 32-bit Gen6 PTE
     * encoding, Broadwell and later the 64-bit Gen8 one; arosdrm_gtt_init()
     * selects the matching layout from the generation.
     */
#if defined(INTEL_NO_GTT)
    IBUG("[i915] GTT surfaces disabled (INTEL_NO_GTT): no PTE programming\n");
    (void)0;
#else
    if (carddata->Generation >= 50 && carddata->mmio && carddata->mmio_size >= 2)
    {
        APTR gtt_table = (APTR)((UBYTE *)carddata->mmio +
                                carddata->mmio_size / 2);
        ULONG gtt_table_size = carddata->mmio_size / 2;
        ULONG bar2_base = (ULONG)pci_resource_start(pdev, 2);
        ULONG bar2_size = (ULONG)pci_resource_len(pdev, 2);

        /*
         * The aperture is the FULL BAR2 (typically 256 MB) - the first 16 MB is
         * reserved for the scanout framebuffer (see arosdrm_gtt_init), the rest
         * is available for GEM windows. The page table mapped in BAR0's upper
         * half (1 MB = 128K 64-bit PTEs) covers 512 MB of 4K pages, so it spans
         * the whole aperture.
         */
        arosdrm_gtt_init(carddata->mmio, gtt_table, gtt_table_size,
                         bar2_base, bar2_size, carddata->Generation);
    }
    else
    {
        IBUG("[i915] GTT surfaces not enabled (Gen %ld)\n",
            carddata->Generation);
    }
#endif /* !INTEL_NO_GTT */

    /* Verify GPU is alive by reading known registers */
    {
        #define GEN7_GT_MODE 0x7008
        ULONG gt_mode = INTEL_READ(carddata, GEN7_GT_MODE);
        IBUG("[i915] GEN7_GT_MODE = 0x%08lx\n", gt_mode);

        #define PIPEACONF 0x70008
        ULONG pipe_a_conf = INTEL_READ(carddata, PIPEACONF);
        IBUG("[i915] PIPE_A_CONF = 0x%08lx\n", pipe_a_conf);

        /* Display detection */
        #define DIGITAL_PORT_HOTPLUG_CNTRL 0x44030
        ULONG hotplug = INTEL_READ(carddata, DIGITAL_PORT_HOTPLUG_CNTRL);
        IBUG("[i915] DIGITAL_PORT_HOTPLUG = 0x%08lx\n", hotplug);

        #define DDI_BUF_CTL_A 0x64000
        ULONG ddi_buf_a = INTEL_READ(carddata, DDI_BUF_CTL_A);
        IBUG("[i915] DDI_BUF_CTL_A = 0x%08lx\n", ddi_buf_a);

        #define SFUSE_STRAP 0xc2014
        ULONG sfuse = INTEL_READ(carddata, SFUSE_STRAP);
        IBUG("[i915] SFUSE_STRAP = 0x%08lx\n", sfuse);

        #define PCH_PORT_HOTPLUG 0xc4030
        ULONG pch_hotplug = INTEL_READ(carddata, PCH_PORT_HOTPLUG);
        IBUG("[i915] PCH_PORT_HOTPLUG = 0x%08lx\n", pch_hotplug);

        /* Power wells and display state */
        #define HSW_PWR_WELL_CTL1 0x45400
        ULONG pw1 = INTEL_READ(carddata, HSW_PWR_WELL_CTL1);
        IBUG("[i915] PWR_WELL_CTL1 = 0x%08lx\n", pw1);

        #define PLANE_CTL_A 0x70180
        ULONG plane_ctl = INTEL_READ(carddata, PLANE_CTL_A);
        IBUG("[i915] PLANE_CTL_A = 0x%08lx\n", plane_ctl);

        #define PLANE_SURF_A 0x7019c
        ULONG plane_surf = INTEL_READ(carddata, PLANE_SURF_A);
        IBUG("[i915] PLANE_SURF_A = 0x%08lx\n", plane_surf);

        #define PLANE_STRIDE_A 0x70188
        ULONG plane_stride = INTEL_READ(carddata, PLANE_STRIDE_A);
        IBUG("[i915] PLANE_STRIDE_A = 0x%08lx\n", plane_stride);

        #define TRANS_DDI_FUNC_CTL_A 0x60400
        ULONG trans_a = INTEL_READ(carddata, TRANS_DDI_FUNC_CTL_A);
        IBUG("[i915] TRANS_DDI_FUNC_CTL_A = 0x%08lx\n", trans_a);

        #define TRANS_DDI_FUNC_CTL_EDP 0x6F400
        ULONG trans_edp = INTEL_READ(carddata, TRANS_DDI_FUNC_CTL_EDP);
        ULONG legacy_edp_pipe = 0xFFFFFFFF;
        IBUG("[i915] TRANS_DDI_FUNC_CTL_EDP = 0x%08lx\n", trans_edp);
        carddata->is_edp = (trans_edp & (1UL << 31)) != 0;

        /*
         * Pre-DDI (Sandy/Ivy) has NO TRANSCODER_EDP/PIPE_EDP block: the
         * 0x6f000/0x7f000 registers do not exist and the internal panel is
         * driven by the CPU DP port A (0x64000, "DP_A") through one of the
         * regular CPU pipes. Bit 31 is the port enable and bits [30:29] (IVB,
         * 3 pipes) / bit 30 (SNB, 2 pipes) select the source pipe. Using
         * PIPECONF(PIPE_EDP) here mis-detects eDP and then redirects the whole
         * legacy mode-set at non-existent timing/config registers, which is
         * why SNB/IVB laptops came up blank (see SNB PRM vol3 pt2 "DP_A").
         */
        if (gpu->generation < 70)
        {
            ULONG dp_a = INTEL_READ(carddata, 0x64000);

            carddata->is_edp = (dp_a & (1UL << 31)) != 0;
            if (carddata->is_edp)
            {
                legacy_edp_pipe = (gpu->generation >= 60) ?
                    ((dp_a >> 29) & 0x3) :   /* Ivy Bridge: DP_PIPE_SEL 30:29 */
                    ((dp_a >> 30) & 0x1);    /* Sandy Bridge: DP_PIPE_SEL 30 */
                IBUG("[i915] pre-DDI eDP: DP_A=0x%08lx pipe=%lu\n",
                    dp_a, (unsigned long)legacy_edp_pipe);
            }
        }

        /* Gen 11+ (Ice Lake/Tiger Lake) display engine: combo PHY + Type-C (TC)
         * ports + DKL PLL. Same DDI/plane register model as Gen 9 for combo
         * ports, but the PHY/clock handling differs (see intelhd_modeset.c). */
        carddata->is_icl_plus = (gpu->generation >= 110);
        /* Gen 12+ (Tiger Lake) moved the TRANS_DDI_FUNC_CTL DDI-port field from
         * bits [30:28] to [30:27] and offsets the port value by +1
         * (TGL_TRANS_DDI_PORT_SHIFT / TGL_TRANS_DDI_SELECT_PORT in Linux). */
        carddata->is_tgl_plus = (gpu->generation >= 120);

        /*
         * Detect the ACTIVE display topology from the BIOS-programmed state.
         * The DP path must target the real port/transcoder/pipe; hardcoding
         * port E + transcoder A + pipe A (Skylake desktop DP) only works on
         * that one board. This is the foundation for the universal driver.
         */
        {
            #define DDI_BUF_CTL(p)   (0x64000 + (p) * 0x100)
            #define TRANS_DDI_CTL(t) (0x60400 + (t) * 0x1000)
            #define PLANE_CTL(p)     (0x70180 + (p) * 0x1000)
            int i;

            carddata->display_port  = 0xFFFFFFFF;
            carddata->display_trans = 0xFFFFFFFF;
            carddata->display_pipe  = 0xFFFFFFFF;
            carddata->display_aux   = 0xFFFFFFFF;

            for (i = 0; i < 5; i++)
            {
                if (INTEL_READ(carddata, DDI_BUF_CTL(i)) & (1UL << 31))
                {
                    carddata->display_port = i;
                    break;
                }
            }
            for (i = 0; i < 4; i++)
            {
                if (INTEL_READ(carddata, TRANS_DDI_CTL(i)) & (1UL << 31))
                {
                    carddata->display_trans = i;
                    break;
                }
            }
            for (i = 0; i < 3; i++)
            {
                if (INTEL_READ(carddata, PLANE_CTL(i)) & (1UL << 31))
                {
                    carddata->display_pipe = i;
                    break;
                }
            }
            /*
             * Pre-DDI (Sandy/Ivy): the active primary plane's pipe is the one
             * being scanned out. If no plane was found (BIOS left it off),
             * fall back to DP_A's pipe-select field for the internal panel.
             * The CPU transcoder number equals the pipe on these parts -
             * there is no separate eDP transcoder - so mirror it into
             * display_trans for the register-dump/readback helpers.
             */
            if (gpu->generation < 70)
            {
                if (carddata->display_pipe == 0xFFFFFFFF &&
                    legacy_edp_pipe != 0xFFFFFFFF)
                    carddata->display_pipe = legacy_edp_pipe;
                if (carddata->display_pipe != 0xFFFFFFFF)
                    carddata->display_trans = carddata->display_pipe;
            }

            /* Skylake DDI E shares its PHY/IO (and AUX) with DDI A; the real
             * AUX channel is refined by probing in intelhd_dp_link_train(). */
            if (carddata->display_port != 0xFFFFFFFF)
                carddata->display_aux = (carddata->display_port == 4) ? 0 : carddata->display_port;

            /* Decode the active output type from the TRANS_DDI_FUNC_CTL mode
             * select on the active transcoder (bits [26:24]: 0=HDMI, 1=DVI,
             * 2=DP_SST, 3=DP_MST). eDP is detected separately above and must
             * win: the EDP transcoder (0x6f400) is not in the A..D scan, and
             * decoding an inactive transcoder-A register can falsely report
             * HDMI/DVI. */
            carddata->output_type = INTEL_OUTPUT_UNKNOWN;
            if (gpu->generation < 70)
            {
                /* Pre-DDI (Sandy/Ivy): no TRANS_DDI_FUNC_CTL; external outputs
                 * go through FDI/PCH. We can't classify DP/HDMI/VGA here, so
                 * mark LEGACY = re-show the BIOS-active output only. */
                carddata->output_type = INTEL_OUTPUT_LEGACY;
            }
            else if (carddata->is_edp)
                carddata->output_type = INTEL_OUTPUT_EDP;
            else if (carddata->display_trans != 0xFFFFFFFF)
            {
                ULONG fctl = INTEL_READ(carddata, TRANS_DDI_CTL(carddata->display_trans));
                switch ((fctl >> 24) & 0x7)
                {
                case 0: carddata->output_type = INTEL_OUTPUT_HDMI; break;
                case 1: carddata->output_type = INTEL_OUTPUT_DVI;  break;
                case 4:
                    /*
                     * FDI mode (Haswell/Broadwell PCH analog/VGA). There is
                     * no DDI link to retrain here: the BIOS already trained
                     * the FDI -> PCH DAC path. Reuse the LEGACY path, which
                     * keeps the BIOS timing/FDI/PCH programming and only
                     * reprograms the CPU pipe, panel fitter and plane.
                     */
                    carddata->output_type = INTEL_OUTPUT_LEGACY;
                    break;
                default: carddata->output_type = INTEL_OUTPUT_DP;  break;
                }
            }

            /* Unconditional: essential for diagnosing black-screen reports
             * (which output/transcoder/pipe/AUX did the BIOS leave active?). */
            bug("[i915] display topology: port=%ld trans=%ld pipe=%ld aux=%ld "
                "out=%d is_edp=%d icl+_display=%d tgl+_display=%d\n",
                (LONG)carddata->display_port, (LONG)carddata->display_trans,
                (LONG)carddata->display_pipe, (LONG)carddata->display_aux,
                carddata->output_type, carddata->is_edp,
                carddata->is_icl_plus, carddata->is_tgl_plus);
            bug("[i915] display regs: DDI_BUF_A=0x%08lx TRANS_DDI_A=0x%08lx "
                "TRANS_DDI_EDP=0x%08lx PIPEACONF=0x%08lx PIPESRC_A=0x%08lx\n",
                INTEL_READ(carddata, 0x64000),
                INTEL_READ(carddata, 0x60400), trans_edp, pipe_a_conf,
                INTEL_READ(carddata, 0x6001c));

            /* Classify the sink: passive DP++ (no DPCD) vs active DP/LSPCON.
             * Only send AUX if there is a full MMIO map (needed for the regs). */
            {
                int dpcd = -1;
                if (carddata->mmio && carddata->display_port != 0xFFFFFFFF)
                    dpcd = i915_probe_dpcd(carddata, carddata->display_port);
                carddata->sink_no_dpcd = (dpcd == 0);
            }

            /* Full BIOS display-register dump (diff against our mode set). */
            intelhd_dumpall(carddata, "bios");
        }

        /*
         * All-port survey. Shows every DDI port's buffer state and the hotplug
         * status, independent of which one is the active scanout. This is what
         * reveals e.g. a laptop HDMI DDI with a monitor attached (DDI_BUF_CTL
         * bit31 = enabled, bit0-6 = link/idle status, PCH hotplug = cable
         * detect) and is the basis for future multi-output support.
         */
        {
            #define DDI_BUF_CTL_ALL(p) (0x64000 + (p) * 0x100)
            #define SKL_HOTPLUG_CTRL   0x44030
            int p;

            for (p = 0; p < 5; p++)
                IBUG("[i915] port %d: DDI_BUF_CTL=0x%08lx\n",
                    p, INTEL_READ(carddata, DDI_BUF_CTL_ALL(p)));

            /* PCH hotplug: which PCH connector port has a cable (status bits
             * latch on HPD pulse and stay until cleared). Enables+status:
             * A bit28/24-25, D bit20/16-17, C bit12/8-9, B bit4/0-1
             * (PCH_PORT_HOTPLUG 0xc4030); E bit4/0-1 (PCH_PORT_HOTPLUG2 0xc403c). */
            {
                #define PCH_HOTPLUG   0xc4030
                #define PCH_HOTPLUG2  0xc403c
                ULONG hp = INTEL_READ(carddata, PCH_HOTPLUG);
                ULONG hp2 = INTEL_READ(carddata, PCH_HOTPLUG2);

                IBUG("[i915] hpd: A en=%d st=%d | B en=%d st=%d | C en=%d st=%d | D en=%d st=%d | E en=%d st=%d\n",
                    (int)((hp >> 28) & 1), (int)((hp >> 24) & 3),
                    (int)((hp >> 4) & 1),  (int)(hp & 3),
                    (int)((hp >> 12) & 1), (int)((hp >> 8) & 3),
                    (int)((hp >> 20) & 1), (int)((hp >> 16) & 3),
                    (int)((hp2 >> 4) & 1), (int)(hp2 & 3));

                /* On laptops (eDP active) with a PCH DDI-B or DDI-C HPD enabled,
                 * that port is the HDMI output and is BIOS-unpowered.
                 *
                 * NOTE: the DDI-B HDMI CLONE is intentionally NOT auto-enabled.
                 * Experimenting with it on this laptop exposed an AROS front-end
                 * freeze in the mode-switch path (outlaptop_9..13) and a flaky
                 * USB/cdceth boot wedge - both outside the IntelHD hardware
                 * code. Until those are resolved, keep the eDP path 100% stable
                 * and leave HDMI for machines where it is the ACTIVE output
                 * (out=HDMI -> the HDMI/DVI branch in intelhd_set_mode). */
                carddata->hdmi_clone_enable = FALSE;
            }
            IBUG("[i915] hotplug: CPU=0x%08lx PCH=0x%08lx\n",
                INTEL_READ(carddata, SKL_HOTPLUG_CTRL),
                INTEL_READ(carddata, 0xc4030));
        }

        /* Read current BIOS DPLL / clock state (Skylake shared DPLLs) */
        #define DPLL_CTRL1   0x6C058
        #define DPLL_CTRL2   0x6C05C
        #define DPLL1_CFGCR1 0x6C040
        #define DPLL1_CFGCR2 0x6C044
        #define DPLL2_CFGCR1 0x6C048
        #define DPLL2_CFGCR2 0x6C04C
        #define DPLL3_CFGCR1 0x6C050
        #define DPLL3_CFGCR2 0x6C054
        #define LCPLL_CTL    0x130040
        #define CDCLK_CTL    0x46000
        #define CDCLK_FREQ   0x46200
        #define LCPLL1_CTL   0x46010
        #define LCPLL2_CTL   0x46014
        #define PS_CTRL_A    0x68180
        #define PS_WIN_SZ_A  0x68174
        #define PS_WIN_POS_A 0x68170
        #define PS_HPHASE_A  0x68194
        #define PS_VPHASE_A  0x68188

        IBUG("[i915] DPLL_CTRL1 = 0x%08lx  DPLL_CTRL2 = 0x%08lx  LCPLL_CTL = 0x%08lx\n",
            INTEL_READ(carddata, DPLL_CTRL1), INTEL_READ(carddata, DPLL_CTRL2),
            INTEL_READ(carddata, LCPLL_CTL));
        IBUG("[i915] CDCLK_CTL = 0x%08lx  CDCLK_FREQ = 0x%08lx\n",
            INTEL_READ(carddata, CDCLK_CTL), INTEL_READ(carddata, CDCLK_FREQ));
        IBUG("[i915] LCPLL1_CTL = 0x%08lx  LCPLL2_CTL = 0x%08lx\n",
            INTEL_READ(carddata, LCPLL1_CTL), INTEL_READ(carddata, LCPLL2_CTL));
        IBUG("[i915] PSR(scaler0) CTL=0x%08lx WIN_SZ=0x%08lx WIN_POS=0x%08lx HPHASE=0x%08lx VPHASE=0x%08lx\n",
            INTEL_READ(carddata, PS_CTRL_A), INTEL_READ(carddata, PS_WIN_SZ_A),
            INTEL_READ(carddata, PS_WIN_POS_A), INTEL_READ(carddata, PS_HPHASE_A),
            INTEL_READ(carddata, PS_VPHASE_A));

        /* BIOS M/N (transcoder A): encodes link rate * bpp * lanes */
        #define PIPE_DATA_M1_A 0x60030
        #define PIPE_DATA_N1_A 0x60034
        #define PIPE_LINK_M1_A 0x60040
        #define PIPE_LINK_N1_A 0x60044
        IBUG("[i915] BIOS M/N: DATA_M1=0x%08lx DATA_N1=0x%08lx LINK_M1=0x%08lx LINK_N1=0x%08lx\n",
            INTEL_READ(carddata, PIPE_DATA_M1_A), INTEL_READ(carddata, PIPE_DATA_N1_A),
            INTEL_READ(carddata, PIPE_LINK_M1_A), INTEL_READ(carddata, PIPE_LINK_N1_A));

        {
            ULONG psz = INTEL_READ(carddata, PS_WIN_SZ_A);
            carddata->panel_width  = (psz >> 16) & 0xFFFF;
            carddata->panel_height = psz & 0xFFFF;

            /*
             * PS_WIN_SZ is the SKL pipe-scaler destination and reads 0 on
             * Haswell/Broadwell. Those generations use the separate panel
             * fitter, whose PFA_WIN_SZ holds the panel's native size. Use it
             * when the EDID is unavailable so the fitter destination is not
             * the (wrong) 1366x768 fallback - a wrong destination leaves the
             * rest of the fixed eDP panel blank/white on scaled modes.
             */
            if (carddata->panel_width < 8 || carddata->panel_height < 8)
            {
                ULONG pfsz = INTEL_READ(carddata, 0x68074);   /* PFA_WIN_SZ */
                ULONG pw = (pfsz >> 16) & 0xFFFF;
                ULONG ph = pfsz & 0xFFFF;

                if (pw >= 8 && ph >= 8)
                {
                    carddata->panel_width  = pw;
                    carddata->panel_height = ph;
                    IBUG("[i915] eDP panel native from PFA_WIN_SZ: %lux%lu\n",
                        (unsigned long)pw, (unsigned long)ph);
                }
            }
        }
        /* Panel native size from PS_WIN_SZ/PFA_WIN_SZ is applied to DRM ioctls
         * AFTER the EDID read below (so a panel without EDID or with PS_WIN_SZ
         * reading 0 can use the EDID native size instead). */
        IBUG("[i915] DPLL1 CFGCR1=0x%08lx CFGCR2=0x%08lx\n",
            INTEL_READ(carddata, DPLL1_CFGCR1), INTEL_READ(carddata, DPLL1_CFGCR2));
        IBUG("[i915] DPLL2 CFGCR1=0x%08lx CFGCR2=0x%08lx\n",
            INTEL_READ(carddata, DPLL2_CFGCR1), INTEL_READ(carddata, DPLL2_CFGCR2));
        IBUG("[i915] DPLL3 CFGCR1=0x%08lx CFGCR2=0x%08lx\n",
            INTEL_READ(carddata, DPLL3_CFGCR1), INTEL_READ(carddata, DPLL3_CFGCR2));

        /* Read current BIOS pipe timings */
        #define HTOTAL_A 0x60000
        #define HBLANK_A 0x60004
        #define HSYNC_A 0x60008
        #define VTOTAL_A 0x6000c
        #define VBLANK_A 0x60010
        #define VSYNC_A 0x60014
        #define PIPESRC_A 0x6001c

        ULONG htotal  = INTEL_READ(carddata, HTOTAL_A);
        ULONG hblank  = INTEL_READ(carddata, HBLANK_A);
        ULONG hsync   = INTEL_READ(carddata, HSYNC_A);
        ULONG vtotal  = INTEL_READ(carddata, VTOTAL_A);
        ULONG vblank  = INTEL_READ(carddata, VBLANK_A);
        ULONG vsync   = INTEL_READ(carddata, VSYNC_A);
        ULONG pipesrc = INTEL_READ(carddata, PIPESRC_A);

        UWORD hactive = pipesrc & 0xffff;
        UWORD vactive = (pipesrc >> 16) & 0xffff;
        UWORD hstart = hsync >> 16;
        UWORD hend   = hsync & 0xffff;
        UWORD vstart = vsync >> 16;
        UWORD vend   = vsync & 0xffff;
        UWORD htotal_v = htotal & 0xffff;
        UWORD vtotal_v = vtotal & 0xffff;

        IBUG("[i915] BIOS mode: %ux%u htotal=%u vtotal=%u\n",
            hactive, vactive, htotal_v, vtotal_v);
        IBUG("[i915] BIOS sync: hstart=%u hend=%u vstart=%u vend=%u\n",
            hstart, hend, vstart, vend);
        IBUG("[i915] BIOS blank: HBLANK=0x%08lx (start=%u end=%u) VBLANK=0x%08lx (start=%u end=%u)\n",
            hblank, (unsigned)(hblank & 0xffff), (unsigned)((hblank >> 16) & 0xffff),
            vblank, (unsigned)(vblank & 0xffff), (unsigned)((vblank >> 16) & 0xffff));

        /* Remove corrupting test: we now know writes work.
         * Allocate a test framebuffer and program the plane. */

        /* Read the monitor/panel EDID over AUX and seed the connector's
         * preferred mode. Failure is non-fatal (static DMT list remains). */
#if !defined(INTEL_NO_EDID)
        {
            struct drm_mode_modeinfo edidmode;
            /* Pre-DDI eDP still has the CPU DP port A AUX channel (0x64010),
             * so try EDID for it. External pre-DDI outputs need GMBUS and are
             * left to the BIOS timing (i915_prefer_bios_mode below). */
            if ((carddata->output_type != INTEL_OUTPUT_LEGACY || carddata->is_edp) &&
                intelhd_read_edid_preferred(carddata, &edidmode))
            {
                IBUG("[i915] EDID preferred mode: %ux%u@%u clk=%u flags=0x%x\n",
                    edidmode.hdisplay, edidmode.vdisplay, edidmode.vrefresh,
                    edidmode.clock, edidmode.flags);

                /* Seed the connector's mode list with ALL of the monitor's
                 * detailed modes (not just the preferred one), so users are
                 * only offered modes the sink actually advertises. */
                {
                    static struct drm_mode_modeinfo edidmodes[8];
                    int n = intelhd_read_edid_modes(carddata, edidmodes, 8);
                    if (n > 0)
                    {
                        int i;
                        for (i = 0; i < n; i++)
                            edidmodes[i].type = DRM_MODE_TYPE_DRIVER;
                        edidmodes[0].type = DRM_MODE_TYPE_PREFERRED |
                                            DRM_MODE_TYPE_DRIVER;
                        arosdrm_set_edid_modes(edidmodes, n);
                        IBUG("[i915] EDID: %d modes seeded\n", n);
                    }
                    else
                        arosdrm_set_edid_mode(&edidmode);
                }

                /* Pre-SKL eDP panels report PS_WIN_SZ as 0 (that register is
                 * SKL-only), so panel_width/height fell back to 1366x768. Use
                 * the EDID native size instead - it is the true fixed-panel
                 * resolution for the panel fitter and the mode-list filter. */
                if (carddata->is_edp &&
                    (carddata->panel_width < 8 || carddata->panel_height < 8))
                {
                    carddata->panel_width = edidmode.hdisplay;
                    carddata->panel_height = edidmode.vdisplay;
                    IBUG("[i915] eDP panel native from EDID: %lux%lu\n",
                        (unsigned long)carddata->panel_width,
                        (unsigned long)carddata->panel_height);
                }
            }
            else
            {
                IBUG("[i915] EDID unavailable - preferring the BIOS mode\n");
                i915_prefer_bios_mode(carddata);
                i915_check_fixed_panel(carddata);
            }
#else
        {
            IBUG("[i915] EDID read DISABLED (INTEL_NO_EDID)\n");
            i915_prefer_bios_mode(carddata);
            i915_check_fixed_panel(carddata);
#endif

            /* Tell the DRM ioctl layer about the panel/connector topology so it
             * can filter the mode list (eDP fixed panel -> only modes <= native). */
            arosdrm_set_panel_native(carddata->is_edp,
                                     carddata->panel_width, carddata->panel_height);
        }

    IBUG("[i915] GPU probe complete. Setting up framebuffer test...\n");
    }

    return 0;
}

int i915_fb_test(struct IntelHDCardData *carddata)
{
    /* Cap the GTT aperture mapping. Mapping the whole BAR2 (256 MB) through
     * pci.hidd/MapPCI corrupted memory on the Skylake PC (surfacing as the
     * muimaster/Exec "wild write" crashes). The scanout framebuffer only needs
     * pitch*height bytes; I915_GTT_MAP_MAX covers all supported modes. The
     * matching range is reserved in i915_aros_probe() so the heap cannot own
     * it. */
    #define GTT_MAP_MAX     I915_GTT_MAP_MAX
    #define GTT_WINDOW_MAX  I915_GTT_WINDOW_MAX
    #define PLANE_CTL_A 0x70180
    #define PLANE_SURF_A 0x7019c
    #define PLANE_SIZE_A 0x70190
    #define PLANE_STRIDE_A 0x70188
    #define PLANE_OFFSET_A 0x701a4
    #define PLANE_CTL_ENABLE (1 << 31)
    #define PLANE_CTL_FORMAT_XRGB8888 (4 << 24)

    ULONG bdsm, pipesize, width, height, pitch, surf_addr;
    ULONG gtt_window_max = (carddata->Generation >= 50 &&
                            carddata->Generation <= 60) ?
                           GTT_WINDOW_MAX : GTT_MAP_MAX;
    resource_size_t bar2_base;
    unsigned long bar2_size, map_size;
    APTR gtt;

    /* Read stolen memory base from PCI config offset 0x5C (BDSM) */
    pci_read_config_dword(carddata->pdev, 0x5C, &bdsm);
    bdsm &= 0xFFF00000;
    IBUG("[i915] BDSM: 0x%08lx\n", bdsm);

    if (!bdsm)
    {
        IBUG("[i915] No stolen memory, skip FB test\n");
        return -1;
    }

    /* Read the BIOS plane size of the ACTIVE pipe (not always pipe A) and use
     * those dimensions. DSPSIZE: [15:0] = width-1, [31:16] = height-1. */
    {
        ULONG pipe = (carddata->display_pipe != 0xFFFFFFFF) ?
                     carddata->display_pipe : 0;
        pipesize = INTEL_READ(carddata, PLANE_SIZE_A + pipe * 0x1000);
    }
    width  = (pipesize & 0xFFFF) + 1;
    height = ((pipesize >> 16) & 0xFFFF) + 1;
    IBUG("[i915] BIOS plane size: %lux%lu (reg=0x%08lx)\n", width, height, pipesize);
    {
        ULONG bp = (carddata->display_pipe != 0xFFFFFFFF) ?
                   carddata->display_pipe : 0;
        IBUG("[i915] BIOS plane regs: DSPCNTR=0x%08lx STRIDE=0x%08lx "
            "POS=0x%08lx SIZE=0x%08lx SURF=0x%08lx TILEOFF=0x%08lx "
            "PIPESRC=0x%08lx PIPECONF=0x%08lx PF_CTL=0x%08lx\n",
            INTEL_READ(carddata, PLANE_CTL_A + bp * 0x1000),
            INTEL_READ(carddata, PLANE_STRIDE_A + bp * 0x1000),
            INTEL_READ(carddata, 0x7018c + bp * 0x1000),
            INTEL_READ(carddata, PLANE_SIZE_A + bp * 0x1000),
            INTEL_READ(carddata, PLANE_SURF_A + bp * 0x1000),
            INTEL_READ(carddata, PLANE_OFFSET_A + bp * 0x1000),
            INTEL_READ(carddata, 0x6001c + bp * 0x1000),
            INTEL_READ(carddata, 0x70008 + bp * 0x1000),
            INTEL_READ(carddata, 0x68080 + bp * 0x800));
    }

    /* Some pre-SKL BIOSes (e.g. Ivy Bridge) leave LSPSIZE at 0 -> 1x1. Fall back
     * to the pipe source / a sane default so the GTT framebuffer isn't 1x1. */
    if (width < 64 || height < 64)
    {
        ULONG pipe = (carddata->display_pipe != 0xFFFFFFFF) ?
                     carddata->display_pipe : 0;
        /* PIPESRC stores (width-1) in [31:16] and (height-1) in [15:0]. */
        ULONG src = INTEL_READ(carddata, 0x6001c + pipe * 0x1000);
        ULONG sw = ((src >> 16) & 0xffff) + 1, sh = (src & 0xffff) + 1;
        if (sw >= 64 && sh >= 64)
        {
            width = sw; height = sh;
        }
        else if (carddata->output_type == INTEL_OUTPUT_LEGACY)
        {
            /* Pre-DDI BIOSes can leave the plane source size stale. The CPU
             * pipe timing block (or the eDP panel size) is the reliable
             * record of what the BIOS is actually driving. */
            struct drm_mode_modeinfo m;

            if (i915_read_pipe_mode(carddata, 0x60000 + pipe * 0x1000, &m))
            {
                width = m.hdisplay; height = m.vdisplay;
            }
            else if (carddata->is_edp &&
                     carddata->panel_width >= 64 && carddata->panel_height >= 64)
            {
                width = carddata->panel_width;
                height = carddata->panel_height;
            }
            else
            {
                width = 1024; height = 768;
            }
        }
        else
        {
            width = 1024; height = 768;
        }
        IBUG("[i915] BIOS plane size invalid - using %lux%lu\n", width, height);
    }

    pitch = width * 4;
    pitch = (pitch + 63) & ~63;

    /* Map GTT aperture via BAR2 */
    bar2_base = pci_resource_start(carddata->pdev, 2);
    bar2_size = pci_resource_len(carddata->pdev, 2);
    IBUG("[i915] GTT BAR2: base=0x%08lx size=%lu\n",
        (unsigned long)bar2_base, bar2_size);

    if (!bar2_base || !bar2_size)
    {
        IBUG("[i915] No GTT BAR, skip FB test\n");
        return -1;
    }

#if defined(INTEL_NO_GTT)
    /* Bisection: skip the (large) GTT aperture mapping entirely. No framebuffer
     * mirror/display, but tells us whether the BAR2 mapping is the corruption
     * trigger on this machine. */
    IBUG("[i915] GTT mapping DISABLED (INTEL_NO_GTT)\n");
    carddata->gtt_fb = NULL;
    carddata->gtt_fb_pitch = pitch;
    carddata->mode_width = width;
    carddata->mode_height = height;
    carddata->mode_bpp = 24;
    carddata->gtt_fb_offset = 0;
    return 0;
#else
    /*
     * Map the GTT aperture. IMPORTANT: do NOT map the whole BAR2 (256 MB).
     * Mapping the full aperture via pci.hidd/MapPCI corrupted memory on the
     * Skylake PC (and then surfaced as the historical "wild write" crashes in
     * muimaster/Exec). The framebuffer only needs pitch*height bytes, so cap
     * the mapping at a modest size that covers the supported modes.
     */
    {
        map_size = bar2_size;
        if (map_size > gtt_window_max)
            map_size = gtt_window_max;

#if defined(INTEL_FB_STOLEN)
        /* Use the BIOS-reserved stolen memory as the scanout framebuffer
         * instead of the BAR2 aperture. The aperture lives in an e820 gap
         * that AROS also treats as usable RAM on the Skylake PC, so writing
         * the framebuffer there corrupts the heap. Stolen memory is
         * GPU-owned/reserved -> safe. The BIOS maps stolen at GTT offset 0
         * (PLANE_SURF=0), so writing the stolen physical base aliases it. */
        map_size = gtt_window_max;
        if (!bdsm)
        {
            bug("[i915] STOLEN: bdsm=0, refusing to map physical 0\n");
            return -1;
        }
        IBUG("[i915] Framebuffer in STOLEN memory base=0x%08lx size=%lu\n",
            (unsigned long)bdsm, map_size);
        gtt = ioremap(bdsm, map_size);
        if (!gtt)
        {
            IBUG("[i915] Failed to map stolen memory\n");
            return -1;
        }
#else
        IBUG("[i915] Mapping GTT: %lu bytes (BAR2 size %lu)\n",
            map_size, (unsigned long)bar2_size);

        gtt = ioremap(bar2_base, map_size);
        if (!gtt)
        {
            IBUG("[i915] Failed to map GTT\n");
            return -1;
        }
#endif
    }

    IBUG("[i915] GTT mapped at %p\n", gtt);

    /*
     * Store the GTT framebuffer. We deliberately do NOT fill it with the
     * 3 MB test pattern here — that fill was a candidate corruption source.
     * The real rendering (Show/UpdateRect) writes the framebuffer contents.
     */
    carddata->gtt_fb = gtt;
    carddata->gtt_fb_pitch = pitch;
    carddata->mode_width = width;
    carddata->mode_height = height;
    carddata->mode_bpp = 24;   /* BIOS boots the plane in XRGB8888 (4 bpp) */

    /*
     * Option B: back the scanout with a WRITE-BACK (cached) buffer instead of
     * the uncached BAR2 aperture. The plane scans a GTT window; map a normal
     * cached allocation there so the CPU writes cached memory (fast) and the
     * display reads it through the GTT. The BAR2 aperture is only used here to
     * seed the buffer with what is currently on screen.
     * arosdrm_gtt_map() flushes the GTT TLB.
     *
     * SNB/IVB (Gen 50/60) cannot re-point the *live* scanout PTE at GTT
     * offset 0 without sometimes black-screening (the display engine keeps the
     * old translation).  Keep the BIOS PTE at offset 0 untouched and map the
     * write-back buffer at a reserved second window instead; the modeset then
     * switches the primary-plane surface (DSP_SURF) to that window.  This is a
     * normal page flip and does not reprogram the BIOS/FDI/PCH path.
     */
    carddata->gtt_fb_offset = 0;
    carddata->gtt_fb_front = NULL;
    carddata->gtt_fb_front_offset = 0;
    carddata->gtt_fb_double = FALSE;
    if (carddata->Generation >= 50)
    {
        /* Gen 50/60 use the reserved page-flip window; Gen 70 (Haswell) and
         * later keep the original offset-0 scanout. */
        ULONG scanout_off = (carddata->Generation >= 50 &&
                             carddata->Generation <= 60) ?
                            I915_SCANOUT_GTT_OFFSET : 0;
        /* Map the whole window (not just the current mode) so a later
         * resolution change cannot outrun the mapping. */
        ULONG seed_size = (pitch * height + 0xfffUL) & ~0xfffUL;
        UBYTE *raw = intelhd_wb_scanout;

        if (!raw)
        {
            /*
             * Match the known-good fix11 allocation (plain MEMF_CLEAR, which
             * returns the same high block on this machine). The earlier crash
             * was CopyMem clobbering RBX, not the block address; the seed loop
             * below avoids that.
             */
            raw = AllocMem(I915_GTT_MAP_MAX + 0x1000, MEMF_CLEAR);
            intelhd_wb_scanout = raw;
            IBUG("[i915] WB scanout alloc: %p size=%lu\n",
                raw, (unsigned long)(I915_GTT_MAP_MAX + 0x1000));
        }
        if (raw)
        {
            IPTR phys = ((IPTR)raw + 0xfff) & ~(IPTR)0xfff;
#if INTEL_IRIS_2D_SHOW || INTEL_IRIS_WORKER_SHOW
            if (!carddata->gtt_fb_double)
            {
                drm_intel_bo *sbo = drm_intel_bo_alloc(carddata->bufmgr,
                    "scanout", I915_GTT_MAP_MAX + 0x1000, 4096);
                if (sbo && drm_intel_gem_bo_map_gtt(sbo) == 0 &&
                    sbo->virtual)
                {
                    carddata->scanout_bo = sbo;
                    phys = (IPTR)sbo->virtual;
                    raw = (UBYTE *)sbo->virtual;
                }
            }
#endif
            /*
             * Do NOT use CopyMem() here. The kernel's optimized CopyMem
             * clobbers RBX on this path (the caller keeps a GOT/SysBase
             * pointer in RBX); the next bug() then faults with RBX containing
             * the CPUID vendor string. A plain longword loop stays inside the
             * function and preserves the caller state.
             */
            {
                ULONG n = seed_size / 4;
                ULONG *src32 = (ULONG *)gtt;
                ULONG *dst32 = (ULONG *)phys;
                while (n--)
                    *dst32++ = *src32++;
            }

            /*
             * Push the seeded pixels out of the CPU cache before the GPU
             * starts reading this buffer through the GTT. The Gen6/7 PTEs
             * are uncached, so any cache line still dirty would make the
             * display read stale (black) memory until it is evicted.
             */
            {
                ULONG off;
                for (off = 0; off < seed_size; off += 64)
                    arosdrm_clflush((APTR)(phys + off));
                __asm__ __volatile__("mfence" ::: "memory");
            }

            if (arosdrm_gtt_map(scanout_off, phys, GTT_MAP_MAX))
            {
                carddata->gtt_fb = (APTR)phys;
                carddata->gtt_fb_offset = scanout_off;
                carddata->gtt_fb_front = (APTR)phys;
                carddata->gtt_fb_front_offset = scanout_off;
                /*
                 * HSW eDP: allocate a second WB scanout at GTT 16 MB and
                 * double-buffer the plane (Show flips PLANE_SURF at vblank).
                 * This removes tearing from the CPU scaler writing the
                 * scanned buffer.
                 */
#if INTELHD_EDP_DOUBLE
                if (carddata->Generation == 70 && carddata->is_edp &&
                    intelhd_edp_experiment(carddata))
                {
                    UBYTE *raw2 = intelhd_wb_scanout2;
                    if (!raw2)
                    {
                        raw2 = AllocMem(I915_GTT_MAP_MAX + 0x1000, MEMF_CLEAR);
                        intelhd_wb_scanout2 = raw2;
                    }
                    if (raw2)
                    {
                        IPTR phys2 = ((IPTR)raw2 + 0xfff) & ~(IPTR)0xfff;
                        if (arosdrm_gtt_map(I915_SCANOUT_GTT_OFFSET, phys2,
                                            GTT_MAP_MAX))
                        {
                            carddata->gtt_fb = (APTR)phys2;
                            carddata->gtt_fb_offset = I915_SCANOUT_GTT_OFFSET;
                            carddata->gtt_fb_front = (APTR)phys;
                            carddata->gtt_fb_front_offset = scanout_off;
                            carddata->gtt_fb_double = TRUE;
                            bug("[i915] WB double buffer: front=0x%lx back=0x%lx "
                                "off=0x%lx\n",
                                (unsigned long)phys,
                                (unsigned long)phys2,
                                (unsigned long)I915_SCANOUT_GTT_OFFSET);
                        }
                    }
                }
#endif
                /*
                 * Exactly one bug() on this path: the AROS bug/KPrintF call
                 * clobbers RBX, and this function keeps a live GOT/SysBase
                 * pointer in RBX across calls. A second bug() here faults
                 * with RBX=screen bytes (see ASUS logs 13-15).
                 */
                bug("[i915] WB scanout: %lu B seed, %lu B mapped, phys=0x%lx "
                    "off=0x%lx pitch=%lu mode=%lux%lu\n",
                    (unsigned long)seed_size, (unsigned long)GTT_MAP_MAX,
                    (unsigned long)phys, (unsigned long)scanout_off,
                    (unsigned long)carddata->gtt_fb_pitch,
                    (unsigned long)carddata->mode_width,
                    (unsigned long)carddata->mode_height);
            }
            else
            {
                bug("[i915] WB scanout: gtt_map failed, keeping aperture\n");
            }
        }
    }
    else
    {
        bug("[i915] scanout: pre-Gen9 - using BAR2 aperture at GTT off 0 "
            "(%lux%lu stride=%lu, BIOS GTT preserved)\n",
            width, height, pitch);
        carddata->gtt_fb = gtt;
    }

    IBUG("[i915] framebuffer ready: gtt_fb=%p off=0x%lx pitch=%lu mode=%lux%lu\n",
        carddata->gtt_fb, (unsigned long)carddata->gtt_fb_offset,
        (unsigned long)carddata->gtt_fb_pitch,
        (unsigned long)carddata->mode_width,
        (unsigned long)carddata->mode_height);

    IBUG("[i915] GTT FB ready (unfilled): %lux%lu stride=%lu\n", width, height, pitch);
#endif

    return 0;
}
