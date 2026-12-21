/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: the data files charset.library reads (tools/genctbl writes
    them at build time). Every number is big-endian.

    LOCALE:Charsets/<codeset>.ctbl -- one 8-bit encoding (version 2)

        offset  size
        0       4       "CTBL"
        4       2       version (2)
        6       2       kind (0: 8-bit, bytes 0x00-0x7F are ASCII)
        8       4       IANA MIBenum, 0 if it has none
        12      2       size of the names block (even)
        14      2       0
        16      names   canonical name, then any aliases, each NUL-terminated,
                        then an empty string (and a pad byte if needed)
        +0      256     bytes 0x80-0xFF as Unicode: 128 x UWORD, 0xFFFF unmapped
        +256    512     the _WCTYPE_* classes of all 256 bytes: 256 x UWORD
        +768    256     toupper of all 256 bytes
        +1024   256     tolower of all 256 bytes

        The file name is the canonical name, so a lookup by canonical name
        reads just that file; aliases and MIBenums are found by scanning
        the directory.

    LOCALE:Charsets/Unicode.uctbl -- wide character classes and case mappings

        offset  size
        0       4       "UCTB"
        4       2       version (1)
        6       2       0
        8       4       number of class ranges (C)
        12      4       number of toupper runs (U)
        16      4       number of tolower runs (L)
        20      4       0
        24      12*C    class ranges: ULONG first, ULONG last, UWORD flags, UWORD 0
        +       12*U    toupper runs: ULONG first, LONG delta, UWORD len, UBYTE stride, UBYTE 0
        +       12*L    tolower runs, as toupper

        The ranges are sorted and disjoint; code points in no range have no
        class. A run maps first, first + stride, ... (len code points) to
        code point + delta.
*/
#ifndef CHARSET_FILES_H
#define CHARSET_FILES_H

#define __CTBL_DIR              "LOCALE:Charsets"
#define __CTBL_SUFFIX           ".ctbl"
#define __CTBL_MAGIC            0x4354424CUL    /* "CTBL" */
#define __CTBL_VERSION          2
#define __CTBL_KIND_8BIT        0
#define __CTBL_HEADER           16
#define __CTBL_TABLES           (256 + 512 + 256 + 256)
#define __CTBL_NAMES_MAX        256

#define __UCTB_FILE             "LOCALE:Charsets/Unicode.uctbl"
#define __UCTB_MAGIC            0x55435442UL    /* "UCTB" */
#define __UCTB_VERSION          1
#define __UCTB_HEADER           24
#define __UCTB_ENTRY            12

#endif /* CHARSET_FILES_H */
