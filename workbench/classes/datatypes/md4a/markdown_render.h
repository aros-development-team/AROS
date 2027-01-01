/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#ifndef MD4A_RENDER_H
#define MD4A_RENDER_H

/* Private document and layout model. Text is owned by the document;
 * coordinates are pixels and never part of a public DataTypes ABI.
 * Link/image begin events carry their raw target bytes; footnote links carry
 * the parser-assigned ID. Layout never opens external targets. */
#include <stddef.h>

#define MD4A_MAX_SOURCE (4U * 1024U * 1024U)
#define MD4A_MAX_ITEMS (512U * 1024U)
#define MD4A_MAX_HEIGHT (16U * 1024U * 1024U)

enum MarkdownKind { MK_TEXT, MK_BREAK, MK_GAP, MK_RULE, MK_BULLET,
    MK_CHECK, MK_NUMBER, MK_TABLE, MK_ROW, MK_CELL, MK_ENDROW, MK_ENDTABLE,
    MK_LINK_BEGIN, MK_LINK_END, MK_IMAGE_BEGIN, MK_IMAGE_END,
    MK_HEADING, MK_ENDHEADING, MK_FOOTNOTE };
enum MarkdownStyle { MS_BOLD = 1, MS_ITALIC = 2, MS_LINK = 4,
    MS_STRIKE = 8, MS_CODE = 16, MS_PRE = 32, MS_CHECKED = 64,
    MS_UNDERLINE = 128, MS_TABLEHEAD = 256 };
enum MarkdownFont { MF_BODY, MF_H1, MF_H2, MF_H3, MF_H4, MF_H5, MF_H6,
    MF_MONO, MF_COUNT };
struct MarkdownToken
{
    unsigned kind, style, font, indent, quote, arg;
    size_t offset, length;
};
struct MarkdownDocument
{
    struct MarkdownToken *tokens;
    char *text;
    size_t count, capacity, used, text_capacity;
};
enum MarkdownPaintKind { MP_TEXT, MP_CODE_BG, MP_QUOTE, MP_RULE,
    MP_BULLET, MP_CHECK, MP_CELL, MP_HEADER_BG, MP_IMAGE };
struct MarkdownPaint
{
    unsigned kind, style, font;
    int x, y, w, h;
    size_t offset, length, link;
    int target_y;
};
struct MarkdownLayout
{
    struct MarkdownPaint *items;
    size_t count, capacity;
    int width, height;
};
struct MarkdownMetrics
{
    int height[MF_COUNT], baseline[MF_COUNT];
    int (*measure)(void *, unsigned, unsigned, const char *, size_t);
    void *context;
    int (*image_size)(void *, size_t, int *, int *);
};
/* A selection is a half-open rectangle in document pixels. */
struct MarkdownSelection { int left, top, right, bottom; };
struct MarkdownSpan { size_t first, length; int x, width; };
int MarkdownSelectionSpan(const struct MarkdownDocument *, const struct MarkdownMetrics *,
    const struct MarkdownPaint *, const struct MarkdownSelection *, struct MarkdownSpan *);
/* Return owned Latin-1 text; a NULL selection copies the semantic document. */
char *MarkdownCopyText(const struct MarkdownDocument *, const struct MarkdownLayout *,
    const struct MarkdownMetrics *, const struct MarkdownSelection *, size_t *);
/* Parse copies callback text. Display uses an explicit Latin-1 subset;
 * unsupported scalars become '?'. No pointer into md4c survives parsing. */
int MarkdownParse(struct MarkdownDocument *, const char *, size_t);
void MarkdownFreeDocument(struct MarkdownDocument *);
/* Layout does not mutate document; failure leaves the output empty. */
int MarkdownLayoutDocument(const struct MarkdownDocument *,
    const struct MarkdownMetrics *, int, struct MarkdownLayout *);
void MarkdownFreeLayout(struct MarkdownLayout *);
/* Accept a bounded relative path of ordinary document-local components. */
int MarkdownImagePath(const char *, size_t);
/* Downsample RGB into a separate caller-owned buffer. */
int MarkdownScaleRGB(const unsigned char *, int, int, unsigned char *, int, int);
/* Validate the bounded opaque BMP subset before opening a picture object. */
int MarkdownBMPHeader(const unsigned char *, size_t, size_t, int *, int *);
/* Return a nonzero link identity and its document Y for a clickable run. */
size_t MarkdownLinkAt(const struct MarkdownLayout *, int, int, int *);
#endif
