/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stdlib.h>
#include <string.h>
#include <exec/types.h>
#include <exec/tasks.h>
#include <exec/io.h>
#include <devices/inputevent.h>
#include <dos/dos.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <intuition/cghooks.h>
#include <intuition/gadgetclass.h>
#include <intuition/screens.h>
#include <libraries/iffparse.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>
#include <cybergraphx/cybergraphics.h>
#include <clib/alib_protos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/diskfont.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/datatypes.h>
#include <proto/iffparse.h>
#include <proto/cybergraphics.h>

#include "markdown_intern.h"

#define G(o) ((struct Gadget *)(o))
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))

static const ULONG methods[] = { OM_NEW, OM_DISPOSE, OM_GET, OM_SET, OM_UPDATE, GM_LAYOUT,
    GM_RENDER, GM_GOACTIVE, GM_HANDLEINPUT, GM_GOINACTIVE, DTM_PROCLAYOUT, DTM_ASYNCLAYOUT,
    DTM_SELECT, DTM_CLEARSELECTED, DTM_COPY, DTM_PRINT, ~0UL };

/* Notify the DataTypes consumer without assuming a particular viewer. */
static IPTR NotifyAttrChanges(Object *o, VOID *ginfo, ULONG flags, Tag tag1, ...)
{
    AROS_SLOWSTACKTAGS_PRE_AS(tag1, IPTR)
    retval = DoMethod(o, OM_NOTIFY, AROS_SLOWSTACKTAGS_ARG(tag1), (IPTR)ginfo, flags);
    AROS_SLOWSTACKTAGS_POST
}

/* Map semantic styles to the same native font setup for measurement and paint. */
static void ApplyFont(struct Md4aData *data, struct RastPort *rp,
    unsigned font, unsigned style)
{
    ULONG soft = (style & MS_BOLD ? FSF_BOLD : 0) |
        (style & MS_ITALIC ? FSF_ITALIC : 0) |
        (style & (MS_LINK | MS_UNDERLINE) ? FSF_UNDERLINED : 0);
    SetFont(rp, data->fonts[font]);
    SetSoftStyle(rp, soft, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED);
}

/* The layout engine supplies at most 256 display bytes per measured run. */
static int Measure(void *context, unsigned font, unsigned style, const char *text, size_t n)
{
    struct RastPort rp;
    InitRastPort(&rp);
    ApplyFont(context, &rp, font, style);
    return TextLength(&rp, (CONST_STRPTR)text, (WORD)n);
}

/* Acquire an owned font reference. Disk access is limited to process context. */
static struct TextFont *OpenDocumentFont(CONST_STRPTR name, UWORD size)
{
    struct TextAttr attr;
    struct TextFont *font = NULL;
    attr.ta_Name = (STRPTR)name;
    attr.ta_YSize = size;
    attr.ta_Style = FS_NORMAL;
    attr.ta_Flags = 0;
    if (FindTask(NULL)->tc_Node.ln_Type == NT_PROCESS)
        font = OpenDiskFont(&attr);
    if (!font) font = OpenFont(&attr);
    if (!font)
    {
        attr.ta_Name = (STRPTR)"topaz.font";
        attr.ta_YSize = 8;
        font = OpenFont(&attr);
    }
    return font;
}

/* Prefer the requested proportional face, otherwise a shipped AROS face.
 * All sizes are measured from the actual opened fonts, including fallbacks. */
static BOOL OpenFonts(struct Md4aData *data, const struct TextAttr *requested)
{
    static const unsigned scale[MF_COUNT] = {100, 200, 165, 140, 125, 115, 100, 100};
    CONST_STRPTR face = (CONST_STRPTR)"arial.font";
    UWORD size = requested ? MAX(12, MIN(32, requested->ta_YSize)) : 12;
    unsigned i;
    if (requested && requested->ta_Name)
    {
        struct TextFont *font = OpenDocumentFont(requested->ta_Name, size);
        if (font)
        {
            if (font->tf_Flags & FPF_PROPORTIONAL)
            {
                data->fonts[MF_BODY] = font;
                face = requested->ta_Name;
            }
            else CloseFont(font);
        }
    }
    for (i = 0; i < MF_COUNT; ++i)
    {
        struct TextFont *font = data->fonts[i];
        if (!font)
            font = data->fonts[i] = OpenDocumentFont(i == MF_MONO ?
                (CONST_STRPTR)"ttcourier.font" : face, (UWORD)(size * scale[i] / 100));
        if (!font || !font->tf_YSize || font->tf_YSize > 256 || font->tf_Baseline >= font->tf_YSize)
            return FALSE;
        data->metrics.height[i] = font->tf_YSize;
        data->metrics.baseline[i] = font->tf_Baseline;
    }
    data->metrics.measure = Measure;
    data->metrics.context = data;
    return TRUE;
}

/* Read a bounded document through the superclass-owned DOS file handle.
 * Streaming Read avoids assuming a FileInfoBlock or 32-bit file size. */
