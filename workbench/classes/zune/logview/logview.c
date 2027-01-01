/* Copyright (C) 2027, The AROS Development Team. All rights reserved. */
#define MUIMASTER_YES_INLINE_STDARG
#include <aros/asmcall.h>
#include <exec/memory.h>
#include <dos/datetime.h>
#include <proto/alib.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/utility.h>
#include <mui/NList_mcc.h>
#include <mui/NListview_mcc.h>
#include <stdio.h>
#include <string.h>
#include "logview_private.h"

/****** LogView.mcc/MUIC_LogView *********************************
*
*   NAME
*       MUIC_LogView
*
*   DESCRIPTION
*       Display a bounded, application-owned-input log in a native Group. The class
*       copies input records and strings; NList borrows the stored records.
*       Call methods in the MUI application task. Do not mutate or dispose
*       the object from synchronous hooks or notifications. The class owns
*       its children. Do not add, remove, or access internal children.
*       Construction fails if the native list classes cannot be created.
*
*/

/****** LogView.mcc/MUIA_LogView_Mode *********************************
*
*   NAME
*       MUIA_LogView_Mode -- [ISG], ULONG
*
*   FUNCTION
*       Select Structured (default) or Stream. Stream displays message text only.
*       Changing the mode rebuilds the view and clears selection.
*
*/

/****** LogView.mcc/MUIA_LogView_MaxEntries *********************************
*
*   NAME
*       MUIA_LogView_MaxEntries -- [ISG], ULONG
*
*   FUNCTION
*       Retain at most this many logical records (1 to 100000; default 1000).
*       Reducing the limit evicts the oldest records.
*
*/

/****** LogView.mcc/MUIA_LogView_MaxBytes *********************************
*
*   NAME
*       MUIA_LogView_MaxBytes -- [ISG], ULONG
*
*   FUNCTION
*       Limit stored row allocation bytes to 1 through 16777216 (default 1048576).
*       Includes row structures and copied strings, not NList or allocator overhead.
*       Reducing the limit evicts the oldest records.
*
*/

/****** LogView.mcc/MUIA_LogView_Entries *********************************
*
*   NAME
*       MUIA_LogView_Entries -- [..G], ULONG
*
*   FUNCTION
*       Number of retained logical records, including filtered and paused records.
*
*/

/****** LogView.mcc/MUIA_LogView_VisibleEntries *********************************
*
*   NAME
*       MUIA_LogView_VisibleEntries -- [..G], ULONG
*
*   FUNCTION
*       Number of records in the current projection, not wrapped display lines.
*
*/

/****** LogView.mcc/MUIA_LogView_DroppedEntries *********************************
*
*   NAME
*       MUIA_LogView_DroppedEntries -- [..G], ULONG
*
*   FUNCTION
*       Count retention evictions since construction, saturating at 0xffffffff.
*       Clear does not reset this counter. Rejected appends are not counted.
*
*/

/****** LogView.mcc/MUIA_LogView_FollowTail *********************************
*
*   NAME
*       MUIA_LogView_FollowTail -- [ISG], BOOL
*
*   FUNCTION
*       Follow new records when the view is already at the bottom (default TRUE).
*       An explicit projection rebuild jumps to the end if enabled.
*       Otherwise retain the first visible logical record, or the next visible
*       retained record if filtered out; fall back to the last visible record.
*
*/

/****** LogView.mcc/MUIA_LogView_Paused *********************************
*
*   NAME
*       MUIA_LogView_Paused -- [ISG], BOOL
*
*   FUNCTION
*       Defer visibility of new records while retaining them (default FALSE).
*       Retention eviction still removes records. Resume rebuilds the projection.
*
*/

/****** LogView.mcc/MUIA_LogView_WordWrap *********************************
*
*   NAME
*       MUIA_LogView_WordWrap -- [ISG], BOOL
*
*   FUNCTION
*       Wrap the message column using NList (default FALSE). Rebuilds the view.
*
*/

