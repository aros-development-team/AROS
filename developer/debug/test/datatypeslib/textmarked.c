/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: what text.datatype writes as FTXT, for classes that know nothing of
          TDTM_GETMARKED and for classes that answer it. They are made from
          ascii.datatype, which is such an old subclass and lays the text out.

    textmarked        runs all; returns 0 if all is well
    textmarked OLD    only what also holds before text.datatype 50.3

    Text is marked with the mouse, through input.device: leave the mouse alone.
*/

#include <exec/memory.h>
#include <dos/dos.h>
#include <intuition/classes.h>
#include <intuition/classusr.h>
#include <intuition/gadgetclass.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/textclass.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <graphics/text.h>
#include <libraries/iffparse.h>
#include <aros/libcall.h>

#include <clib/alib_protos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/datatypes.h>
#include <proto/iffparse.h>

#include <stdio.h>
#include <string.h>

#define TEXTFILE "T:textmarked.txt"
#define COPYFILE "T:textmarked.iff"
#define LINES    "first line\nsecond line\nthird line"
#define TEXT     LINES "\n"
#define MARKED   "ond line\nthi"         /* what the mouse marks */
#define NOCOPY   "nothing copied"
#define LATIN    "given \xe9"
#define UTF8     "given \xc3\xa9 \xe6\xbc\xa2"

enum { PLAIN, LEGACY, BOTH, UNICODE, NEITHER, KINDS };
static const char *const names[KINDS] =
{
    "ascii.datatype itself", "a class without the method", "a class that gives both texts",
    "a class that gives only UTF-8", "a class that gives none"
};

static int   kind;
static ULONG asked;
static char  seen[256]; /* the marked bytes, put together from the positions */

static STRPTR Copied(CONST_STRPTR text, ULONG size, ULONG *length)
{
    STRPTR copy = AllocVec(size, MEMF_ANY);

    if (copy)
    {
        CopyMem((APTR)text, copy, size);
        *length = size;
    }
    return copy;
}

static void Look(const struct tdtGetMarked *msg)
{
    const struct Line *line = msg->tgm_FirstLine;
    ULONG at = 0;

    for (;;)
    {
        ULONG from = line == msg->tgm_FirstLine ? msg->tgm_FirstPos : 0;
        ULONG to   = line == msg->tgm_LastLine ? msg->tgm_LastPos : line->ln_TextLen;

        if (to > from && at + to - from + 2 < sizeof(seen))
        {
            CopyMem(line->ln_Text + from, seen + at, to - from);
            at += to - from;
        }
        if (line == msg->tgm_LastLine)
            break;
        if ((line->ln_Flags & LNF_LF) && at + 2 < sizeof(seen))
            seen[at++] = '\n';
        line = (const struct Line *)line->ln_Link.mln_Succ;
    }
    seen[at] = 0;
}

static AROS_UFH3(IPTR, Sub,
    AROS_UFHA(Class *, cl, A0),
    AROS_UFHA(Object *, o, A2),
    AROS_UFHA(Msg, msg, A1))
{
    AROS_USERFUNC_INIT

    if (msg->MethodID == TDTM_GETMARKED && kind != LEGACY)
    {
        struct tdtGetMarked *marked = (struct tdtGetMarked *)msg;

        asked++;
        Look(marked);
        if (kind == BOTH)
            marked->tgm_Text = Copied(LATIN, sizeof(LATIN) - 1, &marked->tgm_TextLen);
        if (kind == BOTH || kind == UNICODE)
            marked->tgm_UTF8 = Copied(UTF8, sizeof(UTF8) - 1, &marked->tgm_UTF8Len);
        return TRUE;
    }
    return DoSuperMethodA(cl, o, msg);

    AROS_USERFUNC_EXIT
}

