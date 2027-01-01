/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "md4c/md4c.h"
#include "md4c/entity.h"
#include "markdown_render.h"

#define FLAGS (MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS | \
    MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_FOOTNOTES | MD_FLAG_NOHTML)
#define MARGIN 8
#define INDENT 14
#define CELL_PAD 6
#define MAX_COLUMNS 128
#define MAX_PAINT_WIDTH 32767
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))

/* Bounded dynamic storage; do not overwrite the old allocation on failure. */
static void *Grow(void *old, size_t *capacity, size_t needed, size_t unit, size_t limit)
{
    size_t n = *capacity ? *capacity : 64;
    void *p;
    if (needed > limit) return NULL;
    if (needed <= *capacity) return old;
    while (n < needed) n = MIN(n * 2, limit);
    p = realloc(old, n * unit);
    if (p) *capacity = n;
    return p;
}

struct ParseState
{
    struct MarkdownDocument *doc;
    unsigned heading, bold, italic, link, strike, code, pre, underline, tablehead;
    unsigned quote, depth, numbered[64], next[64];
};

/* Append a semantic event, copying transient parser payload. */
static int Emit(struct ParseState *s, unsigned kind, unsigned arg,
    const char *text, size_t n)
{
    struct MarkdownDocument *d = s->doc;
    struct MarkdownToken *p, *t;
    char *buffer;
    unsigned style = (s->bold || s->heading ? MS_BOLD : 0) |
        (s->italic ? MS_ITALIC : 0) | (s->link ? MS_LINK : 0) |
        (s->strike ? MS_STRIKE : 0) | (s->code ? MS_CODE : 0) |
        (s->pre ? MS_PRE : 0) | (s->underline ? MS_UNDERLINE : 0) |
        (s->tablehead ? MS_TABLEHEAD : 0);
    unsigned font = s->heading ? s->heading : (s->code || s->pre ? MF_MONO : MF_BODY);
    if (n)
    {
        if (n > MD4A_MAX_SOURCE * 2U - d->used) return 1;
        buffer = Grow(d->text, &d->text_capacity, d->used+n, 1, MD4A_MAX_SOURCE*2U);
        if (!buffer) return 1;
        d->text = buffer;
    }
    /* Merge contiguous text of equal semantic style, including entities. */
    if (kind == MK_TEXT && n && d->count)
    {
        t = &d->tokens[d->count-1];
        if (t->kind == kind && t->style == style && t->font == font &&
            t->indent == s->depth && t->quote == s->quote)
        {
            memcpy(d->text+d->used, text, n);
            t->length += n; d->used += n;
            return 0;
        }
    }
    p = Grow(d->tokens, &d->capacity, d->count+1, sizeof(*p), MD4A_MAX_ITEMS);
    if (!p) return 1;
    d->tokens = p; t = &p[d->count++];
    t->kind = kind; t->arg = arg; t->style = style; t->font = font;
    t->indent = s->depth; t->quote = s->quote; t->offset = d->used; t->length = n;
    if (n) memcpy(d->text+d->used, text, n);
    d->used += n;
    return 0;
}

/* Map Unicode scalar to the currently supported native 8-bit display set. */
static int Scalar(struct ParseState *s, unsigned cp)
{
    char c = (cp >= 32 && cp <= 126) || (cp >= 160 && cp <= 255) ? (char)cp : '?';
    if (cp == 0xa0) c = ' ';
    return Emit(s, MK_TEXT, 0, &c, 1);
}

/* Consume complete UTF-8 sequences, preserving structural line breaks. */
static int Feed(struct ParseState *s, const char *text, size_t n)
{
    size_t i = 0;
    while (i < n)
    {
        unsigned c = (unsigned char)text[i++], cp, need, j, minimum;
        if (c == '\n' || c == '\r')
        {
            if (c == '\r' && i<n && text[i]=='\n') ++i;
            if (Emit(s, MK_BREAK, 0, NULL, 0)) return 1;
        }
        else if (c == '\t')
        {
            if (Emit(s, MK_TEXT, 0, "    ", 4)) return 1;
        }
        else if (c < 128)
        {
            if (Scalar(s,c)) return 1;
        }
        else
        {
            if (c>=0xc2 && c<=0xdf) { cp=c&31; need=1; minimum=0x80; }
            else if (c>=0xe0 && c<=0xef) { cp=c&15; need=2; minimum=0x800; }
            else if (c>=0xf0 && c<=0xf4) { cp=c&7; need=3; minimum=0x10000; }
            else { if (Scalar(s,0xfffd)) return 1; continue; }
            for (j=0; j<need && i<n && ((unsigned char)text[i]&0xc0)==0x80; ++j)
                cp=(cp<<6)|((unsigned char)text[i++]&63);
            if (j!=need || cp<minimum || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff)) cp=0xfffd;
            if (Scalar(s,cp)) return 1;
        }
    }
    return 0;
}