/****** LogView.mcc/MUIA_LogView_Format *********************************
*
*   NAME
*       MUIA_LogView_Format -- [ISG], ULONG
*
*   FUNCTION
*       Bitmask of optional Time, Level, Origin columns (default All). The
*       message column is always present. Time displays local-format time of day
*       only; the full DateStamp remains available through GetEntry.
*       Stream ignores the bitmask.
*
*/

/****** LogView.mcc/MUIA_LogView_FilterHook *********************************
*
*   NAME
*       MUIA_LogView_FilterHook -- [ISG], struct Hook *
*
*   FUNCTION
*       Borrow a synchronous filter hook (NULL by default). Object argument is NULL;
*       message is a borrowed const LogViewEntry. Nonzero includes the record.
*       Keep hook and data alive until replacement or disposal.
*
*/

/****** LogView.mcc/MUIA_LogView_SearchText *********************************
*
*   NAME
*       MUIA_LogView_SearchText -- [ISG], CONST_STRPTR
*
*   FUNCTION
*       Copy a case-sensitive substring filter, or NULL to disable. Match message,
*       origin, priority label or numeric priority. Getter borrows the copy
*       until the next successful replacement or object disposal.
*
*/

/****** LogView.mcc/MUIA_LogView_ViewValid *********************************
*
*   NAME
*       MUIA_LogView_ViewValid -- [..G], BOOL
*
*   FUNCTION
*       TRUE when the projection is complete. On insertion failure clear the view
*       but retain model records; reapply an attribute to retry the projection.
*
*/

/****** LogView.mcc/MUIA_LogView_Changed *********************************
*
*   NAME
*       MUIA_LogView_Changed -- [..GN], ULONG
*
*   FUNCTION
*       Sequence counter for accepted appends, clear and successful configuration.
*       Read counters in this notification. Wraps at ULONG maximum.
*
*/

/****** LogView.mcc/MUIM_LogView_Append *********************************
*
*   NAME
*       MUIM_LogView_Append
*
*   FUNCTION
*       Copy one record; return 1 if accepted, otherwise 0. Message is required.
*       Origin and label may be NULL. Text fields are at most 16384 bytes
*       each and must not contain ESC. A rejected record does not evict data.
*       On accepted insertion into the model, check ViewValid separately.
*
*/

/****** LogView.mcc/MUIM_LogView_AppendBatch *********************************
*
*   NAME
*       MUIM_LogView_AppendBatch
*
*   FUNCTION
*       Accept up to Count records from a contiguous input array, in order.
*       Return the accepted prefix length; stop at the first invalid record
*       or allocation failure. Count above 100000 returns zero. Retention
*       can evict earlier accepted records. Keep input strings and records valid
*       independently of retained entries until return. Notifications are coalesced.
*
*/

/****** LogView.mcc/MUIM_LogView_Clear *********************************
*
*   NAME
*       MUIM_LogView_Clear
*
*   FUNCTION
*       Remove all records and clear projection; return TRUE, or FALSE if busy.
*       Keep configuration and the retention eviction counter.
*
*/

/****** LogView.mcc/MUIM_LogView_GetEntry *********************************
*
*   NAME
*       MUIM_LogView_GetEntry
*
*   FUNCTION
*       Copy the record at the zero-based retained index to caller storage.
*       Return TRUE on success; FALSE for invalid index or NULL storage.
*       Returned strings remain borrowed until record eviction, clear or disposal.
*
*/

/****** LogView.mcc/MUIM_LogView_Find *********************************
*
*   NAME
*       MUIM_LogView_Find
*
*   FUNCTION
*       Search retained records from Start (inclusive). Text is a non-NULL
*       NUL-terminated case-sensitive substring. Return retained index or None.
*       Filtering and pause do not affect this search.
*
*/

/****** LogView.mcc/MUIM_LogView_Copy *********************************
*
*   NAME
*       MUIM_LogView_Copy
*
*   FUNCTION
*       Copy selected content or all projected entries to clipboard unit zero
*       through NList. Return TRUE on success, otherwise FALSE.
*
*/

