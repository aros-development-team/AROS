#ifndef LIBRARIES_CHARSET_H
#define LIBRARIES_CHARSET_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: charset.library -- shared character set and Unicode tables
*/

#ifndef EXEC_TYPES_H
#   include <exec/types.h>
#endif

#define CHARSETNAME     "charset.library"

/*
 * Character class bits of the class tables (struct CharsetInfo ci_Classes,
 * struct UnicodeClassRange ucr_Flags). They are the C runtime's _WCTYPE_*
 * values.
 */
#define CHCF_UPPER      0x0001
#define CHCF_LOWER      0x0002
#define CHCF_ALPHA      0x0004
#define CHCF_DIGIT      0x0008
#define CHCF_XDIGIT     0x0010
#define CHCF_SPACE      0x0020
#define CHCF_PRINT      0x0040
#define CHCF_GRAPH      0x0080
#define CHCF_BLANK      0x0100
#define CHCF_CNTRL      0x0200
#define CHCF_PUNCT      0x0400

/* ci_Kind */
#define CHK_8BIT        0       /* one byte per character, 0x00-0x7F are ASCII */

/* One entry of the Unicode -> byte table */
struct CharsetFromUCS {
    UWORD       cf_UCS;
    UBYTE       cf_Byte;
    UBYTE       cf_Pad;
};

/*
 * A character set, as ObtainCharset() returns it. Read only, and valid
 * until it is passed to ReleaseCharset(); every user of the same set gets
 * the same copy.
 */
struct CharsetInfo {
    CONST_STRPTR                    ci_Name;        /* canonical (IANA) name */
    CONST_STRPTR                    ci_Aliases;     /* NUL-separated, ends with an empty string */
    ULONG                           ci_MIBenum;     /* IANA MIBenum, 0 if none */
    UWORD                           ci_Kind;        /* CHK_8BIT */
    UWORD                           ci_FromUCSCount;
    const UWORD                    *ci_ToUCS;       /* bytes 0x80-0xFF as Unicode, 0xFFFF unmapped */
    const struct CharsetFromUCS    *ci_FromUCS;     /* the inverse of ci_ToUCS, sorted by cf_UCS */
    const UWORD                    *ci_Classes;     /* CHCF_* of all 256 bytes */
    const UBYTE                    *ci_ToUpper;     /* upper case of all 256 bytes */
    const UBYTE                    *ci_ToLower;     /* lower case of all 256 bytes */
};

/* Code points ucr_First..ucr_Last all have the classes ucr_Flags */
struct UnicodeClassRange {
    ULONG       ucr_First;
    ULONG       ucr_Last;
    UWORD       ucr_Flags;      /* CHCF_* */
    UWORD       ucr_Pad;
};

/* ucc_First, ucc_First + ucc_Stride, ... (ucc_Count code points) map to
   the code point + ucc_Delta */
struct UnicodeCaseRun {
    ULONG       ucc_First;
    LONG        ucc_Delta;
    UWORD       ucc_Count;
    UBYTE       ucc_Stride;
    UBYTE       ucc_Pad;
};

/*
 * The classes and simple case mappings of all of Unicode, as
 * ObtainUnicodeData() returns them. Read only; the arrays are sorted and
 * their ranges disjoint, so they can be binary searched. Code points in
 * no range have no class.
 */
struct UnicodeData {
    const struct UnicodeClassRange *ud_Classes;
    ULONG                           ud_ClassCount;
    const struct UnicodeCaseRun    *ud_ToUpper;
    ULONG                           ud_ToUpperCount;
    const struct UnicodeCaseRun    *ud_ToLower;
    ULONG                           ud_ToLowerCount;
};

/* LanguageCharset() results */
#define LCS_NONE        0       /* charsets.prefs has no entry that applies */
#define LCS_DEFAULT     1       /* the default entry */
#define LCS_LANGUAGE    2       /* the language's own entry */

#endif /* LIBRARIES_CHARSET_H */