static BOOL LoadDocument(Object *o, struct Md4aData *data)
{
    IPTR handle = 0, dtype = 0, source = 0;
    char *buf = NULL;
    size_t used = 0, cap = 0;
    LONG error = ERROR_OBJECT_WRONG_TYPE;
    BOOL ok = FALSE;
    if (GetDTAttrs(o, DTA_SourceType, (IPTR)&source, DTA_Handle, (IPTR)&handle,
            DTA_DataType, (IPTR)&dtype, TAG_DONE) != 3 || source != DTST_FILE || !handle || !dtype ||
            !((struct DataType *)dtype)->dtn_Header ||
            (((struct DataType *)dtype)->dtn_Header->dth_Flags & DTF_TYPE_MASK) != DTF_ASCII)
        goto done;
    for (;;)
    {
        LONG count;
        if (used == MD4A_MAX_SOURCE)
        {
            char extra;
            count = Read((BPTR)handle, &extra, 1);
            if (count < 0) { error = IoErr(); goto done; }
            if (count) { error = ERROR_OBJECT_TOO_LARGE; goto done; }
            break;
        }
        if (used == cap)
        {
            size_t next = cap ? MIN(cap * 2, MD4A_MAX_SOURCE) : 4096;
            char *p = realloc(buf, next);
            if (!p) { error = ERROR_NO_FREE_STORE; goto done; }
            buf = p; cap = next;
        }
        count = Read((BPTR)handle, buf + used, MIN(cap-used, 16384));
        if (count < 0) { error = IoErr(); goto done; }
        if (!count) break;
        if ((size_t)count > cap-used) goto done;
        used += count;
    }
    ok = MarkdownParse(&data->document, buf, used);
    if (ok)
    {
        data->source = buf;
        data->source_length = used;
        buf = NULL;
    }
    else error = ERROR_NO_FREE_STORE;
done:
    free(buf);
    if (!ok) SetIoErr(error);
    return ok;
}

/* Return the geometry of an owned, detached picture buffer. */
static int ImageSize(void *context,size_t token,int *width,int *height)
{
    struct Md4aData *data=context;
    unsigned i;
    for(i=0;i<data->image_count;++i)
        if(data->images[i].token==token)
        {
            *width=data->images[i].width; *height=data->images[i].height;
            return 1;
        }
    return 0;
}

/* Use the picture class to decode a regular local file. Copy its full RGB
 * rows before disposing the child object; no screen or child is retained. */
static BOOL DecodeImage(struct MarkdownImage *image,CONST_STRPTR path,int width,int height)
{
    struct TagItem attrs[]={{DTA_GroupID,GID_PICTURE},{PDTA_DestMode,PMODE_V43},
        {PDTA_Remap,FALSE},{TAG_DONE,0}};
    struct BitMapHeader *header=NULL;
    struct pdtBlitPixelArray msg;
    Object *picture=NewDTObjectA((APTR)path,attrs);
    BOOL ok=FALSE;
    size_t pixels;
    if(!picture) return FALSE;
    if(!GetDTAttrs(picture,PDTA_BitMapHeader,(IPTR)&header,TAG_DONE) || !header ||
        header->bmh_Width!=width || header->bmh_Height!=height || header->bmh_Masking!=mskNone) goto done;
    pixels=(size_t)header->bmh_Width*header->bmh_Height;
    image->width=header->bmh_Width; image->height=header->bmh_Height;
    image->pixels=malloc(pixels*3);
    if(!image->pixels) goto done;
    memset(&msg,0,sizeof(msg));
    msg.MethodID=PDTM_READPIXELARRAY; msg.pbpa_PixelData=image->pixels;
    msg.pbpa_PixelFormat=PBPAFMT_RGB; msg.pbpa_PixelArrayMod=image->width*3;
    msg.pbpa_Width=image->width; msg.pbpa_Height=image->height;
    ok=DoMethodA(picture,(Msg)&msg)!=0;
    if(!ok) {free(image->pixels); image->pixels=NULL;}
done:
    DisposeDTObject(picture);
    return ok;
}

/* Resolve each component from its verified parent. ParentDir/SameLock
 * prevent a resolved link from escaping that parent. Return the final file
 * lock to the caller; all intermediate locks are released here. */
static BPTR ResolveImage(BPTR root,const char *name,size_t n,char *path,
    size_t path_size,struct FileInfoBlock *fib)
{
    BPTR current=root,next=0,parent;
    size_t start=0,end;
    char leaf[128];
    for(end=0;end<=n;++end)
    {
        BOOL final=end==n,ok;
        if(!final && name[end]!='/') continue;
        memcpy(leaf,name+start,end-start); leaf[end-start]=0;
        if(!NameFromLock(current,path,path_size) || !AddPart(path,leaf,path_size)) break;
        next=Lock(path,ACCESS_READ);
        if(!next) break;
        parent=ParentDir(next);
        ok=parent && SameLock(current,parent)==LOCK_SAME && Examine(next,fib) &&
            (final?fib->fib_DirEntryType<0:fib->fib_DirEntryType>0);
        if(parent) UnLock(parent);
        if(!ok) {UnLock(next); next=0; break;}
        if(final) break;
        if(current!=root) UnLock(current);
        current=next; next=0; start=end+1;
    }
    if(current!=root) UnLock(current);
    return next;
}

/* Resolve document-local image paths in process context. Bound attempts and
 * retained pixels; missing providers and unsupported images keep their alt text. */
