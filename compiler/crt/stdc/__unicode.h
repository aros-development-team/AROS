/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: Unicode classification and case mapping tables shared by
    stdc, stdcio and posixc.

    stdc.library gets the tables from charset.library (which reads
    LOCALE:Charsets/Unicode.uctbl once for all its users) when the first
    locale other than C/POSIX is created; only the ASCII classes the C
    locale needs are built in. The array layouts are charset.library's
    (struct UnicodeClassRange, struct UnicodeCaseRun), so its tables are
    used in place. Other
    libraries reach the tables through the __lc_uni pointer of a locale
    object, so the lookup helpers here take the table descriptor as an
    argument instead of naming the symbols.
*/
#ifndef ___UNICODE_H
#define ___UNICODE_H

#include <stdint.h>
#include <wchar.h>

/* A run of consecutive code points with the same _WCTYPE_* flags */
struct __uni_range {
    uint32_t first;
    uint32_t last;
    uint16_t flags;
    uint16_t pad;
};

/* A run of case mappings: first, first+stride, ... (len entries) map to
   code point + delta */
struct __uni_casemap {
    uint32_t first;
    int32_t  delta;
    uint16_t len;
    uint8_t  stride;
    uint8_t  pad;
};

struct __unidata {
    const struct __uni_range   *cls;
    unsigned int                cls_count;
    const struct __uni_casemap *toupper;
    unsigned int                toupper_count;
    const struct __uni_casemap *tolower;
    unsigned int                tolower_count;
};

/* stdc.library: the built-in ASCII tables (__unicode.c), and the full
   tables from charset.library (__encoding.c; 0 if they cannot be had). */
extern const struct __unidata __uni_ascii;
int __uni_load(struct __unidata *u);

static inline unsigned int __uni_classify(const struct __unidata *u, uint32_t wc)
{
    unsigned int lo = 0, hi = u->cls_count;

    while(lo < hi) {
        unsigned int mid = (lo + hi) / 2;

        if(wc < u->cls[mid].first)
            hi = mid;
        else if(wc > u->cls[mid].last)
            lo = mid + 1;
        else
            return u->cls[mid].flags;
    }
    return 0;
}

static inline uint32_t __uni_casemap(const struct __uni_casemap *map, unsigned int count, uint32_t wc)
{
    unsigned int lo = 0, hi = count;

    while(lo < hi) {
        unsigned int mid = (lo + hi) / 2;
        const struct __uni_casemap *m = &map[mid];
        uint32_t end = m->first + (uint32_t)(m->len - 1) * m->stride;

        if(wc < m->first)
            hi = mid;
        else if(wc > end)
            lo = mid + 1;
        else {
            if((wc - m->first) % m->stride == 0)
                return (uint32_t)((int32_t)wc + m->delta);
            return wc;
        }
    }
    return wc;
}

#endif /* ___UNICODE_H */
