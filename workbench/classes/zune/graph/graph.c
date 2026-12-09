/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.
*/

/****** Graph.mcc/MUIC_Graph ************
*
*   NAME
*       MUIC_Graph
*
*   SUPERCLASS
*       Area.mui
*
*   DESCRIPTION
*       Display one or more sampled value series with filled plots, grid
*       divisions, and optional centered information text. Sampling uses
*       caller-supplied hooks and an Application timer handler. The source
*       configuration declares version 0.9.
*       Defaults are ValueCeiling 100, ValueStep 10, PeriodCeiling 10000
*       milliseconds, PeriodStep 1000 milliseconds, and a stored PeriodInterval
*       of 1000 milliseconds. Periodic sampling is initially disabled. One
*       source record is requested at construction, but no sample capacity is
*       allocated by default. Configure valid sample storage and sources before
*       displaying or sampling; a default object is not a ready-to-draw graph.
*       The constructor supplies four-pixel inner margins, initializes its
*       state, then applies caller attributes through OM_SET. Tag order matters.
*       Setup registers an enabled timer; Cleanup removes it. Hide releases
*       display pens but does not stop sampling. Timer delivery follows
*       Application event processing, not elapsed wall-clock measurement.
*       The class owns source records, sample arrays, and copied
*       information-text lines. Hooks and RGB source arrays are borrowed.
*       Complete Hide/Cleanup before disposal; disposal frees data but does not
*       independently remove the timer or release shown-screen pens.
*
*   NOTES
*       Use positive, representable period/value scales and steps. Keep sample
*       counts, source counts, values, and display dimensions within the integer
*       ranges used by drawing. Values are not clamped to ValueCeiling.
*       Minimum/default sizes are derived from ceiling/step ratios; scale
*       changes do not themselves request relayout.
*       Adding sources keeps existing borrowed handles stable. A handle is
*       invalid after object disposal. Callback code must not dispose the
*       graph or change source/storage structure during sampling.
*       OM_SET returns the number of recognized tags plus the superclass result,
*       not a reliable success indicator. Source creation, sample allocation,
*       information-text allocation, pen acquisition, and drawing failures do
*       not share a checked error-reporting contract.
*
*   BUGS
*       ManualRefresh does not dynamically add or remove the redraw
*       notification installed during construction.
*       Drawing assumes usable source arrays and scale divisors and can access
*       samples even before a successful read. Unhooked sources are not
*       automatically populated. The information-text parser dereferences
*       allocation results without checking them.
*       Pen handling has lifecycle limits: source pen numbers are not reset on
*       Hide, and equal line/fill pen numbers share a release path regardless of
*       how reservations were acquired. SetSourceAttrib's FillPenSrc case writes
*       the line-pen field instead of the fill RGB pointer. These are existing
*       implementation limits, not supported alternate behaviors.
*
*/
/****** Graph.mcc/MUIA_Graph_InfoText ************
*
*   NAME
*       MUIA_Graph_InfoText
*
*   FUNCTION
*       Replace the centered text drawn over the graph.
*
*   INPUTS
*       Initialize, set; CONST_STRPTR to a readable NUL-terminated string, or
*       NULL. Default NULL. No local getter.
*
*   NOTES
*       The parser first frees all old text nodes, then copies text into
*       per-line allocations. NULL clears the text; source storage is not
*       retained. Empty strings and consecutive or trailing newlines do not have
*       a consistent blank-line layout contract. This uses graphics Text, not
*       MUI text escape processing.
*       Setting while shown requests an update redraw. Allocation failure is
*       unchecked and previous text is not restored. Use bounded
*       application-owned text. The original pointer is forwarded in the
*       attribute tag; a notification recipient must not assume it points to
*       retained line storage.
*
*/
/****** Graph.mcc/MUIA_Graph_EntryCount ************
*
*   NAME
*       MUIA_Graph_EntryCount
*
*   FUNCTION
*       Set or query the number of history slots per source.
*
*   INPUTS
*       Initialize, set, get; IPTR. Initially zero.
*
*   NOTES
*       Positive values resize every source transactionally and enable
*       fixed-length history. Existing recent samples are retained up to
*       the new capacity. A failed allocation preserves the old capacity
*       and arrays. Zero disables fixed-length mode without deleting the
*       existing storage or sample history. In nonfixed mode a sampling
*       tick grows history as required. The getter reports capacity, not
*       the number of valid recorded samples. Reset clears recorded values.
*
*/
/****** Graph.mcc/MUIA_Graph_Aggregate ************
*
*   NAME
*       MUIA_Graph_Aggregate
*
*   FUNCTION
*       Toggle the combined mean-value plot.
*
*   INPUTS
*       Initialize, set; BOOL. Default FALSE. No local getter.
*
*   NOTES
*       FALSE plots each source separately. TRUE plots one series whose
*       sampled values are the integer arithmetic mean of the available
*       source records at each time index. It does not sum measurements,
*       alter source histories, or change the sampling callbacks. The
*       combined series uses source zero's plot and fill pens. Toggling
*       requests a redraw while the graph is shown.
*
*/
/****** Graph.mcc/MUIA_Graph_PeriodCeiling ************
*
*   NAME
*       MUIA_Graph_PeriodCeiling
*
*   FUNCTION
*       Set the visible horizontal period in milliseconds.
*
*   INPUTS
*       Initialize, set; positive IPTR. Default 10000 ms.
*       No Graph-specific getter.
*
*   NOTES
*       Zero is ignored. In periodic mode this setter attempts to resize
*       history from the new period and current sample interval before
*       storing the new period. A resize failure preserves the old period.
*       In manual mode it changes only the period. Scale changes request
*       redraw while shown, but do not themselves request MUI relayout.
*
*/
/****** Graph.mcc/MUIA_Graph_PeriodStep ************
*
*   NAME
*       MUIA_Graph_PeriodStep
*
*   FUNCTION
*       Set the horizontal grid and tick-step value.
*
*   INPUTS
*       Initialize, set; IPTR milliseconds, default 1000. No local getter.
*
*   NOTES
*       Measurement divides PeriodCeiling by this value; drawing uses it for
*       vertical divisions. Timer adds the stored interval to its tick counter
*       and subtracts PeriodStep once only when the result is greater than
*       PeriodStep. This is not a general modulo reduction or a wall-clock
*       timestamp.
*       Use a positive value and suitable scale ratios. The setter does not
*       validate divisors or request redraw or relayout. Changing PeriodStep
*       does not change the Application timer interval or sample capacity.
*
*/
/****** Graph.mcc/MUIA_Graph_PeriodInterval ************
*
*   NAME
*       MUIA_Graph_PeriodInterval
*
*   FUNCTION
*       Enable periodic sampling with the specified interval, or disable it.
*
*   INPUTS
*       Initialize, set, get; IPTR milliseconds. Initial stored interval 1000,
*       but periodic mode initially disabled. Zero disables periodic mode.
*
*   NOTES
*       A nonzero value enables periodic mode, assigns the timer-node interval,
*       and sets EntryCount to the integer quotient PeriodCeiling/interval. If
*       already set up and not registered, it adds the Application handler.
*       Configure a ceiling and interval that yield a positive, usable capacity.
*       Zero removes an active handler while set up and clears periodic mode,
*       but preserves the stored interval. Get therefore returns the previous
*       interval after disabling; it does not report whether sampling is
*       enabled.
*       Changing a nonzero interval while already registered edits the node
*       without removing and re-adding it. No rescheduling guarantee is
*       provided. EntryCount updates are nested attribute sets and can notify
*       separately. Disabling does not clear samples or reset the write
*       position.
*
*/
/****** Graph.mcc/MUIA_Graph_ValueCeiling ************
*
*   NAME
*       MUIA_Graph_ValueCeiling
*
*   FUNCTION
*       Set the value represented by the full graph height.
*
*   INPUTS
*       Initialize, set, get; IPTR, default 100.
*
*   NOTES
*       Drawing scales samples by object height divided by this ceiling;
*       measurement divides it by ValueStep. Supply a positive ceiling and
*       values appropriate to that scale. No clamping, auto-ranging, or
*       validation occurs.
*       The getter returns the stored ceiling. Setting it alone requests neither
*       redraw nor relayout; the next draw uses the new scale. Large
*       intermediate products and coordinates are not protected against
*       overflow.
*
*/
/****** Graph.mcc/MUIA_Graph_ValueStep ************
*
*   NAME
*       MUIA_Graph_ValueStep
*
*   FUNCTION
*       Set the spacing of horizontal value divisions.
*
*   INPUTS
*       Initialize, set; IPTR, default 10. No local getter.
*
*   NOTES
*       Measurement derives minimum/default height from ValueCeiling/ValueStep.
*       Drawing derives grid spacing from object height times ValueStep divided
*       by ValueCeiling, with a two-pixel lower bound. Supply a positive step
*       and representable ratios.
*       This does not round incoming samples or alter stored values. No redraw
*       or relayout is requested by the setter alone.
*
*/
/****** Graph.mcc/MUIA_Graph_ManualRefresh ************
*
*   NAME
*       MUIA_Graph_ManualRefresh
*
*   FUNCTION
*       Choose whether construction installs the automatic tick-redraw
*       notification.
*
*   INPUTS
*       Initialize, set; BOOL, default FALSE. No local getter.
*
*   NOTES
*       At the end of construction, FALSE causes a notification on
*       PeriodicTick=TRUE to call an internal redraw hook. TRUE skips
*       installation. The flag is writable later, but setting it does not add or
*       remove that notification. Choose the mode at construction.
*       Manual refresh does not disable sampling. Request drawing through the
*       normal MUI redraw mechanism when needed. InfoText changes can still
*       request redraw directly while shown.
*
*/
/****** Graph.mcc/MUIA_Graph_PeriodicTick ************
*
*   NAME
*       MUIA_Graph_PeriodicTick
*
*   FUNCTION
*       Provide an attribute notification trigger after periodic sampling.
*
*   INPUTS
*       Notification/set tag with BOOL. No stored value or local getter.
*
*   NOTES
*       Timer sends TRUE after its periodic sampling pass. The setter only
*       counts this recognized tag and forwards it; manually setting it does not
*       sample data. The constructor normally installs a TRUE-triggered redraw
*       notification unless ManualRefresh was TRUE.
*       A tick notification is not evidence that every hook supplied a value or
*       that storage allocation succeeded. Zero sources still permits the
*       trigger while periodic mode is enabled. There is no separate accumulated
*       tick count exposed by this attribute.
*
*/
/****** Graph.mcc/MUIM_Graph_GetSourceHandle ************
*
*   NAME
*       MUIM_Graph_GetSourceHandle
*
*   FUNCTION
*       Return a borrowed source record handle, creating sources if needed.
*
*   INPUTS
*       SourceNo: ULONG zero-based source index.
*
*   RESULT
*       Nonzero pointer to the source record, or zero on failure.
*
*   NOTES
*       New records and their history are zero-initialized. Source-array
*       growth is transactional; existing returned handles remain valid
*       when other sources are added. A handle remains owned by the graph
*       and is invalid after object disposal. Do not store handles across
*       object lifetimes or pass them to another graph instance.
*
*/
/****** Graph.mcc/MUIM_Graph_SetSourceAttrib ************
*
*   NAME
*       MUIM_Graph_SetSourceAttrib
*
*   SYNOPSIS
*       IPTR result = DoMethod(obj, MUIM_Graph_SetSourceAttrib, handle, attrib,
*       value);
*
*   FUNCTION
*       Assign a read hook or pen setting to an existing source record.
*
*   INPUTS
*       handle - Current source handle belonging to this object; other handles rejected.
*       attrib - One of MUIV_Graph_Source_ReadHook, PenSrc, Pen, FillPenSrc, or
*       FillPen.
*       value - IPTR interpreted according to attrib.
*
*   RESULT
*       Always zero, including unknown selectors or rejected handles. Pen
*       acquisition status is not returned.
*
*   NOTES
*       ReadHook stores a borrowed struct Hook pointer; NULL disables reading
*       that source. Timer calls it synchronously with the destination IPTR
*       sample slot as the hook object and hook->h_Data as the message. Write
*       the sample through that destination; the hook return value is ignored.
*       Keep the hook and its data valid, and do not retain the sample-slot
*       pointer or reconfigure/dispose the graph during the callback.
*       PenSrc stores a borrowed pointer to three ULONG RGB components used by
*       Show for the line pen. Each component ranges from zero to 0xffffffff.
*       The array must remain valid across relevant Show calls. Setting it does
*       not immediately reacquire a pen or redraw.
*       Pen and FillPen replace stored WORD pen numbers. If the previous
*       pen number is not -1, release it against the current screen
*       colormap before assigning the replacement. Supply an
*       appropriate acquired reservation for that same screen; the class
*       releases retained pen numbers during Hide. This is not a
*       borrowed-color-index API. These setters require usable screen state when
*       releasing an old pen.
*       FillPenSrc is incorrectly implemented: it assigns the value to the
*       line-pen field instead of the fill RGB source pointer, without releasing
*       the previous line pen. Do not use it to provide RGB storage. No public
*       working fill-RGB-source assignment is implemented here.
*       Hide does not reset source pen fields, and equal line/fill numbers are
*       not released independently. Do not infer arbitrary repeated assignment
*       or lifecycle safety from these low-level selectors. No setter here
*       requests redraw.
*
*/
/****** Graph.mcc/MUIM_Graph_Reset ************
*
*   NAME
*       MUIM_Graph_Reset
*
*   FUNCTION
*       Clear recorded measurements without changing source configuration.
*
*   INPUTS
*       No method-specific arguments.
*
*   NOTES
*       Clears every source's sample storage, the valid-sample count and
*       grid-phase tick counter. Configured sources, pens, capacity and
*       timer settings remain in place. A shown graph is redrawn. Return
*       value is zero; callers must not interpret it as a Boolean result.
*
*/
/****** Graph.mcc/MUIM_Graph_Timer ************
*
*   NAME
*       MUIM_Graph_Timer
*
*   SYNOPSIS
*       IPTR result = DoMethod(obj, MUIM_Graph_Timer);
*
*   FUNCTION
*       Advance the internal tick phase and, when periodic mode is enabled,
*       sample each hooked source.
*
*   INPUTS
*       obj - Live Graph with valid configured source storage and hooks. No
*       payload arguments.
*
*   RESULT
*       Always zero; sampling and allocation failures are not returned.
*
*   NOTES
*       Add the stored interval to the internal tick counter and subtract
*       PeriodStep once when exceeded. When periodic mode is disabled, stop
*       after that phase update. Manual invocation does not bypass the mode
*       check or measure elapsed time.
*       In periodic mode, shift full fixed histories or grow nonfixed hooked
*       sources as needed, then call each read hook with its destination sample
*       slot and h_Data. Increment the common write position once per pass, not
*       once per hook. Unhooked sources are skipped but still share that
*       position and are still drawn.
*       Send PeriodicTick=TRUE after the pass. Hooks must write a valid sample
*       synchronously. No locking, deferred callback queue, source-lifetime
*       guard, or checked allocation rollback is supplied. Use through the
*       Application GUI lifecycle and do not mutate graph storage during
*       callbacks.
*
*/