static void LoadImages(Object *o,struct Md4aData *data)
{
    IPTR handle=0;
    BPTR parent;
    struct FileInfoBlock *fib;
    char path[1024];
    size_t i,remaining=1024U*1024U;
    unsigned attempts=0,depth=0;
    BOOL table=FALSE;
    if(FindTask(NULL)->tc_Node.ln_Type!=NT_PROCESS ||
       !GetDTAttrs(o,DTA_Handle,(IPTR)&handle,TAG_DONE) || !handle) return;
    for(i=0;i<data->document.count;++i) if(data->document.tokens[i].kind==MK_IMAGE_BEGIN) break;
    if(i==data->document.count) return;
    data->cyber_base=OpenLibrary("cybergraphics.library",40);
    if(!data->cyber_base) return;
    parent=ParentOfFH((BPTR)handle);
    if(!parent) goto release_cyber;
    fib=AllocDosObject(DOS_FIB,NULL);
    if(!fib) {UnLock(parent); goto release_cyber;}
    for(i=0;i<data->document.count && attempts<MD4A_MAX_IMAGES && remaining;++i)
    {
        const struct MarkdownToken *t=&data->document.tokens[i];
        BPTR lock,fh;
        unsigned char header[54];
        int width,height;
        BOOL local;
        struct MarkdownImage *image;
        if(t->kind==MK_TABLE) table=TRUE;
        if(t->kind==MK_ENDTABLE) table=FALSE;
        if(t->kind==MK_IMAGE_END) {if(depth) --depth; continue;}
        if(t->kind!=MK_IMAGE_BEGIN) continue;
        if(depth++ || table) continue;
        if(!MarkdownImagePath(data->document.text+t->offset,t->length)) continue;
        ++attempts;
        lock=ResolveImage(parent,data->document.text+t->offset,t->length,path,sizeof(path),fib);
        if(!lock) continue;
        local=fib->fib_Size>0 && fib->fib_Size<=3*1024*1024;
        if(local && (fh=Open(path,MODE_OLDFILE)))
        {
            local=Read(fh,header,sizeof(header))==(LONG)sizeof(header) &&
                MarkdownBMPHeader(header,sizeof(header),fib->fib_Size,&width,&height) &&
                (size_t)width*height<=remaining;
            Close(fh);
        }
        else local=FALSE;
        if(local)
        {
            image=&data->images[data->image_count];
            if(DecodeImage(image,path,width,height))
            {
                image->token=i; ++data->image_count;
                remaining-=(size_t)image->width*image->height;
            }
        }
        UnLock(lock);
    }
    FreeDosObject(DOS_FIB,fib); UnLock(parent);
    if(data->image_count)
    {
        data->metrics.image_size=ImageSize;
        return;
    }
release_cyber:
    CloseLibrary(data->cyber_base); data->cyber_base=NULL;
}

/* Construct the direct DataTypes subclass; no text.datatype instance exists. */
IPTR Md4a__OM_NEW(Class *cl, Object *o, struct opSet *msg)
{
    Object *obj = (Object *)DoSuperMethodA(cl, o, (Msg)msg);
    if (obj)
    {
        struct Md4aData *data = INST_DATA(cl, obj);
        const struct TextAttr *attr = (const struct TextAttr *)GetTagData(DTA_TextAttr, 0, msg->ops_AttrList);
        LONG error;
        memset(data, 0, sizeof(*data));
        if (LoadDocument(obj, data))
        {
            if (OpenFonts(data, attr))
            {
                error=IoErr();
                LoadImages(obj,data);
                SetIoErr(error);
                SetAttrs(obj, DTA_VertUnit, 1, DTA_HorizUnit, 1,
                    DTA_NominalVert, 480, DTA_NominalHoriz, 640, TAG_DONE);
                return (IPTR)obj;
            }
            SetIoErr(ERROR_NO_FREE_STORE);
        }
        error = IoErr();
        CoerceMethod(cl, obj, OM_DISPOSE);
        SetIoErr(error);
    }
    return 0;
}

/* Release private geometry, parser output and owned font references. */
IPTR Md4a__OM_DISPOSE(Class *cl, Object *o, Msg msg)
{
    struct Md4aData *data = INST_DATA(cl, o);
    unsigned i;
    MarkdownFreeLayout(&data->layout);
    MarkdownFreeDocument(&data->document);
    free(data->source);
    for (i=0;i<data->image_count;++i)
    {
        free(data->images[i].scaled);
        free(data->images[i].pixels);
    }
    if(data->cyber_base) CloseLibrary(data->cyber_base);
    for (i=0;i<MF_COUNT;++i) if (data->fonts[i]) CloseFont(data->fonts[i]);
    return DoSuperMethodA(cl, o, msg);
}

/* Advertise only supported methods; font references are object-owned. */
IPTR Md4a__OM_GET(Class *cl, Object *o, struct opGet *msg)
{
    struct Md4aData *data = INST_DATA(cl, o);
    switch (msg->opg_AttrID)
    {
        case DTA_Methods: *msg->opg_Storage = (IPTR)methods; return TRUE;
        case DTA_TextFont: *msg->opg_Storage = (IPTR)data->fonts[MF_BODY]; return TRUE;
        default: return DoSuperMethodA(cl,o,(Msg)msg);
    }
}