/****** LogView.mcc/MUIM_LogView_Jump *********************************
*
*   NAME
*       MUIM_LogView_Jump
*
*   FUNCTION
*       Request native scrolling to the retained index. Return TRUE if projected
*       and request dispatched, otherwise FALSE. TRUE does not prove a scroll.
*
*/

#define MAX_ENTRIES 100000UL
#define MAX_BYTES (16UL * 1024 * 1024)
#define MAX_TEXT 16384UL

/* Restrict text to bounded strings without MUI escape commands. */
static BOOL textsize(CONST_STRPTR str, ULONG *size)
{
    ULONG n = 0;
    if (str)
        while (str[n])
        {
            if (n == MAX_TEXT || (UBYTE)str[n] == 27)
                return FALSE;
            n++;
        }
    *size = n + 1;
    return TRUE;
}

static struct LogRow *make_row(const struct LogViewEntry *entry, ULONG limit)
{
    ULONG a, b, c, size;
    struct LogRow *row;
    STRPTR p;
    struct DateTime dt;
    if (!entry || !entry->lve_Message ||
        !textsize(entry->lve_Origin, &a) ||
        !textsize(entry->lve_Message, &b) ||
        !textsize(entry->lve_LevelText, &c))
        return NULL;
    size = sizeof(*row) + a + b + c;
    if (size > limit)
        return NULL;
    row = AllocVec(size, MEMF_ANY | MEMF_CLEAR);
    if (!row)
        return NULL;
    row->entry = *entry;
    row->bytes = size;
    p = (STRPTR)(row + 1);
    memcpy(p, entry->lve_Origin ? entry->lve_Origin : (CONST_STRPTR)"", a);
    row->entry.lve_Origin = p;
    p += a;
    memcpy(p, entry->lve_Message, b);
    row->entry.lve_Message = p;
    p += b;
    memcpy(p, entry->lve_LevelText ? entry->lve_LevelText : (CONST_STRPTR)"", c);
    row->entry.lve_LevelText = p;
    snprintf(row->level, sizeof(row->level), "%ld", (long)entry->lve_Level);
    if (entry->lve_HasTime)
    {
        memset(&dt, 0, sizeof(dt));
        dt.dat_Stamp = entry->lve_Time;
        dt.dat_Format = FORMAT_DEF;
        dt.dat_StrTime = row->time;
        if (!DateToStr(&dt))
            row->time[0] = 0;
    }
    return row;
}

AROS_UFH3(IPTR, display_hook,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(char **, columns, A2),
    AROS_UFHA(struct LogRow *, row, A1))
{
    AROS_USERFUNC_INIT
    struct LogView_DATA *d = hook->h_Data;
    ULONG i = 0;
    if (d->mode == MUIV_LogView_Mode_Structured)
    {
        if (d->format & MUIV_LogView_Format_Time)
            columns[i++] = row ? row->time : "";
        if (d->format & MUIV_LogView_Format_Level)
            columns[i++] = row ? (*row->entry.lve_LevelText ?
                (char *)row->entry.lve_LevelText : row->level) : "";
        if (d->format & MUIV_LogView_Format_Origin)
            columns[i++] = row ? (char *)row->entry.lve_Origin : "";
    }
    columns[i] = row ? (char *)row->entry.lve_Message : "";
    return 0;
    AROS_USERFUNC_EXIT
}

static BOOL matches(struct LogRow *r, CONST_STRPTR text)
{
    return !text || !*text || strstr(r->entry.lve_Message, text) ||
        strstr(r->entry.lve_Origin, text) ||
        strstr(r->entry.lve_LevelText, text) || strstr(r->level, text);
}

static LONG position(struct LogView_DATA *d, struct LogRow *r)
{
    LONG p = MUIV_NList_GetPos_Start;
    if (r)
        DoMethod(d->list, MUIM_NList_GetPos, r, &p);
    return p;
}