#define DEBUG 0
#include <aros/debug.h>

#define MUIMASTER_YES_INLINE_STDARG

#include <exec/types.h>
#include <utility/date.h>

#include <aros/asmcall.h>

#include <proto/alib.h>
#include <proto/muimaster.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/timer.h>

#include <graphics/gfxmacros.h>
#include <cybergraphx/cybergraphics.h>

#include <string.h>
#include <stdio.h>
#include <math.h>

#include "graph.h"
#include "graph_intern.h"

/* Individual source records never move: a returned handle survives growth. */
IPTR Graph__UpdateSourceArray(struct Graph_DATA *data, IPTR count)
{
    struct Graph_SourceDATA **newSources;
    IPTR i;

    if (count <= data->graph_SourceCount)
        return (IPTR)data->graph_Sources;
    if (count > ((IPTR)-1) / sizeof(*newSources))
        return 0;

    newSources = AllocMem(count * sizeof(*newSources), MEMF_ANY | MEMF_CLEAR);
    if (!newSources)
        return 0;
    if (data->graph_Sources)
        CopyMem(data->graph_Sources, newSources,
                data->graph_SourceCount * sizeof(*newSources));

    for (i = data->graph_SourceCount; i < count; i++)
    {
        newSources[i] = AllocMem(sizeof(**newSources), MEMF_ANY | MEMF_CLEAR);
        if (!newSources[i])
            break;
        newSources[i]->gs_PlotPen = -1;
        newSources[i]->gs_PlotFillPen = -1;
        if (data->graph_EntryCount)
        {
            newSources[i]->gs_Entries = AllocMem(
                data->graph_EntryCount * sizeof(IPTR), MEMF_ANY | MEMF_CLEAR);
            if (!newSources[i]->gs_Entries)
            {
                FreeMem(newSources[i], sizeof(**newSources));
                break;
            }
        }
    }
    if (i != count)
    {
        while (i > data->graph_SourceCount)
        {
            --i;
            if (newSources[i]->gs_Entries)
                FreeMem(newSources[i]->gs_Entries,
                        data->graph_EntryCount * sizeof(IPTR));
            FreeMem(newSources[i], sizeof(**newSources));
        }
        FreeMem(newSources, count * sizeof(*newSources));
        return 0;
    }

    if (data->graph_Sources)
        FreeMem(data->graph_Sources,
                data->graph_SourceCount * sizeof(*newSources));
    data->graph_Sources = newSources;
    data->graph_SourceCount = count;
    return (IPTR)newSources;
}