/* All chunks of a text as "CHRS:text|UTF8:text|". */
static void Chunks(struct IFFHandle *iff, char *out, ULONG size)
{
    ULONG at = 0;
    LONG  error;

    out[0] = 0;
    if (OpenIFF(iff, IFFF_READ))
        return;
    while (!(error = ParseIFF(iff, IFFPARSE_RAWSTEP)) || error == IFFERR_EOC)
    {
        struct ContextNode *cn = CurrentChunk(iff);
        ULONG id;
        LONG  length;

        if (error == IFFERR_EOC || !cn || cn->cn_ID == ID_FORM)
            continue;
        id = cn->cn_ID;
        if (at + cn->cn_Size + 8 > size)
            break;
        out[at++] = id >> 24; out[at++] = id >> 16; out[at++] = id >> 8; out[at++] = id;
        out[at++] = ':';
        length = ReadChunkBytes(iff, out + at, cn->cn_Size);
        if (length > 0)
            at += length;
        out[at++] = '|';
        out[at] = 0;
    }
    CloseIFF(iff);
}

static void ReadFile(char *out, ULONG size)
{
    struct IFFHandle *iff = AllocIFF();

    out[0] = 0;
    if (iff && (iff->iff_Stream = (IPTR)Open(COPYFILE, MODE_OLDFILE)))
    {
        InitIFFasDOS(iff);
        Chunks(iff, out, size);
        Close((BPTR)iff->iff_Stream);
    }
    if (iff)
        FreeIFF(iff);
}

static void ReadClip(char *out, ULONG size)
{
    struct IFFHandle *iff = AllocIFF();

    out[0] = 0;
    if (iff && (iff->iff_Stream = (IPTR)OpenClipboard(0)))
    {
        InitIFFasClip(iff);
        Chunks(iff, out, size);
        CloseClipboard((struct ClipboardHandle *)iff->iff_Stream);
    }
    if (iff)
        FreeIFF(iff);
}

/* A text of our own, to see when a copy has replaced it. */
static void MarkClip(void)
{
    struct IFFHandle *iff = AllocIFF();

    if (iff && (iff->iff_Stream = (IPTR)OpenClipboard(0)))
    {
        InitIFFasClip(iff);
        if (!OpenIFF(iff, IFFF_WRITE))
        {
            if (!PushChunk(iff, ID_FTXT, ID_FORM, IFFSIZE_UNKNOWN) &&
                !PushChunk(iff, 0, ID_CHRS, IFFSIZE_UNKNOWN))
            {
                WriteChunkBytes(iff, NOCOPY, sizeof(NOCOPY) - 1);
                PopChunk(iff);
                PopChunk(iff);
            }
            CloseIFF(iff);
        }
        CloseClipboard((struct ClipboardHandle *)iff->iff_Stream);
    }
    if (iff)
        FreeIFF(iff);
}

static int Check(const char *what, const char *got, const char *want)
{
    int bad = strcmp(got, want) != 0;

    printf("%s %s, %s\n", bad ? "FAIL" : "PASS", names[kind], what);
    if (bad)
        printf("--- got\n%s\n--- expected\n%s\n---\n", got, want);
    fflush(stdout);
    return bad;
}

/* ---- the mouse ---- */

static struct IOStdReq *input;

static void Event(struct Screen *screen, UBYTE class, UWORD code, UWORD qualifier, LONG x, LONG y)
{
    struct InputEvent   event;
    struct IEPointerPixel pixel;

    memset(&event, 0, sizeof(event));
    event.ie_Class     = class;
    event.ie_Code      = code;
    event.ie_Qualifier = qualifier;
    if (class == IECLASS_NEWPOINTERPOS)
    {
        pixel.iepp_Screen     = screen;
        pixel.iepp_Position.X = x;
        pixel.iepp_Position.Y = y;
        event.ie_SubClass     = IESUBCLASS_PIXEL;
        event.ie_EventAddress = &pixel;
    }
    input->io_Command = IND_WRITEEVENT;
    input->io_Flags   = 0;
    input->io_Length  = sizeof(event);
    input->io_Data    = &event;
    DoIO((struct IORequest *)input);
    Delay(5);
}