/* DATATYPESCLASS owns scroll attributes.  As in the native picture
 * datatype, redraw the attached gadget when its attributes change. */
static IPTR SetDocumentAttrs(Class *cl, Object *o, Msg msg, struct GadgetInfo *gi)
{
    IPTR result = DoSuperMethodA(cl, o, msg);
    struct RastPort *rp;
    if (result && gi && (rp = ObtainGIRPort(gi)))
    {
        DoMethod(o, GM_RENDER, (IPTR)gi, (IPTR)rp, GREDRAW_UPDATE);
        ReleaseGIRPort(rp);
    }
    return result;
}

IPTR Md4a__OM_SET(Class *cl, Object *o, struct opSet *msg)
{
    return SetDocumentAttrs(cl, o, (Msg)msg, msg->ops_GInfo);
}

/* Preserve the method ID and interim flags in the original message. */
IPTR Md4a__OM_UPDATE(Class *cl, Object *o, struct opUpdate *msg)
{
    return SetDocumentAttrs(cl, o, (Msg)msg, msg->opu_GInfo);
}

/* Schedule native async layout from the input task. */
IPTR Md4a__GM_LAYOUT(Class *cl, Object *o, struct gpLayout *msg)
{
    IPTR result = DoSuperMethodA(cl, o, (Msg)msg);
    if (msg->gpl_GInfo)
    {
        NotifyAttrChanges(o,msg->gpl_GInfo,0,GA_ID,G(o)->GadgetID,DTA_Busy,TRUE,TAG_DONE);
        if (DoAsyncLayout(o,msg)) return result+1;
        NotifyAttrChanges(o,msg->gpl_GInfo,0,GA_ID,G(o)->GadgetID,DTA_Busy,FALSE,TAG_DONE);
    }
    return 0;
}

/* Reflow in process context; no layout is performed by GM_RENDER. */
IPTR Md4a__DTM_PROCLAYOUT(Class *cl, Object *o, struct gpLayout *msg)
{
    struct gpLayout layout = *msg;
    DoSuperMethodA(cl,o,(Msg)msg);
    layout.MethodID = DTM_ASYNCLAYOUT;
    return DoMethodA(o,(Msg)&layout);
}

/* Refresh detached scaled buffers while holding the exclusive layout lock.
 * The original pixels remain authoritative; allocation failure retains the
 * caption and outline. The total additional cache cannot exceed the originals. */
static void UpdateImageScales(struct Md4aData *data,const struct MarkdownLayout *layout)
{
    unsigned i;
    size_t j;
    for(i=0;i<data->image_count;++i)
    {
        struct MarkdownImage *image=&data->images[i];
        const struct MarkdownPaint *p=NULL;
        for(j=0;j<layout->count;++j)
            if(layout->items[j].kind==MP_IMAGE && layout->items[j].offset==image->token)
            {p=&layout->items[j]; break;}
        if(p && image->scaled && image->scaled_width==p->w && image->scaled_height==p->h) continue;
        free(image->scaled); image->scaled=NULL;
        image->scaled_width=image->scaled_height=0;
        if(!p || (p->w==image->width && p->h==image->height)) continue;
        image->scaled=malloc((size_t)p->w*p->h*3);
        if(image->scaled && MarkdownScaleRGB(image->pixels,image->width,image->height,
            image->scaled,p->w,p->h))
        {
            image->scaled_width=p->w; image->scaled_height=p->h;
        }
        else {free(image->scaled); image->scaled=NULL;}
    }
}

/* Atomically publish replacement geometry and pixel-based scroll extents. */
IPTR Md4a__DTM_ASYNCLAYOUT(Class *cl, Object *o, struct gpLayout *msg)
{
    struct Md4aData *data = INST_DATA(cl,o);
    struct DTSpecialInfo *si = G(o)->SpecialInfo;
    struct IBox *domain = NULL;
    struct MarkdownLayout replacement;
    LONG width,height,topv,toph,totalv,totalh;
    STRPTR title = NULL;
    if (!si) return 0;
    ObtainSemaphore(&si->si_Lock);
    GetDTAttrs(o,DTA_Domain,(IPTR)&domain,DTA_Name,(IPTR)&title,TAG_DONE);
    if (!domain || domain->Width <= 0 || domain->Height <= 0) goto fail;
    width=domain->Width; height=domain->Height;
    if (data->layout_width != width)
    {
        if (!MarkdownLayoutDocument(&data->document,&data->metrics,width,&replacement)) goto fail;
        UpdateImageScales(data,&replacement);
        MarkdownFreeLayout(&data->layout);
        data->layout=replacement; data->layout_width=width;
        ++data->layout_generation;
        data->selected=FALSE; si->si_Flags&=~DTSIF_HIGHLIGHT;
    }
    si->si_VertUnit=si->si_HorizUnit=1;
    si->si_VisVert=height; si->si_VisHoriz=width;
    si->si_TotVert=totalv=data->layout.height; si->si_TotHoriz=totalh=data->layout.width;
    si->si_TopVert=topv=MAX(0,MIN(si->si_TopVert,totalv-height));
    si->si_TopHoriz=toph=MAX(0,MIN(si->si_TopHoriz,totalh-width));
    ReleaseSemaphore(&si->si_Lock);
    if (msg->gpl_GInfo)
        NotifyAttrChanges(o,msg->gpl_GInfo,0,GA_ID,G(o)->GadgetID,
            DTA_VertUnit,1,DTA_HorizUnit,1,DTA_VisibleVert,height,DTA_TotalVert,totalv,
            DTA_VisibleHoriz,width,DTA_TotalHoriz,totalh,DTA_TopVert,topv,DTA_TopHoriz,toph,
            DTA_Title,(IPTR)title,DTA_Busy,FALSE,DTA_Sync,TRUE,TAG_DONE);
    return TRUE;
fail:
    ReleaseSemaphore(&si->si_Lock);
    if (msg->gpl_GInfo)
        NotifyAttrChanges(o,msg->gpl_GInfo,0,GA_ID,G(o)->GadgetID,DTA_Busy,FALSE,TAG_DONE);
    return 0;
}

