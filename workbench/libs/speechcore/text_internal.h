#ifndef SPEECH_TEXT_INTERNAL_H
#define SPEECH_TEXT_INTERNAL_H

/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include <stddef.h>
#include <stdint.h>

/*
 * SCNormaliseText() first folds UTF-8 into single bytes: printable ASCII,
 * these markers for the symbols the rules match on, and TX_OTHER for any
 * character it cannot fold. The order matches MARKERS in gen_text_tables.py.
 */
#define TX_POUND        0x80
#define TX_EURO         0x81
#define TX_YEN          0x82
#define TX_DEGREE       0x83
#define TX_CELSIUS      0x84
#define TX_FAHRENHEIT   0x85
#define TX_COPYRIGHT    0x86
#define TX_REGISTERED   0x87
#define TX_TRADEMARK    0x88
#define TX_TIMES        0x89
#define TX_DIVIDE       0x8a
#define TX_PLUSMINUS    0x8b
#define TX_SECTION      0x8c
#define TX_ENDASH       0x8d
#define TX_EMDASH       0x8e
#define TX_BAR          0x8f
#define TX_HALF         0x90    /* then thirds, quarters, fifths, eighths */
#define TX_FRACTIONS    10
#define TX_OTHER        0xff

struct SCTextFold
{
    uint16_t codepoint;
    uint16_t offset;        /* into SCTextFoldStrings */
};

extern const char SCTextFoldStrings[];
extern const struct SCTextFold SCTextFolds[];
extern const uint16_t SCTextFoldCount;

/*
 * A backtracking matcher for the subset of regular expressions the rules are
 * written in, so they read as they do in narrator-ts: literals and escapes,
 * classes with ranges, \d \w \s \S \b, groups (capturing, (?:...)),
 * alternation, ? * + {n} {n,} {n,m} (greedy), $, lookahead (?=...) (?!...)
 * and single-character lookbehind (?<=x) (?<!x). Bytes are bytes: \w is
 * ASCII, and markers match only themselves.
 */
#define TR_GROUPS 6

struct TRNode;

struct TRMatch
{
    size_t start, end;
    size_t group_start[TR_GROUPS + 1], group_end[TR_GROUPS + 1];
};

/* Compiles into the arena; returns the root, or NULL if it is full or the
   pattern is malformed. */
const struct TRNode *TRCompile(const char *pattern, uint8_t **arena,
                               uint8_t *arena_end);

/* Matches anchored at pos. Groups that took no part are SIZE_MAX. Each
   step spends one from budget; at zero, nothing more matches. */
int TRMatchAt(const struct TRNode *pattern, const uint8_t *text,
              size_t length, size_t pos, struct TRMatch *match,
              unsigned long *budget);

#endif
