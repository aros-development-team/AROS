/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef MD4A_RECOGNIZE_H
#define MD4A_RECOGNIZE_H
#include <stddef.h>
/* Classify a bounded text prefix; the filename is optional corroboration. */
int MarkdownRecognizeBuffer(const unsigned char *buffer, size_t length,
                            const char *filename);
#endif