/* Preserve named and numeric entity semantics without borrowing parser data. */
static int Entity(struct ParseState *s, const char *text, MD_SIZE n)
{
    if (n>3 && text[1]=='#')
    {
        unsigned cp=0, base=10, digit; MD_SIZE i=2;
        if (text[i]=='x'||text[i]=='X') {base=16; ++i;}
        for (;i<n-1;++i)
        {
            unsigned char c=text[i];
            if (c>='0'&&c<='9') digit=c-'0';
            else if (c>='a'&&c<='f') digit=c-'a'+10;
            else if (c>='A'&&c<='F') digit=c-'A'+10;
            else return Feed(s,text,n);
            if (digit>=base || cp>(0x10ffff-digit)/base) return Scalar(s,0xfffd);
            cp=cp*base+digit;
        }
        return Scalar(s,cp);
    }
    else
    {
        const ENTITY *e=entity_lookup(text,n);
        if (e) return Scalar(s,e->codepoints[0]) ||
            (e->codepoints[1] && Scalar(s,e->codepoints[1]));
    }
    return Feed(s,text,n);
}

/* Format only short generated list/footnote labels. */
static int Number(struct ParseState *s, unsigned n, int footnote)
{
    char buf[24]; int len=snprintf(buf,sizeof(buf),footnote?"[%u]":"%u. ",n);
    return len<0 || (size_t)len>=sizeof(buf) || Emit(s,footnote?MK_TEXT:MK_NUMBER,0,buf,len);
}

/* Preserve block distinctions for the independent layout engine. */
static int EnterBlock(MD_BLOCKTYPE type, void *detail, void *userdata)
{
    struct ParseState *s=userdata;
    switch(type)
    {
        case MD_BLOCK_H:
            if (Emit(s,MK_GAP,0,NULL,0)) return 1;
            s->heading=((MD_BLOCK_H_DETAIL *)detail)->level;
            return Emit(s,MK_HEADING,0,NULL,0);
        case MD_BLOCK_QUOTE: ++s->quote; return Emit(s,MK_BREAK,0,NULL,0);
        case MD_BLOCK_UL: case MD_BLOCK_OL:
            if(s->depth==64) return 1;
            s->numbered[s->depth]=type==MD_BLOCK_OL;
            s->next[s->depth]=type==MD_BLOCK_OL?((MD_BLOCK_OL_DETAIL *)detail)->start:0;
            ++s->depth; return Emit(s,MK_BREAK,0,NULL,0);
        case MD_BLOCK_LI:
        {
            MD_BLOCK_LI_DETAIL *li=detail;
            if(!s->depth || Emit(s,MK_BREAK,0,NULL,0)) return 1;
            if(li->is_task) return Emit(s,MK_CHECK,li->task_mark!=' ',NULL,0);
            if(s->numbered[s->depth-1]) return Number(s,s->next[s->depth-1]++,0);
            return Emit(s,MK_BULLET,0,NULL,0);
        }
        case MD_BLOCK_CODE:
            if(Emit(s,MK_GAP,0,NULL,0)) return 1;
            ++s->pre; return 0;
        case MD_BLOCK_HR: return Emit(s,MK_RULE,0,NULL,0);
        case MD_BLOCK_TABLE:
            return Emit(s,MK_TABLE,((MD_BLOCK_TABLE_DETAIL *)detail)->col_count,NULL,0);
        case MD_BLOCK_TR: return Emit(s,MK_ROW,0,NULL,0);
        case MD_BLOCK_TH: case MD_BLOCK_TD:
            if(type==MD_BLOCK_TH) {++s->bold; ++s->tablehead;}
            return Emit(s,MK_CELL,(type==MD_BLOCK_TH) | (((MD_BLOCK_TD_DETAIL *)detail)->align << 1),NULL,0);
        case MD_BLOCK_FOOTNOTE_DEF:
            return Emit(s,MK_FOOTNOTE,((MD_BLOCK_FOOTNOTE_DEF_DETAIL *)detail)->id,NULL,0) ||
                Number(s,((MD_BLOCK_FOOTNOTE_DEF_DETAIL *)detail)->id,1) || Emit(s,MK_TEXT,0," ",1);
        default: return 0;
    }
}

/* Close structural state; paragraph gaps are suppressed inside lists/tables. */
static int LeaveBlock(MD_BLOCKTYPE type, void *detail, void *userdata)
{
    struct ParseState *s=userdata; (void)detail;
    switch(type)
    {
        case MD_BLOCK_H: s->heading=0; return Emit(s,MK_ENDHEADING,0,NULL,0) || Emit(s,MK_GAP,0,NULL,0);
        case MD_BLOCK_QUOTE: --s->quote; return Emit(s,MK_GAP,0,NULL,0);
        case MD_BLOCK_UL: case MD_BLOCK_OL: --s->depth; return Emit(s,s->depth?MK_BREAK:MK_GAP,0,NULL,0);
        case MD_BLOCK_LI: return Emit(s,MK_BREAK,0,NULL,0);
        case MD_BLOCK_P: return Emit(s,s->depth?MK_BREAK:MK_GAP,0,NULL,0);
        case MD_BLOCK_CODE:
            --s->pre; return Emit(s,MK_GAP,0,NULL,0);
        case MD_BLOCK_TH: --s->bold; --s->tablehead; return 0;
        case MD_BLOCK_TR: return Emit(s,MK_ENDROW,0,NULL,0);
        case MD_BLOCK_TABLE: return Emit(s,MK_ENDTABLE,0,NULL,0);
        case MD_BLOCK_FOOTNOTE_DEF: return Emit(s,MK_GAP,0,NULL,0);
        default: return 0;
    }
}

