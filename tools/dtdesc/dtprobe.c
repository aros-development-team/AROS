/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Inspect native DataType recognition results.
*/

#include <exec/libraries.h>
#include <dos/dos.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/datatypes.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int DataTypesBase_version = 45;

struct Match
{
    struct DataType *dt;
    struct Match *next;
};

struct Matches
{
    struct Match *head;
    LONG ioerr;
};

enum MatchStatus
{
    MATCH_END,
    MATCH_IOERR,
    MATCH_REPEAT,
    MATCH_INVALID,
    MATCH_NOMEM,
    MATCH_BREAK,
    MATCH_NO_REGISTRY
};

/****i* dtprobe/ReleaseMatches ********************************************
*
*   NAME
*       ReleaseMatches -- Release each acquired descriptor and list node.
*
*   INPUTS
*       matches - Initialized match list, possibly empty.
*
*   RESULT
*       The list is empty. No acquired reference remains in it.
*
****************************************************************************
*/
static void ReleaseMatches(struct Matches *matches)
{
    while (matches->head)
    {
        struct Match *entry = matches->head;
        matches->head = entry->next;
        ReleaseDataType(entry->dt);
        free(entry);
    }
}

/****i* dtprobe/CollectMatches ********************************************
*
*   NAME
*       CollectMatches -- Collect the native continuation sequence.
*
*   FUNCTION
*       Obtain descriptors through ObtainDataTypeA() with the same source
*       and group on each call. Keep prior references alive until the
*       caller releases the entire list. Stop on repeated descriptors,
*       invalid results, allocation failure, break or native termination.
*
*   INPUTS
*       type - DTST_FILE or DTST_RAM (enumeration only).
*       handle - Valid caller-owned DOS lock as APTR, or NULL for RAM.
*       group - Native GroupID, or zero to accept every group.
*       matches - Output list, not previously populated.
*
*   RESULT
*       MATCH_END for NULL with zero IoErr(); other values describe an
*       incomplete traversal. Even on failure the caller owns the list.
*       NULL does not distinguish every library failure from exhaustion.
*
*   NOTES
*       This is a sequence of API results, not a census of all matching
*       predicates. The registry and source must remain stable for a
*       meaningful comparison; calls are not one atomic snapshot.
*       Named lookup of the built-in binary descriptor avoids asking the
*       RAM enumerator to start on an uninitialized or empty registry.
*
****************************************************************************
*/
static enum MatchStatus CollectMatches(ULONG type, APTR handle, ULONG group,
                                       struct Matches *matches)
{
    struct Match **tail = &matches->head;
    struct TagItem tags[] =
    {
        { DTA_GroupID, group },
        { DTA_DataType, 0 },
        { TAG_DONE, 0 }
    };

    matches->head = NULL;
    matches->ioerr = 0;

    if (type == DTST_RAM)
    {
        struct DataType *basic = ObtainDataTypeA(DTST_RAM, (APTR)"binary", NULL);
        if (!basic)
            return MATCH_NO_REGISTRY;
        ReleaseDataType(basic);
    }

    for (;;)
    {
        struct DataType *dt;
        const struct DataTypeHeader *header;
        const struct Match *previous;
        struct Match *entry;

        if (CheckSignal(SIGBREAKF_CTRL_C))
            return MATCH_BREAK;

        SetIoErr(0);
        dt = ObtainDataTypeA(type, handle, tags);
        matches->ioerr = IoErr();
        if (!dt)
            return matches->ioerr ? MATCH_IOERR : MATCH_END;

        for (previous = matches->head; previous; previous = previous->next)
        {
            if (previous->dt == dt)
            {
                ReleaseDataType(dt);
                return MATCH_REPEAT;
            }
        }

        header = dt->dtn_Header;
        if (!header || !header->dth_Name || !header->dth_BaseName ||
            (group && header->dth_GroupID != group))
        {
            ReleaseDataType(dt);
            return MATCH_INVALID;
        }

        entry = malloc(sizeof(*entry));
        if (!entry)
        {
            ReleaseDataType(dt);
            return MATCH_NOMEM;
        }
        entry->dt = dt;
        entry->next = NULL;
        *tail = entry;
        tail = &entry->next;
        tags[1].ti_Data = (IPTR)dt;
    }
}