/* Clip filled rectangles to the private viewport bitmap. */
static void Fill(struct RastPort *rp,LONG x,LONG y,LONG w,LONG h,LONG vw,LONG vh,ULONG pen)
{
    LONG right=MIN(vw,x+w),bottom=MIN(vh,y+h);
    x=MAX(0,x); y=MAX(0,y);
    if (x<right && y<bottom)
    {
        SetAPen(rp,pen);
        RectFill(rp,x,y,right-1,bottom-1);
    }
}

/* Clip both source and destination before invoking the native RGB writer.
 * On indexed screens the visible caption remains the readable fallback. */
static void PaintImage(struct Md4aData *data,struct RastPort *rp,
    const struct MarkdownPaint *p,LONG x,LONG y,LONG width,LONG height,ULONG edge,ULONG bg)
{
    struct Library *CyberGfxBase=data->cyber_base;
    unsigned i;
    LONG left=MAX(0,x),top=MAX(0,y),right=MIN(width,x+p->w),bottom=MIN(height,y+p->h);
    if(left>=right || top>=bottom) return;
    if(CyberGfxBase && GetBitMapAttr(rp->BitMap,BMA_DEPTH)>=15)
        for(i=0;i<data->image_count;++i)
        {
            const struct MarkdownImage *image=&data->images[i];
            const UBYTE *pixels;
            if(image->token!=p->offset) continue;
            if(p->w==image->width && p->h==image->height) pixels=image->pixels;
            else if(p->w==image->scaled_width && p->h==image->scaled_height) pixels=image->scaled;
            else pixels=NULL;
            if(pixels && WritePixelArray((APTR)pixels,left-x,top-y,
                p->w*3,rp,left,top,right-left,bottom-top,RECTFMT_RGB)==
                (ULONG)((right-left)*(bottom-top))) return;
            break;
        }
    Fill(rp,x,y,p->w,p->h,width,height,bg);
    Fill(rp,x,y,p->w,1,width,height,edge);
    Fill(rp,x,y+p->h-1,p->w,1,width,height,edge);
    Fill(rp,x,y,1,p->h,width,height,edge);
    Fill(rp,x+p->w-1,y,1,p->h,width,height,edge);
}

/* Paint all backgrounds before text; the offscreen bitmap clips text edges.
 * The final blit uses the caller's RastPort and its existing layer clipping. */
