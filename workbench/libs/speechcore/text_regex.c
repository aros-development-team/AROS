/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include "text_internal.h"

#include <string.h>

enum
{
    N_SET,          /* one byte from set */
    N_GROUP,        /* alternatives in body, each an N_ALT */
    N_ALT,          /* one alternative: body is its sequence */
    N_REPEAT,       /* body min..max times, greedily */
    N_BOUNDARY,     /* \b */
    N_END,          /* $ */
    N_LOOKAHEAD,    /* alternatives in body */
    N_LOOKBEHIND    /* body is one N_SET */
};

#define TR_FOREVER 0xffff
/* Recursion happens only at groups and repeats. Every expand.tsv case
   fits in 32 levels; deeper fails the match rather than the stack. On
   m68k a level is at most Match and Repeat, 136 bytes at -O2, so 64 levels
   stay under 9K of speech.device's 16K task stack. */
#ifndef TR_DEPTH
#define TR_DEPTH 64
#endif

struct TRNode
{
    uint8_t type, negate, group;
    uint16_t min, max;
    const struct TRNode *next;      /* the rest of this sequence */
    const struct TRNode *body;
    const struct TRNode *alt;       /* the next alternative, for N_ALT */
    uint8_t set[32];
};

/* ------------------------------------------------------------ compiling */

struct Parser
{
    const char *at;
    uint8_t **arena;
    uint8_t *end;
    uint8_t groups;
    int failed;
};

static struct TRNode *New(struct Parser *p, uint8_t type)
{
    uintptr_t at = ((uintptr_t)*p->arena + sizeof(void *) - 1) &
                   ~(uintptr_t)(sizeof(void *) - 1);
    struct TRNode *n;
    if (at + sizeof(*n) > (uintptr_t)p->end)
    {
        p->failed = 1;
        return NULL;
    }
    n = (struct TRNode *)at;
    *p->arena = (uint8_t *)(at + sizeof(*n));
    memset(n, 0, sizeof(*n));
    n->type = type;
    return n;
}

static void Add(uint8_t *set, unsigned c)
{
    set[c >> 3] |= (uint8_t)(1U << (c & 7));
}

static void AddRange(uint8_t *set, unsigned from, unsigned to)
{
    for (; from <= to; ++from)
        Add(set, from);
}

static int Has(const uint8_t *set, unsigned c)
{
    return (set[c >> 3] >> (c & 7)) & 1;
}

static int IsWord(unsigned c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') || c == '_';
}