/* For count greater than the shared recorded capacity, select sourceNo and
 * allocate a larger array. Copy and free the old array using the shared
 * capacity, then install the replacement if allocation succeeded. New tail
 * bytes are uninitialized. Return the source record even on allocation
 * failure, or NULL when no growth was requested. Do not change shared
 * capacity here.
 */
IPTR Graph__UpdateSourceEntries(struct Graph_DATA *data, IPTR sourceNo, IPTR count)
{
    struct Graph_SourceDATA *dataSource = NULL;

    D(bug("[Graph] %s(%d:%d)\n", __func__, sourceNo, count);)

    if (count > data->graph_EntryCount)
    {
        IPTR *newEntries;

        dataSource = data->graph_Sources[sourceNo];

        newEntries =  AllocMem(sizeof(IPTR) * count, MEMF_ANY);
        if (newEntries)
        {
            if (dataSource->gs_Entries)
            {
                CopyMem(dataSource->gs_Entries, newEntries, sizeof(IPTR) * data->graph_EntryCount);
                FreeMem(dataSource->gs_Entries, sizeof(IPTR) * data->graph_EntryCount);
            }
            dataSource->gs_Entries = newEntries;
        }
    }

    return (IPTR)dataSource;
}

/* Replace every source's sample storage before changing the shared capacity. */
BOOL Graph__ResizeEntries(struct Graph_DATA *data, IPTR count)
{
    IPTR **arrays;
    IPTR oldValid, copyCount, start, i;

    if (count == data->graph_EntryCount)
        return TRUE;
    if (!count || count > ((IPTR)-1) / sizeof(IPTR) ||
        !data->graph_SourceCount ||
        data->graph_SourceCount > ((IPTR)-1) / sizeof(*arrays))
        return FALSE;

    arrays = AllocMem(data->graph_SourceCount * sizeof(*arrays), MEMF_ANY | MEMF_CLEAR);
    if (!arrays)
        return FALSE;

    oldValid = data->graph_EntryPtr;
    if (oldValid > data->graph_EntryCount)
        oldValid = data->graph_EntryCount;
    copyCount = oldValid < count ? oldValid : count;
    start = oldValid - copyCount;
    for (i = 0; i < data->graph_SourceCount; i++)
    {
        arrays[i] = AllocMem(count * sizeof(IPTR), MEMF_ANY | MEMF_CLEAR);
        if (!arrays[i])
            break;
        if (data->graph_Sources[i]->gs_Entries && copyCount)
            CopyMem(data->graph_Sources[i]->gs_Entries + start,
                    arrays[i], copyCount * sizeof(IPTR));
    }
    if (i != data->graph_SourceCount)
    {
        while (i > 0)
            FreeMem(arrays[--i], count * sizeof(IPTR));
        FreeMem(arrays, data->graph_SourceCount * sizeof(*arrays));
        return FALSE;
    }

    for (i = 0; i < data->graph_SourceCount; i++)
    {
        if (data->graph_Sources[i]->gs_Entries)
            FreeMem(data->graph_Sources[i]->gs_Entries,
                    data->graph_EntryCount * sizeof(IPTR));
        data->graph_Sources[i]->gs_Entries = arrays[i];
    }
    FreeMem(arrays, data->graph_SourceCount * sizeof(*arrays));
    data->graph_EntryCount = count;
    data->graph_EntryPtr = copyCount;
    return TRUE;
}

/* Remove and free every owned information-text node, resetting the stored
 * line count to zero. Require an initialized list in a live instance. No
 * caller string is freed and no redraw or error result is produced.
 */
void Graph__FreeInfoText(Class *cl, Object *obj)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);
    struct Node *infoLine, *tmp;

    D(bug("[Graph] %s()\n", __func__);)

    ForeachNodeSafe(&data->graph_InfoText, infoLine, tmp)
    {
        D(bug("[Graph] %s: Deleting old infotext line @ 0x%p - '%s'\n", __func__, infoLine, infoLine->ln_Name);)
        Remove(infoLine);
        FreeVec(infoLine);
    }
    data->graph_ITHeight = 0;
}

/* Discard prior information text, then allocate and copy delimited
 * fragments of a readable NUL-terminated input. NULL leaves an empty list.
 * Terminator handling can add empty nodes and consecutive newlines are not
 * consistently split as blank lines. Allocation results are unchecked.
 * Return the stored node count; no rollback or reliable allocation error is
 * provided.
 */