/****i* dtprobe/IsFallback ************************************************
*
*   NAME
*       IsFallback -- Identify the native generic binary, ASCII and IFF types.
*
*   INPUTS
*       header - Header of an acquired descriptor with a valid name.
*
*   RESULT
*       Nonzero for a generic type created by AddDataTypes; zero otherwise.
*
*   NOTES
*       Used only for presentation and collision counts, never for matching.
*
****************************************************************************
*/
static int IsFallback(const struct DataTypeHeader *header)
{
    const char *name = (const char *)header->dth_Name;
    switch (header->dth_Flags & DTF_TYPE_MASK)
    {
    case DTF_BINARY:
        return header->dth_GroupID == GID_SYSTEM && header->dth_ID == ID_BINARY &&
               !strcmp(name, "binary");
    case DTF_ASCII:
        return header->dth_GroupID == GID_TEXT && header->dth_ID == ID_ASCII &&
               !strcmp(name, "ascii");
    case DTF_IFF:
        return header->dth_GroupID == GID_SYSTEM && header->dth_ID == ID_IFF &&
               !strcmp(name, "iff");
    default:
        return 0;
    }
}

/****i* dtprobe/Report ****************************************************
*
*   NAME
*       Report -- Display acquired descriptors in native result order.
*
*   INPUTS
*       name - Source label for output.
*       type - DTST_FILE or DTST_RAM.
*       group - Requested GroupID, zero for all.
*       matches - Acquired descriptors, not consumed.
*       status - Termination reason from CollectMatches().
*
*   RESULT
*       RETURN_OK for a nonempty sequence ending without a reported error,
*       RETURN_WARN for an empty sequence, RETURN_ERROR on incomplete
*       traversal. A collision is diagnostic output, not a command error.
*
****************************************************************************
*/
static int Report(const char *name, ULONG type, ULONG group,
                  const struct Matches *matches, enum MatchStatus status)
{
    const struct Match *entry;
    unsigned long count = 0, specific = 0;

    printf("%s: %s group=%08lx\n", type == DTST_FILE ? "Source" : "Registry",
           name, (unsigned long)group);
    for (entry = matches->head; entry; entry = entry->next)
    {
        const struct DataTypeHeader *header = entry->dt->dtn_Header;
        int fallback = IsFallback(header);
        const char *role = type == DTST_RAM ? "registered" :
                           count == 0 ? "primary" : "alternative";
        ++count;
        if (!fallback)
            ++specific;
        printf("  %lu %s %s name=%s base=%s group=%08lx id=%08lx flags=%04x priority=%d mask=%d\n",
               count, role, fallback ? "generic" : "specific",
               (const char *)header->dth_Name, (const char *)header->dth_BaseName,
               (unsigned long)header->dth_GroupID, (unsigned long)header->dth_ID,
               (unsigned int)header->dth_Flags, (int)(WORD)header->dth_Priority,
               (int)header->dth_MaskLen);
    }
    if (type == DTST_FILE)
        printf("  matches=%lu specific=%lu collision=%s\n", count, specific,
               specific > 1 ? "observed" : status == MATCH_END ? "not-observed" : "unknown");
    else
        printf("  registered=%lu\n", count);

    switch (status)
    {
    case MATCH_END:
        puts("  end=native-null ioerr=0");
        return count ? RETURN_OK : RETURN_WARN;
    case MATCH_IOERR:
        printf("  incomplete: native NULL, IoErr=%ld\n", (long)matches->ioerr);
        break;
    case MATCH_REPEAT:
        puts("  incomplete: repeated descriptor (continuation unavailable or unstable)");
        break;
    case MATCH_INVALID:
        puts("  incomplete: invalid descriptor or group mismatch");
        break;
    case MATCH_NOMEM:
        puts("  incomplete: out of memory");
        break;
    case MATCH_BREAK:
        puts("  incomplete: interrupted");
        break;
    case MATCH_NO_REGISTRY:
        puts("  incomplete: initialize the registry with AddDataTypes first");
        break;
    }
    return RETURN_ERROR;
}