/* Track styling and retain the image target and readable alternative text. */
static int EnterSpan(MD_SPANTYPE type, void *detail, void *userdata)
{
    struct ParseState *s=userdata;
    switch(type)
    {
        case MD_SPAN_EM: ++s->italic; break;
        case MD_SPAN_STRONG: ++s->bold; break;
        case MD_SPAN_U: ++s->underline; break;
        case MD_SPAN_A:
        {
            const MD_ATTRIBUTE *href=&((MD_SPAN_A_DETAIL *)detail)->href;
            ++s->link;
            return Emit(s,MK_LINK_BEGIN,0,href->text,href->size);
        }
        case MD_SPAN_CODE: ++s->code; break;
        case MD_SPAN_DEL: ++s->strike; break;
        case MD_SPAN_IMG:
        {
            const MD_ATTRIBUTE *src=&((MD_SPAN_IMG_DETAIL *)detail)->src;
            return Emit(s,MK_IMAGE_BEGIN,0,src->text,src->size) ||
                Emit(s,MK_TEXT,0,"[image: ",8);
        }
        case MD_SPAN_FOOTNOTE_REF:
        {
            unsigned id=((MD_SPAN_FOOTNOTE_REF_DETAIL *)detail)->id;
            int error;
            if(s->link) return Number(s,id,1);
            ++s->link;
            error=Emit(s,MK_LINK_BEGIN,id,NULL,0) || Number(s,id,1);
            --s->link;
            return error || Emit(s,MK_LINK_END,0,NULL,0);
        }
        default: break;
    }
    return 0;
}

/* Match span entry state without emitting Markdown delimiter text. */
static int LeaveSpan(MD_SPANTYPE type, void *detail, void *userdata)
{
    struct ParseState *s=userdata; (void)detail;
    switch(type)
    {
        case MD_SPAN_EM: --s->italic; break;
        case MD_SPAN_STRONG: --s->bold; break;
        case MD_SPAN_U: --s->underline; break;
        case MD_SPAN_A: --s->link; return Emit(s,MK_LINK_END,0,NULL,0);
        case MD_SPAN_CODE: --s->code; break;
        case MD_SPAN_DEL: --s->strike; break;
        case MD_SPAN_IMG: return Emit(s,MK_TEXT,0,"]",1) || Emit(s,MK_IMAGE_END,0,NULL,0);
        default: break;
    }
    return 0;
}

/* Dispatch parser text events; soft breaks participate in normal reflow. */
static int TextEvent(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE n, void *userdata)
{
    struct ParseState *s=userdata;
    switch(type)
    {
        case MD_TEXT_BR: return Emit(s,MK_BREAK,0,NULL,0);
        case MD_TEXT_SOFTBR: return Emit(s,MK_TEXT,0," ",1);
        case MD_TEXT_NULLCHAR: return Scalar(s,0xfffd);
        case MD_TEXT_ENTITY: return Entity(s,text,n);
        default: return Feed(s,text,n);
    }
}

/* The caller supplies an empty document and owns the successful result. */
int MarkdownParse(struct MarkdownDocument *d, const char *source, size_t n)
{
    struct ParseState s; MD_PARSER parser;
    memset(d,0,sizeof(*d)); memset(&s,0,sizeof(s)); memset(&parser,0,sizeof(parser));
    if (!source || n>MD4A_MAX_SOURCE) return 0;
    s.doc=d; parser.flags=FLAGS;
    parser.enter_block=EnterBlock; parser.leave_block=LeaveBlock;
    parser.enter_span=EnterSpan; parser.leave_span=LeaveSpan; parser.text=TextEvent;
    if(md_parse(source,(MD_SIZE)n,&parser,&s)) { MarkdownFreeDocument(d); return 0; }
    return 1;
}

/* Release all document-owned allocations. */
void MarkdownFreeDocument(struct MarkdownDocument *d)
{
    free(d->tokens); free(d->text); memset(d,0,sizeof(*d));
}

struct Flow
{
    struct MarkdownLayout *out;
    const struct MarkdownMetrics *m;
    int x,y,left,right,line_h,ascent,quote,pre,active,gap;
    int cols,cell,row_y,row_bottom,header,align,hanging;
    int column[MAX_COLUMNS+1];
    size_t start,link;
};