IPTR Graph__ParseInfoText(Class *cl, Object *obj, char *infoTxt)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);

    int i, srcLen, start = 0;
    struct Node *infoLine;

    D(bug("[Graph] %s(0x%p)\n", __func__, infoTxt);)

    Graph__FreeInfoText(cl, obj);

    if (infoTxt)
    {
        srcLen = strlen(infoTxt);

        for (i = 0; i < (srcLen + 1); i ++)
        {
            if (((i - start) > 0) && (infoTxt[i] == '\n') || (infoTxt[i] == '\0'))
            {
                infoLine = (struct Node *)AllocVec(sizeof(struct Node) + 1 + (i - start), MEMF_ANY|MEMF_CLEAR);
                infoLine->ln_Name = (char *)&infoLine[1];

                CopyMem(&infoTxt[start], infoLine->ln_Name, (i - start));

                D(bug("[Graph] %s: New infotext line @ 0x%p - '%s'\n", __func__, infoLine, infoLine->ln_Name);)
                AddTail(&data->graph_InfoText, infoLine);

                data->graph_ITHeight += 1;
                start = i + 1;
            }
        }
    }
    D(bug("[Graph] %s: InfoText>  %d lines\n", __func__, data->graph_ITHeight);)
    return data->graph_ITHeight;
}

/* The exact average, without overflowing IPTR while summing sources. */
static IPTR Graph__SampleAt(struct Graph_DATA *data, IPTR sourceNo, IPTR index)
{
    IPTR value = 0, remaining = 0, i, count;

    if (!(data->graph_Flags & GRAPHF_AGGR))
    {
        struct Graph_SourceDATA *source = data->graph_Sources[sourceNo];
        return source->gs_Entries ? source->gs_Entries[index] : 0;
    }
    count = data->graph_SourceCount;
    if (!count)
        return 0;
    for (i = 0; i < count; i++)
    {
        struct Graph_SourceDATA *source = data->graph_Sources[i];
        IPTR sample = source->gs_Entries ? source->gs_Entries[index] : 0;
        IPTR fraction = sample % count;
        value += sample / count;
        if (remaining >= count - fraction)
        {
            value++;
            remaining -= count - fraction;
        }
        else
            remaining += fraction;
    }
    return value;
}

/* Clamp first, then scale: width * raw_sample may overflow on i386. */
static LONG Graph__SampleY(const struct Graph_DATA *data,
                           LONG height, IPTR value)
{
    if (value >= data->graph_ValCeiling)
        return height;
    return (LONG)(((double)value * height) / data->graph_ValCeiling);
}

/* Persist area work buffers across redraws and change them atomically. */
static BOOL Graph__EnsureFillBuffers(struct Graph_DATA *data,
                                    ULONG width, ULONG height, IPTR vectors)
{
    IPTR bytes, vectorBytes;
    APTR newTmp = data->graph_FillTmp, newVectors = data->graph_FillVectors;

    /* AROS InitArea takes a signed WORD MaxVectors (up to 32767). */
    if (!width || !height || !vectors || vectors > 32767)
        return FALSE;
    /* RASSIZE expands width to a 16-pixel boundary before multiplying.
     * Avoid an overflowing macro expression on the 32-bit target. */
    if (width > ((ULONG)-1) - 15 ||
        height > ((ULONG)-1) / (width + 15))
        return FALSE;
    bytes = RASSIZE(width, height);
    vectorBytes = vectors * 5;
    if (!bytes)
        return FALSE;

    if (bytes > data->graph_FillTmpBytes)
    {
        newTmp = AllocMem(bytes, MEMF_CHIP | MEMF_CLEAR);
        if (!newTmp)
            return FALSE;
    }
    if (vectorBytes > data->graph_FillVectorBytes)
    {
        newVectors = AllocVec(vectorBytes, MEMF_ANY | MEMF_CLEAR);
        if (!newVectors)
        {
            if (newTmp != data->graph_FillTmp)
                FreeMem(newTmp, bytes);
            return FALSE;
        }
    }

    if (newTmp != data->graph_FillTmp)
    {
        if (data->graph_FillTmp)
            FreeMem(data->graph_FillTmp, data->graph_FillTmpBytes);
        data->graph_FillTmp = newTmp;
        data->graph_FillTmpBytes = bytes;
    }
    if (newVectors != data->graph_FillVectors)
    {
        if (data->graph_FillVectors)
            FreeVec(data->graph_FillVectors);
        data->graph_FillVectors = newVectors;
        data->graph_FillVectorBytes = vectorBytes;
    }
    return TRUE;
}

static void Graph__ClearEntries(struct Graph_DATA *data)
{
    IPTR i;
    data->graph_EntryPtr = 0;
    data->graph_Tick = 0;
    for (i = 0; i < data->graph_SourceCount; i++)
        if (data->graph_Sources[i]->gs_Entries && data->graph_EntryCount)
            memset(data->graph_Sources[i]->gs_Entries, 0,
                   data->graph_EntryCount * sizeof(IPTR));
}

/* Receive the installed PeriodicTick notification through the AROS hook ABI
 * and request MADF_DRAWUPDATE for the supplied object. Ignore hook and
 * message arguments. No sampling, allocation, or manual-refresh flag test
 * occurs here; callback lifetime follows the object notification.
 */
AROS_UFH3(
    void, Graph__HookFunc_DrawUpdateFunc,
    AROS_UFHA(struct Hook *,    hook,   A0),
    AROS_UFHA(Object *,           obj,    A2),
    AROS_UFHA(APTR,             param,  A1)
)
{
    AROS_USERFUNC_INIT

    D(bug("[Graph] %s(0x%p)\n", __func__, obj));

    MUI_Redraw(obj, MADF_DRAWUPDATE);

    AROS_USERFUNC_EXIT
}

/*** Methods ****************************************************************/
/* Create the superclass with default inner margins, initialize
 * text/state/pens, request source zero, and initialize timer defaults with
 * periodic mode off. Apply the original tags through SetAttrsA. Install the
 * tick redraw hook only if automatic refresh is selected at that moment.
 * Return superclass object or NULL; subordinate allocation failures are not
 * comprehensively checked.
 */
IPTR Graph__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct Graph_DATA *data;

    D(bug("[Graph] %s()\n", __func__);)

    obj = (Object *) DoSuperNewTags
    (
        cl, obj, NULL,
    
        MUIA_InnerLeft,   4,
        MUIA_InnerTop,    4,
        MUIA_InnerRight,  4,
        MUIA_InnerBottom, 4,
        
        TAG_MORE, (IPTR) msg->ops_AttrList
    );

    if (obj)
    {
        data = INST_DATA(cl, obj);

        NEWLIST(&data->graph_InfoText);
        data->graph_ITHeight = 0;

        data->graph_RastPort = NULL;

        data->graph_Flags =  (GRAPHF_CLEAR | GRAPHF_REDRAWUPDATE | GRAPHF_DRAWAXIS | GRAPHF_DRAWSEGS);
        data->graph_Flags |= GRAPHF_FILL;

        data->graph_BackPen = -1;
        data->graph_AxisPen = -1;
        data->graph_SegmentPen = -1;

        /* Do not instantiate an object without source storage. */
        if (!Graph__UpdateSourceArray(data, 1))
        {
            MUI_DisposeObject(obj);
            return 0;
        }

        data->graph_IHN.ihn_Flags  = MUIIHNF_TIMER;
        data->graph_IHN.ihn_Method = MUIM_Graph_Timer;
        data->graph_IHN.ihn_Object = obj;
        data->graph_IHN.ihn_Millis = 1000;

        data->graph_PeriodCeiling = data->graph_IHN.ihn_Millis * 10;
        data->graph_PeriodStepping = data->graph_IHN.ihn_Millis;

        data->graph_ValCeiling = 100;
        data->graph_ValStepping = 10;

        SetAttrsA(obj, msg->ops_AttrList);

        if (data->graph_Flags & GRAPHF_REDRAWUPDATE)
        {
            D(bug("[Graph] %s: Configuring notification ... \n", __func__);)
            data->graph_DrawUpdateHook.h_Entry = ( HOOKFUNC )Graph__HookFunc_DrawUpdateFunc;
            DoMethod
              (
                obj, MUIM_Notify, MUIA_Graph_PeriodicTick, TRUE,
                (IPTR) obj, 3,
                MUIM_CallHook, &data->graph_DrawUpdateHook, (IPTR)NULL
              );
        }
    }

    return (IPTR)obj;
}

