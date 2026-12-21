/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: Generates the C runtime's character data files from the Unicode
          character database:

    genctbl --emit-unicode <ucd-dir> <out.uctbl>
        Wide character classes and case mappings for all of Unicode.

    genctbl --emit-charset <ucd-dir> <mapping.txt> <out.ctbl>
        One 8-bit encoding: its byte <-> Unicode mapping, and the classes
        and case mappings of its 256 bytes.

    genctbl --emit-prefs <charsets.txt> <out.prefs>
        The default charsets.prefs (language -> codeset) from a text list.

    The formats are described in workbench/libs/charset/charset_files.h and
    compiler/include/prefs/charsets.h.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <stdarg.h>

/* These MUST match the _WCTYPE_* flags in compiler/crt/stdc/include/aros/stdc/wctype.h
   (and the narrow _ctype_* flags they mirror). */
#define FLAG_UPPER   0x0001
#define FLAG_LOWER   0x0002
#define FLAG_ALPHA   0x0004
#define FLAG_DIGIT   0x0008
#define FLAG_XDIGIT  0x0010
#define FLAG_SPACE   0x0020
#define FLAG_PRINT   0x0040
#define FLAG_GRAPH   0x0080
#define FLAG_BLANK   0x0100
#define FLAG_CNTRL   0x0200
#define FLAG_PUNCT   0x0400

/* These MUST match workbench/libs/charset/charset_files.h */
#define CTBL_VERSION        2
#define CTBL_KIND_8BIT      0
#define CTBL_NAMES_MAX      256
#define UCTB_VERSION        1

/* These MUST match compiler/include/prefs/charsets.h */
#define CHARSETPREFS_VERSION    1
#define CHARSETPREFS_NAMELEN    32

static char *make_path(const char *format, ...)
{
    va_list args;
    char *path;
    int length;
    size_t size;

    va_start(args, format);
    length = vsnprintf(NULL, 0, format, args);
    va_end(args);
    if(length < 0)
        return NULL;
    size = (size_t)length + 1;
    if(!(path = malloc(size)))
        return NULL;
    va_start(args, format);
    vsnprintf(path, size, format, args);
    va_end(args);
    return path;
}

/* Big-endian output */
static void put16(FILE *o, unsigned int v)
{
    fputc((v >> 8) & 0xFF, o);
    fputc(v & 0xFF, o);
}

static void put32(FILE *o, uint32_t v)
{
    put16(o, (v >> 16) & 0xFFFF);
    put16(o, v & 0xFFFF);
}

/*
 * The classes follow ISO C and POSIX rather than raw Unicode categories:
 *  - digit and xdigit are ASCII only (C11 7.4.1.5, 7.30.2.1.5); other decimal
 *    digits (Nd) are alpha, so they stay alnum;
 *  - punct is every graph character that is not alnum (C11 7.30.2.1.9), so
 *    symbols (S*) are punct as well as P*;
 *  - space is the Unicode separators except the no-break spaces, plus
 *    \t \n \v \f \r; blank is space minus the line/paragraph separators and
 *    \n \v \f \r;
 *  - cntrl is Cc plus the line and paragraph separators;
 *  - print is every assigned character except Cc, Cs, Zl and Zp; graph is
 *    print minus the space separators.
 */
#define UNI_MAX 0x110000

static int uni_nobreak(unsigned int cp)
{
    return cp == 0x00A0 || cp == 0x2007 || cp == 0x202F;
}

static uint16_t uni_flags(unsigned int cp, const char *cat)
{
    uint16_t flags = 0;
    int zs = (strcmp(cat, "Zs") == 0);
    int zlp = (strcmp(cat, "Zl") == 0 || strcmp(cat, "Zp") == 0);

    if(strcmp(cat, "Lu") == 0)
        flags |= FLAG_UPPER | FLAG_ALPHA;
    else if(strcmp(cat, "Ll") == 0)
        flags |= FLAG_LOWER | FLAG_ALPHA;
    else if(cat[0] == 'L')
        flags |= FLAG_ALPHA;

    if(cp >= '0' && cp <= '9')
        flags |= FLAG_DIGIT;
    else if(strcmp(cat, "Nd") == 0)
        flags |= FLAG_ALPHA;

    if((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'F') || (cp >= 'a' && cp <= 'f'))
        flags |= FLAG_XDIGIT;

    if(((zs || zlp) && !uni_nobreak(cp)) || (cp >= '\t' && cp <= '\r'))
        flags |= FLAG_SPACE;
    if((zs && !uni_nobreak(cp)) || cp == '\t')
        flags |= FLAG_BLANK;

    if(strcmp(cat, "Cc") == 0 || zlp)
        flags |= FLAG_CNTRL;

    if(strcmp(cat, "Cc") != 0 && strcmp(cat, "Cs") != 0 && !zlp) {
        flags |= FLAG_PRINT;
        if(!zs)
            flags |= FLAG_GRAPH;
    }

    if((flags & FLAG_GRAPH) && !(flags & (FLAG_ALPHA | FLAG_DIGIT)))
        flags |= FLAG_PUNCT;

    return flags;
}

