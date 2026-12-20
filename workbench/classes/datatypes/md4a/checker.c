/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/system.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <datatypes/datatypes.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "markdown_recognize.h"

#define MARKDOWN_PREFIX 4096

/*
 * AddDataTypes calls the first code address in the native sidecar. The
 * supplied library bases and file handle are borrowed. File recognition
 * reads at most MARKDOWN_PREFIX bytes; the library resets the stream.
 */
BOOL __startup Md4aCheck(struct DTHookContext *context)
{
    const char *filename;
    const unsigned char *buffer;
    size_t length;
    BOOL result;

    if (!context || !context->dthc_Buffer || !context->dthc_BufferLength)
        return FALSE;

    filename = context->dthc_FIB
        ? (const char *)context->dthc_FIB->fib_FileName : NULL;
    buffer = (const unsigned char *)context->dthc_Buffer;
    length = context->dthc_BufferLength;
    if (length > MARKDOWN_PREFIX)
        length = MARKDOWN_PREFIX;

    if (context->dthc_FileHandle && length < MARKDOWN_PREFIX &&
        context->dthc_SysBase && context->dthc_DOSBase)
    {
        struct ExecBase *SysBase = (struct ExecBase *)context->dthc_SysBase;
        struct DosLibrary *DOSBase = (struct DosLibrary *)context->dthc_DOSBase;
        unsigned char *prefix = AllocVec(MARKDOWN_PREFIX, MEMF_ANY);
        LONG count;

        if (!prefix)
            return FALSE;
        count = Seek(context->dthc_FileHandle, 0, OFFSET_BEGINNING) == -1
            ? -1 : Read(context->dthc_FileHandle, prefix, MARKDOWN_PREFIX);
        result = count > 0 && MarkdownRecognizeBuffer(prefix, count, filename);
        FreeVec(prefix);
        return result;
    }

    return MarkdownRecognizeBuffer(buffer, length, filename) ? TRUE : FALSE;
}
