/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: charset.library: the table cache and its loader process

    Callers look in the cache themselves (Charset_FindLoaded() under
    cb_Lock). For anything else they queue a request and wait; the loader
    process, started for the first queued request, reads the disk with DOS
    requesters off and ends when the queue is empty. Only the loader adds
    tables, one request at a time, so the cache never holds two copies of
    one table.
*/

#include <aros/debug.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <prefs/prefhdr.h>
#include <prefs/charsets.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>

#include LC_LIBDEFS_FILE
#include "charset_intern.h"
#include "charset_files.h"

#define CHARSETS_PREFS  "ENV:Sys/charsets.prefs"

/* Compare charset names the way IANA and glibc do in practice: case
   insensitively, ignoring '-', '_', '.' and ' ' (so "UTF-8", "utf8" and
   "UTF_8" are all the same name). 0 if they are equal. */
int Charset_NameCmp(CONST_STRPTR a, CONST_STRPTR b)
{
    for(;;) {
        while(*a == '-' || *a == '_' || *a == '.' || *a == ' ')
            a++;
        while(*b == '-' || *b == '_' || *b == '.' || *b == ' ')
            b++;
        if(*a == '\0' || *b == '\0')
            return !(*a == '\0' && *b == '\0');
        {
            char ca = *a, cb = *b;

            if(ca >= 'a' && ca <= 'z')
                ca -= 'a' - 'A';
            if(cb >= 'a' && cb <= 'z')
                cb -= 'a' - 'A';
            if(ca != cb)
                return 1;
        }
        a++;
        b++;
    }
}

/* Compare len characters, ASCII case insensitively. 0 if they are equal. */
static int Charset_CaseCmp(CONST_STRPTR a, CONST_STRPTR b, size_t len)
{
    for(; len; len--, a++, b++) {
        char ca = *a, cb = *b;

        if(ca >= 'a' && ca <= 'z')
            ca -= 'a' - 'A';
        if(cb >= 'a' && cb <= 'z')
            cb -= 'a' - 'A';
        if(ca != cb)
            return 1;
        if(!ca)
            break;
    }
    return 0;
}

static BOOL Charset_Matches(CONST_STRPTR canonical, CONST_STRPTR aliases, ULONG mib,
                            CONST_STRPTR name, ULONG mibenum)
{
    CONST_STRPTR alias;

    if(!name)
        return mib != 0 && mib == mibenum;
    if(Charset_NameCmp(name, canonical) == 0)
        return TRUE;
    for(alias = aliases; *alias; alias += strlen(alias) + 1)
        if(Charset_NameCmp(name, alias) == 0)
            return TRUE;
    return FALSE;
}

/* A loaded character set, by name (or by MIBenum when name is NULL).
   Called with cb_Lock held. */
struct CharsetEntry *Charset_FindLoaded(struct CharsetBase_intern *CharsetBase,
                                        CONST_STRPTR name, ULONG mibenum)
{
    struct CharsetEntry *ce;

    ForeachNode(&CharsetBase->cb_Charsets, ce) {
        if(Charset_Matches(ce->ce_Info.ci_Name, ce->ce_Info.ci_Aliases, ce->ce_Info.ci_MIBenum,
                           name, mibenum))
            return ce;
    }
    return NULL;
}

/* Free the tables nobody uses, or all of them. Called with cb_Lock held
   (or under Forbid() at expunge). Does not allocate. */
void Charset_FreeUnused(struct CharsetBase_intern *CharsetBase, BOOL all)
{
    struct CharsetEntry *ce, *tmp;

    ForeachNodeSafe(&CharsetBase->cb_Charsets, ce, tmp) {
        if(all || ce->ce_Users == 0) {
            D(bug("[charset] freeing %s\n", ce->ce_Info.ci_Name));
            Remove((struct Node *)ce);
            FreeMem(ce, ce->ce_Size);
        }
    }
    if(CharsetBase->cb_UnicodeMem && (all || CharsetBase->cb_UnicodeUsers == 0)) {
        D(bug("[charset] freeing the Unicode data\n"));
        FreeMem(CharsetBase->cb_UnicodeMem, CharsetBase->cb_UnicodeSize);
        CharsetBase->cb_UnicodeMem = NULL;
        memset(&CharsetBase->cb_Unicode, 0, sizeof(CharsetBase->cb_Unicode));
    }
}

/***************************************************************************
 * Reading the files (loader process only)
 ***************************************************************************/