/* Append one bounded paint primitive; geometry is document-local. */
static int Paint(struct Flow *f, unsigned kind, unsigned style, unsigned font,
    int x,int y,int w,int h,size_t off,size_t n)
{
    struct MarkdownPaint *p;
    if(w<0 || w>MAX_PAINT_WIDTH || h<0 || x<0 || x>MAX_PAINT_WIDTH-w || y<0 || y>(int)MD4A_MAX_HEIGHT-h) return 0;
    f->out->width=MAX(f->out->width,x+w);
    p=Grow(f->out->items,&f->out->capacity,f->out->count+1,sizeof(*p),MD4A_MAX_ITEMS);
    if(!p) return 0;
    f->out->items=p; p+=f->out->count++;
    p->kind=kind; p->style=style; p->font=font; p->x=x; p->y=y;
    p->w=w; p->h=h; p->offset=off; p->length=n;
    p->link=kind==MP_TEXT?f->link:0; p->target_y=-1;
    return 1;
}

/* Align mixed fonts on a shared baseline; append decorations separately. */
static int FinishLine(struct Flow *f)
{
    size_t i; int shift=0;
    if(!f->active) return 1;
    if(f->cols && f->right>f->x)
        shift=f->align==MD_ALIGN_RIGHT?f->right-f->x:
            f->align==MD_ALIGN_CENTER?(f->right-f->x)/2:0;
    if(f->y>(int)MD4A_MAX_HEIGHT-f->line_h-3) return 0;
    for(i=f->start;i<f->out->count;++i)
    {
        struct MarkdownPaint *p=&f->out->items[i];
        p->x+=shift;
        if(p->kind==MP_TEXT) p->y=f->y+f->ascent-f->m->baseline[p->font];
        else p->y=f->y+(f->line_h-p->h)/2;
    }
    if(f->pre && !Paint(f,MP_CODE_BG,0,0,f->left-2,f->y,f->right-f->left+4,f->line_h+3,0,0)) return 0;
    if(f->quote && !Paint(f,MP_QUOTE,0,0,f->left-7,f->y,2,f->line_h+3,0,0)) return 0;
    f->y+=f->line_h+3; f->active=0; f->x=f->left;
    return 1;
}

/* Choose horizontal bounds from semantic nesting, not source indentation. */
static void StartLine(struct Flow *f,const struct MarkdownToken *t)
{
    int indent=MIN((int)(t->indent+t->quote)*INDENT,MAX(0,f->right-MARGIN-24));
    if(!f->cols) f->left=MARGIN+indent+(t->style&MS_PRE?4:0)+
        MIN(f->hanging,MAX(0,f->right-MARGIN-indent-24));
    f->x=f->left; f->quote=t->quote!=0 && !f->cols; f->pre=(t->style&MS_PRE)!=0;
    f->ascent=f->m->baseline[t->font]; f->line_h=f->m->height[t->font];
    f->start=f->out->count; f->active=1;
}

/* Extend the line's descent/ascent for mixed body/code fonts. */
static void ExtendLine(struct Flow *f,unsigned font)
{
    int descent=MAX(f->line_h-f->ascent,f->m->height[font]-f->m->baseline[font]);
    f->ascent=MAX(f->ascent,f->m->baseline[font]); f->line_h=f->ascent+descent;
}

/* Wrap by measured words, splitting only runs wider than the available line. */
static int FlowText(struct Flow *f,const struct MarkdownDocument *d,const struct MarkdownToken *t)
{
    size_t pos=t->offset,end=pos+t->length;
    while(pos<end)
    {
        size_t n=1, take; int w, available;
        int space=d->text[pos]==' ';
        while(pos+n<end && n<256 && (d->text[pos+n]==' ')==space) ++n;
        if(!f->active) StartLine(f,t);
        if(space && !(t->style&MS_PRE) && f->x==f->left) {pos+=n; continue;}
        w=f->m->measure(f->m->context,t->font,t->style,d->text+pos,n);
        if(w<0 || w>32767) return 0;
        if(w>f->right-f->x && f->x>f->left)
        {
            if(!FinishLine(f)) return 0;
            if(space && !(t->style&MS_PRE)) {pos+=n; continue;}
            StartLine(f,t);
        }
        available=MAX(1,f->right-f->x); take=n;
        if(w>available && take>1)
        {
            size_t lo=1, hi=take-1;
            take=1;
            w=f->m->measure(f->m->context,t->font,t->style,d->text+pos,1);
            if(w<0 || w>MAX_PAINT_WIDTH) return 0;
            while(lo<=hi)
            {
                size_t mid=lo+(hi-lo)/2;
                int measured=f->m->measure(f->m->context,t->font,t->style,d->text+pos,mid);
                if(measured<0 || measured>MAX_PAINT_WIDTH) return 0;
                if(measured<=available) {take=mid; w=measured; lo=mid+1;}
                else hi=mid-1;
            }
        }
        ExtendLine(f,t->font);
        if(!Paint(f,MP_TEXT,t->style,t->font,f->x,f->y,w,f->m->height[t->font],pos,take)) return 0;
        f->x+=w; pos+=take;
        if(pos<end && take<n && !FinishLine(f)) return 0;
    }
    return 1;
}

/* Size columns from their contents. At narrow widths retain room for the
 * widest individual glyph and scroll horizontally rather than overlap cells.
 * The table scan is bounded by the document token count. */
