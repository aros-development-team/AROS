/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 amigazen project
 * Copyright 2026 Jaime Dias
 *
 * sd_common.c - opening dnssd.library, native output and string helpers,
 * a session and the wait for its events, and a browse that resolves what
 * it finds, for the mDNS tools. Output is streamed from exec.library's
 * VNewRawDoFmt() to dos.library; no C library I/O or string functions are
 * used.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/rawfmt.h>
#include <dos/dos.h>
#include <libraries/locale.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/locale.h>
#include <proto/dnssd.h>
#include <stdarg.h>

#include "sd_common.h"

#define CATCOMP_NUMBERS
#define CATCOMP_STRINGS
#include "../strings.h"
#include "../catalogs/catalog_version.h"

struct Library *DNSSDBase = NULL;
static struct Catalog *SDCatalog;

/*------------------------------------------------------------------------*/
/* The catalog */

void
SDLocaleOpen(void)
{
    /* without locale.library or the catalog, the built-in English */
    if (LocaleBase != NULL) {
        SDCatalog = OpenCatalog(NULL, (CONST_STRPTR)SD_CATALOG_NAME,
            OC_Version, CATALOG_VERSION, TAG_DONE);
    }
}

void
SDLocaleClose(void)
{
    if (SDCatalog != NULL) {
        CloseCatalog(SDCatalog);
        SDCatalog = NULL;
    }
}

CONST_STRPTR
SDMsgText(LONG id, CONST_STRPTR english)
{
    return SDCatalog != NULL ? GetCatalogStr(SDCatalog, id, english) : english;
}

/*------------------------------------------------------------------------*/
/* The library */

int
SDAppOpen(void)
{
    DNSSDBase = OpenLibrary((CONST_STRPTR)DNSSDNAME, DNSSD_VERSION);
    return DNSSDBase != NULL;
}

void
SDAppClose(void)
{
    if (DNSSDBase != NULL) {
        CloseLibrary(DNSSDBase);
        DNSSDBase = NULL;
    }
}

CONST_STRPTR
SDErrorText(LONG code)
{
    switch (code) {
    case DNSSD_ERR_NOENGINE:  return SDMsg(MSG_ERR_NOENGINE);
    case DNSSD_ERR_BADPARAM:  return SDMsg(MSG_ERR_BADPARAM);
    case DNSSD_ERR_NOMEM:     return SDMsg(MSG_ERR_NOMEM);
    case DNSSD_ERR_BUSY:      return SDMsg(MSG_ERR_BUSY);
    case DNSSD_ERR_STALE:     return SDMsg(MSG_ERR_STALE);
    case DNSSD_ERR_TIMEOUT:   return SDMsg(MSG_ERR_TIMEOUT);
    case DNSSD_ERR_NOTFOUND:  return SDMsg(MSG_ERR_NOTFOUND);
    case DNSSD_ERR_CANCELLED: return SDMsg(MSG_ERR_CANCELLED);
    case DNSSD_ERR_BADNAME:   return SDMsg(MSG_ERR_BADNAME);
    case DNSSD_ERR_EXISTS:    return SDMsg(MSG_ERR_EXISTS);
    case DNSSD_ERR_CONFLICT:  return SDMsg(MSG_ERR_CONFLICT);
    default:                  return SDMsg(MSG_ERR_OTHER);
    }
}

void
SDAppPrintError(CONST_STRPTR where, LONG code)
{
    SDPrintf("%s: %s (%ld)\n", where, SDErrorText(code), code);
}

void
SDAppPrintNoLibrary(void)
{
    SDPrintf(SDMsg(MSG_CANT_OPEN_LIBRARY), (CONST_STRPTR)DNSSDNAME, (LONG)DNSSD_VERSION);
}

/*------------------------------------------------------------------------*/
/* Native formatted output, streamed to dos.library. */

/* Into a file, through a small buffer; or, with bo_Text, into that text,
 * cut at bo_Max - 1 bytes and always ended. */
struct SDOutput
{
    BPTR  bo_File;
    char *bo_Text;
    LONG  bo_Max;
    UBYTE bo_Buffer[128];
    LONG  bo_Length;
};

static APTR
SDPutChar(APTR data, UBYTE c)
{
    struct SDOutput *out = (struct SDOutput *)data;

    if (out->bo_Text != NULL) {
        if (c == '\0' || out->bo_Length < out->bo_Max - 1) {
            out->bo_Text[out->bo_Length] = (char)c;
        } else {
            out->bo_Text[out->bo_Length] = '\0';
            return data;
        }
        if (c != '\0') {
            out->bo_Length++;
        }
        return data;
    }
    if (c != '\0') {
        out->bo_Buffer[out->bo_Length++] = c;
    }
    if (c == '\0' || out->bo_Length == (LONG)sizeof(out->bo_Buffer)) {
        if (out->bo_Length != 0) {
            Write(out->bo_File, out->bo_Buffer, out->bo_Length);
            out->bo_Length = 0;
        }
    }
    return data;
}