static void clear_view(struct LogView_DATA *d)
{
    struct LogRow *r;
    DoMethod(d->list, MUIM_NList_Clear);
    for (r = d->head; r; r = r->next)
        r->shown = FALSE;
    d->visible = 0;
}

static ULONG columns_before_message(struct LogView_DATA *d)
{
    ULONG i, n = 0;
    if (d->mode == MUIV_LogView_Mode_Structured)
        for (i = 1; i <= 4; i <<= 1)
            if (d->format & i)
                n++;
    return n;
}

/* Insert a borrowed row; verify the new last payload, not just BOOL. */
static BOOL insert_row(struct LogView_DATA *d, struct LogRow *r)
{
    IPTR count = 0;
    APTR last = NULL;
    if (r->pending || !matches(r, d->search) ||
        (d->filter && !CallHookPkt(d->filter, NULL, &r->entry)))
        return TRUE;
    if (d->wrap)
        DoMethod(d->list, MUIM_NList_InsertSingleWrap, r,
            MUIV_NList_Insert_Bottom, 1UL << columns_before_message(d), ALIGN_LEFT);
    else
        DoMethod(d->list, MUIM_NList_InsertSingle, r, MUIV_NList_Insert_Bottom);
    get(d->list, MUIA_NList_Entries, &count);
    if ((LONG)count > 0)
        DoMethod(d->list, MUIM_NList_GetEntry, (LONG)count - 1, &last);
    if (last != r)
        return FALSE;
    r->shown = TRUE;
    d->visible++;
    return TRUE;
}

static void rebuild(struct LogView_DATA *d)
{
    static const char *formats[] = { "", "BAR,", "BAR,BAR,", "BAR,BAR,BAR," };
    struct LogRow *r, *anchor = NULL, *target = NULL, *last = NULL;
    IPTR first = 0;
    BOOL reached = FALSE;
    if (!d->follow && d->valid)
    {
        get(d->list, MUIA_NList_First, &first);
        if ((LONG)first >= 0)
            DoMethod(d->list, MUIM_NList_GetEntry, (LONG)first, &anchor);
    }
    set(d->list, MUIA_NList_Quiet, TRUE);
    clear_view(d);
    set(d->list, MUIA_NList_Format, formats[columns_before_message(d)]);
    set(d->list, MUIA_NList_TypeSelect, d->mode == MUIV_LogView_Mode_Stream ?
        MUIV_NList_TypeSelect_Char : MUIV_NList_TypeSelect_Line);
    d->valid = TRUE;
    for (r = d->head; r; r = r->next)
        if (!insert_row(d, r))
        {
            clear_view(d);
            d->valid = FALSE;
            break;
        }
    set(d->list, MUIA_NList_Quiet, FALSE);
    if (d->follow && d->valid)
        DoMethod(d->list, MUIM_NList_Jump, MUIV_NList_Jump_Bottom);
    else if (anchor && d->valid)
    {
        for (r = d->head; r; r = r->next)
        {
            if (r == anchor)
                reached = TRUE;
            if (r->shown)
            {
                last = r;
                if (reached && !target)
                    target = r;
            }
        }
        if (!target)
            target = last;
        if (target)
        {
            LONG pos = position(d, target);
            if (pos >= 0)
                set(d->list, MUIA_NList_First, pos);
        }
    }
}

static void evict(struct LogView_DATA *d)
{
    struct LogRow *r = d->head;
    if (r->shown)
    {
        LONG p = position(d, r);
        if (p < 0 || !DoMethod(d->list, MUIM_NList_Remove, p) ||
            position(d, r) >= 0)
        {
            clear_view(d);
            d->valid = FALSE;
        }
        else
            d->visible--;
    }
    d->head = r->next;
    if (!d->head)
        d->tail = NULL;
    d->count--;
    d->bytes -= r->bytes;
    if (d->dropped != MUIV_LogView_None)
        d->dropped++;
    FreeVec(r);
}

static void trim(struct LogView_DATA *d, ULONG incoming)
{
    while (d->head && (d->count >= d->maxEntries ||
        d->bytes > d->maxBytes - incoming))
        evict(d);
}

