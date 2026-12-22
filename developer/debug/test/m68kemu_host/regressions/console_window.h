/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

/* The production typed lookup accepts both Intuition's manual shadows
   and the Window type returned by the layout table. */
typedef intptr_t SIPTR;
struct M68KStructLayout { UWORD shadow_type, m68k_size; };
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout window = { 101, 136 };
    static const struct M68KStructLayout port = { 193, 34 };
    if (!strcmp(name, "MsgPort"))
        return &port;
    return !strcmp(name, "Window") ? &window : NULL;
}