/*
 * RawDoFmt format codes: %ld/%lu/%lx take a LONG (32 bits on every AROS
 * architecture) and %s a pointer; VNewRawDoFmt() reads them from the C
 * argument list, whatever the machine's calling convention.
 */
void
SDPrintf(CONST_STRPTR fmt, ...)
{
    struct SDOutput out;
    va_list args;

    out.bo_File = Output();
    out.bo_Text = NULL;
    out.bo_Length = 0;
    va_start(args, fmt);
    VNewRawDoFmt(fmt, (VOID_FUNC)SDPutChar, &out, args);
    va_end(args);
}

void
SDFormat(char *text, LONG max, CONST_STRPTR fmt, ...)
{
    struct SDOutput out;
    va_list args;

    if (max <= 0) {
        return;
    }
    out.bo_File = BNULL;
    out.bo_Text = text;
    out.bo_Max = max;
    out.bo_Length = 0;
    va_start(args, fmt);
    VNewRawDoFmt(fmt, (VOID_FUNC)SDPutChar, &out, args);
    va_end(args);
}

/* each string escaped straight into the output, no copy of it */
static void
SDPutTXT(struct SDOutput *out, const UBYTE *txt, LONG length)
{
    static const char hex[] = "0123456789abcdef";
    LONG pos = 0;

    while (pos < length) {
        LONG n = txt[pos++];
        LONG i;

        if (n > length - pos) {
            break;                  /* a string longer than the record */
        }
        if (pos > 1) {
            SDPutChar(out, ' ');
        }
        for (i = 0; i < n; i++) {
            UBYTE c = txt[pos + i];

            if (c == ' ' || c == '\\') {
                SDPutChar(out, '\\');
                SDPutChar(out, c);
            } else if (c > 0x20 && c < 0x7f) {
                SDPutChar(out, c);
            } else {
                SDPutChar(out, '\\');
                SDPutChar(out, 'x');
                SDPutChar(out, hex[c >> 4]);
                SDPutChar(out, hex[c & 15]);
            }
        }
        pos += n;
    }
    SDPutChar(out, '\0');           /* writes, or ends, what is there */
}

void
SDPrintTXT(const UBYTE *txt, LONG length)
{
    struct SDOutput out;

    out.bo_File = Output();
    out.bo_Text = NULL;
    out.bo_Length = 0;
    SDPutTXT(&out, txt, length);
}

void
SDTXTText(const UBYTE *txt, LONG length, char *text, LONG max)
{
    struct SDOutput out;

    if (max <= 0) {
        return;
    }
    out.bo_File = BNULL;
    out.bo_Text = text;
    out.bo_Max = max;
    out.bo_Length = 0;
    SDPutTXT(&out, txt, length);
}

static LONG
hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/*------------------------------------------------------------------------*/
/* Native string helpers (no string.h) */

LONG
SDStrLen(const char *s)
{
    LONG n = 0;

    if (s != NULL) {
        while (s[n] != '\0') {
            n++;
        }
    }
    return n;
}

void
SDStrCopy(char *d, const char *s, LONG max)
{
    LONG i = 0;

    if (d == NULL || max <= 0) {
        return;
    }
    if (s != NULL) {
        while (i < max - 1 && s[i] != '\0') {
            d[i] = s[i];
            i++;
        }
    }
    d[i] = '\0';
}

void
SDStrAppend(char *d, const char *s, LONG max)
{
    LONG len = SDStrLen(d);

    if (len < max) {
        SDStrCopy(d + len, s, max - len);
    }
}

BOOL
SDStrEqual(const char *a, const char *b)
{
    LONG i = 0;

    if (a == NULL || b == NULL) {
        return FALSE;
    }
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return FALSE;
        }
        i++;
    }
    return (BOOL)(a[i] == b[i]);
}

BOOL
SDParseNum(const char *s, LONG *value)
{
    ULONG v = 0;
    LONG i;

    if (s == NULL || value == NULL || s[0] == '\0') {
        return FALSE;
    }
    for (i = 0; s[i] != '\0'; i++) {
        ULONG digit;

        if (s[i] < '0' || s[i] > '9') {
            return FALSE;
        }
        digit = (ULONG)(s[i] - '0');
        if (v > (0x7fffffffUL - digit) / 10) {
            return FALSE;
        }
        v = v * 10 + digit;
    }
    *value = (LONG)v;
    return TRUE;
}