static void PaintDocument(struct Md4aData *data,struct RastPort *rp,
    LONG topx,LONG topy,LONG width,LONG height,const struct DrawInfo *di)
{
    ULONG fg=1,bg=0,fill=0,filltext=1,edge=1;
    size_t i;
    if (di && di->dri_Pens && di->dri_NumPens > BACKGROUNDPEN)
    {
        fg=di->dri_Pens[TEXTPEN]; bg=di->dri_Pens[BACKGROUNDPEN];
        fill=di->dri_Pens[FILLPEN];
        filltext=di->dri_Pens[FILLTEXTPEN]; edge=di->dri_Pens[SHADOWPEN];
    }
    SetDrMd(rp,JAM1);
    Fill(rp,0,0,width,height,width,height,bg);
    for (i=0;i<data->layout.count;++i)
    {
        const struct MarkdownPaint *p=&data->layout.items[i];
        LONG x=p->x-topx,y=p->y-topy;
        if (y+p->h<=0 || y>=height || x+p->w<=0 || x>=width) continue;
        if (p->kind==MP_CODE_BG || p->kind==MP_HEADER_BG || (p->kind==MP_TEXT && (p->style&MS_CODE)))
            Fill(rp,x,y,p->w,p->h,width,height,fill);
    }
    for (i=0;i<data->layout.count;++i)
    {
        const struct MarkdownPaint *p=&data->layout.items[i];
        LONG x=p->x-topx,y=p->y-topy,w=p->w,h=p->h;
        if (y+h<=0 || y>=height || x+w<=0 || x>=width) continue;
        switch (p->kind)
        {
            case MP_TEXT:
                ApplyFont(data,rp,p->font,p->style);
                /* Link underlining is independent of the screen's highlight pen.
                 * Use the text pen paired with the actual background. */
                SetAPen(rp,p->style&(MS_CODE|MS_PRE|MS_TABLEHEAD)?filltext:fg);
                Move(rp,x,y+data->metrics.baseline[p->font]);
                Text(rp,(CONST_STRPTR)data->document.text+p->offset,(WORD)p->length);
                if (p->style&MS_STRIKE)
                    Fill(rp,x,y+h/2,w,1,width,height,p->style&(MS_CODE|MS_PRE|MS_TABLEHEAD)?filltext:fg);
                if (data->selected)
                {
                    struct MarkdownSpan span;
                    if (MarkdownSelectionSpan(&data->document,&data->metrics,p,&data->selection,&span))
                    {
                        LONG sx=span.x-topx;
                        Fill(rp,sx,y,span.width,h,width,height,fg);
                        SetAPen(rp,bg);
                        Move(rp,sx,y+data->metrics.baseline[p->font]);
                        Text(rp,(CONST_STRPTR)data->document.text+p->offset+span.first,(WORD)span.length);
                        if (p->style&MS_STRIKE) Fill(rp,sx,y+h/2,span.width,1,width,height,bg);
                    }
                }
                break;
            case MP_IMAGE: PaintImage(data,rp,p,x,y,width,height,edge,bg); break;
            case MP_CELL: case MP_CHECK:
                Fill(rp,x,y,w,1,width,height,edge);
                Fill(rp,x,y+h-1,w,1,width,height,edge);
                Fill(rp,x,y,1,h,width,height,edge);
                Fill(rp,x+w-1,y,1,h,width,height,edge);
                if (p->kind==MP_CHECK && (p->style&MS_CHECKED))
                {
                    SetAPen(rp,fg);
                    Move(rp,x+2,y+h/2); Draw(rp,x+w/2,y+h-3);
                    Draw(rp,x+w-2,y+2);
                }
                break;
            case MP_BULLET: Fill(rp,x+w/3,y+h/3,MAX(2,w/3),MAX(2,h/3),width,height,fg); break;
            case MP_RULE: case MP_QUOTE: Fill(rp,x,y,w,h,width,height,edge); break;
            default: break;
        }
    }
}

/* Draw a complete viewport without mutating the caller's RastPort state. */
IPTR Md4a__GM_RENDER(Class *cl, Object *o, struct gpRender *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    struct DTSpecialInfo *si=G(o)->SpecialInfo;
    struct IBox *domain=NULL;
    struct RastPort rp;
    struct BitMap *bitmap;
    LONG w,h;
    IPTR result=FALSE;
    if (!si || !msg->gpr_RPort || !msg->gpr_RPort->BitMap ||
        (si->si_Flags&DTSIF_LAYOUT) || !AttemptSemaphoreShared(&si->si_Lock)) return FALSE;
    if (!GetAttr(DTA_Domain,o,(IPTR *)&domain) || !domain) goto done;
    w=domain->Width; h=domain->Height;
    if (w<=0 || h<=0 || w!=data->layout_width || w>4096 || h>4096 || w*h>4194304) goto done;
    bitmap=AllocBitMap(w,h,GetBitMapAttr(msg->gpr_RPort->BitMap,BMA_DEPTH),BMF_MINPLANES,msg->gpr_RPort->BitMap);
    if (!bitmap) goto done;
    InitRastPort(&rp); rp.BitMap=bitmap;
    PaintDocument(data,&rp,si->si_TopHoriz,si->si_TopVert,w,h,msg->gpr_GInfo?msg->gpr_GInfo->gi_DrInfo:NULL);
    BltBitMapRastPort(bitmap,0,0,msg->gpr_RPort,domain->Left,domain->Top,w,h,0xc0);
    WaitBlit(); FreeBitMap(bitmap); result=TRUE;
done:
    ReleaseSemaphore(&si->si_Lock);
    return result;
}

/* Refresh after releasing the layout semaphore. No port is retained. */
static void RefreshSelection(Object *o,struct GadgetInfo *gi)
{
    struct RastPort *rp;
    if (gi && (rp=ObtainGIRPort(gi)))
    {
        DoMethod(o,GM_RENDER,(IPTR)gi,(IPTR)rp,GREDRAW_REDRAW);
        ReleaseGIRPort(rp);
    }
}

/* Clear selection before the superclass enters its shared input lock.
 * AROS DATATYPESCLASS calls DTM_CLEARSELECTED inside that lock on a new mark. */
IPTR Md4a__GM_GOACTIVE(Class *cl,Object *o,struct gpInput *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    struct DTSpecialInfo *si=G(o)->SpecialInfo;
    struct InputEvent *event=msg->gpi_IEvent;
    data->link_active=FALSE;
    if (si && event && event->ie_Class==IECLASS_RAWMOUSE && event->ie_Code==IECODE_LBUTTON &&
        !(si->si_Flags&(DTSIF_DRAGSELECT|DTSIF_LAYOUT)) && AttemptSemaphoreShared(&si->si_Lock))
    {
        int target;
        if(msg->gpi_Mouse.X>=0 && msg->gpi_Mouse.X<si->si_VisHoriz &&
           msg->gpi_Mouse.Y>=0 && msg->gpi_Mouse.Y<si->si_VisVert)
        {
            data->pressed_link=MarkdownLinkAt(&data->layout,si->si_TopHoriz+msg->gpi_Mouse.X,
                si->si_TopVert+msg->gpi_Mouse.Y,&target);
            data->pressed_generation=data->layout_generation;
            data->link_active=data->pressed_link!=0;
        }
        ReleaseSemaphore(&si->si_Lock);
        if(data->link_active) return GMR_MEACTIVE;
    }
    if (si && msg->gpi_IEvent && (si->si_Flags&DTSIF_DRAGSELECT))
    {
        /* The native superclass transports selection coordinates as WORDs. */
        if (si->si_TopVert>=32768 || si->si_TopHoriz>=32768) return GMR_NOREUSE;
        if ((si->si_Flags&DTSIF_HIGHLIGHT) && !DoMethod(o,DTM_CLEARSELECTED,(IPTR)msg->gpi_GInfo)) return GMR_NOREUSE;
    }
    return DoSuperMethodA(cl,o,(Msg)msg);
}

