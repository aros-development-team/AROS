/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The native locale: the language and country chosen in the Locale
    preferences, as a POSIX locale for setlocale(..., "") and for names like
    "pl_PL.ISO-8859-2".

    The language, country and their data come from locale.library
    (OpenLocale(NULL)). The codeset is the language's entry in
    ENV:Sys/charsets.prefs, which charset.library reads (as it does for
    locale.library's loc_CodeSet), so an older locale.library that leaves
    loc_CodeSet 0 makes no difference.
*/

#include <aros/debug.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <libraries/locale.h>
#include <libraries/localestd.h>
#include <proto/exec.h>
#include <proto/locale.h>

#include <stddef.h>
#include <string.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/* ISO 639 code of each language driver. loc_LanguageName holds the
   language's native name (the driver's LANG_NAME string, in its own
   codeset), so both that and the driver's file name are listed. */
static const struct {
    const char  *driver;
    const char  *native;
    const char  *iso;
} __lc_languages[] = {
    { "albanian",          "shqipja",                   "sq" },
    { "basque",            "euskara",                   "eu" },
    { "catalan",           "catal\xE0",                 "ca" },
    { "croatian",          "hrvatski",                  "hr" },
    { "czech",             "czech",                     "cs" },
    { "danish",            "dansk",                     "da" },
    { "dutch",             "nederlands",                "nl" },
    { "english",           "english",                   "en" },
    { "esperanto",         "esperanto",                 "eo" },
    { "finnish",           "suomi",                     "fi" },
    { "french",            "fran\xE7" "ais",             "fr" },
    { "german",            "deutsch",                   "de" },
    { "greek",             "greek",                     "el" },
    { "hungarian",         "magyar",                    "hu" },
    { "icelandic",         "\xED" "slenska",            "is" },
    { "italian",           "italiano",                  "it" },
    { "maltese",           "malti",                     "mt" },
    { "norwegian",         "norsk",                     "nb" },
    { "polish",            "polski",                    "pl" },
    { "portuguese",        "portugu\xEA" "s",            "pt" },
    { "portuguese-brazil", "portugu\xEA" "s-brasil",     "pt" },
    { "romanian",          "rom\xE2" "n\xE3",            "ro" },
    { "russian",           "russian",                   "ru" },
    { "serbian",           "srpski",                    "sr" },
    { "slovak",            "sloven\xE8" "ina",           "sk" },
    { "slovene",           "sloven\xB9\xE8" "ina",       "sl" },
    { "spanish",           "espa\xF1" "ol",              "es" },
    { "swedish",           "svenska",                   "sv" },
    { "thai",              "thai",                      "th" },
    { "turkish",           "t\xFC" "rk\xE7" "e",          "tr" },
    { NULL, NULL, NULL }
};

/* A codeset name that can stand in a POSIX locale name */
static int __lc_codeset_name_ok(const char *s)
{
    if(!*s)
        return 0;
    for(; *s; s++)
        if(!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') ||
                *s == '-' || *s == '_'))
            return 0;
    return 1;
}

/* ISO 3166 code of each country (locale.library identifies countries by
   their international vehicle registration code) */
static const struct {
    const char  *ivr;
    const char  *iso;
} __lc_countries[] = {
    { "A", "AT" },   { "AND", "AD" }, { "ANG", "AO" }, { "AUS", "AU" }, { "B", "BE" },
    { "BiH", "BA" }, { "BR", "BR" },  { "BG", "BG" },  { "CDN", "CA" }, { "CV", "CV" },
    { "CN", "CN" },  { "CR", "CR" },  { "HR", "HR" },  { "CZ", "CZ" },  { "DK", "DK" },
    { "TL", "TL" },  { "EST", "EE" }, { "FIN", "FI" }, { "F", "FR" },   { "D", "DE" },
    { "GB", "GB" },  { "GR", "GR" },  { "RH", "HT" },  { "H", "HU" },   { "IS", "IS" },
    { "RI", "ID" },  { "IR", "IR" },  { "IRL", "IE" }, { "I", "IT" },   { "J", "JP" },
    { "LV", "LV" },  { "FL", "LI" },  { "LT", "LT" },  { "L", "LU" },   { "M", "MT" },
    { "MD", "MD" },  { "MC", "MC" },  { "MNE", "ME" }, { "NL", "NL" },  { "NZ", "NZ" },
    { "N", "NO" },   { "PL", "PL" },  { "P", "PT" },   { "RO", "RO" },  { "RUS", "RU" },
    { "RSM", "SM" }, { "SK", "SK" },  { "SLO", "SI" }, { "ROK", "KR" }, { "E", "ES" },
    { "S", "SE" },   { "CH", "CH" },  { "RC", "TW" },  { "T", "TH" },   { "TR", "TR" },
    { "UA", "UA" },  { "UK", "GB" },  { "USA", "US" }, { "SCV", "VA" }, { "RA", "AR" },
    { NULL, NULL }
};

