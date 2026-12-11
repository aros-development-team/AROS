/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/macros.h>
#include <dos/dos.h>
#include <dos/doshunks.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

/* two hunks; one 32-bit relocation of each kind:
   hunk 0 longword 0 -> hunk 1 + 4 (HUNK_RELOC32, absolute)
   hunk 0 longword 1 -> hunk 1 relative to the longword (HUNK_ABSRELOC16)
   hunk 1 longword 1 -> hunk 0 + 4 relative to the longword (HUNK_RELRELOC32) */
static const ULONG image[] =
{
    HUNK_HEADER, 0, 2, 0, 1, 2, 2,
    HUNK_CODE, 2, 0x00000004, 0x00000000,
    HUNK_RELOC32, 1, 1, 0, 0,
    HUNK_ABSRELOC16, 0x00010001, 0x00040000,
    HUNK_END,
    HUNK_DATA, 2, 0x00000000, 0x00000004,
    HUNK_RELRELOC32, 0x00010000, 0x00040000,
    HUNK_END
};

#ifndef __mc68000
/* File indexes 0 through 4 form the whole chain, with unused trailing slots. */
static const ULONG memory_image[] =
{
    HUNK_HEADER, 0, 6, 0, 4,
    HUNKF_CHIP | 2, HUNKF_FAST | 1,
    HUNKF_CHIP | HUNKF_FAST | 1, MEMF_CHIP | MEMF_PUBLIC | MEMF_CLEAR,
    1,
    HUNKF_CHIP | HUNKF_FAST | 1, MEMF_FAST | MEMF_PUBLIC | MEMF_CLEAR,
    HUNK_DATA, 2, 0x11, 0, HUNK_END,
    HUNK_DATA, 1, 0x22, HUNK_END,
    HUNK_DATA, 1, 0x33, HUNK_END,
    HUNK_DATA, 1, 0x44, HUNK_END,
    HUNK_DATA, 1, 0x55, HUNK_END
};
#endif

static int failures;

static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

/* indexes in image[]: the HUNK_RELOC32 count, target hunk and offset, and
   the count/target and offset/end words of the two 16-bit groups */
#define RELOC32_COUNT 12
#define RELOC32_TARGET 13
#define RELOC32_OFFSET 14
#define ABSRELOC16_GROUP 17
#define ABSRELOC16_OFFSET 18
#define RELRELOC32_GROUP 25
#define RELRELOC32_OFFSET 26

static BPTR load_image(CONST_STRPTR name, const ULONG *img, ULONG longs)
{
    ULONG file[longs];
    BPTR fh, seg;
    ULONG i;

    for (i = 0; i < longs; i++)
        file[i] = AROS_LONG2BE(img[i]);
    if (!(fh = Open(name, MODE_NEWFILE)))
    {
        check(0, "the hunk file can be created");
        return BNULL;
    }
    Write(fh, file, longs * sizeof(ULONG));
    Close(fh);
    seg = LoadSeg(name);
    /* LoadSeg() closes the file whether or not it loads it */
    if (!DeleteFile(name))
        check(0, "the hunk file can be deleted after LoadSeg()");
    return seg;
}

/* image[] with one longword changed must not load */
static void check_refused(CONST_STRPTR name, ULONG index, ULONG value, const char *what)
{
    ULONG bad[sizeof(image) / sizeof(ULONG)];

    memcpy(bad, image, sizeof(image));
    bad[index] = value;
    check(load_image(name, bad, sizeof(bad) / sizeof(ULONG)) == BNULL, what);
}

#ifndef __mc68000
static void check_memory(CONST_STRPTR name)
{
    static const ULONG want[] = { MEMF_CHIP, MEMF_FAST, MEMF_CHIP, 0, MEMF_FAST };
    const ULONG nhunks = sizeof(want) / sizeof(want[0]);
    const struct HunkMemTable *memory = NULL;
    struct HunkRelocTable *relocs = NULL;
    struct TagItem tags[] =
    {
        { GSLI_68KHUNKMEM, (IPTR)&memory },
        { GSLI_68KRELOCS,  (IPTR)&relocs },
        { TAG_DONE,       0 }
    };
    BPTR hunk, seg = load_image(name, memory_image, sizeof(memory_image) / sizeof(ULONG));
    ULONG got, i;

    check(seg != BNULL, "LoadSeg() with hunk memory requirements");
    if (!seg)
        return;

    got = GetSegListInfo(seg, tags);
    check(got == 2 && memory && relocs, "memory requirements and relocations answered together");
    check(relocs && relocs->hrt_Groups == 0, "the image has no relocation groups");
    check(memory && memory->hmt_Count == nhunks, "one requirement per linked hunk");

    for (hunk = seg, i = 0; hunk && i < nhunks; hunk = AROS_SEG_NEXT(hunk), i++)
    {
        char what[64];

        sprintf(what, "seglist hunk %lu has the expected data and requirement", (unsigned long)i);
        check(AROS_BE2LONG(*(const ULONG *)AROS_SEG_DATA(hunk)) == 0x11 * (i + 1) &&
              memory && memory->hmt_Requirements && i < memory->hmt_Count &&
              memory->hmt_Requirements[i] == want[i], what);
    }
    check(!hunk && i == nhunks, "the seglist ends after its fifth hunk");
    UnLoadSeg(seg);
}
#endif