/* Release individually-owned source records after the normal Hide/Cleanup lifecycle. */
IPTR Graph__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);
    IPTR i;

    if (data->graph_Sources)
    {
        for (i = 0; i < data->graph_SourceCount; i++)
        {
            struct Graph_SourceDATA *source = data->graph_Sources[i];
            if (source->gs_Entries)
                FreeMem(source->gs_Entries,
                        data->graph_EntryCount * sizeof(IPTR));
            FreeMem(source, sizeof(*source));
        }
        FreeMem(data->graph_Sources,
                data->graph_SourceCount * sizeof(*data->graph_Sources));
    }
    if (data->graph_FillTmp)
        FreeMem(data->graph_FillTmp, data->graph_FillTmpBytes);
    if (data->graph_FillVectors)
        FreeVec(data->graph_FillVectors);

    Graph__FreeInfoText(cl, obj);
    return DoSuperMethodA(cl, obj, msg);
}

/* Process recognized tags sequentially and count them. Interval can issue a
 * nested EntryCount set and register/remove the timer. Text alone marks
 * direct redraw while shown. Forward original tags and return recognized
 * count plus superclass result. Allocation failures are not represented by
 * that total and no change is transactional.
 */
IPTR Graph__OM_SET(Class *cl, Object *obj, struct opSet *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);
    struct TagItem *tags  = msg->ops_AttrList;
    struct TagItem       *tag;
    IPTR                  count = 0;
    BOOL                  redraw = FALSE;

    D(bug("[Graph] %s()\n", __func__);)

    while ((tag = NextTagItem(&tags)) != NULL)
    {
        switch(tag->ti_Tag)
        {
            case MUIA_Graph_PeriodicTick:
                count++;
                break;

            /* Aggregate mode plots the mean of the available source values. */
            case MUIA_Graph_Aggregate:
                data->graph_Flags &= ~GRAPHF_AGGR;
                if (tag->ti_Data)
                    data->graph_Flags |= GRAPHF_AGGR;
                redraw = TRUE;
                count++;
                break;

            /* Set the info text to display */
            case MUIA_Graph_InfoText:
                Graph__ParseInfoText(cl, obj, (char *)tag->ti_Data);
                redraw = TRUE;
                count++;
                break;

            /* Set the input value ceiling and stepping */
            case MUIA_Graph_ValueCeiling:
                data->graph_ValCeiling = tag->ti_Data;
                count++;
                break;

            case MUIA_Graph_ValueStep:
                data->graph_ValStepping = tag->ti_Data;
                count++;
                break;

            /* Set the period ceiling and stepping */
            case MUIA_Graph_PeriodCeiling:
                if (tag->ti_Data)
                {
                    IPTR entries = data->graph_IHN.ihn_Millis ?
                        tag->ti_Data / data->graph_IHN.ihn_Millis : 0;
                    if (!entries)
                        entries = 1;
                    if (!(data->graph_Flags & GRAPHF_PERIODIC) ||
                        Graph__ResizeEntries(data, entries))
                    {
                        data->graph_PeriodCeiling = tag->ti_Data;
                        redraw = TRUE;
                    }
                }
                count++;
                break;

            case MUIA_Graph_PeriodStep:
                data->graph_PeriodStepping = tag->ti_Data;
                count++;
                break;

            /* Set or turn off periodic update mode */
            case MUIA_Graph_PeriodInterval:
                if (tag->ti_Data)
                {
                    data->graph_Flags |= GRAPHF_PERIODIC;
                    data->graph_IHN.ihn_Millis = tag->ti_Data;
                    SET(obj, MUIA_Graph_EntryCount, (data->graph_PeriodCeiling/ data->graph_IHN.ihn_Millis));
                    if ((data->graph_Flags & GRAPHF_SETUP) && !(data->graph_Flags & GRAPHF_HANDLER))
                    {
                        data->graph_Flags |= GRAPHF_HANDLER;
                        DoMethod(_app(obj), MUIM_Application_AddInputHandler, (IPTR) &data->graph_IHN);
                    }
                }
                else
                {
                    data->graph_Flags &= ~GRAPHF_PERIODIC;
                    if ((data->graph_Flags & GRAPHF_SETUP) && (data->graph_Flags & GRAPHF_HANDLER))
                    {
                        DoMethod(_app(obj), MUIM_Application_RemInputHandler, (IPTR) &data->graph_IHN);
                        data->graph_Flags &= ~GRAPHF_HANDLER;
                    }
                }
                count++;
                break;

            /* Set or turn off Fixed entry count mode */
            case MUIA_Graph_EntryCount:
                if (tag->ti_Data)
                {
                    if (Graph__ResizeEntries(data, tag->ti_Data))
                    {
                        data->graph_Flags |= GRAPHF_FIXEDLEN;
                        redraw = TRUE;
                    }
                }
                else
                {
                    data->graph_Flags &= ~GRAPHF_FIXEDLEN;
                    redraw = TRUE;
                }
                count++;
                break;

            case MUIA_Graph_ManualRefresh:
                if (tag->ti_Data)
                {
                    data->graph_Flags &= ~GRAPHF_REDRAWUPDATE;
                }
                else
                {
                    data->graph_Flags |= GRAPHF_REDRAWUPDATE;
                }
                count++;
                break;
        }
    }

    if ((data->graph_Flags & GRAPHF_SHOW) && (redraw))
        MUI_Redraw(obj, MADF_DRAWUPDATE);

    return count + DoSuperMethodA(cl, obj, (Msg)msg);
}


/* Return ValueCeiling, stored EntryCount, or stored PeriodInterval with
 * TRUE; delegate all other attributes. Counts do not describe initialized
 * sample population, and the interval remains stored after disabling
 * periodic mode. No other Graph attribute has a local getter.
 */
IPTR Graph__OM_GET(Class *cl, Object *obj, struct opGet *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);
    IPTR              retval = TRUE;

    D(bug("[Graph] %s()\n", __func__);)

    switch(msg->opg_AttrID)
    {
        case MUIA_Graph_ValueCeiling:
            *(msg->opg_Storage) = data->graph_ValCeiling;
            break;

        case MUIA_Graph_EntryCount:
            *(msg->opg_Storage) = data->graph_EntryCount;
            break;

        case MUIA_Graph_PeriodInterval:
            *(msg->opg_Storage) = data->graph_IHN.ihn_Millis;
            break;

        default:
            retval = DoSuperMethodA(cl, obj, (Msg)msg);
            break;
    }
    
    return retval;
}

/* Set up the superclass, returning FALSE on its failure. Register the
 * Application timer if periodic and not already marked registered, then set
 * the setup flag. Return TRUE without checking registration success.
 * Hidden-state transitions do not own this timer.
 */