static void free_rows(struct LogView_DATA *d)
{
    struct LogRow *r;
    while ((r = d->head))
    {
        d->head = r->next;
        FreeVec(r);
    }
    d->tail = NULL;
    d->count = d->bytes = d->visible = 0;
}

static void changed(Object *obj, struct LogView_DATA *d)
{
    d->changed++;
    /* Keep busy set during synchronous notifications. */
    set(obj, MUIA_LogView_Changed, d->changed);
}

static BOOL configure(struct LogView_DATA *d, struct TagItem *tags)
{
    struct TagItem *tag;
    IPTR entries = d->maxEntries, bytes = d->maxBytes, mode = d->mode;
    IPTR format = d->format;
    ULONG n;
    BOOL follow = d->follow, paused = d->paused, wrap = d->wrap;
    BOOL refresh, refilter = FALSE;
    struct Hook *filter = d->filter;
    CONST_STRPTR search = d->search;
    STRPTR copy = NULL;
    struct LogRow *r;
    while ((tag = NextTagItem(&tags)))
        switch (tag->ti_Tag)
        {
            case MUIA_LogView_Mode: mode = tag->ti_Data; break;
            case MUIA_LogView_MaxEntries: entries = tag->ti_Data; break;
            case MUIA_LogView_MaxBytes: bytes = tag->ti_Data; break;
            case MUIA_LogView_Format: format = tag->ti_Data; break;
            case MUIA_LogView_FollowTail: follow = !!tag->ti_Data; break;
            case MUIA_LogView_Paused: paused = !!tag->ti_Data; break;
            case MUIA_LogView_WordWrap: wrap = !!tag->ti_Data; break;
            case MUIA_LogView_FilterHook: filter = (struct Hook *)tag->ti_Data; refilter = TRUE; break;
            case MUIA_LogView_SearchText: search = (CONST_STRPTR)tag->ti_Data; break;
        }
    if (!entries || entries > MAX_ENTRIES || !bytes || bytes > MAX_BYTES ||
        mode > 1 || format > 7 || !textsize(search, &n))
        return FALSE;
    refresh = !d->valid || mode != d->mode || format != d->format ||
        wrap != d->wrap || refilter || search != d->search ||
        (d->paused && !paused);
    if (search != d->search && search)
    {
        copy = AllocVec(n, MEMF_ANY);
        if (!copy)
            return FALSE;
        memcpy(copy, search, n);
    }
    if (search != d->search)
    {
        if (d->search)
            FreeVec(d->search);
        d->search = copy;
    }
    d->maxEntries = entries;
    d->maxBytes = bytes;
    d->mode = mode;
    d->format = format;
    d->follow = follow;
    d->paused = paused;
    d->wrap = wrap;
    d->filter = filter;
    if (!paused)
        for (r = d->head; r; r = r->next)
            r->pending = FALSE;
    while (d->head && (d->count > entries || d->bytes > bytes))
        evict(d);
    if (refresh || !d->valid)
        rebuild(d);
    return TRUE;
}

IPTR LogView__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct LogView_DATA *d;
    Object *view;
    IPTR list = 0;
    obj = (Object *)DoSuperNewTags(cl, obj, NULL, TAG_MORE, (IPTR)msg->ops_AttrList);
    if (!obj)
        return 0;
    d = INST_DATA(cl, obj);
    memset(d, 0, sizeof(*d));
    d->maxEntries = 1000;
    d->maxBytes = 1024UL * 1024;
    d->format = MUIV_LogView_Format_All;
    d->follow = TRUE;
    d->valid = FALSE;
    d->display.h_Entry = (HOOKFUNC)display_hook;
    d->display.h_Data = d;
    view = MUI_NewObject(MUIC_NListview,
        MUIA_NList_DisplayHook, &d->display,
        MUIA_NList_AutoVisible, FALSE,
        MUIA_NList_Input, TRUE,
        MUIA_NList_DragSortable, FALSE,
        MUIA_NList_MultiSelect, MUIV_NList_MultiSelect_Default,
        MUIA_NList_Format, "BAR,BAR,BAR,", TAG_DONE);
    if (!view)
        goto fail;
    get(view, MUIA_NListview_NList, &list);
    d->list = (Object *)list;
    if (!d->list)
    {
        MUI_DisposeObject(view);
        goto fail;
    }
    if (!DoMethod(obj, OM_ADDMEMBER, view))
    {
        d->list = NULL;
        MUI_DisposeObject(view);
        goto fail;
    }
    if (!configure(d, msg->ops_AttrList))
        goto fail;
    return (IPTR)obj;