/****i* dtprobe/ParseGroup ************************************************
*
*   NAME
*       ParseGroup -- Decode a four-character GroupID without byte-order assumptions.
*
*   INPUTS
*       text - Four printable ASCII bytes, NUL-terminated.
*       group - Output GroupID, unchanged on failure.
*
*   RESULT
*       Nonzero on success, zero for an invalid argument.
*
****************************************************************************
*/
static int ParseGroup(const char *text, ULONG *group)
{
    ULONG value = 0;
    unsigned int i;
    if (strlen(text) != 4)
        return 0;
    for (i = 0; i < 4; ++i)
    {
        unsigned char ch = (unsigned char)text[i];
        if (ch < 32 || ch > 126)
            return 0;
        value = (value << 8) | ch;
    }
    *group = value;
    return 1;
}

/****i* dtprobe/main ******************************************************
*
*   NAME
*       main -- Inspect file recognition or enumerate registered descriptors.
*
*   INPUTS
*       argc, argv - Command line; see PROBE for usage and result codes.
*
*   RESULT
*       RETURN_OK, RETURN_WARN or RETURN_ERROR. Multiple files retain the
*       most severe result. Every acquired descriptor and lock is released.
*
*   NOTES
*       Uses the running datatypes.library, not a private recognition engine.
*       Does not install descriptors or instantiate datatype objects.
*
****************************************************************************
*/
int main(int argc, char **argv)
{
    ULONG group = 0;
    int list = 0, first = 1, result = RETURN_OK;
    int endoptions = 0;
    struct Library *library;

    if (argc == 2 && !strcmp(argv[1], "-h"))
    {
        puts("usage: dtprobe [-g fourcc] [-l | [--] file ...]");
        return RETURN_OK;
    }
    while (first < argc && argv[first][0] == '-')
    {
        if (!strcmp(argv[first], "--"))
        {
            ++first;
            endoptions = 1;
            break;
        }
        if (!strcmp(argv[first], "-g") && !group && first + 1 < argc &&
            ParseGroup(argv[first + 1], &group))
            first += 2;
        else if (!strcmp(argv[first], "-l") && !list)
        {
            list = 1;
            ++first;
        }
        else
            break;
    }
    if ((list && first != argc) || (!list && first >= argc) ||
        (first < argc && argv[first][0] == '-' && !endoptions))
    {
        fputs("usage: dtprobe [-g fourcc] [-l | [--] file ...]\n", stderr);
        return RETURN_ERROR;
    }

    library = OpenLibrary((CONST_STRPTR)"datatypes.library", 45);
    if (!library)
    {
        fputs("dtprobe: datatypes.library v45 required\n", stderr);
        return RETURN_ERROR;
    }
    printf("datatypes.library %u.%u\n", (unsigned int)library->lib_Version,
           (unsigned int)library->lib_Revision);
    if (library->lib_IdString)
        printf("Library ID: %s\n", (const char *)library->lib_IdString);

    if (list)
    {
        struct Matches matches;
        enum MatchStatus status = CollectMatches(DTST_RAM, NULL, group, &matches);
        result = Report("registered descriptors", DTST_RAM, group, &matches, status);
        ReleaseMatches(&matches);
    }
    else
    {
        int i;
        for (i = first; i < argc; ++i)
        {
            BPTR lock;
            int current = RETURN_ERROR;
            if (CheckSignal(SIGBREAKF_CTRL_C))
            {
                result = RETURN_ERROR;
                break;
            }
            lock = Lock((STRPTR)argv[i], ACCESS_READ);
            if (lock)
            {
                struct Matches matches;
                enum MatchStatus status = CollectMatches(DTST_FILE, (APTR)(IPTR)lock,
                                                         group, &matches);
                current = Report(argv[i], DTST_FILE, group, &matches, status);
                ReleaseMatches(&matches);
                UnLock(lock);
                if (status == MATCH_BREAK)
                {
                    result = RETURN_ERROR;
                    break;
                }
            }
            else
                fprintf(stderr, "dtprobe: cannot lock %s (IoErr=%ld)\n",
                        argv[i], (long)IoErr());
            if (current > result)
                result = current;
        }
    }
    CloseLibrary(library);
    if (fflush(stdout) == EOF || ferror(stdout))
        result = RETURN_ERROR;
    return result;
}