/* The classes and simple case mappings of every code point */
static uint16_t *uni_cls;
static uint32_t *uni_up;
static uint32_t *uni_lo;

static int load_unicode(const char *unicode_dir)
{
    char *path = make_path("%s/UnicodeData.txt", unicode_dir);
    char line[512];
    unsigned int range_first = 0;
    int in_range = 0;
    FILE *f;

    uni_cls = calloc(UNI_MAX, sizeof(uint16_t));
    uni_up = calloc(UNI_MAX, sizeof(uint32_t));
    uni_lo = calloc(UNI_MAX, sizeof(uint32_t));
    if(!uni_cls || !uni_up || !uni_lo || !path)
        return 1;
    if(!(f = fopen(path, "r"))) {
        perror(path);
        return 1;
    }

    while(fgets(line, sizeof(line), f)) {
        char *fields[15] = {0};
        int n = 0;
        char *p = line;
        unsigned int cp, v;

        line[strcspn(line, "\r\n")] = '\0';
        while(n < 15 && p) {
            char *semi = strchr(p, ';');
            fields[n++] = p;
            if(!semi)
                break;
            *semi = '\0';
            p = semi + 1;
        }
        if(n < 3 || sscanf(fields[0], "%x", &cp) != 1 || cp >= UNI_MAX)
            continue;

        /* "<Name, First>" ... "<Name, Last>" cover a whole block */
        if(strstr(fields[1], ", First>")) {
            range_first = cp;
            in_range = 1;
            continue;
        }
        if(in_range && strstr(fields[1], ", Last>")) {
            for(unsigned int c = range_first; c <= cp; c++)
                uni_cls[c] = uni_flags(c, fields[2]);
            in_range = 0;
            continue;
        }

        uni_cls[cp] = uni_flags(cp, fields[2]);
        if(n > 12 && fields[12][0] && sscanf(fields[12], "%x", &v) == 1)
            uni_up[cp] = v;
        if(n > 13 && fields[13][0] && sscanf(fields[13], "%x", &v) == 1)
            uni_lo[cp] = v;
    }
    fclose(f);
    free(path);
    return 0;
}

/* Case mappings as runs where from and to advance together by the same
   delta, with a stride of 1 or 2 (Latin Extended alternates upper and
   lower case). Writes the runs if o is not NULL; returns their number. */
static unsigned int casemap_runs(const uint32_t *map, FILE *o)
{
    unsigned int count = 0;

    for(unsigned int c = 0; c < UNI_MAX;) {
        if(!map[c] || map[c] == c) {
            c++;
            continue;
        }

        int32_t delta = (int32_t)map[c] - (int32_t)c;
        unsigned int stride = 1, s = c, len = 1;

        if(c + 2 < UNI_MAX && map[c + 1] == 0 && map[c + 2] &&
                (int32_t)map[c + 2] - (int32_t)(c + 2) == delta)
            stride = 2;
        while(s + len * stride < UNI_MAX && len < 0xFFFF) {
            unsigned int n = s + len * stride;

            if(!map[n] || (int32_t)map[n] - (int32_t)n != delta)
                break;
            if(stride == 2 && map[n - 1] && map[n - 1] != n - 1)
                break;
            len++;
        }
        if(o) {
            put32(o, s);
            put32(o, (uint32_t)delta);
            put16(o, len);
            fputc(stride, o);
            fputc(0, o);
        }
        count++;
        c = s + (len - 1) * stride + 1;
    }
    return count;
}

/* Class ranges: runs of consecutive code points with identical flags.
   Unassigned code points (flags 0) are left out. */
static unsigned int class_ranges(FILE *o)
{
    unsigned int count = 0;

    for(unsigned int c = 0; c < UNI_MAX;) {
        unsigned int s = c;
        uint16_t fl = uni_cls[c];

        while(c < UNI_MAX && uni_cls[c] == fl)
            c++;
        if(fl) {
            if(o) {
                put32(o, s);
                put32(o, c - 1);
                put16(o, fl);
                put16(o, 0);
            }
            count++;
        }
    }
    return count;
}