LONG
SDTXTFromItems(UBYTE *txt, LONG max, char **items)
{
    ULONG length = 0;
    LONG i;

    for (i = 0; items != NULL && items[i] != NULL; i++) {
        /* the item, its escapes undone: a key, then "=" and its value */
        UBYTE item[256];
        const char *c = items[i];
        LONG n = 0, equals = -1;

        while (*c != '\0') {
            UBYTE b = (UBYTE)*c++;

            if (b == '\\') {
                if (*c == '\\' || *c == ' ') {
                    b = (UBYTE)*c++;
                } else if (*c == 'x' && hex_value(c[1]) >= 0 &&
                           hex_value(c[2]) >= 0) {
                    b = (UBYTE)(hex_value(c[1]) * 16 + hex_value(c[2]));
                    c += 3;
                } else {
                    return -1;
                }
            } else if (b == '=' && equals < 0) {
                equals = n;
            }
            if (n == 255) {
                return -1;
            }
            item[n++] = b;
        }
        if (equals >= 0) {
            item[equals] = '\0';
        } else {
            item[n] = '\0';
        }
        if (DNSSD_TXTAddItem(txt, &length, (ULONG)max, (CONST_STRPTR)item,
                equals >= 0 ? item + equals + 1 : NULL,
                equals >= 0 ? (ULONG)(n - equals - 1) : 0) != DNSSD_OK) {
            return -1;
        }
    }
    return (LONG)length;
}

void
SDItemsText(char *out, LONG max, char **items)
{
    LONG i;

    SDStrCopy(out, "", max);
    for (i = 0; items != NULL && items[i] != NULL; i++) {
        if (i != 0) {
            SDStrAppend(out, " ", max);
        }
        SDStrAppend(out, items[i], max);
    }
}

/*------------------------------------------------------------------------*/
/* A session and its events */

LONG
SDSessionOpen(struct SDSession *s, LONG seconds)
{
    LONG rc;

    s->bs_Session = NULL;
    s->bs_TimerPort = NULL;
    s->bs_Timer = NULL;
    s->bs_TimerOn = FALSE;
    s->bs_Size = sizeof(struct DNSSDEvent) + 2048;
    s->bs_Event = AllocVec(s->bs_Size, MEMF_ANY);
    s->bs_Port = CreateMsgPort();
    if (s->bs_Event == NULL || s->bs_Port == NULL) {
        SDSessionClose(s);
        return DNSSD_ERR_NOMEM;
    }
    if (seconds > 0) {
        s->bs_TimerPort = CreateMsgPort();
        if (s->bs_TimerPort != NULL) {
            s->bs_Timer = (struct timerequest *)CreateIORequest(
                s->bs_TimerPort, sizeof(struct timerequest));
        }
        if (s->bs_Timer == NULL ||
            OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_VBLANK,
                (struct IORequest *)s->bs_Timer, 0) != 0) {
            if (s->bs_Timer != NULL) {
                DeleteIORequest((struct IORequest *)s->bs_Timer);
            }
            s->bs_Timer = NULL;
            SDSessionClose(s);
            return DNSSD_ERR_NOMEM;
        }
        s->bs_Timer->tr_node.io_Command = TR_ADDREQUEST;
        s->bs_Timer->tr_time.tv_secs = (ULONG)seconds;
        s->bs_Timer->tr_time.tv_micro = 0;
        SendIO((struct IORequest *)s->bs_Timer);
        s->bs_TimerOn = TRUE;
    }
    rc = DNSSD_OpenSessionA(&s->bs_Session, s->bs_Port, NULL);
    if (rc != DNSSD_OK) {
        s->bs_Session = NULL;
        SDSessionClose(s);
    }
    return rc;
}

LONG
SDSessionWait(struct SDSession *s)
{
    ULONG mask = 1UL << s->bs_Port->mp_SigBit;

    if (s->bs_TimerOn) {
        mask |= 1UL << s->bs_TimerPort->mp_SigBit;
    }
    for (;;) {
        ULONG got;

        /* the session's message: there are events (it is the library's,
         * taken off the port, never replied) */
        if (GetMsg(s->bs_Port) != NULL) {
            return SD_WAIT_EVENTS;
        }
        if (s->bs_TimerOn &&
            CheckIO((struct IORequest *)s->bs_Timer) != NULL) {
            WaitIO((struct IORequest *)s->bs_Timer);
            s->bs_TimerOn = FALSE;
            return SD_WAIT_TIME;
        }
        got = Wait(mask | SIGBREAKF_CTRL_C);
        if (got & SIGBREAKF_CTRL_C) {
            return SD_WAIT_BREAK;
        }
    }
}