/* An internal link activates only on release over the same link, with the
 * same layout generation. The input task never waits for a layout lock. */
IPTR Md4a__GM_HANDLEINPUT(Class *cl,Object *o,struct gpInput *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    struct DTSpecialInfo *si=G(o)->SpecialInfo;
    struct InputEvent *event=msg->gpi_IEvent;
    LONG top=0; BOOL moved=FALSE;
    if(!data->link_active) return DoSuperMethodA(cl,o,(Msg)msg);
    if(!event || event->ie_Class!=IECLASS_RAWMOUSE) return GMR_MEACTIVE;
    if(event->ie_Code==IECODE_RBUTTON) return GMR_NOREUSE;
    if(event->ie_Code!=(IECODE_LBUTTON|IECODE_UP_PREFIX)) return GMR_MEACTIVE;
    if(si && !(si->si_Flags&DTSIF_LAYOUT) && AttemptSemaphore(&si->si_Lock))
    {
        int target;
        if(data->pressed_generation==data->layout_generation &&
           msg->gpi_Mouse.X>=0 && msg->gpi_Mouse.X<si->si_VisHoriz &&
           msg->gpi_Mouse.Y>=0 && msg->gpi_Mouse.Y<si->si_VisVert &&
           MarkdownLinkAt(&data->layout,si->si_TopHoriz+msg->gpi_Mouse.X,
               si->si_TopVert+msg->gpi_Mouse.Y,&target)==data->pressed_link)
        {
            top=MAX(0,MIN(target,si->si_TotVert-si->si_VisVert));
            si->si_TopVert=top; moved=TRUE;
        }
        ReleaseSemaphore(&si->si_Lock);
    }
    if(moved && msg->gpi_GInfo)
    {
        NotifyAttrChanges(o,msg->gpi_GInfo,0,GA_ID,G(o)->GadgetID,DTA_TopVert,top,DTA_Sync,TRUE,TAG_DONE);
        RefreshSelection(o,msg->gpi_GInfo);
    }
    return GMR_NOREUSE;
}

/* Cancel the private click gesture; native marking still belongs to the
 * superclass, including its own inactive processing. */
IPTR Md4a__GM_GOINACTIVE(Class *cl,Object *o,struct gpGoInactive *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    if(data->link_active) {data->link_active=FALSE; return 0;}
    return DoSuperMethodA(cl,o,(Msg)msg);
}

/* DTM_SELECT uses inclusive document coordinates from DATATYPESCLASS.
 * Keep a half-open rectangle, protected by the same lock as its geometry.
 * Input-task calls never wait for the layout process. */
IPTR Md4a__DTM_SELECT(Class *cl,Object *o,struct dtSelect *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    struct DTSpecialInfo *si=G(o)->SpecialInfo;
    struct MarkdownSelection *r=&data->selection;
    struct IBox box;
    BOOL selected;
    if (!si || !AttemptSemaphore(&si->si_Lock)) return FALSE;
    r->left=MAX(0,msg->dts_Select.MinX); r->top=MAX(0,msg->dts_Select.MinY);
    r->right=MIN(data->layout.width,(LONG)msg->dts_Select.MaxX+1);
    r->bottom=MIN(data->layout.height,(LONG)msg->dts_Select.MaxY+1);
    data->selected=msg->dts_Select.MinX>=0 && msg->dts_Select.MinY>=0 &&
        (!msg->dts_GInfo || (si->si_TopVert<32768 && si->si_TopHoriz<32768)) &&
        r->right>r->left && r->bottom>r->top &&
        r->right-r->left<=32767 && r->bottom-r->top<=32767;
    selected=data->selected;
    if (selected)
    {
        box.Left=r->left; box.Top=r->top; box.Width=r->right-r->left; box.Height=r->bottom-r->top;
        SetAttrs(o,DTA_SelectDomain,(IPTR)&box,TAG_DONE);
        si->si_Flags|=DTSIF_HIGHLIGHT;
    }
    else si->si_Flags&=~DTSIF_HIGHLIGHT;
    ReleaseSemaphore(&si->si_Lock);
    RefreshSelection(o,msg->dts_GInfo);
    return selected;
}