static inline ULONG be16(const UBYTE *p)
{
    return ((ULONG)p[0] << 8) | p[1];
}

static inline ULONG be32(const UBYTE *p)
{
    return (be16(p) << 16) | be16(p + 2);
}

/*
 * Read a .ctbl file if it is the character set asked for (by name, or by
 * MIBenum when name is NULL). Only the header and the names are read from
 * a file that is not. Returns a new entry, not in the cache.
 */
static struct CharsetEntry *Charset_LoadFile(CONST_STRPTR path, CONST_STRPTR name, ULONG mibenum)
{
    UBYTE hdr[__CTBL_HEADER], names[__CTBL_NAMES_MAX], extra;
    UBYTE *tab = NULL;
    struct CharsetEntry *ce = NULL;
    ULONG mib, namesize, nlen, size;
    BPTR fh;
    int i, j, n;

    if(!(fh = Open(path, MODE_OLDFILE)))
        return NULL;

    if(Read(fh, hdr, sizeof(hdr)) != sizeof(hdr) || be32(hdr) != __CTBL_MAGIC ||
            be16(hdr + 4) != __CTBL_VERSION || be16(hdr + 6) != __CTBL_KIND_8BIT)
        goto out;
    mib = be32(hdr + 8);
    namesize = be16(hdr + 12);
    if(mib > 0xFFFF || (namesize & 1) || namesize < 2 || namesize > __CTBL_NAMES_MAX ||
            Read(fh, names, namesize) != (LONG)namesize)
        goto out;

    /* The names block: strings, then an empty one, within the block */
    for(nlen = 0; nlen < namesize && names[nlen]; nlen += strlen((const char *)names + nlen) + 1)
        if(memchr(names + nlen, '\0', namesize - nlen) == NULL)
            goto out;
    if(nlen >= namesize || nlen == 0)
        goto out;
    nlen++;

    if(!Charset_Matches((CONST_STRPTR)names, (CONST_STRPTR)names + strlen((const char *)names) + 1,
                        mib, name, mibenum))
        goto out;

    /* The tables, and nothing after them */
    if(!(tab = AllocMem(__CTBL_TABLES, MEMF_ANY)))
        goto out;
    if(Read(fh, tab, __CTBL_TABLES) != __CTBL_TABLES || Read(fh, &extra, 1) != 0)
        goto out;

    size = sizeof(*ce) + nlen;
    if(!(ce = AllocMem(size, MEMF_PUBLIC | MEMF_CLEAR)))
        goto out;
    ce->ce_Size = size;
    CopyMem(names, ce->ce_Names, nlen);

    for(i = 0, n = 0; i < 128; i++) {
        ULONG u = be16(tab + 2 * i);

        /* An upper byte cannot be ASCII: ASCII is the lower half */
        if(u < 0x80) {
            FreeMem(ce, size);
            ce = NULL;
            goto out;
        }
        ce->ce_ToUCS[i] = (UWORD)u;
        if(u == 0xFFFF)
            continue;
        /* Insert into the Unicode -> byte table, sorted by Unicode */
        for(j = n; j > 0 && ce->ce_FromUCS[j - 1].cf_UCS > u; j--)
            ce->ce_FromUCS[j] = ce->ce_FromUCS[j - 1];
        ce->ce_FromUCS[j].cf_UCS = (UWORD)u;
        ce->ce_FromUCS[j].cf_Byte = (UBYTE)(0x80 + i);
        n++;
    }
    for(i = 0; i < 256; i++) {
        ce->ce_Classes[i] = (UWORD)be16(tab + 256 + 2 * i);
        ce->ce_ToUpper[i] = tab[768 + i];
        ce->ce_ToLower[i] = tab[1024 + i];
    }

    ce->ce_Info.ci_Name = ce->ce_Names;
    ce->ce_Info.ci_Aliases = ce->ce_Names + strlen(ce->ce_Names) + 1;
    ce->ce_Info.ci_MIBenum = mib;
    ce->ce_Info.ci_Kind = CHK_8BIT;
    ce->ce_Info.ci_FromUCSCount = (UWORD)n;
    ce->ce_Info.ci_ToUCS = ce->ce_ToUCS;
    ce->ce_Info.ci_FromUCS = ce->ce_FromUCS;
    ce->ce_Info.ci_Classes = ce->ce_Classes;
    ce->ce_Info.ci_ToUpper = ce->ce_ToUpper;
    ce->ce_Info.ci_ToLower = ce->ce_ToLower;
    D(bug("[charset] loaded %s (MIBenum %lu) from %s\n", ce->ce_Info.ci_Name, mib, path));

out:
    if(tab)
        FreeMem(tab, __CTBL_TABLES);
    Close(fh);
    return ce;
}

