/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include <exec/memory.h>
#include <libraries/iffparse.h>
#include <datatypes/textclass.h>
#include <proto/exec.h>
#define __IFFPARSE_LIBBASE iffBase
#include <proto/iffparse.h>
#include "patterngrid_clipboard.h"

/* Write a nonempty byte sequence to clipboard unit zero as FORM FTXT/CHRS.
 * Return TRUE only after a complete write and successful chunk closure.
 * The input is borrowed; a failed write may alter clipboard contents. */
BOOL Grid_WriteClipboard(const UBYTE *text, ULONG length)
{
    struct Library *iffBase;
    struct IFFHandle *iff;
    BOOL ok = FALSE;
    if (!text || !length || length > 0x7fffffffUL)
        return FALSE;
    iffBase = OpenLibrary("iffparse.library", 0);
    if (!iffBase)
        return FALSE;
    if ((iff = AllocIFF()))
    {
        if ((iff->iff_Stream = (IPTR)OpenClipboard(0)))
        {
            InitIFFasClip(iff);
            if (!OpenIFF(iff, IFFF_WRITE))
            {
                if (!PushChunk(iff, ID_FTXT, ID_FORM, IFFSIZE_UNKNOWN))
                {
                    if (!PushChunk(iff, ID_FTXT, ID_CHRS, (LONG)length))
                    {
                        BOOL wrote = WriteChunkBytes(iff, (APTR)text, (LONG)length) == (LONG)length;
                        if (!PopChunk(iff))
                            ok = !PopChunk(iff) && wrote;
                    }
                    else
                        PopChunk(iff);
                }
                CloseIFF(iff);
            }
            CloseClipboard((struct ClipboardHandle *)iff->iff_Stream);
        }
        FreeIFF(iff);
    }
    CloseLibrary(iffBase);
    return ok;
}

/* Read the first FTXT/CHRS chunk from clipboard unit 0; reject empty or
 * oversized chunks.
 * Return an AllocVec buffer without a terminator; the caller must FreeVec it.
 * Set a supplied length to zero on failure; reject NULL length. */
UBYTE *Grid_ReadClipboard(ULONG limit, ULONG *length)
{
    struct Library *iffBase;
    struct IFFHandle *iff;
    UBYTE *text = NULL;
    if (!length)
        return NULL;
    *length = 0;
    if (!limit || limit > 0x7fffffffUL)
        return NULL;
    iffBase = OpenLibrary("iffparse.library", 0);
    if (!iffBase)
        return NULL;
    if ((iff = AllocIFF()))
    {
        if ((iff->iff_Stream = (IPTR)OpenClipboard(0)))
        {
            InitIFFasClip(iff);
            if (!OpenIFF(iff, IFFF_READ))
            {
                if (!StopChunk(iff, ID_FTXT, ID_CHRS) && !ParseIFF(iff, IFFPARSE_SCAN))
                {
                    struct ContextNode *cn = CurrentChunk(iff);
                    if (cn && cn->cn_Type == ID_FTXT && cn->cn_ID == ID_CHRS
                        && cn->cn_Size > 0 && (ULONG)cn->cn_Size <= limit)
                    {
                        LONG size = cn->cn_Size;
                        if ((text = AllocVec((ULONG)size, MEMF_ANY)))
                        {
                            if (ReadChunkBytes(iff, text, size) == size)
                                *length = (ULONG)size;
                            else
                            {
                                FreeVec(text);
                                text = NULL;
                            }
                        }
                    }
                }
                CloseIFF(iff);
            }
            CloseClipboard((struct ClipboardHandle *)iff->iff_Stream);
        }
        FreeIFF(iff);
    }
    CloseLibrary(iffBase);
    return text;
}