static const char *__lc_country_iso(ULONG code)
{
    char ivr[5];
    int n = 0;

    for(int shift = 24; shift >= 0; shift -= 8) {
        char c = (char)((code >> shift) & 0xFF);

        if(!c)
            break;
        ivr[n++] = c;
    }
    ivr[n] = '\0';
    for(int i = 0; __lc_countries[i].ivr; i++)
        if(strcmp(__lc_countries[i].ivr, ivr) == 0)
            return __lc_countries[i].iso;
    return NULL;
}

/* A native string as Unicode: decoded with the native codeset, or with
   '?' for the bytes of a codeset the runtime has no codec for */
static wchar_t *__lc_native_wstr(const struct __encoding *enc, CONST_STRPTR s, wchar_t **pool)
{
    wchar_t *out = *pool;

    for(; s && *s; s++) {
        unsigned char b = (unsigned char) * s;
        wchar_t wc = '?';
        mbstate_t st = { 0 };

        if(b < 0x80)
            wc = b;
        else if(enc && __enc_mbrtowc(enc, &wc, (const char *)&b, 1, &st) != 1)
            wc = '?';
        *(*pool)++ = wc;
    }
    *(*pool)++ = L'\0';
    return out;
}

static char *__lc_native_str(CONST_STRPTR s, char **pool)
{
    char *out = *pool;
    size_t len = s ? strlen((const char *)s) + 1 : 1;

    if(s)
        memcpy(out, s, len);
    else
        *out = '\0';
    *pool += len;
    return out;
}

static size_t __lc_slen(CONST_STRPTR s)
{
    return s ? strlen((const char *)s) + 1 : 1;
}

/*
 * The native locale, created on first use and kept (locale objects are
 * immutable and immortal). A change of language, country or codeset in the
 * preferences gives a new name and so a new object; other changes made in
 * the preferences while a program runs are not seen by it.
 *
 * Called without __lc_sem held: locale.library and charset.library may
 * read the disk, so the lock is only taken to look in and add to the list
 * of named locales. Returns NULL if locale.library cannot be
 * opened or the language is not known.
 */