static int emit_unicode(const char *unicode_dir, const char *out_path)
{
    FILE *o;

    if(load_unicode(unicode_dir))
        return 1;
    if(!(o = fopen(out_path, "wb"))) {
        perror(out_path);
        return 1;
    }

    fwrite("UCTB", 1, 4, o);
    put16(o, UCTB_VERSION);
    put16(o, 0);
    put32(o, class_ranges(NULL));
    put32(o, casemap_runs(uni_up, NULL));
    put32(o, casemap_runs(uni_lo, NULL));
    put32(o, 0);
    class_ranges(o);
    casemap_runs(uni_up, o);
    casemap_runs(uni_lo, o);

    if(fclose(o) != 0) {
        perror(out_path);
        return 1;
    }
    return 0;
}

/* Split a line into whitespace separated words, in place */
static int split_words(char *line, char **words, int max)
{
    int n = 0;
    char *p = line;

    while(n < max) {
        while(*p && isspace((unsigned char)*p))
            p++;
        if(!*p || *p == '#')
            break;
        words[n++] = p;
        while(*p && !isspace((unsigned char)*p))
            p++;
        if(*p)
            *p++ = '\0';
    }
    return n;
}

/*
 * A mapping file: "Name:", "Aliases:" and "MIBenum:" lines, then one
 * "0xBB 0xUUUU" line per mapped byte 0x80-0xFF ("#" starts a comment).
 * Bytes 0x00-0x7F are always ASCII.
 */