static int SizeTable(struct Flow *f,const struct MarkdownDocument *d,size_t start,int width)
{
    int minimum[MAX_COLUMNS], preferred[MAX_COLUMNS];
    int col=-1, line=0, total=0, demand=0, spare, j;
    size_t i;
    for(j=0;j<f->cols;++j) minimum[j]=preferred[j]=24;
    for(i=start+1;i<d->count;++i)
    {
        const struct MarkdownToken *t=&d->tokens[i];
        if(t->kind==MK_ENDTABLE) break;
        if(t->kind==MK_ROW) {col=-1; line=0;}
        else if(t->kind==MK_CELL)
        {
            if(++col>=f->cols) return 0;
            line=0;
        }
        else if(t->kind==MK_BREAK) line=0;
        else if(t->kind==MK_TEXT && col>=0)
        {
            size_t off=0;
            unsigned char seen[32]={0};
            while(off<t->length)
            {
                size_t n=MIN(t->length-off,256), k;
                const char *text=d->text+t->offset+off;
                int w=f->m->measure(f->m->context,t->font,t->style,text,n);
                if(w<0 || w>MAX_PAINT_WIDTH) return 0;
                line=MIN(width,line+w);
                for(k=0;k<n;++k)
                {
                    unsigned char c=(unsigned char)text[k];
                    unsigned char bit=1U<<(c&7);
                    int glyph;
                    if(seen[c>>3]&bit) continue;
                    seen[c>>3]|=bit;
                    glyph=f->m->measure(f->m->context,t->font,t->style,text+k,1);
                    if(glyph<0 || glyph>MAX_PAINT_WIDTH-2*CELL_PAD) return 0;
                    minimum[col]=MAX(minimum[col],glyph+2*CELL_PAD);
                }
                preferred[col]=MAX(preferred[col],line+2*CELL_PAD);
                off+=n;
            }
        }
    }
    if(i==d->count) return 0;
    for(j=0;j<f->cols;++j)
    {
        total+=minimum[j];
        demand+=MAX(0,preferred[j]-minimum[j]);
    }
    if(total>MAX_PAINT_WIDTH-2*MARGIN) return 0;
    spare=MAX(0,width-2*MARGIN-total);
    f->column[0]=MARGIN;
    for(j=0;j<f->cols;++j)
    {
        int need=MAX(0,preferred[j]-minimum[j]), extra;
        if(spare>=demand)
            extra=need+(spare-demand)/(f->cols-j);
        else
            extra=spare*need/demand;
        f->column[j+1]=f->column[j]+minimum[j]+extra;
        spare-=extra; demand-=need;
    }
    f->out->width=MAX(f->out->width,f->column[f->cols]+MARGIN);
    return 1;
}

/* Close a table cell and accumulate the row's maximum content height. */
static int CloseCell(struct Flow *f)
{
    if(!FinishLine(f)) return 0;
    f->row_bottom=MAX(f->row_bottom,f->y+CELL_PAD);
    return 1;
}

/* Rebuild geometry for one viewport width; caller publishes only on success. */
/* Heading identifiers are ASCII lowercase words joined by hyphens. Punctuation
 * is ignored; headings with non-ASCII display bytes are not actionable. */
#define MAX_ANCHORS 256
#define MAX_ANCHOR_NAME 128
struct DocumentAnchor { unsigned footnote; int y; char name[MAX_ANCHOR_NAME+1]; };

static int HeadingName(const struct MarkdownDocument *d,size_t i,char *name)
{
    size_t n=0,j; int gap=0;
    for(++i;i<d->count && d->tokens[i].kind!=MK_ENDHEADING;++i)
    {
        const struct MarkdownToken *t=&d->tokens[i];
        if(t->kind!=MK_TEXT) continue;
        for(j=0;j<t->length;++j)
        {
            unsigned c=(unsigned char)d->text[t->offset+j];
            if(c>=128) return 0;
            if(c==' ') {gap=n!=0; continue;}
            if(c>='A' && c<='Z') c+='a'-'A';
            if(!((c>='a' && c<='z') || (c>='0' && c<='9') || c=='-' || c=='_')) continue;
            if(gap) {if(n==MAX_ANCHOR_NAME) return 0; name[n++]='-'; gap=0;}
            if(n==MAX_ANCHOR_NAME) return 0;
            name[n++]=(char)c;
        }
    }
    name[n]=0;
    return n!=0;
}

/* Resolve once per laid-out link; never open files, URLs, or external tools. */
static void ResolveLinks(const struct MarkdownDocument *d,struct MarkdownLayout *out,
    const struct DocumentAnchor *anchors,size_t count)
{
    size_t i,j,last=0; int target=-1;
    for(i=0;i<out->count;++i)
    {
        struct MarkdownPaint *p=&out->items[i];
        const struct MarkdownToken *t;
        if(!p->link) continue;
        if(p->link!=last)
        {
            last=p->link; target=-1; t=&d->tokens[last-1];
            for(j=0;j<count;++j)
            {
                const struct DocumentAnchor *a=&anchors[j];
                int match=t->arg ? a->footnote==t->arg :
                    !a->footnote && t->length>1 && t->length<=MAX_ANCHOR_NAME+1 &&
                    d->text[t->offset]=='#' && strlen(a->name)==t->length-1 &&
                    !memcmp(a->name,d->text+t->offset+1,t->length-1);
                if(match) {if(target!=-1) {target=-1; break;} target=a->y;}
            }
        }
        p->target_y=target;
    }
}