const struct DNSSDEvent *
SDSessionRead(struct SDSession *s, LONG *rc)
{
    for (;;) {
        ULONG size = s->bs_Size;

        *rc = DNSSD_ReadEvent(s->bs_Session, s->bs_Event, &size);
        if (*rc == DNSSD_OK) {
            return s->bs_Event;
        }
        if (*rc != DNSSD_ERR_TOOSMALL) {
            return NULL;
        }
        /* a larger event (a TXT of up to 8900 bytes): a larger buffer */
        FreeVec(s->bs_Event);
        s->bs_Size = (size + 3) & ~3UL;
        s->bs_Event = AllocVec(s->bs_Size, MEMF_ANY);
        if (s->bs_Event == NULL) {
            s->bs_Size = 0;
            *rc = DNSSD_ERR_NOMEM;
            return NULL;
        }
    }
}

void
SDSessionClose(struct SDSession *s)
{
    if (s->bs_Session != NULL) {
        DNSSD_CloseSession(s->bs_Session);
        s->bs_Session = NULL;
    }
    if (s->bs_Port != NULL) {
        DeleteMsgPort(s->bs_Port);
        s->bs_Port = NULL;
    }
    if (s->bs_Timer != NULL) {
        if (s->bs_TimerOn) {
            AbortIO((struct IORequest *)s->bs_Timer);
            WaitIO((struct IORequest *)s->bs_Timer);
            s->bs_TimerOn = FALSE;
        }
        CloseDevice((struct IORequest *)s->bs_Timer);
        DeleteIORequest((struct IORequest *)s->bs_Timer);
        s->bs_Timer = NULL;
    }
    if (s->bs_TimerPort != NULL) {
        DeleteMsgPort(s->bs_TimerPort);
        s->bs_TimerPort = NULL;
    }
    if (s->bs_Event != NULL) {
        FreeVec(s->bs_Event);
        s->bs_Event = NULL;
    }
}

const UBYTE *
SDEventPart(const struct DNSSDEvent *e, const struct DNSSDRef *r)
{
    return r->dr_Size != 0 ? (const UBYTE *)e + r->dr_Offset : NULL;
}

void
SDEventName(const struct DNSSDEvent *e, const struct DNSSDRef *r, char *text,
    LONG max)
{
    const UBYTE *name = SDEventPart(e, r);

    if (name == NULL || DNSSD_NameToText(name, r->dr_Size, (STRPTR)text,
            (ULONG)max) < 0) {
        SDStrCopy(text, "", max);
    }
}

ULONG
SDEventIPv4(const struct DNSSDEvent *e)
{
    const struct DNSSDAddress *a =
        (const struct DNSSDAddress *)SDEventPart(e, &e->de_Addresses);
    ULONG i, address = 0;

    for (i = 0; a != NULL && i < e->de_AddressCount; i++) {
        if (a[i].da_Family == DNSSD_FAMILY_IPV4) {
            CopyMem((APTR)a[i].da_Bytes, &address, 4);
            break;
        }
    }
    return address;
}

ULONG
SDEventAddresses(const struct DNSSDEvent *e, struct DNSSDAddress *out,
    ULONG max)
{
    const struct DNSSDAddress *a =
        (const struct DNSSDAddress *)SDEventPart(e, &e->de_Addresses);
    ULONG i, n = 0, pass;

    for (pass = 0; pass < 2; pass++) {
        for (i = 0; a != NULL && i < e->de_AddressCount && n < max; i++) {
            if ((a[i].da_Family == DNSSD_FAMILY_IPV4) == (pass == 0)) {
                out[n++] = a[i];
            }
        }
    }
    return n;
}

/*------------------------------------------------------------------------*/
/* A browse that resolves what it finds: dnssd.library's find, or, for the
 * types on the link, a browse */

