#include "support.h"

#include <fdt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <aros/kernel.h>

static struct TagItem bootInfo[2];
static IPTR mappedPhysical;
static IPTR mappedVirtual;
static ULONG mappedSize;

APTR KrnGetBootInfo(void)
{
    return bootInfo;
}

IPTR GetTagData(ULONG tag, IPTR defaultValue, struct TagItem *items)
{
    for (; items->ti_Tag; ++items)
    {
        if (items->ti_Tag == tag)
            return items->ti_Data;
    }

    return defaultValue;
}

BOOL KrnMapGlobal(APTR physical, APTR virtualAddress, ULONG size, ULONG flags)
{
    (void)flags;
    mappedPhysical = (IPTR)physical;
    mappedVirtual = (IPTR)virtualAddress;
    mappedSize = size;
    return TRUE;
}

void CopyMem(const void *src, void *dst, ULONG len)
{
    memcpy(dst, src, len);
}

static void reset_map(void)
{
    mappedPhysical = 0;
    mappedVirtual = 0;
    mappedSize = 0;
}

static BOOL discover(APTR dtb, struct dwmac_hw *hw)
{
    struct DWMACBase base;

    base.dwm_KernelBase = NULL;
    base.dwm_UtilityBase = NULL;
    memset(hw, 0, sizeof(*hw));
    bootInfo[0].ti_Tag = KRN_FlattenedDeviceTree;
    bootInfo[0].ti_Data = (IPTR)dtb;
    bootInfo[1].ti_Tag = 0;
    bootInfo[1].ti_Data = 0;
    return DWMAC_Discover(&base, hw);
}

static APTR read_file(const char *path)
{
    FILE *file;
    long length;
    void *data;

    file = fopen(path, "rb");
    if (!file)
    {
        perror(path);
        exit(1);
    }
    if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET))
    {
        fprintf(stderr, "invalid DTB fixture: %s\n", path);
        exit(1);
    }
    data = malloc((size_t)length);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length)
    {
        fprintf(stderr, "could not read DTB fixture: %s\n", path);
        exit(1);
    }
    fclose(file);
    return data;
}

static void expect_success(APTR dtb, BOOL gmac3, ULONG irq, ULONG phyAddr)
{
    struct dwmac_hw hw;

    reset_map();
    if (!discover(dtb, &hw))
    {
        fprintf(stderr, "expected discovery success\n");
        exit(1);
    }
    if (hw.gmac3 != gmac3 || hw.irq != irq || hw.phyAddr != phyAddr)
    {
        fprintf(stderr,
                "unexpected result: gmac3=%d irq=%u phy=%u\n",
                hw.gmac3, hw.irq, hw.phyAddr);
        exit(1);
    }
    if (!mappedPhysical || mappedPhysical != mappedVirtual ||
        mappedSize != (ULONG)hw.size)
    {
        fprintf(stderr, "register mapping was not identity-mapped\n");
        exit(1);
    }
}

static void expect_p4_baseline(APTR dtb)
{
    struct dwmac_hw hw;

    reset_map();
    if (!discover(dtb, &hw) || !hw.gmac3 || hw.phys != 0x50098000UL ||
        hw.size != 0x2000 || hw.base != hw.phys || hw.irq != 23 ||
        hw.phyAddr != 1 || hw.csrClock != 360000000 ||
        hw.maxSpeed != 100 || hw.rxFifo != 256)
    {
        fprintf(stderr, "P4 baseline discovery fixture has wrong values\n");
        exit(1);
    }
    if (mappedPhysical != 0x50098000UL ||
        mappedPhysical != mappedVirtual || mappedSize != 0x2000)
    {
        fprintf(stderr, "baseline P4 registers were not identity-mapped\n");
        exit(1);
    }
}

static void expect_failure(APTR dtb)
{
    struct dwmac_hw hw;

    reset_map();
    if (discover(dtb, &hw))
    {
        fprintf(stderr, "expected discovery failure\n");
        exit(1);
    }
    if (mappedPhysical || mappedVirtual || mappedSize)
    {
        fprintf(stderr, "failed discovery mapped registers\n");
        exit(1);
    }
}

static void test_file(const char *path, BOOL success, BOOL gmac3,
                      ULONG irq, ULONG phyAddr)
{
    APTR dtb = read_file(path);

    if (success)
        expect_success(dtb, gmac3, irq, phyAddr);
    else
        expect_failure(dtb);

    free(dtb);
}

int main(int argc, char **argv)
{
    APTR baseline;

    if (argc != 25)
    {
        fprintf(stderr,
                "usage: discovery_test BASELINE TWO AMBIGUOUS DISABLED "
                "BADPHY BADIRQ BADPARENT BADCELLS DW4 DW4PHY DW4NOIRQ "
                "DW5 DISABLEDFALLBACK GENERIC BADHANDLE NONMDIO "
                "DISABLEDHANDLE BADDRANGE "
                "SHORT EXTERNALPHY MALFORMEDPHY MIIDEFAULT NESTED SHORTWINDOW\n");
        return 2;
    }

    baseline = read_file(argv[1]);
    expect_p4_baseline(baseline);
    free(baseline);
    test_file(argv[2], TRUE, TRUE, 23, 7);
    test_file(argv[3], FALSE, FALSE, 0, 0);
    test_file(argv[4], TRUE, TRUE, 23, 7);
    test_file(argv[5], FALSE, FALSE, 0, 0);
    test_file(argv[6], FALSE, FALSE, 0, 0);
    test_file(argv[7], FALSE, FALSE, 0, 0);
    test_file(argv[8], FALSE, FALSE, 0, 0);
    test_file(argv[9], TRUE, FALSE, 5, 0);
    test_file(argv[10], TRUE, FALSE, 5, 3);
    test_file(argv[11], TRUE, FALSE, 0, 0);
    test_file(argv[12], TRUE, FALSE, 6, 0);
    test_file(argv[13], TRUE, FALSE, 8, 0);
    test_file(argv[14], FALSE, FALSE, 0, 0);
    test_file(argv[15], FALSE, FALSE, 0, 0);
    test_file(argv[16], FALSE, FALSE, 0, 0);
    test_file(argv[17], FALSE, FALSE, 0, 0);
    test_file(argv[18], FALSE, FALSE, 0, 0);
    test_file(argv[19], FALSE, FALSE, 0, 0);
    test_file(argv[20], TRUE, FALSE, 5, 3);
    test_file(argv[21], TRUE, FALSE, 5, 3);
    baseline = read_file(argv[22]);
    expect_p4_baseline(baseline);
    free(baseline);
    baseline = read_file(argv[23]);
    expect_p4_baseline(baseline);
    free(baseline);
    test_file(argv[24], FALSE, FALSE, 0, 0);

    puts("discovery regression tests passed");
    return 0;
}