static int IsSpace(unsigned c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

/* \d \w \s \S \D \W into set; returns 0 if c is not a class letter. */
static int AddClass(uint8_t *set, char c)
{
    unsigned i;
    int negate = c == 'D' || c == 'W' || c == 'S';
    switch (c)
    {
    case 'd': case 'D': case 'w': case 'W': case 's': case 'S':
        for (i = 0; i < 256; ++i)
        {
            int in = (c == 'd' || c == 'D') ? (i >= '0' && i <= '9') :
                     (c == 'w' || c == 'W') ? IsWord(i) : IsSpace(i);
            if (in != negate)
                Add(set, i);
        }
        return 1;
    }
    return 0;
}

static const struct TRNode *Alternation(struct Parser *p);

/* The byte an escaped character stands for: \n \t \r \f \v, or itself. */
static unsigned Escaped(char c)
{
    switch (c)
    {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    }
    return (uint8_t)c;
}

static struct TRNode *Atom(struct Parser *p)
{
    struct TRNode *n;
    char c = *p->at++;

    if (c == '(')
    {
        uint8_t type = N_GROUP, group = 0;
        if (p->at[0] == '?' && p->at[1] == ':')
            p->at += 2;
        else if (p->at[0] == '?' && (p->at[1] == '=' || p->at[1] == '!'))
        {
            type = N_LOOKAHEAD;
            p->at += 2;
        }
        else if (p->at[0] == '?' && p->at[1] == '<' &&
                 (p->at[2] == '=' || p->at[2] == '!'))
        {
            int negate = p->at[2] == '!';
            p->at += 3;
            n = New(p, N_LOOKBEHIND);
            if (n == NULL)
                return NULL;
            n->negate = (uint8_t)negate;
            n->body = Atom(p);
            if (n->body == NULL || n->body->type != N_SET || *p->at++ != ')')
            {
                p->failed = 1;
                return NULL;
            }
            return n;
        }
        else if (++p->groups > TR_GROUPS)
        {
            p->failed = 1;
            return NULL;
        }
        else
            group = p->groups;
        n = New(p, type);
        if (n == NULL)
            return NULL;
        n->negate = (uint8_t)(type == N_LOOKAHEAD && p->at[-1] == '!');
        n->group = group;
        n->body = Alternation(p);
        if (p->failed || *p->at++ != ')')
        {
            p->failed = 1;
            return NULL;
        }
        return n;
    }

    if (c == '$')
        return New(p, N_END);

    n = New(p, N_SET);
    if (n == NULL)
        return NULL;
    if (c == '[')
    {
        int negate = *p->at == '^';
        unsigned i;
        if (negate)
            ++p->at;
        while (*p->at != ']')
        {
            unsigned from;
            if (*p->at == 0)
            {
                p->failed = 1;
                return NULL;
            }
            if (*p->at == '\\')
            {
                if (AddClass(n->set, p->at[1]))
                {
                    p->at += 2;
                    continue;
                }
                from = Escaped(p->at[1]);
                p->at += 2;
            }
            else
                from = (uint8_t)*p->at++;
            if (p->at[0] == '-' && p->at[1] != ']' && p->at[1] != 0)
            {
                unsigned to = (uint8_t)p->at[1];
                if (p->at[1] == '\\')
                {
                    to = Escaped(p->at[2]);
                    ++p->at;
                }
                p->at += 2;
                AddRange(n->set, from, to);
            }
            else
                Add(n->set, from);
        }
        ++p->at;
        if (negate)
            for (i = 0; i < 32; ++i)
                n->set[i] = (uint8_t)~n->set[i];
        return n;
    }
    if (c == '\\')
    {
        c = *p->at++;
        if (c == 'b')
        {
            n->type = N_BOUNDARY;
            return n;
        }
        if (!AddClass(n->set, c))
            Add(n->set, Escaped(c));
        return n;
    }
    if (c == '.')
    {
        AddRange(n->set, 0, 255);
        n->set['\n' >> 3] &= (uint8_t)~(1U << ('\n' & 7));
        return n;
    }
    Add(n->set, (uint8_t)c);
    return n;
}

static unsigned Number(struct Parser *p)
{
    unsigned n = 0;
    while (*p->at >= '0' && *p->at <= '9')
        n = n * 10 + (unsigned)(*p->at++ - '0');
    return n;
}

static const struct TRNode *Sequence(struct Parser *p)
{
    struct TRNode *head = NULL, **tail = &head;
    while (*p->at != 0 && *p->at != '|' && *p->at != ')')
    {
        struct TRNode *atom = Atom(p), *n = atom;
        unsigned min = 1, max = 1;
        if (atom == NULL)
            return NULL;
        switch (*p->at)
        {
        case '?': min = 0; max = 1; ++p->at; break;
        case '*': min = 0; max = TR_FOREVER; ++p->at; break;
        case '+': min = 1; max = TR_FOREVER; ++p->at; break;
        case '{':
            ++p->at;
            min = max = Number(p);
            if (*p->at == ',')
            {
                ++p->at;
                max = *p->at == '}' ? TR_FOREVER : Number(p);
            }
            if (*p->at++ != '}')
            {
                p->failed = 1;
                return NULL;
            }
            break;
        }
        if (min != 1 || max != 1)
        {
            n = New(p, N_REPEAT);
            if (n == NULL)
                return NULL;
            n->min = (uint16_t)min;
            n->max = (uint16_t)max;
            n->body = atom;
        }
        *tail = n;
        tail = (struct TRNode **)&n->next;
    }
    return head;
}

static const struct TRNode *Alternation(struct Parser *p)
{
    struct TRNode *first = NULL, **tail = &first;
    for (;;)
    {
        struct TRNode *alt = New(p, N_ALT);
        if (alt == NULL)
            return NULL;
        alt->body = Sequence(p);
        if (p->failed)
            return NULL;
        *tail = alt;
        tail = (struct TRNode **)&alt->alt;
        if (*p->at != '|')
            return first;
        ++p->at;
    }
}

const struct TRNode *TRCompile(const char *pattern, uint8_t **arena,
                               uint8_t *arena_end)
{
    struct Parser p;
    struct TRNode *root;
    p.at = pattern;
    p.arena = arena;
    p.end = arena_end;
    p.groups = 0;
    p.failed = 0;
    root = New(&p, N_GROUP);
    if (root == NULL)
        return NULL;
    root->body = Alternation(&p);
    return p.failed || *p.at != 0 ? NULL : root;
}

/* ------------------------------------------------------------- matching */

/* What to match once the current sequence runs out. */
enum { K_GROUP, K_REPEAT, K_LOOK };

struct Cont
{
    uint8_t kind;
    uint16_t count;
    const struct TRNode *node;
    size_t start;
    const struct Cont *next;
};

struct State
{
    const uint8_t *text;
    size_t length;
    unsigned long *budget;
    unsigned depth;
    struct TRMatch *m;
};

static int Match(struct State *s, const struct TRNode *n, size_t pos,
                 const struct Cont *k);

static int Repeat(struct State *s, const struct TRNode *n, unsigned count,
                  size_t pos, const struct Cont *k)
{
    if (count < n->max)
    {
        struct Cont c;
        c.kind = K_REPEAT;
        c.count = (uint16_t)(count + 1);
        c.node = n;
        c.start = pos;
        c.next = k;
        if (Match(s, n->body, pos, &c))
            return 1;
    }
    return count >= n->min && Match(s, n->next, pos, k);
}

static int Continue(struct State *s, size_t pos, const struct Cont *k)
{
    if (k == NULL)
    {
        s->m->end = pos;
        return 1;
    }
    switch (k->kind)
    {
    case K_GROUP:
    {
        uint8_t g = k->node->group;
        size_t old_start = s->m->group_start[g], old_end = s->m->group_end[g];
        if (g != 0)
        {
            s->m->group_start[g] = k->start;
            s->m->group_end[g] = pos;
        }
        if (Match(s, k->node->next, pos, k->next))
            return 1;
        s->m->group_start[g] = old_start;
        s->m->group_end[g] = old_end;
        return 0;
    }
    case K_REPEAT:
        /* An iteration that matched nothing would repeat forever. */
        if (pos == k->start && k->count > k->node->min)
            return 0;
        return Repeat(s, k->node, k->count, pos, k->next);
    default:
        return 1;
    }
}

static int Choose(struct State *s, const struct TRNode *n, size_t pos,
                  const struct Cont *k)
{
    switch (n->type)
    {
    case N_GROUP:
    {
        struct Cont c;
        const struct TRNode *alt;
        c.kind = K_GROUP;
        c.node = n;
        c.start = pos;
        c.next = k;
        for (alt = n->body; alt != NULL; alt = alt->alt)
            if (Match(s, alt->body, pos, &c))
                return 1;
        return 0;
    }
    case N_REPEAT:
        if (n->body->type == N_SET)
        {
            /* A run of one class: count it, then give back one at a time,
               without a stack frame per byte. */
            size_t run = 0;
            while (run < n->max && pos + run < s->length &&
                    Has(n->body->set, s->text[pos + run]))
                ++run;
            if (run < n->min || *s->budget < run)
                return 0;
            *s->budget -= run;
            for (;;)
            {
                if (Match(s, n->next, pos + run, k))
                    return 1;
                if (run == n->min || *s->budget == 0)
                    return 0;
                --run;
            }
        }
        return Repeat(s, n, 0, pos, k);
    }
    return 0;
}

/* Deterministic nodes run in this loop; only groups and repeats, which
   may have to try again, take a stack frame. */
static int Match(struct State *s, const struct TRNode *n, size_t pos,
                 const struct Cont *k)
{
    int matched;
    if (s->depth >= TR_DEPTH)
        return 0;
    for (;;)
    {
        if (*s->budget == 0)
            return 0;
        --*s->budget;
        if (n == NULL)
        {
            ++s->depth;
            matched = Continue(s, pos, k);
            --s->depth;
            return matched;
        }
        switch (n->type)
        {
        case N_SET:
            if (pos >= s->length || !Has(n->set, s->text[pos]))
                return 0;
            ++pos;
            break;
        case N_BOUNDARY:
        {
            int before = pos > 0 && IsWord(s->text[pos - 1]);
            int after = pos < s->length && IsWord(s->text[pos]);
            if (before == after)
                return 0;
            break;
        }
        case N_END:
            if (pos != s->length)
                return 0;
            break;
        case N_LOOKBEHIND:
            if ((pos > 0 && Has(n->body->set, s->text[pos - 1])) == n->negate)
                return 0;
            break;
        case N_LOOKAHEAD:
        {
            /* Captures inside a lookahead are not supported, and the rules
               have none, so nothing needs restoring. */
            struct Cont c;
            const struct TRNode *alt;
            int found = 0;
            c.kind = K_LOOK;
            c.next = NULL;
            ++s->depth;
            for (alt = n->body; alt != NULL && !found; alt = alt->alt)
                found = Match(s, alt->body, pos, &c);
            --s->depth;
            if (found == n->negate)
                return 0;
            break;
        }
        default:
            ++s->depth;
            matched = Choose(s, n, pos, k);
            --s->depth;
            return matched;
        }
        n = n->next;
    }
}

int TRMatchAt(const struct TRNode *pattern, const uint8_t *text,
              size_t length, size_t pos, struct TRMatch *match,
              unsigned long *budget)
{
    struct State s;
    unsigned g;
    for (g = 0; g <= TR_GROUPS; ++g)
        match->group_start[g] = match->group_end[g] = SIZE_MAX;
    s.text = text;
    s.length = length;
    s.budget = budget;
    s.depth = 0;
    s.m = match;
    match->start = pos;
    return Match(&s, pattern, pos, NULL);
}