IPTR Graph__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);

    D(bug("[Graph] %s()\n", __func__);)

    if (!DoSuperMethodA(cl, obj, (Msg)msg)) return FALSE;

    if ((data->graph_Flags & GRAPHF_PERIODIC) && !(data->graph_Flags & GRAPHF_HANDLER))
    {
        data->graph_Flags |= GRAPHF_HANDLER;
        DoMethod(_app(obj), MUIM_Application_AddInputHandler, (IPTR) &data->graph_IHN);
    }

    data->graph_Flags |= GRAPHF_SETUP;

    return TRUE;
}


/* Show the superclass and return FALSE on its failure. Obtain
 * background/axis/grid pens and source pens from borrowed RGB arrays, then
 * mark shown. Acquisition failure does not make Show fail. Equal line/fill
 * source pointers skip fill acquisition without assigning a shared pen
 * number. Return TRUE.
 */
IPTR Graph__MUIM_Show(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);
    int i;

    D(bug("[Graph] %s()\n", __func__);)

    if (!DoSuperMethodA(cl, obj, (Msg)msg)) return FALSE;

    data->graph_BackPen = ObtainBestPen(_screen(obj)->ViewPort.ColorMap,
                                  0xF2F2F2F2,
                                  0xF8F8F8F8,
                                  0xFAFAFAFA,
                                  OBP_Precision, PRECISION_GUI,
                                  OBP_FailIfBad, FALSE,
                                  TAG_DONE);

    data->graph_AxisPen = ObtainBestPen(_screen(obj)->ViewPort.ColorMap,
                                  0x7A7A7A7A,
                                  0xC5C5C5C5,
                                  0xDEDEDEDE,
                                  OBP_Precision, PRECISION_GUI,
                                  OBP_FailIfBad, FALSE,
                                  TAG_DONE);

    data->graph_SegmentPen = ObtainBestPen(_screen(obj)->ViewPort.ColorMap,
                                  0x85858585,
                                  0xD3D3D3D3,
                                  0xEDEDEDED,
                                  OBP_Precision, PRECISION_GUI,
                                  OBP_FailIfBad, FALSE,
                                  TAG_DONE);

    for (i = 0; i < data->graph_SourceCount; i ++)
    {
        ULONG *penSrc;
        if (((penSrc = (ULONG *)data->graph_Sources[i]->gs_PlotFillPenSrc) != NULL) &&
            (data->graph_Sources[i]->gs_PlotFillPenSrc != data->graph_Sources[i]->gs_PlotPenSrc))
            data->graph_Sources[i]->gs_PlotFillPen = ObtainBestPen(_screen(obj)->ViewPort.ColorMap,
                                  penSrc[0],
                                  penSrc[1],
                                  penSrc[2],
                                  OBP_Precision, PRECISION_GUI,
                                  OBP_FailIfBad, FALSE,
                                  TAG_DONE);

        if ((penSrc = (ULONG *)data->graph_Sources[i]->gs_PlotPenSrc) != NULL)
            data->graph_Sources[i]->gs_PlotPen = ObtainBestPen(_screen(obj)->ViewPort.ColorMap,
                                  penSrc[0],
                                  penSrc[1],
                                  penSrc[2],
                                  OBP_Precision, PRECISION_GUI,
                                  OBP_FailIfBad, FALSE,
                                  TAG_DONE);
    }

    data->graph_Flags |= GRAPHF_SHOW;

    return TRUE;
}

/* Clear shown, release background/axis/grid pens and reset their sentinels.
 * Release source fill pens only when distinct from line pens, then release
 * line pens; source fields remain unchanged. Delegate Hide. This does not
 * unregister the sampling timer or reconcile independent equal-index
 * reservations.
 */
IPTR Graph__MUIM_Hide(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);
    int i;

    D(bug("[Graph] %s()\n", __func__);)

    data->graph_Flags &= ~GRAPHF_SHOW;

    if (data->graph_SegmentPen != -1)
    {
        ReleasePen(_screen(obj)->ViewPort.ColorMap, data->graph_SegmentPen);
        data->graph_SegmentPen = -1;
    }

    if (data->graph_AxisPen != -1)
    {
        ReleasePen(_screen(obj)->ViewPort.ColorMap, data->graph_AxisPen);
        data->graph_AxisPen = -1;
    }

    if (data->graph_BackPen != -1)
    {
        ReleasePen(_screen(obj)->ViewPort.ColorMap, data->graph_BackPen);
        data->graph_BackPen = -1;
    }

    for (i = 0; i < data->graph_SourceCount; i ++)
    {
        if ((data->graph_Sources[i]->gs_PlotFillPen != -1) &&
            (data->graph_Sources[i]->gs_PlotFillPen != data->graph_Sources[i]->gs_PlotPen))
                ReleasePen(_screen(obj)->ViewPort.ColorMap, data->graph_Sources[i]->gs_PlotFillPen);
        if (data->graph_Sources[i]->gs_PlotPen != -1)
                ReleasePen(_screen(obj)->ViewPort.ColorMap, data->graph_Sources[i]->gs_PlotPen);
    }
    
    return DoSuperMethodA(cl, obj, (Msg)msg);
}

/* Clear setup and remove the timer only when both periodic and handler
 * flags are set, then clear the handler flag. Delegate Cleanup and return
 * its result. Screen pens belong to Hide and are not released here.
 */
IPTR Graph__MUIM_Cleanup(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);

    D(bug("[Graph] %s()\n", __func__);)

    data->graph_Flags &= ~GRAPHF_SETUP;

    if ((data->graph_Flags & GRAPHF_PERIODIC) && (data->graph_Flags & GRAPHF_HANDLER))
    {
        DoMethod(_app(obj), MUIM_Application_RemInputHandler, (IPTR) &data->graph_IHN);
        data->graph_Flags &= ~GRAPHF_HANDLER;
    }
    
    return DoSuperMethodA(cl, obj, (Msg)msg);
}


/* Delegate measurement, then add two pixels per ceiling/step division to
 * minima and ten to defaults, using period for width and value for height.
 * Set maxima MUI_MAXMAX and return TRUE. Require nonzero steps and
 * representable products; there is no validation or text-size contribution.
 */
IPTR Graph__MUIM_AskMinMax(Class *cl, Object *obj, struct MUIP_AskMinMax *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);

    D(bug("[Graph] %s()\n", __func__);)

    DoSuperMethodA(cl, obj, (Msg)msg);
    
    msg->MinMaxInfo->MinWidth  += (data->graph_PeriodCeiling / data->graph_PeriodStepping) * 2;
    msg->MinMaxInfo->MinHeight += (data->graph_ValCeiling / data->graph_ValStepping) * 2;
    msg->MinMaxInfo->DefWidth  += (data->graph_PeriodCeiling / data->graph_PeriodStepping) * 10;
    msg->MinMaxInfo->DefHeight += (data->graph_ValCeiling / data->graph_ValStepping) * 10;
    msg->MinMaxInfo->MaxWidth   = MUI_MAXMAX;
    msg->MinMaxInfo->MaxHeight  = MUI_MAXMAX;

    return TRUE;
}