/* ---- */

static Object *NewText(Class *sub)
{
    Object *object;
    BPTR    file;

    if (!sub)
        return NewDTObject((APTR)TEXTFILE, DTA_GroupID, GID_TEXT, TAG_DONE);
    else
    {
        /* As NewDTObjectA(), but with a class of our own. */
        BPTR             lock = Lock(TEXTFILE, ACCESS_READ);
        struct DataType *type = lock ? ObtainDataTypeA(DTST_FILE, (APTR)lock, NULL) : NULL;

        file   = type ? Open(TEXTFILE, MODE_OLDFILE) : BNULL;
        object = file ? NewObject(sub, NULL, DTA_Name, (IPTR)TEXTFILE, DTA_SourceType, DTST_FILE,
                                  DTA_Handle, (IPTR)file, DTA_DataType, (IPTR)type, TAG_DONE) : NULL;
        if (lock)
            UnLock(lock);
        return object;
    }
}

static int TestKind(Class *sub, struct Window *window)
{
    static char got[1024], want[1024];
    const char *lines = kind == BOTH ? LATIN : TEXT, *marked = kind == BOTH ? LATIN : MARKED;
    const char *utf8 = kind == BOTH || kind == UNICODE ? "UTF8:" UTF8 "|" : "";
    Object *object = NewText(sub);
    struct DTSpecialInfo *info;
    struct dtWrite msg;
    struct TextFont *font = NULL;
    struct IBox *domain = NULL;
    BPTR file;
    LONG x, y;
    int bad = 0, i;

    if (!object)
    {
        printf("FAIL %s: no object\n", names[kind]);
        return 1;
    }
    SetAttrs(object, GA_Left, window->BorderLeft, GA_Top, window->BorderTop,
        GA_Width, window->Width - window->BorderLeft - window->BorderRight,
        GA_Height, window->Height - window->BorderTop - window->BorderBottom, TAG_DONE);
    info = (struct DTSpecialInfo *)((struct Gadget *)object)->SpecialInfo;
    AddDTObject(window, NULL, object, -1);
    RefreshDTObjects(object, window, NULL, TAG_DONE);
    Delay(10); /* the layout starts on a process of its own */
    for (i = 0; i < 500 && (info->si_Flags & DTSIF_LAYOUT); i++)
        Delay(2);

    /* nothing marked: all of the text */
    asked = 0;
    msg.MethodID       = DTM_WRITE;
    msg.dtw_GInfo      = NULL;
    msg.dtw_FileHandle = file = Open(COPYFILE, MODE_NEWFILE);
    msg.dtw_Mode       = DTWM_IFF;
    msg.dtw_AttrList   = NULL;
    DoMethodA(object, (Msg)&msg);
    Close(file);
    ReadFile(got, sizeof(got));
    snprintf(want, sizeof(want), "CHRS:%s|%s", lines, utf8);
    bad |= Check("saved as IFF", got, want);
    if (kind > LEGACY)
        bad |= Check("asked once for all of it", asked == 1 ? seen : "not asked once", LINES);

    /* marked with the mouse: from "sec|ond" to "thi|rd" */
    asked = 0;
    MarkClip();
    GetDTAttrs(object, DTA_TextFont, (IPTR)&font, DTA_Domain, (IPTR)&domain, TAG_DONE);
    x = window->LeftEdge + domain->Left + 3 * font->tf_XSize;
    y = window->TopEdge + domain->Top + font->tf_YSize / 2;
    Event(window->WScreen, IECLASS_NEWPOINTERPOS, 0, 0, x + 1, y + font->tf_YSize);
    Event(window->WScreen, IECLASS_RAWMOUSE, IECODE_LBUTTON, IEQUALIFIER_LEFTBUTTON, 0, 0);
    Event(window->WScreen, IECLASS_NEWPOINTERPOS, 0, IEQUALIFIER_LEFTBUTTON, x + 5, y + font->tf_YSize + 2);
    Event(window->WScreen, IECLASS_NEWPOINTERPOS, 0, IEQUALIFIER_LEFTBUTTON, x + 1, y + 2 * font->tf_YSize);
    Event(window->WScreen, IECLASS_RAWMOUSE, IECODE_LBUTTON | IECODE_UP_PREFIX, 0, 0, 0);
    /* another process copies; the first time it may have to load clipboard.device */
    i = 0;
    do
    {
        Delay(10);
        ReadClip(got, sizeof(got));
    }
    while (!strcmp(got, "CHRS:" NOCOPY "|") && ++i < 50);
    snprintf(want, sizeof(want), "CHRS:%s|%s", marked, utf8);
    bad |= Check("copied with the mouse", got, want);
    if (kind > LEGACY)
        bad |= Check("asked once for what is marked", asked == 1 ? seen : "not asked once", MARKED);
    Delay(60); /* the next press must not be a double click */

    RemoveDTObject(window, object);
    DisposeDTObject(object);
    return bad;
}