const struct __lc_named *__lc_native(void)
{
    struct LocaleBase *LocaleBase;
    struct Locale *loc;
    const struct __lc_named *result = NULL;
    const char *lang = NULL, *terr, *csname;
    const struct __encoding *enc;
    char driver[32], name[48], csprefs[32];
    unsigned long mibenum = 0;
    int i;

    LocaleBase = (struct LocaleBase *)OpenLibrary("locale.library", 38);
    if(!LocaleBase)
        return NULL;
    loc = OpenLocale(NULL);
    if(!loc) {
        CloseLibrary((struct Library *)LocaleBase);
        return NULL;
    }
    __lc_need_unicode();

    /* The language's name, e.g. "polski" from "polski.language" */
    for(i = 0; loc->loc_LanguageName && loc->loc_LanguageName[i] &&
            loc->loc_LanguageName[i] != '.' && i < (int)sizeof(driver) - 1; i++)
        driver[i] = loc->loc_LanguageName[i];
    driver[i] = '\0';
    for(i = 0; __lc_languages[i].driver; i++) {
        if(strcmp(__lc_languages[i].driver, driver) == 0 ||
                strcmp(__lc_languages[i].native, driver) == 0) {
            lang = __lc_languages[i].iso;
            /* From here on the driver's file name, for the tables below */
            strcpy(driver, __lc_languages[i].driver);
            break;
        }
    }

    /* The codeset: charsets.prefs, else what locale.library says, else
       Latin-1 for English (the codeset of the built-in English) */
    csname = NULL;
    enc = NULL;
    csprefs[0] = '\0';
    if(__lc_language_charset(driver, &mibenum, csprefs, sizeof(csprefs)) != 2 && loc->loc_CodeSet) {
        mibenum = loc->loc_CodeSet;
        csprefs[0] = '\0';
    }
    if(mibenum)
        enc = __enc_find_mib(mibenum);
    if(!enc && csprefs[0])
        enc = __enc_find(csprefs);
    /* Nothing says which codeset: Latin-1 is only known to be right for
       the built-in English. Another language then has no native locale
       (setlocale(LC_ALL, "") gives C) rather than one that misreads its
       text. */
    if(!enc && !mibenum && !csprefs[0] && strcmp(driver, "english") == 0)
        enc = &__enc_latin1;
    if(enc)
        csname = enc->name;
    else if(__lc_codeset_name_ok(csprefs))
        csname = csprefs;
    terr = __lc_country_iso(loc->loc_CountryCode);
    /* Brazilian Portuguese has its own driver */
    if(strcmp(driver, "portuguese-brazil") == 0)
        terr = "BR";

    if(lang && csname) {
        struct __lc_named *n;

        strcpy(name, lang);
        if(terr) {
            strcat(name, "_");
            strcat(name, terr);
        }
        strcat(name, ".");
        strcat(name, csname);

        ObtainSemaphore(&__lc_sem);
        ForeachNode(&__lc_named_list, n) {
            if(strcmp(n->name, name) == 0) {
                result = n;
                break;
            }
        }

        if(!result) {
            CONST_STRPTR names[7 + 7 + 12 + 12 + 2];
            size_t wlen = 0, slen = strlen(name) + 1;
            int k = 0;

            for(i = 0; i < 7; i++)
                names[k++] = GetLocaleStr(loc, ABDAY_1 + i);
            for(i = 0; i < 7; i++)
                names[k++] = GetLocaleStr(loc, DAY_1 + i);
            for(i = 0; i < 12; i++)
                names[k++] = GetLocaleStr(loc, ABMON_1 + i);
            for(i = 0; i < 12; i++)
                names[k++] = GetLocaleStr(loc, MON_1 + i);
            names[k++] = GetLocaleStr(loc, AM_STR);
            names[k++] = GetLocaleStr(loc, PM_STR);
            for(i = 0; i < k; i++)
                wlen += __lc_slen(names[i]);

            slen += __lc_slen(loc->loc_DecimalPoint) + __lc_slen(loc->loc_GroupSeparator) +
                    __lc_slen((CONST_STRPTR)loc->loc_Grouping) +
                    __lc_slen(loc->loc_MonDecimalPoint) + __lc_slen(loc->loc_MonGroupSeparator) +
                    __lc_slen((CONST_STRPTR)loc->loc_MonGrouping) +
                    __lc_slen(loc->loc_MonCS) + __lc_slen(loc->loc_MonIntCS) +
                    __lc_slen(loc->loc_MonPositiveSign) + __lc_slen(loc->loc_MonNegativeSign);

            n = AllocVec(sizeof(struct __lc_named) + sizeof(struct __lc_numeric) +
                         sizeof(struct __lc_time) + wlen * sizeof(wchar_t) + slen,
                         MEMF_PUBLIC | MEMF_CLEAR);
            if(n) {
                struct __lc_numeric *num = (struct __lc_numeric *)(n + 1);
                struct __lc_time *tm = (struct __lc_time *)(num + 1);
                wchar_t *wpool = (wchar_t *)(tm + 1);
                char *spool = (char *)(wpool + wlen);

                k = 0;
                for(i = 0; i < 7; i++)
                    tm->abday[i] = __lc_native_wstr(enc, names[k++], &wpool);
                for(i = 0; i < 7; i++)
                    tm->day[i] = __lc_native_wstr(enc, names[k++], &wpool);
                for(i = 0; i < 12; i++)
                    tm->abmon[i] = __lc_native_wstr(enc, names[k++], &wpool);
                for(i = 0; i < 12; i++)
                    tm->mon[i] = __lc_native_wstr(enc, names[k++], &wpool);
                tm->am_pm[0] = __lc_native_wstr(enc, names[k++], &wpool);
                tm->am_pm[1] = __lc_native_wstr(enc, names[k++], &wpool);

                n->name = __lc_native_str((CONST_STRPTR)name, &spool);
                num->decimal_point = __lc_native_str(loc->loc_DecimalPoint, &spool);
                num->thousands_sep = __lc_native_str(loc->loc_GroupSeparator, &spool);
                num->grouping = __lc_native_str((CONST_STRPTR)loc->loc_Grouping, &spool);
                num->mon_decimal_point = __lc_native_str(loc->loc_MonDecimalPoint, &spool);
                num->mon_thousands_sep = __lc_native_str(loc->loc_MonGroupSeparator, &spool);
                num->mon_grouping = __lc_native_str((CONST_STRPTR)loc->loc_MonGrouping, &spool);
                num->currency_symbol = __lc_native_str(loc->loc_MonCS, &spool);
                num->int_curr_symbol = __lc_native_str(loc->loc_MonIntCS, &spool);
                num->positive_sign = __lc_native_str(loc->loc_MonPositiveSign, &spool);
                num->negative_sign = __lc_native_str(loc->loc_MonNegativeSign, &spool);
                num->frac_digits = loc->loc_MonFracDigits;
                num->int_frac_digits = loc->loc_MonIntFracDigits;
                num->p_cs_precedes = loc->loc_MonPositiveCSPos == CSP_PRECEDES;
                num->n_cs_precedes = loc->loc_MonNegativeCSPos == CSP_PRECEDES;
                num->p_sep_by_space = loc->loc_MonPositiveSpaceSep == SS_SPACE;
                num->n_sep_by_space = loc->loc_MonNegativeSpaceSep == SS_SPACE;
                num->p_sign_posn = loc->loc_MonPositiveSignPos;
                num->n_sign_posn = loc->loc_MonNegativeSignPos;

                n->flags = __LCF_NATIVE | (enc ? 0 : __LCF_NOCODEC);
                n->enc = enc ? enc : &__enc_latin1;
                n->bytes = enc ? __lc_bytes_for(enc) : __lc_named_C.bytes;
                n->numeric = num;
                n->time = tm;
                if(n->bytes) {
                    AddTail((struct List *)&__lc_named_list, (struct Node *)n);
                    result = n;
                } else
                    FreeVec(n);
            }
        }
        ReleaseSemaphore(&__lc_sem);
    }

    CloseLocale(loc);
    CloseLibrary((struct Library *)LocaleBase);
    return result;
}