static int emit_charset(const char *unicode_dir, const char *map_path, const char *out_path)
{
    char line[512], names[CTBL_NAMES_MAX];
    size_t names_len = 0;
    unsigned long mibenum = 0;
    uint32_t to_ucs[256];
    unsigned int cls[256], up[256], lo[256];
    int have_name = 0, lineno = 0;
    FILE *f, *o;

    if(load_unicode(unicode_dir))
        return 1;

    for(int b = 0; b < 256; b++)
        to_ucs[b] = b < 0x80 ? (uint32_t)b : 0xFFFF;

    if(!(f = fopen(map_path, "r"))) {
        perror(map_path);
        return 1;
    }
    while(fgets(line, sizeof(line), f)) {
        char *w[16];
        int n;

        lineno++;
        line[strcspn(line, "\r\n")] = '\0';
        n = split_words(line, w, 16);
        if(!n)
            continue;

        if(strcmp(w[0], "Name:") == 0 || strcmp(w[0], "Aliases:") == 0) {
            int is_name = (w[0][0] == 'N');

            if(is_name ? (n != 2 || have_name) : !have_name) {
                fprintf(stderr, "%s:%d: Name: must come first, once, with one name\n", map_path, lineno);
                fclose(f);
                return 1;
            }
            for(int i = 1; i < n; i++) {
                size_t l = strlen(w[i]) + 1;

                if(names_len + l + 2 > sizeof(names)) {
                    fprintf(stderr, "%s:%d: too many names\n", map_path, lineno);
                    fclose(f);
                    return 1;
                }
                memcpy(names + names_len, w[i], l);
                names_len += l;
            }
            have_name = 1;
        } else if(strcmp(w[0], "MIBenum:") == 0 && n == 2)
            mibenum = strtoul(w[1], NULL, 0);
        else if(n == 2 && strncmp(w[0], "0x", 2) == 0) {
            unsigned long b = strtoul(w[0], NULL, 16), u = strtoul(w[1], NULL, 16);

            if(b > 0xFF || u >= 0xFFFF || (b < 0x80 && u != b)) {
                fprintf(stderr, "%s:%d: bad mapping (bytes 0x00-0x7F must be ASCII)\n", map_path, lineno);
                fclose(f);
                return 1;
            }
            to_ucs[b] = (uint32_t)u;
        } else {
            fprintf(stderr, "%s:%d: syntax error\n", map_path, lineno);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    if(!have_name) {
        fprintf(stderr, "%s: no Name:\n", map_path);
        return 1;
    }
    names[names_len++] = '\0';
    if(names_len & 1)
        names[names_len++] = '\0';

    /* No two bytes may stand for the same character */
    for(int a = 0x80; a < 256; a++)
        for(int b = 0; b < a; b++)
            if(to_ucs[a] != 0xFFFF && to_ucs[a] == to_ucs[b]) {
                fprintf(stderr, "%s: bytes 0x%02X and 0x%02X both map to U+%04X\n",
                        map_path, b, a, (unsigned int)to_ucs[a]);
                return 1;
            }

    for(int b = 0; b < 256; b++) {
        uint32_t u = to_ucs[b];

        cls[b] = 0;
        up[b] = lo[b] = b;
        if(u == 0xFFFF)
            continue;
        cls[b] = uni_cls[u];
        for(int c = 0; c < 256; c++) {
            if(uni_up[u] && uni_up[u] != u && to_ucs[c] == uni_up[u])
                up[b] = c;
            if(uni_lo[u] && uni_lo[u] != u && to_ucs[c] == uni_lo[u])
                lo[b] = c;
        }
    }

    if(!(o = fopen(out_path, "wb"))) {
        perror(out_path);
        return 1;
    }
    fwrite("CTBL", 1, 4, o);
    put16(o, CTBL_VERSION);
    put16(o, CTBL_KIND_8BIT);
    put32(o, (uint32_t)mibenum);
    put16(o, (unsigned int)names_len);
    put16(o, 0);
    fwrite(names, 1, names_len, o);
    for(int b = 0x80; b < 256; b++)
        put16(o, to_ucs[b]);
    for(int b = 0; b < 256; b++)
        put16(o, cls[b]);
    for(int b = 0; b < 256; b++)
        fputc(up[b], o);
    for(int b = 0; b < 256; b++)
        fputc(lo[b], o);
    if(fclose(o) != 0) {
        perror(out_path);
        return 1;
    }
    return 0;
}

/*
 * The default charsets.prefs: an IFF FORM PREF with a PRHD chunk and one
 * CHRS chunk (struct CharsetPrefs) per "language codeset mibenum" line of
 * the source; language "*" is the default.
 */
static void put_name(FILE *o, const char *s)
{
    char buf[CHARSETPREFS_NAMELEN] = {0};

    strncpy(buf, s, sizeof(buf) - 1);
    fwrite(buf, 1, sizeof(buf), o);
}

static int emit_prefs(const char *src_path, const char *out_path)
{
    const unsigned int chrs_size = 4 * 4 + 4 + 2 * CHARSETPREFS_NAMELEN;
    char line[256];
    char *words[3];
    unsigned int count = 0;
    int lineno = 0;
    FILE *f, *o;

    if(!(f = fopen(src_path, "r"))) {
        perror(src_path);
        return 1;
    }
    while(fgets(line, sizeof(line), f)) {
        int n = split_words(line, words, 3);

        lineno++;
        if(!n)
            continue;
        if(n != 3 || strlen(words[0]) >= CHARSETPREFS_NAMELEN ||
                strlen(words[1]) >= CHARSETPREFS_NAMELEN) {
            fprintf(stderr, "%s:%d: expected \"language codeset mibenum\"\n", src_path, lineno);
            fclose(f);
            return 1;
        }
        count++;
    }

    if(!(o = fopen(out_path, "wb"))) {
        perror(out_path);
        fclose(f);
        return 1;
    }
    fwrite("FORM", 1, 4, o);
    put32(o, 4 + (8 + 6) + count * (8 + chrs_size));
    fwrite("PREF", 1, 4, o);
    fwrite("PRHD", 1, 4, o);
    put32(o, 6);
    fputc(CHARSETPREFS_VERSION, o);     /* ph_Version */
    fputc(0, o);                        /* ph_Type */
    put32(o, 0);                        /* ph_Flags */

    rewind(f);
    while(fgets(line, sizeof(line), f)) {
        if(split_words(line, words, 3) != 3)
            continue;
        fwrite("CHRS", 1, 4, o);
        put32(o, chrs_size);
        for(int i = 0; i < 4; i++)
            put32(o, 0);                /* cp_Reserved */
        put32(o, (uint32_t)strtoul(words[2], NULL, 0));
        put_name(o, strcmp(words[0], "*") == 0 ? "" : words[0]);
        put_name(o, words[1]);
    }
    fclose(f);
    if(fclose(o) != 0) {
        perror(out_path);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if(argc == 4 && strcmp(argv[1], "--emit-unicode") == 0)
        return emit_unicode(argv[2], argv[3]);
    if(argc == 5 && strcmp(argv[1], "--emit-charset") == 0)
        return emit_charset(argv[2], argv[3], argv[4]);
    if(argc == 4 && strcmp(argv[1], "--emit-prefs") == 0)
        return emit_prefs(argv[2], argv[3]);

    fprintf(stderr,
            "Usage: %s --emit-unicode <ucd-dir> <out.uctbl>\n"
            "       %s --emit-charset <ucd-dir> <mapping.txt> <out.ctbl>\n"
            "       %s --emit-prefs <charsets.txt> <out.prefs>\n",
            argv[0], argv[0], argv[0]);
    return 1;
}
