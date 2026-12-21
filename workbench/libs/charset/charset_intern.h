#ifndef CHARSET_INTERN_H
#define CHARSET_INTERN_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: charset.library internals

    Every table is loaded once and shared by all users. A loaded character
    set or the Unicode data stays cached while nobody uses it, until the
    library is expunged or the low memory handler frees it.

    Lookups of what is already loaded happen in the caller. Everything
    that touches the disk (LOCALE:Charsets, ENV:Sys/charsets.prefs) is done
    by the loader, a process the library starts when a request arrives and
    which ends when it has none left -- so tasks can use the library, no
    DOS requester can appear in a caller's name, and a slow disk holds up
    only the callers that wait for it.
*/

#include <stddef.h>

#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/ports.h>
#include <exec/semaphores.h>
#include <exec/interrupts.h>
#include <dos/dosextens.h>
#include <libraries/charset.h>

/* A loaded character set */
struct CharsetEntry {
    struct MinNode          ce_Node;
    struct CharsetInfo      ce_Info;
    ULONG                   ce_Users;
    ULONG                   ce_Size;            /* of this allocation */
    UWORD                   ce_ToUCS[128];
    struct CharsetFromUCS   ce_FromUCS[128];
    UWORD                   ce_Classes[256];
    UBYTE                   ce_ToUpper[256];
    UBYTE                   ce_ToLower[256];
    char                    ce_Names[];         /* name, aliases, "" */
};

#define CHARSET_ENTRY(ci) \
    ((struct CharsetEntry *)((UBYTE *)(ci) - offsetof(struct CharsetEntry, ce_Info)))

/* Requests to the loader */
#define CRQ_NAME        0       /* a character set by name */
#define CRQ_MIB         1       /* a character set by MIBenum */
#define CRQ_UNICODE     2       /* the Unicode data */
#define CRQ_LANGUAGE    3       /* a language's charsets.prefs entry */

struct CharsetRequest {
    struct Message      cr_Msg;
    UWORD               cr_Type;
    CONST_STRPTR        cr_Name;        /* CRQ_NAME, CRQ_LANGUAGE */
    ULONG               cr_MIBenum;     /* CRQ_MIB; CRQ_LANGUAGE result */
    STRPTR              cr_Buffer;      /* CRQ_LANGUAGE result */
    ULONG               cr_BufSize;
    APTR                cr_Result;      /* CRQ_NAME, CRQ_MIB, CRQ_UNICODE */
    ULONG               cr_Return;      /* CRQ_LANGUAGE */
};

struct CharsetBase_intern {
    struct Library          cb_Lib;
    /* Guards everything below. Never held while reading the disk. */
    struct SignalSemaphore  cb_Lock;
    struct MinList          cb_Charsets;        /* struct CharsetEntry */
    struct UnicodeData      cb_Unicode;
    APTR                    cb_UnicodeMem;      /* NULL: not loaded */
    ULONG                   cb_UnicodeSize;
    ULONG                   cb_UnicodeUsers;
    struct MinList          cb_Requests;        /* struct CharsetRequest, for the loader */
    struct Process         *cb_Loader;          /* NULL: not running */
    struct Interrupt        cb_MemHandler;
};

/* Room for a codeset name from charsets.prefs (CHARSETPREFS_NAMELEN) */
#define CHARSET_PREFS_NAMELEN   32

/* charset_loader.c */
int Charset_NameCmp(CONST_STRPTR a, CONST_STRPTR b);
struct CharsetEntry *Charset_FindLoaded(struct CharsetBase_intern *CharsetBase,
                                        CONST_STRPTR name, ULONG mibenum);
BOOL Charset_Request(struct CharsetBase_intern *CharsetBase, struct CharsetRequest *req);
void Charset_FreeUnused(struct CharsetBase_intern *CharsetBase, BOOL all);

#endif /* CHARSET_INTERN_H */