/* Draw bounded history, area fill, grid, frame and copied information text. */
IPTR Graph__MUIM_Draw(Class *cl, Object *obj, struct MUIP_Draw *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);
    struct RastPort *renderPort;
    struct Region *region;
    struct Node *line;
    struct Rectangle rect;
    APTR clip = NULL;
    IPTR sourceNo, sourceLimit, start, i, valid;
    LONG width, height, y, x, pos;
    double pixelsPerSample, gridPixels, phase;
    BOOL hasData;

    rect.MinX = _left(obj);
    rect.MinY = _top(obj);
    rect.MaxX = _right(obj);
    rect.MaxY = _bottom(obj);
    region = NewRegion();
    if (region)
    {
        OrRectRegion(region, &rect);
        clip = MUI_AddClipRegion(muiRenderInfo(obj), region);
    }
    DoSuperMethodA(cl, obj, (Msg)msg);
    if (!(msg->flags & (MADF_DRAWOBJECT | MADF_DRAWUPDATE)))
        goto finished;

    renderPort = data->graph_RastPort ? data->graph_RastPort : _rp(obj);
    if (data->graph_RastPort)
    {
        rect.MinX = rect.MinY = 0;
        rect.MaxX = _right(obj) - _left(obj);
        rect.MaxY = _bottom(obj) - _top(obj);
    }
    width = (LONG)rect.MaxX - rect.MinX + 1;
    height = (LONG)rect.MaxY - rect.MinY + 1;
    if (width <= 0 || height <= 0 || !data->graph_PeriodCeiling ||
        !data->graph_ValCeiling)
        goto finished;

    pixelsPerSample = ((double)width *
        (data->graph_IHN.ihn_Millis ? data->graph_IHN.ihn_Millis :
                                     data->graph_PeriodStepping)) /
        data->graph_PeriodCeiling;
    data->graph_PeriodSize = pixelsPerSample;
    valid = data->graph_EntryPtr;
    if (valid > data->graph_EntryCount)
        valid = data->graph_EntryCount;
    hasData = data->graph_Sources && valid && pixelsPerSample > 0.0;
    start = 0;
    if (hasData && ((double)valid * pixelsPerSample > width + pixelsPerSample))
        start = valid - (IPTR)((double)width / pixelsPerSample) - 2;
    if (start > valid)
        start = 0;
    sourceLimit = (data->graph_Flags & GRAPHF_AGGR) ? 1 : data->graph_SourceCount;

    if (data->graph_Flags & GRAPHF_CLEAR)
    {
        SetAPen(renderPort, data->graph_BackPen >= 0 ? data->graph_BackPen :
                            _pens(obj)[MPEN_BACKGROUND]);
        RectFill(renderPort, rect.MinX, rect.MinY, rect.MaxX, rect.MaxY);
    }

    if (hasData && valid - start >= 2 &&
        (data->graph_Flags & GRAPHF_FILL) &&
        valid - start <= ((IPTR)-1) - 4 &&
        Graph__EnsureFillBuffers(data, width, height, valid - start + 4))
    {
        struct RastPort *areaPort = CloneRastPort(renderPort);
        if (areaPort)
        {
            struct AreaInfo info;
            struct TmpRas tmp;
            UWORD dither[] = { 0x5555, 0xAAAA };

            memset(&info, 0, sizeof(info));
            memset(data->graph_FillTmp, 0, RASSIZE(width, height));
            memset(data->graph_FillVectors, 0, (valid - start + 4) * 5);
            InitArea(&info, data->graph_FillVectors, valid - start + 4);
            InitTmpRas(&tmp, data->graph_FillTmp, data->graph_FillTmpBytes);
            areaPort->AreaInfo = &info;
            areaPort->TmpRas = &tmp;

            for (sourceNo = 0; sourceNo < sourceLimit; sourceNo++)
            {
                struct Graph_SourceDATA *source = data->graph_Sources[sourceNo];
                BOOL first = TRUE;
                LONG firstX = 0, lastX = 0;
                if (!source->gs_Entries)
                    continue;
                if (source->gs_PlotFillPen >= 0)
                {
                    SetAPen(areaPort, source->gs_PlotFillPen);
                    SetAfPt(areaPort, NULL, 0);
                }
                else
                {
                    SetAPen(areaPort, source->gs_PlotPen >= 0 ?
                            source->gs_PlotPen : _pens(obj)[MPEN_TEXT]);
                    SetAfPt(areaPort, dither, 1);
                }
                for (i = start; i < valid; i++)
                {
                    {
                        double sampleX = rect.MaxX -
                            (double)(valid - i) * pixelsPerSample;
                        x = sampleX <= rect.MinX ? rect.MinX :
                            (sampleX >= rect.MaxX ? rect.MaxX : (LONG)sampleX);
                    }
                    y = rect.MaxY - Graph__SampleY(data, height - 1,
                                                   Graph__SampleAt(data, sourceNo, i));
                    if (first)
                    {
                        firstX = x;
                        AreaMove(areaPort, x, rect.MaxY);
                        AreaDraw(areaPort, x, y);
                        first = FALSE;
                    }
                    else
                        AreaDraw(areaPort, x, y);
                    lastX = x;
                }
                if (!first)
                {
                    AreaDraw(areaPort, lastX, rect.MaxY);
                    AreaDraw(areaPort, firstX, rect.MaxY);
                    AreaEnd(areaPort);
                }
            }
            areaPort->AreaInfo = NULL;
            areaPort->TmpRas = NULL;
            FreeRastPort(areaPort);
        }
    }

    if (data->graph_Flags & GRAPHF_DRAWSEGS)
    {
        SetAPen(renderPort, data->graph_SegmentPen >= 0 ?
                           data->graph_SegmentPen : _pens(obj)[MPEN_SHADOW]);
        gridPixels = (double)width * data->graph_PeriodStepping /
                     data->graph_PeriodCeiling;
        if (gridPixels < 2.0) gridPixels = 2.0;
        if (gridPixels > width) gridPixels = width;
        /* Normalize the scrolling offset to one rendered grid step.
         * Handles steps larger than the visible period without losing lines. */
        phase = ((data->graph_Flags & GRAPHF_PERIODIC) &&
                 data->graph_PeriodStepping) ?
            (gridPixels * (double)(data->graph_Tick %
                                   data->graph_PeriodStepping) /
             data->graph_PeriodStepping) : 0.0;
        for (pos = 0; pos <= width / gridPixels + 1; pos++)
        {
            x = rect.MinX + (LONG)(pos * gridPixels - phase);
            if (x >= rect.MinX && x <= rect.MaxX)
            {
                Move(renderPort, x, rect.MinY);
                Draw(renderPort, x, rect.MaxY);
            }
        }
        gridPixels = (double)height * data->graph_ValStepping /
                     data->graph_ValCeiling;
        if (gridPixels < 2.0) gridPixels = 2.0;
        if (gridPixels > height) gridPixels = height;
        for (pos = 0; pos <= height / gridPixels; pos++)
        {
            y = rect.MaxY - (LONG)(pos * gridPixels);
            Move(renderPort, rect.MinX, y);
            Draw(renderPort, rect.MaxX, y);
        }
    }

    if (data->graph_Flags & GRAPHF_DRAWAXIS)
    {
        SetAPen(renderPort, data->graph_AxisPen >= 0 ?
                           data->graph_AxisPen : _pens(obj)[MPEN_TEXT]);
        Move(renderPort, rect.MinX, rect.MinY);
        Draw(renderPort, rect.MaxX, rect.MinY);
        Draw(renderPort, rect.MaxX, rect.MaxY);
        Draw(renderPort, rect.MinX, rect.MaxY);
        Draw(renderPort, rect.MinX, rect.MinY);
    }

    if (hasData)
    {
        for (sourceNo = 0; sourceNo < sourceLimit; sourceNo++)
        {
            struct Graph_SourceDATA *source = data->graph_Sources[sourceNo];
            BOOL first = TRUE;
            if (!source->gs_Entries)
                continue;
            SetAPen(renderPort, source->gs_PlotPen >= 0 ?
                               source->gs_PlotPen : _pens(obj)[MPEN_TEXT]);
            for (i = start; i < valid; i++)
            {
                {
                    double sampleX = rect.MaxX -
                        (double)(valid - i) * pixelsPerSample;
                    x = sampleX <= rect.MinX ? rect.MinX :
                        (sampleX >= rect.MaxX ? rect.MaxX : (LONG)sampleX);
                }
                y = rect.MaxY - Graph__SampleY(data, height - 1,
                                               Graph__SampleAt(data, sourceNo, i));
                if (first)
                {
                    WritePixel(renderPort, x, y);
                    Move(renderPort, x, y);
                    first = FALSE;
                }
                else
                    Draw(renderPort, x, y);
            }
        }
    }

    if (!IsListEmpty(&data->graph_InfoText))
        SetFont(renderPort, _font(obj));
    SetAPen(renderPort, _pens(obj)[MPEN_TEXT]);
    pos = rect.MinY + (height - _font(obj)->tf_YSize * data->graph_ITHeight)/2
          + _font(obj)->tf_Baseline;
    ForeachNode(&data->graph_InfoText, line)
    {
        LONG length = strlen(line->ln_Name);
        LONG textWidth = TextLength(renderPort, line->ln_Name, length);
        if (textWidth > 0)
        {
            Move(renderPort, rect.MinX + (width - textWidth)/2, pos);
            Text(renderPort, (CONST_STRPTR)line->ln_Name, length);
            pos += _font(obj)->tf_YSize;
        }
    }

    if (renderPort != _rp(obj))
    {
        BltBitMapRastPort(renderPort->BitMap, 0, 0, _rp(obj),
                          _left(obj), _top(obj), width, height, 0x0C0);
    }

