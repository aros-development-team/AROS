/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: the character encodings (LC_CTYPE codecs) of the C runtime.

    Every multibyte/wide conversion in stdc, stdcio and posixc goes through
    __enc_mbrtowc()/__enc_wcrtomb() with the encoding of the active locale
    (or of a stream, see fwide()). wchar_t values are Unicode code points in
    every locale; an encoding only maps its bytes to and from Unicode.

    The codecs are static inline so stdcio and posixc can run them on
    encoding descriptors they get from a stdc locale object without calling
    into stdc.library.

    mbstate_t use (the public layout is unchanged):
        __state & 0xFF   tag: 0 initial, 1 mbrtoc16 pending low surrogate,
                         2 partial UTF-8 sequence
        tag 2:  __state bits 8-11 sequence length, bits 12-15 bytes seen,
                bits 16-23 the lead byte; __value the bits gathered so far.
*/
#ifndef ___ENCODING_H
#define ___ENCODING_H

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>
#include <errno.h>

#define __ENC_8BIT      0
#define __ENC_UTF8      1

#define __MBS_TAG(ps)           ((ps)->__state & 0xFF)
#define __MBS_TAG_C16           1
#define __MBS_TAG_UTF8          2

/* charset.library's struct CharsetFromUCS */
struct __enc_rev {
    uint16_t ucs;
    uint8_t  byte;
    uint8_t  pad;
};

struct __encoding {
    const char             *name;       /* canonical (IANA) name, as nl_langinfo(CODESET) */
    const char             *aliases;    /* NUL-separated, double-NUL terminated */
    uint16_t                mibenum;    /* IANA MIBenum (as in catalog CSET chunks) */
    uint8_t                 kind;       /* __ENC_8BIT or __ENC_UTF8 */
    uint8_t                 mb_max;     /* MB_CUR_MAX */
    const uint16_t         *to_ucs;     /* 8-bit: bytes 0x80-0xFF, 0xFFFF = unmapped; NULL = identity */
    const struct __enc_rev *from_ucs;   /* 8-bit: sorted by ucs, the inverse of to_ucs */
    uint16_t                from_ucs_count;
    /* 8-bit encodings from charset.library: the classes and case
       mappings of their 256 bytes (NULL: derived from the Unicode data) */
    const uint16_t         *byte_cls;
    const uint8_t          *byte_upper;
    const uint8_t          *byte_lower;
};

static inline void __enc_reset(mbstate_t *ps)
{
    ps->__state = 0;
    ps->__count = 0;
    ps->__value = 0;
}

static inline size_t __enc_ilseq(mbstate_t *ps)
{
    __enc_reset(ps);
    errno = EILSEQ;
    return (size_t) -1;
}