/* Find an actionable text run at a document pixel, after alignment and reflow.
 * Return its stable token identity; leave target untouched on a miss. */
size_t MarkdownLinkAt(const struct MarkdownLayout *out,int x,int y,int *target)
{
    size_t i;
    for(i=0;i<out->count;++i)
    {
        const struct MarkdownPaint *p=&out->items[i];
        if(p->link && p->target_y>=0 && x>=p->x && x<p->x+p->w && y>=p->y && y<p->y+p->h)
        { *target=p->target_y; return p->link; }
    }
    return 0;
}

/* Accept bounded relative paths with ordinary, non-hidden components.
 * Reject assigns, traversal, escapes, control characters and URI syntax. */
int MarkdownImagePath(const char *name,size_t n)
{
    size_t i,start=0;
    unsigned components=1;
    if(!name || !n || n>127) return 0;
    for(i=0;i<=n;++i)
    {
        unsigned char c=i<n?name[i]:'/';
        if(c=='/')
        {
            if(i==start || name[start]=='.' || name[start]==' ' || name[i-1]==' ') return 0;
            if(i<n && ++components>8) return 0;
            start=i+1;
        }
        else if(!((c>='a' && c<='z') || (c>='A' && c<='Z') ||
            (c>='0' && c<='9') || c=='_' || c=='-' || c=='.' || c==' ')) return 0;
    }
    return 1;
}

/* Downsample detached RGB rows using a bounded nearest-neighbour mapping.
 * No allocation or clipping occurs here; the caller owns both buffers. */
int MarkdownScaleRGB(const unsigned char *src,int sw,int sh,
    unsigned char *dst,int dw,int dh)
{
    int x,y;
    if(!src || !dst || sw<1 || sh<1 || sw>1024 || sh>1024 ||
        dw<1 || dh<1 || dw>sw || dh>sh) return 0;
    for(y=0;y<dh;++y)
        for(x=0;x<dw;++x)
        {
            size_t from=((size_t)(y*sh/dh)*sw+x*sw/dw)*3;
            size_t to=((size_t)y*dw+x)*3;
            memcpy(dst+to,src+from,3);
        }
    return 1;
}

/* Read the BMP format's little-endian fields without unaligned loads. */
static unsigned long BMPWord(const unsigned char *p)
{
    return (unsigned long)p[0] | (unsigned long)p[1]<<8 |
        (unsigned long)p[2]<<16 | (unsigned long)p[3]<<24;
}

/* Check the subset consumed by the native BMP decoder before it allocates.
 * Only standard bottom-up, opaque 24-bit BI_RGB files are accepted. */
int MarkdownBMPHeader(const unsigned char *p,size_t n,size_t bytes,int *width,int *height)
{
    unsigned long w,h,stride;
    if(n<54 || bytes<54 || bytes>3U*1024U*1024U || p[0]!='B' || p[1]!='M' ||
       BMPWord(p+2)!=bytes || BMPWord(p+6)!=0 || BMPWord(p+10)!=54 ||
       BMPWord(p+14)!=40 || BMPWord(p+26)!=0x00180001UL || BMPWord(p+30)!=0 ||
       BMPWord(p+46)!=0 || BMPWord(p+50)!=0) return 0;
    w=BMPWord(p+18); h=BMPWord(p+22);
    if(!w || !h || w>1024 || h>1024) return 0;
    stride=(w*3+3)&~3UL;
    if(bytes!=54+stride*h || (BMPWord(p+34) && BMPWord(p+34)!=stride*h)) return 0;
    *width=(int)w; *height=(int)h;
    return 1;
}

/* Fit a decoded image into the available line without enlarging it.
 * The following alternative text remains visible and copyable. */
static int FlowImage(struct Flow *f,const struct MarkdownToken *t,size_t token)
{
    int w,h,available;
    if(f->cols || !f->m->image_size || !f->m->image_size(f->m->context,token,&w,&h)) return 1;
    if(w<1 || h<1 || w>1024 || h>1024) return 0;
    if(!FinishLine(f)) return 0;
    f->y+=f->gap; f->gap=0;
    StartLine(f,t);
    available=MAX(1,f->right-f->x);
    if(w>available)
    {
        h=MAX(1,(h*available+w/2)/w);
        w=available;
    }
    if(!Paint(f,MP_IMAGE,0,MF_BODY,f->x,f->y,w,h,token,0)) return 0;
    f->line_h=h;
    return FinishLine(f);
}