int main(void)
{
    CONST_STRPTR name = (CONST_STRPTR)"T:seglistrelocs.hunk";
    ULONG bad[sizeof(image) / sizeof(ULONG)];
    BPTR seg;
#ifndef __mc68000
    ULONG i;
#endif

    seg = load_image(name, image, sizeof(image) / sizeof(ULONG));
    check(seg != BNULL, "LoadSeg() of the hunk file");
    if (seg)
    {
        /* static: GetSegListInfo() answers through the tags */
        static struct HunkRelocTable *table;
        static const struct HunkMemTable *memory;
        struct TagItem tags[] =
        {
            { GSLI_68KRELOCS,  (IPTR)&table },
            { GSLI_68KHUNKMEM, (IPTR)&memory },
            { TAG_DONE,       0 }
        };
        ULONG *h0 = (ULONG *)AROS_SEG_DATA(seg);
        BPTR seg1 = AROS_SEG_NEXT(seg);
        ULONG *h1 = (ULONG *)AROS_SEG_DATA(seg1);
        ULONG got = GetSegListInfo(seg, tags);

        check(seg1 != BNULL, "the seglist has a second segment");
        check(AROS_BE2LONG(h0[0]) == (ULONG)((IPTR)h1 + 4), "absolute relocation applied");
        check(AROS_BE2LONG(h0[1]) == (ULONG)((IPTR)h1 - ((IPTR)h0 + 4)), "relative relocation applied");
        check(AROS_BE2LONG(h1[1]) == (ULONG)((IPTR)h0 + 4 - ((IPTR)h1 + 4)), "PC-relative relocation applied");
#ifdef __mc68000
        check(got == 0 && table == NULL && memory == NULL, "neither metadata tag is answered on 68k");
#else
        check(got == 2 && table != NULL && memory != NULL, "both metadata tags answered");
        check(memory && memory->hmt_Count == 2 && memory->hmt_Requirements &&
              memory->hmt_Requirements[0] == 0 && memory->hmt_Requirements[1] == 0,
              "plain hunks with relocations have no memory requirements");
        check(table && table->hrt_Groups == 3 && table->hrt_Group, "three relocation groups");
        if (table && table->hrt_Groups == 3 && table->hrt_Group)
        {
            static const struct { ULONG hunk, target, kind, offset; } want[] =
            {
                { 0, 1, HUNKRELOC_ABS,  0 },
                { 0, 1, HUNKRELOC_REL,  4 },
                { 1, 0, HUNKRELOC_REL,  4 },
            };
            for (i = 0; i < 3; i++)
            {
                const struct HunkRelocGroup *g = &table->hrt_Group[i];
                char what[64];
                sprintf(what, "group %lu: hunk %lu target %lu kind %lu, one offset %lu", (unsigned long)i,
                        (unsigned long)want[i].hunk, (unsigned long)want[i].target,
                        (unsigned long)want[i].kind, (unsigned long)want[i].offset);
                check(g->hrg_Hunk == want[i].hunk && g->hrg_Target == want[i].target &&
                      g->hrg_Kind == want[i].kind && g->hrg_Count == 1 &&
                      g->hrg_Offsets[0] == want[i].offset, what);
            }
        }
#endif
        UnLoadSeg(seg);
    }

    /* a count the table cannot hold must fail the load, not hang or overflow it */
    memcpy(bad, image, sizeof(image));
    bad[RELOC32_COUNT] = 0x80000001;
    check(load_image(name, bad, sizeof(bad) / sizeof(ULONG)) == BNULL, "relocation count above 2^31 fails the load");
    bad[RELOC32_COUNT] = 0x40000001;
    check(load_image(name, bad, sizeof(bad) / sizeof(ULONG)) == BNULL, "relocation count above 2^30 fails the load");

    /* a relocation outside the hunk it patches, or towards a hunk the file
       does not have, must fail the load too. Both hunks are 8 bytes long. */
    check_refused(name, RELOC32_OFFSET, 8, "32-bit relocation after the end of its hunk fails the load");
    check_refused(name, RELOC32_OFFSET, 6, "32-bit relocation across the end of its hunk fails the load");
    check_refused(name, RELOC32_TARGET, 2, "32-bit relocation towards a missing hunk fails the load");
    check_refused(name, RELOC32_TARGET, 0x10000, "32-bit relocation towards a hunk number out of range fails the load");
    check_refused(name, ABSRELOC16_OFFSET, 0x00080000, "16-bit relocation after the end of its hunk fails the load");
    check_refused(name, ABSRELOC16_GROUP, 0x00010002, "16-bit relocation towards a missing hunk fails the load");
    check_refused(name, RELRELOC32_OFFSET, 0x00060000, "PC-relative relocation across the end of its hunk fails the load");
    check_refused(name, RELRELOC32_GROUP, 0x0001ffff, "PC-relative relocation towards a hunk number out of range fails the load");
#ifndef __mc68000
    check_memory(name);
#endif

    printf("SEGLISTRELOCS %s\n", failures ? "FAIL" : "PASS");
    return failures ? 10 : 0;
}