/* Clearing is idempotent and a width-changing reflow also clears the mark. */
IPTR Md4a__DTM_CLEARSELECTED(Class *cl,Object *o,struct dtGeneral *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    struct DTSpecialInfo *si=G(o)->SpecialInfo;
    if (!si || !AttemptSemaphore(&si->si_Lock)) return FALSE;
    data->selected=FALSE; si->si_Flags&=~DTSIF_HIGHLIGHT;
    ReleaseSemaphore(&si->si_Lock);
    RefreshSelection(o,msg->dtg_GInfo);
    return TRUE;
}

/* Write the standard FTXT/CHRS clipboard form through the native IFF owner.
 * Pop both chunks explicitly to propagate finalization errors. */
static BOOL CopyToClipboard(char *text,size_t length)
{
    struct Library *IFFParseBase=OpenLibrary("iffparse.library",33);
    struct IFFHandle *iff;
    struct ClipboardHandle *clip;
    BOOL ok=FALSE;
    if (!IFFParseBase) return FALSE;
    if ((iff=AllocIFF()))
    {
        if ((clip=OpenClipboard(0)))
        {
            iff->iff_Stream=(IPTR)clip;
            InitIFFasClip(iff);
            if (!OpenIFF(iff,IFFF_WRITE))
            {
                if (!PushChunk(iff,MAKE_ID('F','T','X','T'),MAKE_ID('F','O','R','M'),IFFSIZE_UNKNOWN))
                {
                    if (!PushChunk(iff,0,MAKE_ID('C','H','R','S'),length))
                    {
                        ok=WriteChunkBytes(iff,text,length)==(LONG)length;
                        if (PopChunk(iff)) ok=FALSE;
                    }
                    if (PopChunk(iff)) ok=FALSE;
                }
                CloseIFF(iff);
            }
            CloseClipboard(clip);
        }
        FreeIFF(iff);
    }
    CloseLibrary(IFFParseBase);
    return ok;
}

/* MultiView calls DTM_COPY from process context, without GadgetInfo.
 * Snapshot while geometry is locked; release before clipboard I/O. */
IPTR Md4a__DTM_COPY(Class *cl,Object *o,struct dtGeneral *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    struct DTSpecialInfo *si=G(o)->SpecialInfo;
    size_t length;
    char *text;
    BOOL ok;
    (void)msg;
    if (!si || FindTask(NULL)->tc_Node.ln_Type!=NT_PROCESS) return FALSE;
    ObtainSemaphoreShared(&si->si_Lock);
    text=MarkdownCopyText(&data->document,&data->layout,&data->metrics,
        data->selected?&data->selection:NULL,&length);
    ReleaseSemaphore(&si->si_Lock);
    if (!text) return FALSE;
    ok=CopyToClipboard(text,length);
    free(text);
    return ok;
}

/* Print the complete semantic text through the caller's open printer request.
 * The snapshot is independent of viewport and marking; no layout lock is
 * held while the device is working. Return the native printer error code. */
IPTR Md4a__DTM_PRINT(Class *cl,Object *o,struct dtPrint *msg)
{
    struct Md4aData *data=INST_DATA(cl,o);
    struct DTSpecialInfo *si=G(o)->SpecialInfo;
    struct Task *task=FindTask(NULL);
    struct IOStdReq *pio;
    struct IORequest *io;
    struct MsgPort *port;
    size_t length;
    char *text;
    ULONG mask;
    LONG result;
    BOOL cancelled=FALSE;

    if (!si || task->tc_Node.ln_Type!=NT_PROCESS || !msg->dtp_PIO)
        return PDERR_CANCEL;
    pio=&msg->dtp_PIO->ios;
    io=(struct IORequest *)pio;
    port=pio->io_Message.mn_ReplyPort;
    if (!port || port->mp_SigTask!=task || port->mp_SigBit>=32 ||
        (port->mp_Flags&PF_ACTION)!=PA_SIGNAL || !pio->io_Device)
        return PDERR_CANCEL;
    mask=1UL<<port->mp_SigBit;
    if (mask==SIGBREAKF_CTRL_C || (SetSignal(0,SIGBREAKF_CTRL_C)&SIGBREAKF_CTRL_C))
        return PDERR_CANCEL;

    ObtainSemaphoreShared(&si->si_Lock);
    text=MarkdownCopyText(&data->document,&data->layout,&data->metrics,NULL,&length);
    ReleaseSemaphore(&si->si_Lock);
    if (!text) return PDERR_CANCEL;
    if (SetSignal(0,SIGBREAKF_CTRL_C)&SIGBREAKF_CTRL_C)
    {
        free(text);
        return PDERR_CANCEL;
    }

    pio->io_Command=CMD_WRITE;
    pio->io_Data=text;
    pio->io_Length=length;
    pio->io_Actual=0;
    SendIO(io);
    while (!CheckIO(io))
    {
        if (Wait(mask|SIGBREAKF_CTRL_C)&SIGBREAKF_CTRL_C)
        {
            cancelled=TRUE;
            if (!CheckIO(io)) AbortIO(io);
            break;
        }
    }
    result=WaitIO(io);
    if (cancelled || (SetSignal(0,SIGBREAKF_CTRL_C)&SIGBREAKF_CTRL_C))
        result=PDERR_CANCEL;
    else if (!result && pio->io_Actual!=length)
        result=PDERR_CANCEL;
    pio->io_Data=NULL;
    pio->io_Length=0;
    free(text);
    return (IPTR)result;
}