int MarkdownLayoutDocument(const struct MarkdownDocument *d,const struct MarkdownMetrics *m,
    int width,struct MarkdownLayout *out)
{
    struct Flow f; size_t i,anchor_count=0; int j;
    struct DocumentAnchor *anchors=NULL;
    memset(out,0,sizeof(*out)); memset(&f,0,sizeof(f));
    if(!m || !m->measure || width<1 || width>32767) return 0;
    for(j=0;j<MF_COUNT;++j) if(m->height[j]<1 || m->height[j]>256 || m->baseline[j]<0 || m->baseline[j]>=m->height[j]) return 0;
    width=MAX(32,width);
    anchors=calloc(MAX_ANCHORS,sizeof(*anchors));
    if(!anchors) return 0;
    f.out=out; f.m=m; f.y=MARGIN; f.right=width-MARGIN;
    out->width=width;
    for(i=0;i<d->count;++i)
    {
        const struct MarkdownToken *t=&d->tokens[i];
        if(f.y>(int)MD4A_MAX_HEIGHT-512) goto fail;
        if(t->kind==MK_IMAGE_BEGIN) { if(!FlowImage(&f,t,i)) goto fail; continue; }
        if(t->kind==MK_LINK_BEGIN) { f.link=i+1; continue; }
        if(t->kind==MK_LINK_END) { f.link=0; continue; }
        if(t->kind==MK_HEADING || t->kind==MK_FOOTNOTE)
        {
            if(anchor_count<MAX_ANCHORS)
            {
                struct DocumentAnchor *a=&anchors[anchor_count];
                a->footnote=t->arg; a->y=f.y+f.gap;
                if(a->footnote || HeadingName(d,i,a->name)) ++anchor_count;
            }
            else anchor_count=MAX_ANCHORS; /* Disable navigation on overflow below. */
            continue;
        }
        if(t->kind==MK_TEXT || t->kind==MK_BULLET || t->kind==MK_CHECK || t->kind==MK_NUMBER)
        {
            if(f.gap) {f.y+=f.gap; f.gap=0;}
            if(t->kind==MK_TEXT) {if(!FlowText(&f,d,t)) goto fail;}
            else if(t->kind==MK_NUMBER)
            {
                if(!FlowText(&f,d,t)) goto fail;
                f.hanging=f.x-f.left;
            }
            else
            {
                int size=MIN(m->height[MF_BODY],10);
                if(!f.active) StartLine(&f,t);
                if(!Paint(&f,t->kind==MK_CHECK?MP_CHECK:MP_BULLET,t->arg?MS_CHECKED:0,MF_BODY,
                    f.x,f.y,size,size,0,0)) goto fail;
                f.x+=size+5; f.hanging=size+5;
            }
        }
        else if(t->kind==MK_BREAK || t->kind==MK_GAP)
        {
            if(t->kind==MK_BREAK && !f.active && (t->style&MS_PRE)) StartLine(&f,t);
            if(!FinishLine(&f)) goto fail;
            f.hanging=0;
            if(t->kind==MK_GAP && !f.cols && f.y>MARGIN) f.gap=m->height[MF_BODY]*3/4+2;
        }
        else if(t->kind==MK_RULE)
        {
            if(!FinishLine(&f)) goto fail;
            f.y+=MAX(f.gap,m->height[MF_BODY]/2);
            f.gap=0;
            if(!Paint(&f,MP_RULE,0,0,MARGIN,f.y,MAX(1,width-2*MARGIN),1,0,0)) goto fail;
            f.y+=1; f.gap=m->height[MF_BODY]/2;
        }
        else if(t->kind==MK_TABLE)
        {
            if(!FinishLine(&f) || !t->arg || t->arg>MAX_COLUMNS) goto fail;
            f.y+=f.gap; f.gap=0; f.cols=t->arg;
            if(!SizeTable(&f,d,i,width)) goto fail;
        }
        else if(t->kind==MK_ROW)
        {
            f.cell=0; f.row_y=f.y; f.row_bottom=f.y+m->height[MF_BODY]+2*CELL_PAD; f.header=0;
        }
        else if(t->kind==MK_CELL)
        {
            if(!f.cols || f.cell>=f.cols || (f.cell && !CloseCell(&f))) goto fail;
            f.header|=t->arg&1; f.align=t->arg>>1;
            f.left=f.column[f.cell]+CELL_PAD;
            f.right=f.column[f.cell+1]-CELL_PAD; f.y=f.row_y+CELL_PAD;
            ++f.cell;
        }
        else if(t->kind==MK_ENDROW)
        {
            if(!CloseCell(&f)) goto fail;
            for(j=0;j<f.cols;++j)
            {
                int x=f.column[j],w=f.column[j+1]-x,h=f.row_bottom-f.row_y;
                if(f.header && !Paint(&f,MP_HEADER_BG,0,0,x,f.row_y,w,h,0,0)) goto fail;
                if(!Paint(&f,MP_CELL,0,0,x,f.row_y,w,h,0,0)) goto fail;
            }
            f.y=f.row_bottom;
        }
        else if(t->kind==MK_ENDTABLE)
        {
            f.cols=0; f.left=MARGIN; f.right=MAX(MARGIN+1,width-MARGIN); f.gap=m->height[MF_BODY]*3/4+2;
        }
    }
    if(!FinishLine(&f) || f.y>(int)MD4A_MAX_HEIGHT-MARGIN) goto fail;
    out->height=f.y+MARGIN;
    if(anchor_count<MAX_ANCHORS) ResolveLinks(d,out,anchors,anchor_count);
    free(anchors); return 1;
fail:
    free(anchors); MarkdownFreeLayout(out); return 0;
}