/* The native locale's data in another codeset ("pl_PL.UTF-8"). Called with
   __lc_sem held. */
const struct __lc_named *__lc_native_variant(const struct __lc_named *native,
        const struct __encoding *enc)
{
    const char *dot = strchr(native->name, '.');
    size_t base = dot ? (size_t)(dot - native->name) : strlen(native->name);
    size_t len = base + 1 + strlen(enc->name) + 1;
    struct __lc_named *n;
    char name[48];

    if(enc == native->enc && !(native->flags & __LCF_NOCODEC))
        return native;
    if(len > sizeof(name))
        return NULL;
    memcpy(name, native->name, base);
    name[base] = '.';
    strcpy(name + base + 1, enc->name);

    ForeachNode(&__lc_named_list, n) {
        if(strcmp(n->name, name) == 0)
            return n;
    }

    n = AllocVec(sizeof(*n) + len, MEMF_PUBLIC | MEMF_CLEAR);
    if(!n)
        return NULL;
    n->name = (char *)(n + 1);
    strcpy((char *)n->name, name);
    n->flags = __LCF_NATIVE;
    n->enc = enc;
    n->bytes = __lc_bytes_for(enc);
    n->numeric = native->numeric;
    n->time = native->time;
    if(!n->bytes) {
        FreeVec(n);
        return NULL;
    }
    AddTail((struct List *)&__lc_named_list, (struct Node *)n);
    return n;
}
