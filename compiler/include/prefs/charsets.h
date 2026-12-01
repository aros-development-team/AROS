#ifndef PREFS_CHARSETS_H
#define PREFS_CHARSETS_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Character set prefs definitions (ENV:Sys/charsets.prefs)
    Lang: english

    The codeset (character set) each language uses: the encoding of its
    language driver's strings and catalogs. locale.library takes
    loc_CodeSet from here, the C runtime the codeset of the native locale,
    and the Locale preferences the CHARSET variable.

    The file is an IFF FORM PREF: a PRHD chunk (struct PrefHeader, version
    CHARSETPREFS_VERSION) followed by one CHRS chunk (struct CharsetPrefs)
    per language. The numbers are big-endian, as in every IFF file; the
    strings are NUL-terminated ASCII. A chunk whose cp_Language is empty
    gives the codeset of every language without a chunk of its own.
*/

#ifndef EXEC_TYPES_H
#   include <exec/types.h>
#endif
#ifndef LIBRARIES_IFFPARSE_H
#   include <libraries/iffparse.h>
#endif

#define ID_CHRS MAKE_ID('C','H','R','S')

#define CHARSETPREFS_VERSION    1

#define CHARSETPREFS_NAMELEN    32

struct CharsetPrefs {
    ULONG cp_Reserved[4];
    ULONG cp_CodeSet;                           /* IANA MIBenum, 0 if it has none */
    char  cp_Language[CHARSETPREFS_NAMELEN];    /* language driver name, without ".language";
                                                   empty for the default */
    char  cp_CodeSetName[CHARSETPREFS_NAMELEN]; /* the codeset's (IANA) name */
};

#endif /* PREFS_CHARSETS_H */
