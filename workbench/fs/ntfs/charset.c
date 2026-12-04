#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "ntfs_fs.h"
#include "charset.h"
#include "ntfs_record.h"

static ULONG readLine(BPTR fh, char *buf, ULONG size)
{
    char *c;

    if((c = FGets(fh, buf, size)) == NULL)
        return FALSE;

    for(; *c; c++) {
        if(*c == '\n' || *c == '\r') {
            *c = '\0';
            break;
        }
    }

    return TRUE;
}

void InitCharsetTables(void)
{
    int i;

    for (i = 0; i < 65536; i++)
        if (i < 256) {
            glob->from_unicode[i] = i;
            glob->to_unicode[i] = i;
        } else
            glob->from_unicode[i] = '_';
}

// Reads a coding table
BOOL ReadUnicodeTable(STRPTR name)
{
    BPTR fh;

    fh = Open(name, MODE_OLDFILE);
    if (fh) {
        int i, n;
        char buf[512];

        while(readLine(fh, buf, 512*sizeof(char))) {
            if(!isdigit(*buf))
                continue;
            else {
                char *p = buf;
                int fmt2 = 0;

                if((*p=='=') || (fmt2 = ((*p=='0') || (*(p+1)=='x')))) {
                    p++;
                    p += fmt2;

                    i = strtol((const char *)p,(char **)&p,16);
                    if(i>=0 && i<256) {
                        while(isspace(*p)) p++;

                        if(!strnicmp(p, "U+", 2)) {
                            p += 2;
                            n = strtol((const char *)p,(char **)&p,16);
                        } else {
                            if(*p!='#')
                                n = strtol((const char *)p,(char **)&p,0);
                            else
                                n = -1;
                        }
                        if (n >= 0 && n < 65536) {
                            glob->from_unicode[n] = i;
                            glob->to_unicode[i] = n;
                        }
                    }
                }
            }
        }
        Close(fh);
    }
    return fh ? TRUE : FALSE;
}


/* One well-formed Unicode scalar value from a UTF-8 path component. */
static BOOL ReadUTF8(const UBYTE **input, const UBYTE *end, ULONG *code)
{
    const UBYTE *p = *input;
    ULONG lead = *p++, value, minimum, trail;

    if (lead < 0x80) {
        *code = lead;
        *input = p;
        return TRUE;
    }
    if (lead >= 0xc2 && lead <= 0xdf) {
        trail = 1;
        minimum = 0x80;
        value = lead & 0x1f;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        trail = 2;
        minimum = 0x800;
        value = lead & 0x0f;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        trail = 3;
        minimum = 0x10000;
        value = lead & 7;
    } else {
        return FALSE;
    }
    if ((ULONG)(end - p) < trail)
        return FALSE;
    while (trail--) {
        if ((*p & 0xc0) != 0x80)
            return FALSE;
        value = value << 6 | (*p++ & 0x3f);
    }
    if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff))
        return FALSE;
    *code = value;
    *input = p;
    return TRUE;
}

/* Output is the exact UTF-16LE spelling used in the file and index keys. */
ULONG NTFSNameToDisk(const struct FSData *volume, const UBYTE *name, ULONG length,
                     UBYTE *out, BOOL creating)
{
    const UBYTE *end = name + length;
    ULONG count = 0, code = 0;

    while (name < end) {
        if (volume->utf8_names) {
            if (!ReadUTF8(&name, end, &code))
                return 0;
        } else {
            UBYTE byte = *name++;

            code = glob->to_unicode[byte];
            if (creating && glob->from_unicode[code] != byte)
                return 0;
        }
        if (!code || (creating && (code < 32 || code == 127 ||
            (code < 128 && strchr("<>:\"/\\|?*", code)) || (code >= 0xd800 && code <= 0xdfff) || code == 0xfffe || code == 0xffff)))
            return 0;
        if (count == NTFS_MAX_NAME_UNITS || (code > 0xffff && count == NTFS_MAX_NAME_UNITS - 1))
            return 0;
        if (code > 0xffff) {
            ULONG tail = code - 0x10000;

            NTFSPut16(out + 2 * count++, 0xd800 + (tail >> 10));
            NTFSPut16(out + 2 * count++, 0xdc00 + (tail & 0x3ff));
        } else {
            NTFSPut16(out + 2 * count++, code);
        }
    }
    if (creating && (code == ' ' || code == '.'))
        return 0;
    return count;
}

static char *WriteUTF8(char *out, ULONG code)
{
    if (code >= 0x10000) {
        *out++ = 0xf0 | (code >> 18);
        *out++ = 0x80 | ((code >> 12) & 0x3f);
    } else if (code >= 0x800) {
        *out++ = 0xe0 | (code >> 12);
    }
    if (code >= 0x800)
        *out++ = 0x80 | ((code >> 6) & 0x3f);
    else if (code >= 0x80)
        *out++ = 0xc0 | (code >> 6);
    *out++ = code < 0x80 ? code : 0x80 | (code & 0x3f);
    return out;
}

char *NTFSNameFromDisk(const struct FSData *volume, const UBYTE *name, ULONG units)
{
    char *result = AllocVec((volume->utf8_names ? 3 : 1) * units + 1, MEMF_ANY);
    char *out = result;
    ULONG i;

    if (!result)
        return NULL;
    for (i = 0; i < units; ++i) {
        ULONG code = NTFSGet16(name + 2 * i);

        if (volume->utf8_names) {
            if (code >= 0xd800 && code <= 0xdbff && i + 1 < units) {
                UWORD low = NTFSGet16(name + 2 * (i + 1));

                if (low >= 0xdc00 && low <= 0xdfff) {
                    code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
                    ++i;
                }
            }
            if (!code || (code >= 0xd800 && code <= 0xdfff))
                code = 0xfffd;
            out = WriteUTF8(out, code);
        } else {
            *out++ = glob->from_unicode[code];
        }
    }
    *out = '\0';
    return result;
}

ULONG NTFSNamePrefix(const struct FSData *volume, const char *name, ULONG length, ULONG limit)
{
    if (length <= limit)
        return length;
    if (volume->utf8_names)
        while (limit && (((UBYTE)name[limit] & 0xc0) == 0x80))
            --limit;
    return limit;
}