static inline size_t __enc_mbrtowc(const struct __encoding *enc, wchar_t *pwc,
                                   const char *s, size_t n, mbstate_t *ps)
{
    const unsigned char *u;
    unsigned int len, seen, lead;
    uint32_t acc;
    size_t used = 0;

    if(s == NULL) {
        /* Equivalent to mbrtowc(NULL, "", 1, ps): a NUL after a partial
           sequence is an encoding error, otherwise back to the initial state */
        if(__MBS_TAG(ps) == __MBS_TAG_UTF8)
            return __enc_ilseq(ps);
        __enc_reset(ps);
        return 0;
    }
    if(n == 0)
        return (size_t) -2;

    u = (const unsigned char *)s;

    if(enc->kind == __ENC_8BIT) {
        uint32_t wc = u[0];

        if(wc >= 0x80 && enc->to_ucs) {
            wc = enc->to_ucs[wc - 0x80];
            if(wc == 0xFFFF)
                return __enc_ilseq(ps);
        }
        if(pwc)
            *pwc = (wchar_t)wc;
        return wc ? 1 : 0;
    }

    /* UTF-8 */
    if(__MBS_TAG(ps) == __MBS_TAG_UTF8) {
        len  = (ps->__state >> 8) & 0xF;
        seen = (ps->__state >> 12) & 0xF;
        lead = (ps->__state >> 16) & 0xFF;
        acc  = (uint32_t)ps->__value;
    } else {
        lead = u[used++];
        if(lead < 0x80) {
            if(pwc)
                *pwc = (wchar_t)lead;
            return lead ? 1 : 0;
        }
        if(lead >= 0xC2 && lead <= 0xDF) {
            len = 2;
            acc = lead & 0x1F;
        } else if(lead >= 0xE0 && lead <= 0xEF) {
            len = 3;
            acc = lead & 0x0F;
        } else if(lead >= 0xF0 && lead <= 0xF4) {
            len = 4;
            acc = lead & 0x07;
        } else
            return __enc_ilseq(ps);
        seen = 1;
    }

    while(seen < len && used < n) {
        unsigned int b = u[used];
        unsigned int lo = 0x80, hi = 0xBF;

        /* The second byte excludes overlong forms, the UTF-16 surrogates and
           values above U+10FFFF */
        if(seen == 1) {
            if(lead == 0xE0)
                lo = 0xA0;
            else if(lead == 0xED)
                hi = 0x9F;
            else if(lead == 0xF0)
                lo = 0x90;
            else if(lead == 0xF4)
                hi = 0x8F;
        }
        if(b < lo || b > hi)
            return __enc_ilseq(ps);
        acc = (acc << 6) | (b & 0x3F);
        seen++;
        used++;
    }

    if(seen < len) {
        /* A valid prefix: keep it for the next call */
        ps->__state = __MBS_TAG_UTF8 | (len << 8) | (seen << 12) | (lead << 16);
        ps->__count = 0;
        ps->__value = (wchar_t)acc;
        return (size_t) -2;
    }

    __enc_reset(ps);
    if(pwc)
        *pwc = (wchar_t)acc;
    return used;
}

static inline size_t __enc_wcrtomb(const struct __encoding *enc, char *s,
                                   wchar_t wc, mbstate_t *ps)
{
    uint32_t c = (uint32_t)wc;

    if(s == NULL) {
        /* Equivalent to wcrtomb(buf, L'\0', ps): the shift sequence (none
           here) plus a NUL, and the initial state */
        __enc_reset(ps);
        return 1;
    }

    if(enc->kind == __ENC_8BIT) {
        if(c < 0x80) {
            *s = (char)c;
            return 1;
        }
        if(!enc->to_ucs) {
            if(c > 0xFF)
                return __enc_ilseq(ps);
            *s = (char)c;
            return 1;
        }
        {
            unsigned int lo = 0, hi = enc->from_ucs_count;

            while(lo < hi) {
                unsigned int mid = (lo + hi) / 2;

                if(c < enc->from_ucs[mid].ucs)
                    hi = mid;
                else if(c > enc->from_ucs[mid].ucs)
                    lo = mid + 1;
                else {
                    *s = (char)enc->from_ucs[mid].byte;
                    return 1;
                }
            }
        }
        return __enc_ilseq(ps);
    }

    /* UTF-8 */
    if(c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
        return __enc_ilseq(ps);
    if(c < 0x80) {
        s[0] = (char)c;
        return 1;
    }
    if(c < 0x800) {
        s[0] = (char)(0xC0 | (c >> 6));
        s[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if(c < 0x10000) {
        s[0] = (char)(0xE0 | (c >> 12));
        s[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        s[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    s[0] = (char)(0xF0 | (c >> 18));
    s[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    s[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    s[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* Implemented in stdc.library (__encoding.c). Only ISO-8859-1 (the C
   locale's byte mapping) and UTF-8 are built in; the other encodings come
   from charset.library when first looked up, and stdc holds them until it
   is expunged. */
extern const struct __encoding __enc_latin1;
extern const struct __encoding __enc_utf8;
const struct __encoding *__enc_find(const char *name);
const struct __encoding *__enc_find_mib(unsigned int mibenum);
void __enc_init(void);
void __enc_expunge(void);

#endif /* ___ENCODING_H */