/* Free layout independently of its source document. */
void MarkdownFreeLayout(struct MarkdownLayout *out)
{
    free(out->items); memset(out,0,sizeof(*out));
}

/* Return the displayed bytes intersecting the selection, with their advance
 * bounds. Measure only boundary runs; the layout owns the full-run width. */
int MarkdownSelectionSpan(const struct MarkdownDocument *d, const struct MarkdownMetrics *m,
    const struct MarkdownPaint *p, const struct MarkdownSelection *rect, struct MarkdownSpan *span)
{
    size_t i, first=0, end;
    int start=0, right=p->w;
    if(rect->left>=rect->right || rect->top>=rect->bottom ||
        p->kind!=MP_TEXT || !p->length || p->x>=rect->right || p->x+p->w<=rect->left ||
        p->y>=rect->bottom || p->y+p->h<=rect->top) return 0;
    end=p->length;
    if(rect->left>p->x)
    {
        for(i=1;i<=p->length;++i)
        {
            int w=m->measure(m->context,p->font,p->style,d->text+p->offset,i);
            if(w<0 || w>p->w) return 0;
            if(p->x+w>rect->left) break;
            first=i; start=w;
        }
    }
    if(rect->right<p->x+p->w)
    {
        for(i=first+1;i<=p->length;++i)
        {
            right=m->measure(m->context,p->font,p->style,d->text+p->offset,i);
            if(right<0 || right>p->w) return 0;
            if(p->x+right>=rect->right) {end=i; break;}
        }
    }
    if(end<=first || right<=start) return 0;
    span->first=first; span->length=end-first; span->x=p->x+start; span->width=right-start;
    return 1;
}

/* Append a structural break without creating leading empty lines. */
static void CopyBreak(char *buf,size_t *used,unsigned count)
{
    size_t n=*used;
    if(!n) return;
    if(buf[n-1]!='\n') buf[n++]='\n';
    if(count==2 && n>=2 && buf[n-2]!='\n') buf[n++]='\n';
    *used=n;
}

/* A marked rectangle copies visible text in layout traversal order. Without
 * a mark, copy semantic text, not viewport wraps or hidden link/image URLs.
 * Allocation is bounded by the existing model limits. Empty output is NULL. */
char *MarkdownCopyText(const struct MarkdownDocument *d,const struct MarkdownLayout *layout,
    const struct MarkdownMetrics *m,const struct MarkdownSelection *rect,size_t *length)
{
    size_t i,n=0,cap=d->used+(rect?layout->count*2:d->count*8)+1;
    char *buf=malloc(cap);
    *length=0;
    if(!buf) return NULL;
    if(rect)
    {
        int lastbase=-1,lastx=0;
        for(i=0;i<layout->count;++i)
        {
            const struct MarkdownPaint *p=&layout->items[i];
            struct MarkdownSpan span;
            int base;
            if(!MarkdownSelectionSpan(d,m,p,rect,&span)) continue;
            base=p->y+m->baseline[p->font];
            if(n && base!=lastbase) buf[n++]='\n';
            else if(n && span.x>lastx) buf[n++]='\t';
            memcpy(buf+n,d->text+p->offset+span.first,span.length); n+=span.length;
            lastbase=base; lastx=span.x+span.width;
        }
    }
    else
    {
        unsigned cells=0;
        for(i=0;i<d->count;++i)
        {
            const struct MarkdownToken *t=&d->tokens[i];
            switch(t->kind)
            {
                case MK_TEXT: case MK_NUMBER:
                    memcpy(buf+n,d->text+t->offset,t->length); n+=t->length; break;
                case MK_BULLET: memcpy(buf+n,"- ",2); n+=2; break;
                case MK_CHECK: memcpy(buf+n,t->arg?"[x] ":"[ ] ",4); n+=4; break;
                case MK_BREAK:
                    if(t->style&MS_PRE) buf[n++]='\n'; else CopyBreak(buf,&n,1);
                    break;
                case MK_GAP: CopyBreak(buf,&n,2); break;
                case MK_RULE: CopyBreak(buf,&n,1); memcpy(buf+n,"---\n",4); n+=4; break;
                case MK_TABLE: case MK_ENDTABLE: CopyBreak(buf,&n,2); break;
                case MK_ROW: cells=0; break;
                case MK_CELL: if(cells++) buf[n++]='\t'; break;
                case MK_ENDROW: CopyBreak(buf,&n,1); break;
                default: break;
            }
        }
    }
    if(!n) {free(buf); return NULL;}
    buf[n]=0; *length=n; return buf;
}
