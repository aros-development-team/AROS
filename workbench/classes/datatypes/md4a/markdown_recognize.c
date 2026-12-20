/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "markdown_recognize.h"

/* Fold ASCII letters only. */
static int lower_ascii(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
/* Recognize horizontal Markdown indentation characters. */
static int space(unsigned char c) { return c == ' ' || c == '\t'; }

/* Compare a bounded prefix without reading past its end. */
static int starts_ci(const unsigned char *p, size_t n, const char *s)
{
    size_t i = 0;
    while (s[i]) {
        if (i >= n || lower_ascii(p[i]) != lower_ascii((unsigned char)s[i]))
            return 0;
        ++i;
    }
    return 1;
}

/* Recognize a filename suffix as corroborating evidence only. */
static int md_suffix(const char *name)
{
    static const char *suf[] = {".md",".markdown",".mdown",".mkd"};
    size_t n=0, i, j, m;
    if (!name) return 0;
    while (name[n]) ++n;
    for (i=0;i<sizeof(suf)/sizeof(suf[0]);++i) {
        m=0; while (suf[i][m]) ++m;
        if (n < m) continue;
        for (j=0;j<m;++j)
            if (lower_ascii((unsigned char)name[n-m+j]) !=
                lower_ascii((unsigned char)suf[i][j])) break;
        if (j == m) return 1;
    }
    return 0;
}

/* Count at most three leading spaces. */
static size_t indent3(const unsigned char *p, size_t n)
{
    size_t i=0; while (i<n && i<3 && p[i]==' ') ++i; return i;
}

/* Check a line for at least min markers and optional whitespace. */
static int all_mark(const unsigned char *p,size_t n,unsigned char c,size_t min)
{
    size_t i,k=0;
    for(i=0;i<n;++i) {
        if(p[i]==c) ++k;
        else if(!space(p[i])) return 0;
    }
    return k>=min;
}

/* Recognize a possible fenced code delimiter. */
static int fence(const unsigned char *p,size_t n)
{
    size_t i=indent3(p,n), k=0; unsigned char c;
    if(i>=n || (p[i]!='`' && p[i]!='~')) return 0;
    c=p[i]; while(i<n && p[i]==c){++i;++k;} return k>=3;
}

/* Recognize an ATX heading marker with a delimiter. */
static int heading(const unsigned char *p,size_t n)
{
    size_t i=indent3(p,n), k=0;
    while(i<n && p[i]=='#' && k<7){++i;++k;}
    return k>=1 && k<=6 && (i==n || space(p[i]));
}

/* Recognize a bullet and optionally return the content offset. */
static int ul(const unsigned char *p,size_t n,size_t *after)
{
    size_t i=indent3(p,n);
    if(i+1>=n || (p[i]!='-' && p[i]!='+' && p[i]!='*') || !space(p[i+1]))
        return 0;
    i+=2; while(i<n && space(p[i])) ++i;
    if(after) *after=i;
    return 1;
}

/* Recognize an ordered list marker of at most nine digits. */
static int ol(const unsigned char *p,size_t n)
{
    size_t i=indent3(p,n), d=0;
    while(i<n && p[i]>='0' && p[i]<='9' && d<9){++i;++d;}
    return d && i+1<n && (p[i]=='.'||p[i]==')') && space(p[i+1]);
}

/* Recognize a task marker after a bullet. */
static int task(const unsigned char *p,size_t n,size_t i)
{
    return i+2<n && p[i]=='[' && p[i+2]==']' &&
           (p[i+1]==' '||p[i+1]=='x'||p[i+1]=='X') &&
           (i+3==n || space(p[i+3]));
}

/* Recognize the start of a link reference definition. */
static int refdef(const unsigned char *p,size_t n)
{
    size_t i=indent3(p,n);
    if(i>=n || p[i]!='[') return 0;
    ++i; while(i<n && p[i]!=']') ++i;
    return i+1<n && p[i]==']' && p[i+1]==':';
}

/* Recognize a pipe-delimited table separator. */
static int table_sep(const unsigned char *p,size_t n)
{
    size_t i=indent3(p,n), d; int pipe=0,cells=0;
    while(i<n) {
        while(i<n && space(p[i])) ++i;
        if(i<n && p[i]=='|'){pipe=1;++i;continue;}
        if(i<n && p[i]==':') ++i;
        d=0; while(i<n && p[i]=='-'){++i;++d;}
        if(d<3) return 0;
        if(i<n && p[i]==':') ++i;
        ++cells;
        while(i<n && space(p[i])) ++i;
        if(i==n) break;
        if(p[i]!='|') return 0;
        pipe=1; ++i;
    }
    return pipe && cells>=1;
}

/* Find two separated pairs of the same delimiter. */
static int pair2(const unsigned char *p,size_t n,unsigned char a)
{
    size_t i,first=n;
    for(i=0;i+1<n;++i) if(p[i]==a && p[i+1]==a) {
        if(first==n){first=i;++i;} else if(i>first+2) return 1;
    }
    return 0;
}

/* Find a nonempty backtick-delimited span. */
static int codespan(const unsigned char *p,size_t n)
{
    size_t i,first=n;
    for(i=0;i<n;++i) if(p[i]=='`') {
        if(first==n) first=i; else if(i>first+1) return 1;
    }
    return 0;
}

/* Find a simple inline link or image; this is not a syntax parser. */
static int linkish(const unsigned char *p,size_t n,int *image)
{
    size_t i=0,j,k;
    while(i<n) {
        if(p[i]=='!' && i+1<n && p[i+1]=='['){*image=1;++i;}
        if(p[i]!='['){++i;continue;}
        j=i+1; while(j<n && p[j]!=']') ++j;
        if(j+2<n && p[j]==']' && p[j+1]=='(') {
            k=j+2; while(k<n && p[k]!=')') ++k;
            if(k<n && j>i+1 && k>j+2) return 1;
        }
        i=j<n?j+1:n;
    }
    return 0;
}

/* Reject unmistakable alternate document or source syntax. */
static int negative(const unsigned char *p,size_t n)
{
    size_t i=indent3(p,n); p+=i; n-=i;
    return starts_ci(p,n,"#!") || starts_ci(p,n,"#include ") ||
           starts_ci(p,n,"#include<") || starts_ci(p,n,"#define ") ||
           starts_ci(p,n,"/*") || starts_ci(p,n,"//") || starts_ci(p,n,"@database") || starts_ci(p,n,"@node") ||
           starts_ci(p,n,"@endnode") || starts_ci(p,n,"<!doctype html") ||
           starts_ci(p,n,"<html") || starts_ci(p,n,"<?xml") ||
           starts_ci(p,n,"{\\rtf");
}

/* Score the supplied prefix. No file I/O or allocation is performed. */
int MarkdownRecognizeBuffer(const unsigned char *b,size_t len,const char *name)
{
    size_t pos=0,i,controls=0; int score=0,prev=0;
    int h=0,u=0,o=0,q=0,lnk=0,em=0,cs=0,st=0;
    unsigned char fence_char=0;
    size_t fence_length=0;
    if(!b || len<3) return 0;
    for(i=0;i<len;++i) {
        unsigned char c=b[i];
        if(!c) return 0;
        if(c<0x20 && c!='\n' && c!='\r' && c!='\t' && c!='\f') ++controls;
    }
    if(controls>1 && controls*16>len) return 0;

    while(pos<len) {
        size_t s=pos,e,n,after=0,ind; const unsigned char *p;
        int nonblank=0,img=0;
        while(pos<len && b[pos]!='\n') ++pos;
        e=pos; if(pos<len) ++pos; if(e>s && b[e-1]=='\r') --e;
        p=b+s; n=e-s;
        ind=indent3(p,n);
        if(fence_char) {
            size_t end=ind;
            while(end<n && p[end]==fence_char) ++end;
            if(end-ind>=fence_length) {
                while(end<n && space(p[end])) ++end;
                if(end==n) fence_char=0;
            }
            continue;
        }
        if(negative(p,n)) return 0;
        if(fence(p,n)) {
            size_t end=ind;
            fence_char=p[ind];
            while(end<n && p[end]==fence_char) ++end;
            fence_length=end-ind;
            score+=6;
            prev=0;
            continue;
        }
        for(i=0;i<n;++i) if(!space(p[i])){nonblank=1;break;}

        if(heading(p,n) && h++<2) score+=4;
        if(ul(p,n,&after)) {
            if(task(p,n,after)) score+=6;
            else if(u++<3) score+=2;
        } else if(ol(p,n) && o++<3) score+=2;

        ind=indent3(p,n);
        if(ind+1<n && p[ind]=='>' && space(p[ind+1]) && q++<2) score+=2;
        if(refdef(p,n)) score+=4;
        if(table_sep(p,n) && prev) score+=6;

        if(prev && (all_mark(p+ind,n-ind,'=',3)||all_mark(p+ind,n-ind,'-',3)))
            score+=4;
        else if(all_mark(p+ind,n-ind,'-',3)||all_mark(p+ind,n-ind,'*',3)||
                all_mark(p+ind,n-ind,'_',3)) score+=3;

        if(linkish(p,n,&img) && !lnk++){score+=img?5:4;}
        if((pair2(p,n,'*')||pair2(p,n,'_')) && !em++) score+=2;
        if(codespan(p,n) && !cs++) score+=2;
        if(pair2(p,n,'~') && !st++) score+=2;
        prev=nonblank;
    }

    if(md_suffix(name) && score>=2) score+=2;
    return score>=6;
}