/* A name that can be a file name in LOCALE:Charsets */
static BOOL Charset_FileNameOK(CONST_STRPTR name)
{
    size_t len = strlen(name);

    if(len == 0 || len > 48)
        return FALSE;
    for(; *name; name++) {
        char c = *name;

        if(!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_'))
            return FALSE;
    }
    return TRUE;
}

/* A character set from disk: the file named after it, else every .ctbl
   file in turn */
static struct CharsetEntry *Charset_FromDisk(CONST_STRPTR name, ULONG mibenum)
{
    struct CharsetEntry *ce = NULL;
    char path[sizeof(__CTBL_DIR) + 1 + 108 + sizeof(__CTBL_SUFFIX)];
    BPTR dir;
    struct FileInfoBlock *fib;

    if(name && Charset_FileNameOK(name)) {
        strcpy(path, __CTBL_DIR "/");
        strcat(path, name);
        strcat(path, __CTBL_SUFFIX);
        ce = Charset_LoadFile(path, name, mibenum);
    }
    if(ce)
        return ce;

    dir = Lock(__CTBL_DIR, ACCESS_READ);
    fib = AllocDosObject(DOS_FIB, NULL);
    if(dir && fib && Examine(dir, fib)) {
        while(!ce && ExNext(dir, fib)) {
            size_t flen = strlen((const char *)fib->fib_FileName);
            size_t slen = sizeof(__CTBL_SUFFIX) - 1;

            if(fib->fib_DirEntryType >= 0 || flen <= slen || flen > 107 ||
                    Charset_CaseCmp((CONST_STRPTR)fib->fib_FileName + flen - slen, __CTBL_SUFFIX, slen + 1) != 0)
                continue;
            strcpy(path, __CTBL_DIR "/");
            strcat(path, (const char *)fib->fib_FileName);
            ce = Charset_LoadFile(path, name, mibenum);
        }
    }
    if(fib)
        FreeDosObject(DOS_FIB, fib);
    if(dir)
        UnLock(dir);
    return ce;
}

static BOOL Charset_ReadRuns(BPTR fh, struct UnicodeCaseRun *run, ULONG count)
{
    UBYTE e[__UCTB_ENTRY];

    for(ULONG i = 0; i < count; i++) {
        if(Read(fh, e, sizeof(e)) != sizeof(e))
            return FALSE;
        run[i].ucc_First = be32(e);
        run[i].ucc_Delta = (LONG)be32(e + 4);
        run[i].ucc_Count = (UWORD)be16(e + 8);
        run[i].ucc_Stride = e[10];
        run[i].ucc_Pad = 0;
        if(run[i].ucc_First > 0x10FFFF || run[i].ucc_Count == 0 || run[i].ucc_Stride == 0 ||
                (i && run[i].ucc_First <= run[i - 1].ucc_First))
            return FALSE;
    }
    return TRUE;
}

/* Read Unicode.uctbl into one allocation */
static BOOL Charset_LoadUnicode(struct UnicodeData *ud, APTR *mem, ULONG *memsize)
{
    UBYTE hdr[__UCTB_HEADER], e[__UCTB_ENTRY];
    ULONG ncls, nup, nlo, i, size = 0;
    struct UnicodeClassRange *cls = NULL;
    struct UnicodeCaseRun *up, *lo;
    BOOL ok = FALSE;
    BPTR fh;

    if(!(fh = Open(__UCTB_FILE, MODE_OLDFILE)))
        return FALSE;

    if(Read(fh, hdr, sizeof(hdr)) == sizeof(hdr) && be32(hdr) == __UCTB_MAGIC &&
            be16(hdr + 4) == __UCTB_VERSION) {
        ncls = be32(hdr + 8);
        nup = be32(hdr + 12);
        nlo = be32(hdr + 16);
        if(ncls && ncls < 0x10000 && nup < 0x10000 && nlo < 0x10000) {
            size = ncls * sizeof(*cls) + (nup + nlo) * sizeof(*up);
            cls = AllocMem(size, MEMF_PUBLIC);
        }
        if(cls) {
            up = (struct UnicodeCaseRun *)(cls + ncls);
            lo = up + nup;
            ok = TRUE;
            for(i = 0; ok && i < ncls; i++) {
                if(Read(fh, e, sizeof(e)) != sizeof(e))
                    ok = FALSE;
                else {
                    cls[i].ucr_First = be32(e);
                    cls[i].ucr_Last = be32(e + 4);
                    cls[i].ucr_Flags = (UWORD)be16(e + 8);
                    cls[i].ucr_Pad = 0;
                    if(cls[i].ucr_Last < cls[i].ucr_First || cls[i].ucr_Last > 0x10FFFF ||
                            (i && cls[i].ucr_First <= cls[i - 1].ucr_Last))
                        ok = FALSE;
                }
            }
            ok = ok && Charset_ReadRuns(fh, up, nup) && Charset_ReadRuns(fh, lo, nlo);
            if(ok) {
                ud->ud_Classes = cls;
                ud->ud_ClassCount = ncls;
                ud->ud_ToUpper = up;
                ud->ud_ToUpperCount = nup;
                ud->ud_ToLower = lo;
                ud->ud_ToLowerCount = nlo;
                *mem = cls;
                *memsize = size;
                D(bug("[charset] loaded %s: %lu classes, %lu/%lu case runs\n",
                      __UCTB_FILE, ncls, nup, nlo));
            } else
                FreeMem(cls, size);
        }
    }
    Close(fh);
    return ok;
}

/* Does a charsets.prefs language name ("polski") name the language asked
   for ("polski" or "polski.language")? Case insensitive. */
static BOOL Charset_SameLanguage(CONST_STRPTR prefs, CONST_STRPTR language)
{
    size_t len = strcspn(language, ".");

    return strlen(prefs) == len && Charset_CaseCmp(prefs, language, len) == 0;
}

/* The language's entry in charsets.prefs, else its default entry. The file
   is FORM PREF with a CHRS chunk (struct CharsetPrefs) per language. */
static ULONG Charset_ReadPrefs(CONST_STRPTR language, ULONG *mibenum, STRPTR name, ULONG namesize)
{
    UBYTE hdr[12];
    struct CharsetPrefs cp;
    ULONG found = LCS_NONE;
    BPTR fh;

    if(!(fh = Open(CHARSETS_PREFS, MODE_OLDFILE)))
        return LCS_NONE;
    if(Read(fh, hdr, 12) == 12 && be32(hdr) == ID_FORM && be32(hdr + 8) == ID_PREF) {
        while(found != LCS_LANGUAGE && Read(fh, hdr, 8) == 8) {
            ULONG size = be32(hdr + 4);
            ULONG skip = size + (size & 1);

            if(be32(hdr) == ID_CHRS && size >= sizeof(cp)) {
                BOOL own;

                if(Read(fh, &cp, sizeof(cp)) != sizeof(cp))
                    break;
                skip -= sizeof(cp);
                cp.cp_Language[CHARSETPREFS_NAMELEN - 1] = '\0';
                cp.cp_CodeSetName[CHARSETPREFS_NAMELEN - 1] = '\0';
                own = language && cp.cp_Language[0] && Charset_SameLanguage(cp.cp_Language, language);
                /* The language's own entry wins over the default */
                if(own || (cp.cp_Language[0] == '\0' && found == LCS_NONE)) {
                    *mibenum = be32((const UBYTE *)&cp.cp_CodeSet);
                    if(name && namesize) {
                        strncpy(name, cp.cp_CodeSetName, namesize - 1);
                        name[namesize - 1] = '\0';
                    }
                    found = own ? LCS_LANGUAGE : LCS_DEFAULT;
                }
            }
            if(skip && Seek(fh, skip, OFFSET_CURRENT) < 0)
                break;
        }
    }
    Close(fh);
    return found;
}

/***************************************************************************
 * The loader process
 ***************************************************************************/

static void Charset_Serve(struct CharsetBase_intern *CharsetBase, struct CharsetRequest *req)
{
    struct CharsetEntry *ce;

    switch(req->cr_Type) {
    case CRQ_NAME:
    case CRQ_MIB: {
        CONST_STRPTR name = req->cr_Type == CRQ_NAME ? req->cr_Name : NULL;

        /* An earlier request may have loaded it */
        ObtainSemaphore(&CharsetBase->cb_Lock);
        if((ce = Charset_FindLoaded(CharsetBase, name, req->cr_MIBenum)))
            ce->ce_Users++;
        ReleaseSemaphore(&CharsetBase->cb_Lock);
        if(!ce && (ce = Charset_FromDisk(name, req->cr_MIBenum))) {
            ce->ce_Users = 1;
            ObtainSemaphore(&CharsetBase->cb_Lock);
            AddTail((struct List *)&CharsetBase->cb_Charsets, (struct Node *)ce);
            ReleaseSemaphore(&CharsetBase->cb_Lock);
        }
        req->cr_Result = ce ? &ce->ce_Info : NULL;
        break;
    }

    case CRQ_UNICODE: {
        struct UnicodeData ud;
        APTR mem;
        ULONG size;
        BOOL loaded;

        ObtainSemaphore(&CharsetBase->cb_Lock);
        loaded = CharsetBase->cb_UnicodeMem != NULL;
        if(loaded)
            CharsetBase->cb_UnicodeUsers++;
        ReleaseSemaphore(&CharsetBase->cb_Lock);
        if(!loaded && Charset_LoadUnicode(&ud, &mem, &size)) {
            ObtainSemaphore(&CharsetBase->cb_Lock);
            CharsetBase->cb_Unicode = ud;
            CharsetBase->cb_UnicodeMem = mem;
            CharsetBase->cb_UnicodeSize = size;
            CharsetBase->cb_UnicodeUsers = 1;
            ReleaseSemaphore(&CharsetBase->cb_Lock);
            loaded = TRUE;
        }
        req->cr_Result = loaded ? &CharsetBase->cb_Unicode : NULL;
        break;
    }

    case CRQ_LANGUAGE:
        req->cr_Return = Charset_ReadPrefs(req->cr_Name, &req->cr_MIBenum,
                                           req->cr_Buffer, req->cr_BufSize);
        break;
    }
}

static void Charset_Loader(void)
{
    struct Task *me = FindTask(NULL);
    struct CharsetBase_intern *CharsetBase = me->tc_UserData;
    struct CharsetRequest *req;

    D(bug("[charset] loader started\n"));
    for(;;) {
        ObtainSemaphore(&CharsetBase->cb_Lock);
        req = (struct CharsetRequest *)RemHead((struct List *)&CharsetBase->cb_Requests);
        if(!req) {
            /* Done. Forbid() until the process is gone: once cb_Loader is
               NULL the library may be expunged, and this code with it. */
            Forbid();
            CharsetBase->cb_Loader = NULL;
            ReleaseSemaphore(&CharsetBase->cb_Lock);
            D(bug("[charset] loader done\n"));
            return;
        }
        ReleaseSemaphore(&CharsetBase->cb_Lock);

        Charset_Serve(CharsetBase, req);
        ReplyMsg(&req->cr_Msg);
    }
}

/* Have the loader serve a request, and wait for it. FALSE if it could not
   be sent. */
BOOL Charset_Request(struct CharsetBase_intern *CharsetBase, struct CharsetRequest *req)
{
    struct MsgPort *port;
    BOOL ok = TRUE;

    if(!(port = CreateMsgPort()))
        return FALSE;
    req->cr_Msg.mn_Node.ln_Type = NT_MESSAGE;
    req->cr_Msg.mn_ReplyPort = port;
    req->cr_Msg.mn_Length = sizeof(*req);

    ObtainSemaphore(&CharsetBase->cb_Lock);
    AddTail((struct List *)&CharsetBase->cb_Requests, (struct Node *)&req->cr_Msg);
    if(!CharsetBase->cb_Loader) {
        CharsetBase->cb_Loader = CreateNewProcTags(
                                     NP_Entry, (IPTR)Charset_Loader,
                                     NP_Name, (IPTR)"charset.library loader",
                                     NP_UserData, (IPTR)CharsetBase,
                                     NP_WindowPtr, (IPTR) - 1,
                                     NP_Input,       BNULL,
                                     NP_Output,      BNULL,
                                     NP_CloseInput,  FALSE,
                                     NP_CloseOutput, FALSE,
                                     NP_CurrentDir,  BNULL,
                                     NP_HomeDir,     BNULL,
                                     NP_CopyVars,    FALSE,
                                     NP_StackSize,   AROS_STACKSIZE,
                                     TAG_DONE);
        if(!CharsetBase->cb_Loader) {
            Remove((struct Node *)&req->cr_Msg);
            ok = FALSE;
        }
    }
    ReleaseSemaphore(&CharsetBase->cb_Lock);

    if(ok) {
        WaitPort(port);
        GetMsg(port);
    }
    DeleteMsgPort(port);
    return ok;
}