LONG
SDFinderStart(struct SDFinder *f, struct SDSession *s, CONST_STRPTR type)
{
    LONG rc;

    f->bf_Session = s;
    f->bf_Operation = NULL;
    f->bf_Types = SDStrEqual((const char *)type, SD_TYPE_SERVICES);
    if (f->bf_Types) {
        rc = DNSSD_Browse(s->bs_Session, type, &f->bf_Operation, TAG_DONE);
    } else {
        char base[256], subtype[64];
        LONG at;

        /* "_printer._sub._ipp._tcp": the subtype, and the type it is of */
        SDStrCopy(base, (const char *)type, (LONG)sizeof(base));
        subtype[0] = '\0';
        for (at = 0; base[at] != '\0' && base[at] != '.'; at++) {
        }
        if (base[at] == '.' && base[at + 1] == '_' && base[at + 2] == 's' &&
            base[at + 3] == 'u' && base[at + 4] == 'b' && base[at + 5] == '.' &&
            at < (LONG)sizeof(subtype)) {
            base[at] = '\0';
            SDStrCopy(subtype, base, (LONG)sizeof(subtype));
            SDStrCopy(base, (const char *)type + at + 6, (LONG)sizeof(base));
        }
        rc = DNSSD_Find(s->bs_Session, (CONST_STRPTR)base, &f->bf_Operation,
            DNSSD_FindFollow, SD_FINDER_FOLLOWED,
            DNSSD_FindResolve, SD_FINDER_RESOLVES,
            subtype[0] != '\0' ? DNSSD_Subtype : TAG_IGNORE, (IPTR)subtype,
            TAG_DONE);
    }
    if (rc == DNSSD_OK) {
        f->bf_ID = DNSSD_OperationID(f->bf_Operation);
    } else {
        f->bf_Operation = NULL;
    }
    return rc;
}

static void
bytes_clear(APTR to, ULONG size)
{
    UBYTE *b = to;

    while (size-- != 0) {
        *b++ = 0;
    }
}

LONG
SDFinderEvent(struct SDFinder *f, const struct DNSSDEvent *e,
    struct SDService *out, LONG *rc)
{
    static struct SDService now;            /* off a 68k task's small stack */
    struct SDService *sv = &now;
    const UBYTE *label;
    ULONG length, i;

    *rc = DNSSD_OK;
    if (e->de_Kind == DNSSD_EVENT_LOST) {
        /* a find begins again by itself; the types' browse ends */
        if (!f->bf_Types || f->bf_Operation == NULL) {
            return SD_FOUND_NONE;
        }
        *rc = DNSSD_ERR_BUSY;
        return SD_FOUND_END;
    }
    if (f->bf_Operation == NULL || e->de_Operation != f->bf_ID) {
        return SD_FOUND_NONE;
    }
    if (e->de_Kind == DNSSD_EVENT_END) {
        *rc = e->de_Result;
        return SD_FOUND_END;
    }
    if (e->de_Kind == DNSSD_EVENT_TYPE) {
        SDEventName(e, &e->de_Type, out->sv_Type, (LONG)sizeof(out->sv_Type));
        return (e->de_Flags & DNSSD_EVENTF_REMOVED) ? SD_FOUND_NOTYPE :
            SD_FOUND_TYPE;
    }
    if (e->de_Kind != DNSSD_EVENT_FOUND) {
        return SD_FOUND_NONE;
    }
    label = SDEventPart(e, &e->de_Instance);
    length = e->de_Instance.dr_Size < 63 ? e->de_Instance.dr_Size : 63;
    bytes_clear(sv, sizeof(*sv));
    for (i = 0; label != NULL && i < length; i++) {
        sv->sv_Name[i] = (char)label[i];
    }
    SDEventName(e, &e->de_Type, sv->sv_Type, (LONG)sizeof(sv->sv_Type));
    SDEventName(e, &e->de_Target, sv->sv_Target, (LONG)sizeof(sv->sv_Target));
    sv->sv_Interface = e->de_Interface;
    sv->sv_Address = SDEventIPv4(e);
    sv->sv_AddressCount = (UWORD)SDEventAddresses(e, sv->sv_Addresses, SD_ADDRESSES);
    sv->sv_Port = e->de_Port;
    length = e->de_TXT.dr_Size < SD_TXT_SHOWN ? e->de_TXT.dr_Size : SD_TXT_SHOWN;
    sv->sv_TXTLength = (UWORD)length;
    if (length != 0) {
        CopyMem((APTR)SDEventPart(e, &e->de_TXT), sv->sv_TXT, length);
    }
    *out = *sv;
    if (e->de_Flags & DNSSD_EVENTF_REMOVED) {
        return SD_FOUND_REMOVE;
    }
    return (e->de_Flags & DNSSD_EVENTF_CHANGED) ? SD_FOUND_UPDATE : SD_FOUND_ADD;
}

void
SDFinderStop(struct SDFinder *f)
{
    if (f->bf_Operation != NULL) {
        DNSSD_Cancel(f->bf_Operation);
        f->bf_Operation = NULL;
    }
}