finished:
    if (region)
        MUI_RemoveClipRegion(muiRenderInfo(obj), clip);
    return 0;
}

/* Grow records transactionally and return a stable, borrowed source pointer. */
IPTR Graph__MUIM_Graph_GetSourceHandle(Class *cl, Object *obj,
                                     struct MUIP_Graph_GetSourceHandle *msg)
{
    struct Graph_DATA *data = INST_DATA(cl, obj);

    if (msg->SourceNo == (ULONG)-1)
        return 0;
    if (msg->SourceNo >= data->graph_SourceCount &&
        !Graph__UpdateSourceArray(data, (IPTR)msg->SourceNo + 1))
        return 0;

    return (IPTR)data->graph_Sources[msg->SourceNo];
}

/* Assign the selected hook, RGB pointer, or WORD pen directly through an
 * unchecked source handle. Pen replacements release prior reservations
 * using the current screen. FillPenSrc incorrectly writes the line-pen
 * field. Return zero for all selectors without requesting redraw or
 * reporting failure.
 */
IPTR Graph__MUIM_Graph_SetSourceAttrib(Class *cl, Object *obj, struct MUIP_Graph_SetSourceAttrib *msg)
{
    struct Graph_SourceDATA *dataSource = (struct Graph_SourceDATA *)msg->SourceHandle;
    struct Graph_DATA *data = INST_DATA(cl, obj);
    IPTR i;

    for (i = 0; i < data->graph_SourceCount; i++)
        if (dataSource && data->graph_Sources[i] == dataSource)
            break;
    if (i == data->graph_SourceCount)
        return 0;

    D(bug("[Graph] %s()\n", __func__);)

    switch (msg->Attrib)
    {
        case MUIV_Graph_Source_ReadHook:
            dataSource->gs_ReadHook = (struct Hook *)msg->AttribVal;
            break;
        case MUIV_Graph_Source_PenSrc:
            dataSource->gs_PlotPenSrc = msg->AttribVal;
            break;
        case MUIV_Graph_Source_Pen:
            if (dataSource->gs_PlotPen != -1)
                ReleasePen(_screen(obj)->ViewPort.ColorMap, dataSource->gs_PlotPen);
            dataSource->gs_PlotPen = (WORD)msg->AttribVal;
            break;
        case MUIV_Graph_Source_FillPenSrc:
            dataSource->gs_PlotPen = msg->AttribVal;
            break;
        case MUIV_Graph_Source_FillPen:
            if (dataSource->gs_PlotFillPen != -1)
                ReleasePen(_screen(obj)->ViewPort.ColorMap, dataSource->gs_PlotFillPen);
            dataSource->gs_PlotFillPen = (WORD)msg->AttribVal;
            break;
    }

    return 0;
}

/* Clear all recorded values and tick phase without disposing source configuration. */
IPTR Graph__MUIM_Graph_Reset(Class *cl, Object *obj, Msg msg)
{
    D(bug("[Graph] %s()\n", __func__);)

    struct Graph_DATA *data = INST_DATA(cl, obj);

    Graph__ClearEntries(data);
    if (data->graph_Flags & GRAPHF_SHOW)
        MUI_Redraw(obj, MADF_DRAWUPDATE);
    return 0;
}

/* Advance tick phase by the stored interval, with a single strict-greater-
 * than step subtraction. If periodic, prepare fixed/nonfixed slots, call
 * each read hook synchronously, advance shared position and send
 * PeriodicTick TRUE. Storage growth failures are ignored. Return zero;
 * require stable source/storage lifetimes throughout callbacks.
 */
IPTR Graph__MUIM_Graph_Timer(Class *cl, Object *obj, Msg msg)
{
    struct Graph_DATA *data;
    int i;

    D(bug("[Graph] %s()\n", __func__);)

    data = INST_DATA(cl, obj);

    if ((data->graph_Tick += data->graph_IHN.ihn_Millis) > data->graph_PeriodStepping)
        data->graph_Tick -= data->graph_PeriodStepping;

    if (data->graph_Flags & GRAPHF_PERIODIC)
    {
        if (data->graph_SourceCount > 0)
        {
            BOOL updateEntries = FALSE, updated = FALSE, move = FALSE;

            if (data->graph_Flags & GRAPHF_FIXEDLEN)
            {
                if (data->graph_EntryPtr >= data->graph_EntryCount)
                {
                    data->graph_EntryPtr = data->graph_EntryCount - 1;
                    move = TRUE;
                }
            }
            else
            {
                if (!(data->graph_EntryCount) || (data->graph_EntryPtr >= data->graph_EntryCount))
                    updateEntries = TRUE;
            }

            D(bug("[Graph] %s: reading entry %d\n", __func__, data->graph_EntryPtr);)

            for (i = 0; i < data->graph_SourceCount; i ++)
            {
                if (data->graph_Sources[i]->gs_ReadHook)
                {
                    if (updateEntries)
                    {
                        Graph__UpdateSourceEntries(data, i, (data->graph_EntryPtr + 1));
                        updated = TRUE;
                    }

                    if (move)
                    {
                        CopyMem(&data->graph_Sources[i]->gs_Entries[1], &data->graph_Sources[i]->gs_Entries[0], sizeof(IPTR) * (data->graph_EntryCount - 1));
                    }

                    D(bug("[Graph] %s: source %d entries @ 0x%p\n", __func__, i, data->graph_Sources[i]->gs_Entries);)
                    CALLHOOKPKT(data->graph_Sources[i]->gs_ReadHook,
                        (APTR)&data->graph_Sources[i]->gs_Entries[data->graph_EntryPtr],
                        data->graph_Sources[i]->gs_ReadHook->h_Data);
                }
            }
            if (updated)
                data->graph_EntryCount++;
            data->graph_EntryPtr++;
        }

        SET(obj, MUIA_Graph_PeriodicTick, TRUE);
    }
    
    return 0;
}