fail:
    CoerceMethod(cl, obj, OM_DISPOSE);
    return 0;
}

IPTR LogView__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    struct LogView_DATA *d = INST_DATA(cl, obj);
    if (d->list)
        clear_view(d);
    free_rows(d);
    if (d->search)
        FreeVec(d->search);
    return DoSuperMethodA(cl, obj, msg);
}

IPTR LogView__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct LogView_DATA *d = INST_DATA(cl, obj);
    struct TagItem *tags = msg->ops_AttrList, *tag;
    BOOL own = FALSE;
    IPTR result;
    /* Changed is forwarded to Notify without recursively rebuilding. */
    while ((tag = NextTagItem(&tags)))
        if (tag->ti_Tag >= MUIA_LogView_Mode && tag->ti_Tag <= MUIA_LogView_SearchText &&
            !(tag->ti_Tag >= MUIA_LogView_Entries && tag->ti_Tag <= MUIA_LogView_DroppedEntries))
            own = TRUE;
    if (!own)
        return DoSuperMethodA(cl, obj, (Msg)msg);
    if (d->busy)
        return FALSE;
    d->busy = TRUE;
    if (!configure(d, msg->ops_AttrList))
    {
        d->busy = FALSE;
        return FALSE;
    }
    result = DoSuperMethodA(cl, obj, (Msg)msg);
    changed(obj, d);
    d->busy = FALSE;
    return result;
}

IPTR LogView__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    struct LogView_DATA *d = INST_DATA(cl, obj);
    IPTR v;
    switch (msg->opg_AttrID)
    {
        case MUIA_LogView_Mode: v = d->mode; break;
        case MUIA_LogView_MaxEntries: v = d->maxEntries; break;
        case MUIA_LogView_MaxBytes: v = d->maxBytes; break;
        case MUIA_LogView_Entries: v = d->count; break;
        case MUIA_LogView_VisibleEntries: v = d->visible; break;
        case MUIA_LogView_DroppedEntries: v = d->dropped; break;
        case MUIA_LogView_FollowTail: v = d->follow; break;
        case MUIA_LogView_Paused: v = d->paused; break;
        case MUIA_LogView_WordWrap: v = d->wrap; break;
        case MUIA_LogView_Format: v = d->format; break;
        case MUIA_LogView_FilterHook: v = (IPTR)d->filter; break;
        case MUIA_LogView_SearchText: v = (IPTR)d->search; break;
        case MUIA_LogView_ViewValid: v = d->valid; break;
        case MUIA_LogView_Changed: v = d->changed; break;
        case MUIA_Version: v = 0; break;
        case MUIA_Revision: v = 2; break;
        default: return DoSuperMethodA(cl, obj, (Msg)msg);
    }
    *msg->opg_Storage = v;
    return TRUE;
}