int main(int argc, char **argv)
{
    struct Library  *base = OpenLibrary("datatypes/ascii.datatype", 0);
    struct Library  *text;
    struct MsgPort  *port = CreateMsgPort();
    struct Screen   *screen = LockPubScreen(NULL);
    struct Window   *window = OpenWindowTags(NULL, WA_Left, 20, WA_Top, 40, WA_Width, 400, WA_Height, 150,
        WA_Title, (IPTR)"textmarked", WA_Activate, TRUE, WA_IDCMP, 0, TAG_DONE);
    Class *sub = base ? MakeClass(NULL, "ascii.datatype", NULL, 0, 0) : NULL;
    BPTR   file = Open(TEXTFILE, MODE_NEWFILE);
    int    last = argc > 1 && !strcmp(argv[1], "OLD") ? LEGACY : NEITHER, bad = 1;

    if (file)
    {
        Write(file, TEXT, sizeof(TEXT) - 1);
        Close(file);
    }
    input = port ? (struct IOStdReq *)CreateIORequest(port, sizeof(*input)) : NULL;
    if (file && sub && window && input && !OpenDevice("input.device", 0, (struct IORequest *)input, 0))
    {
        if ((text = (struct Library *)FindName(&SysBase->LibList, "text.datatype")))
            printf("text.datatype %d.%d\n", text->lib_Version, text->lib_Revision);
        sub->cl_Dispatcher.h_Entry = (APTR)AROS_ASMSYMNAME(Sub);
        Delay(25);
        /* Not part of the test: on an emulated Amiga the first press after
           booting takes the pointer to the corner of the screen. */
        Event(screen, IECLASS_NEWPOINTERPOS, 0, 0, window->LeftEdge + 60, window->TopEdge + 60);
        Event(screen, IECLASS_RAWMOUSE, IECODE_LBUTTON, IEQUALIFIER_LEFTBUTTON, 0, 0);
        Event(screen, IECLASS_RAWMOUSE, IECODE_LBUTTON | IECODE_UP_PREFIX, 0, 0, 0);
        Delay(60);
        for (bad = 0, kind = PLAIN; kind <= last; kind++)
            bad |= TestKind(kind == PLAIN ? NULL : sub, window);
        CloseDevice((struct IORequest *)input);
    }
    else
        printf("FAIL: not enough to start\n");
    DeleteIORequest((struct IORequest *)input);
    DeleteMsgPort(port);
    if (window)
        CloseWindow(window);
    if (screen)
        UnlockPubScreen(NULL, screen);
    if (sub)
        FreeClass(sub);
    if (base)
        CloseLibrary(base);
    DeleteFile(TEXTFILE);
    DeleteFile(COPYFILE);
    return bad ? RETURN_ERROR : RETURN_OK;
}
