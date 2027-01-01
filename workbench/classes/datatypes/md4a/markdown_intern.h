/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#ifndef MD4A_INTERN_H
#define MD4A_INTERN_H

#include <graphics/text.h>
#include "markdown_render.h"

#define MD4A_MAX_IMAGES 8
struct MarkdownImage
{
    size_t token;
    UBYTE *pixels,*scaled;
    UWORD width,height,scaled_width,scaled_height;
};

struct Md4aData
{
    struct MarkdownDocument document;
    char *source;
    size_t source_length;
    struct MarkdownLayout layout;
    struct MarkdownMetrics metrics;
    struct TextFont *fonts[MF_COUNT];
    LONG layout_width;
    struct MarkdownSelection selection;
    BOOL selected;
    BOOL link_active;
    size_t pressed_link;
    ULONG layout_generation, pressed_generation;
    struct Library *cyber_base;
    struct MarkdownImage images[MD4A_MAX_IMAGES];
    unsigned image_count;
};
#endif