static ULONG append(Object *obj, struct LogView_DATA *d,
    const struct LogViewEntry *entries, ULONG count)
{
    ULONG i;
    IPTR first = 0, visible = 0, lines = 0;
    BOOL tail;
    if (d->busy || !entries || count > MAX_ENTRIES)
        return 0;
    d->busy = TRUE;
    get(d->list, MUIA_NList_First, &first);
    get(d->list, MUIA_NList_Visible, &visible);
    get(d->list, MUIA_NList_Entries, &lines);
    tail = d->follow && (lines == 0 || (LONG)visible < 0 || ((LONG)visible > 0 &&
        (LONG)first >= (LONG)lines - (LONG)visible));
    set(d->list, MUIA_NList_Quiet, TRUE);
    for (i = 0; i < count; i++)
    {
        struct LogRow *r = make_row(entries + i, d->maxBytes);
        if (!r)
            break;
        trim(d, r->bytes);
        r->pending = d->paused;
        if (d->tail)
            d->tail->next = r;
        else
            d->head = r;
        d->tail = r;
        d->count++;
        d->bytes += r->bytes;
        if (d->valid && !insert_row(d, r))
        {
            clear_view(d);
            d->valid = FALSE;
        }
    }
    set(d->list, MUIA_NList_Quiet, FALSE);
    if (tail && !d->paused && d->valid)
        DoMethod(d->list, MUIM_NList_Jump, MUIV_NList_Jump_Bottom);
    if (i)
        changed(obj, d);
    d->busy = FALSE;
    return i;
}

IPTR LogView__MUIM_LogView_Append(Class *cl, Object *obj, struct MUIP_LogView_Append *msg)
{
    return append(obj, INST_DATA(cl, obj), msg->Entry, 1);
}

IPTR LogView__MUIM_LogView_AppendBatch(Class *cl, Object *obj, struct MUIP_LogView_AppendBatch *msg)
{
    return append(obj, INST_DATA(cl, obj), msg->Entries, msg->Count);
}

IPTR LogView__MUIM_LogView_Clear(Class *cl, Object *obj, struct MUIP_LogView_Clear *msg)
{
    struct LogView_DATA *d = INST_DATA(cl, obj);
    (void)msg;
    if (d->busy)
        return FALSE;
    d->busy = TRUE;
    clear_view(d);
    free_rows(d);
    d->valid = TRUE;
    changed(obj, d);
    d->busy = FALSE;
    return TRUE;
}

static struct LogRow *row_at(struct LogView_DATA *d, ULONG index)
{
    struct LogRow *r = d->head;
    while (r && index--)
        r = r->next;
    return r;
}

IPTR LogView__MUIM_LogView_GetEntry(Class *cl, Object *obj, struct MUIP_LogView_GetEntry *msg)
{
    struct LogRow *r = row_at(INST_DATA(cl, obj), msg->Index);
    if (!r || !msg->Entry)
        return FALSE;
    *msg->Entry = r->entry;
    return TRUE;
}

IPTR LogView__MUIM_LogView_Find(Class *cl, Object *obj, struct MUIP_LogView_Find *msg)
{
    struct LogView_DATA *d = INST_DATA(cl, obj);
    struct LogRow *r = row_at(d, msg->Start);
    ULONG i = msg->Start;
    if (!msg->Text)
        return MUIV_LogView_None;
    for (; r; r = r->next, i++)
        if (matches(r, msg->Text))
            return i;
    return MUIV_LogView_None;
}

IPTR LogView__MUIM_LogView_Copy(Class *cl, Object *obj, struct MUIP_LogView_Copy *msg)
{
    struct LogView_DATA *d = INST_DATA(cl, obj);
    if (d->busy || !d->valid || msg->Mode > MUIV_LogView_Copy_All)
        return 0;
    return DoMethod(d->list, MUIM_NList_CopyToClip,
        msg->Mode == MUIV_LogView_Copy_All ? MUIV_NList_CopyToClip_All :
        MUIV_NList_CopyToClip_Selected, 0, NULL, NULL) == MUIV_NLCT_Success;
}

IPTR LogView__MUIM_LogView_Jump(Class *cl, Object *obj, struct MUIP_LogView_Jump *msg)
{
    struct LogView_DATA *d = INST_DATA(cl, obj);
    LONG p = position(d, row_at(d, msg->Index));
    if (d->busy || !d->valid || p < 0)
        return FALSE;
    DoMethod(d->list, MUIM_NList_Jump, p);
    return TRUE;
}
