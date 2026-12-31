/*
 * Copyright (c) 1988-1997 Sam Leffler
 * Copyright (c) 1991-1997 Silicon Graphics, Inc.
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/*
 * TIFF Library UNIX-specific Routines. These are should also work with the
 * Windows Common RunTime Library.
 */

#include <aros/debug.h>
#include <aros/symbolsets.h>

#include <exec/semaphores.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include "tif_config.h"

#ifdef HAVE_SYS_TYPES_H
# include <sys/types.h>
#endif

#include <errno.h>

#include <stdarg.h>
#include <stdlib.h>
#include <sys/stat.h>

#ifdef HAVE_UNISTD_H
# include <unistd.h>
#endif

#ifdef HAVE_FCNTL_H
# include <fcntl.h>
#endif

#ifdef HAVE_IO_H
# include <io.h>
#endif

#include "tiffiop.h"


#define TIFF_IO_MAX 2147483647U


typedef union bptr_as_handle_union
{
	BPTR doshandle;
	thandle_t h;
} bptr_as_handle_union_t;

TIFF *TIFFBPTROpenExt(BPTR fhandle, const char *name, const char *mode,
                    TIFFOpenOptions *opts);

/*
 * Seek() fails beyond the end of the file. libtiff expects such a seek to
 * work, for example when it aligns a directory to an even offset. The
 * position is only remembered here, and the file grows when data is written
 * there. A read at that position finds the end of the file.
 */
struct TiffSeekGap
{
	struct TiffSeekGap *next;
	BPTR fh;
	LONG pos;
};

/* One list for all tasks that use the library. */
static struct TiffSeekGap *_tiffSeekGaps;
static struct SignalSemaphore _tiffSeekGapLock;

static int
_tiffInitSeekGaps(struct Library *lh)
{
	(void) lh;

	InitSemaphore(&_tiffSeekGapLock);
	return TRUE;
}

ADD2INITLIB(_tiffInitSeekGaps, 0)

static BOOL
_tiffAddGap(BPTR fh, LONG pos)
{
	struct TiffSeekGap *gap = AllocMem(sizeof(struct TiffSeekGap), MEMF_ANY);

	if (!gap)
		return FALSE;
	gap->fh = fh;
	gap->pos = pos;
	ObtainSemaphore(&_tiffSeekGapLock);
	gap->next = _tiffSeekGaps;
	_tiffSeekGaps = gap;
	ReleaseSemaphore(&_tiffSeekGapLock);
	return TRUE;
}

static BOOL
_tiffHasGap(BPTR fh)
{
	struct TiffSeekGap *gap;

	ObtainSemaphoreShared(&_tiffSeekGapLock);
	for (gap = _tiffSeekGaps; gap; gap = gap->next)
	{
		if (gap->fh == fh)
			break;
	}
	ReleaseSemaphore(&_tiffSeekGapLock);
	return gap != NULL;
}

/* Forget the remembered position. Returns -1 when there is none. */
static LONG
_tiffTakeGap(BPTR fh)
{
	struct TiffSeekGap **link, *gap;
	LONG pos = -1;

	ObtainSemaphore(&_tiffSeekGapLock);
	for (link = &_tiffSeekGaps; (gap = *link) != NULL; link = &gap->next)
	{
		if (gap->fh == fh)
		{
			*link = gap->next;
			break;
		}
	}
	ReleaseSemaphore(&_tiffSeekGapLock);
	if (gap)
	{
		pos = gap->pos;
		FreeMem(gap, sizeof(struct TiffSeekGap));
	}
	return pos;
}

/* Extend the file with zeros up to the position the next data goes to. */
static BOOL
_tiffFillGap(BPTR fh, LONG pos)
{
	static const ULONG zeros[4];
	LONG pad, chunk;

	if (Seek(fh, 0, OFFSET_END) == -1)
		return FALSE;
	pad = Seek(fh, 0, OFFSET_CURRENT);
	if (pad == -1)
		return FALSE;
	for (pad = pos - pad; pad > 0; pad -= chunk)
	{
		chunk = pad < (LONG)sizeof(zeros) ? pad : (LONG)sizeof(zeros);
		if (Write(fh, (APTR)zeros, chunk) != chunk)
			return FALSE;
	}
	return Seek(fh, pos, OFFSET_BEGINNING) != -1;
}

static tmsize_t
_tiffReadProc(thandle_t fd, void* buf, tmsize_t size)
{
	bptr_as_handle_union_t fdh;
	const size_t bytes_total = (size_t) size;
        size_t bytes_read;
        tmsize_t count = -1;

    D(bug("[TIFF] %s(0x%p, 0x%p, %u)\n", __func__, fd, buf, size);)

	if ((tmsize_t) bytes_total != size)
	{
		return (tmsize_t) -1;
	}
	fdh.h = fd;
	if (_tiffHasGap(fdh.doshandle))
		return 0;
	for (bytes_read=0; bytes_read < bytes_total; bytes_read+=count)
	{
		char *buf_offset = (char *) buf+bytes_read;
		size_t io_size = bytes_total-bytes_read;
		if (io_size > TIFF_IO_MAX)
			io_size = TIFF_IO_MAX;
		count=Read(fdh.doshandle, buf_offset, (TIFFIOSize_t) io_size);
                if (count <= 0)
                        break;
        }
        if (count < 0)
                return (tmsize_t)-1;
        return (tmsize_t) bytes_read;
}

static tmsize_t
_tiffWriteProc(thandle_t fd, void* buf, tmsize_t size)
{
	bptr_as_handle_union_t fdh;
	const size_t bytes_total = (size_t) size;
        size_t bytes_written;
        tmsize_t count = -1;
	LONG gap;

    D(bug("[TIFF] %s(0x%p, 0x%p, %u)\n", __func__, fd, buf, size);)
	
	if ((tmsize_t) bytes_total != size)
	{
		errno=EINVAL;
		return (tmsize_t) -1;
	}
	fdh.h = fd;
	if (size > 0 && (gap = _tiffTakeGap(fdh.doshandle)) != -1)
	{
		if (!_tiffFillGap(fdh.doshandle, gap))
			return (tmsize_t) -1;
	}
        for (bytes_written=0; bytes_written < bytes_total; bytes_written+=count)
        {
                const char *buf_offset = (char *) buf+bytes_written;
                size_t io_size = bytes_total-bytes_written;
                if (io_size > TIFF_IO_MAX)
                        io_size = TIFF_IO_MAX;
                count=Write(fdh.doshandle, buf_offset, (TIFFIOSize_t) io_size);
                if (count <= 0)
                        break;
        }
        if (count < 0)
                return (tmsize_t)-1;
        return (tmsize_t) bytes_written;
}

/* Seek() has failed. Remember the position if it is beyond the end. */
static uint64_t
_tiffSeekBeyond(BPTR fh, int64_t target, LONG mode)
{
	LONG oldpos, size;

	oldpos = Seek(fh, 0, OFFSET_END);
	size = Seek(fh, 0, OFFSET_CURRENT);
	if (oldpos == -1 || size == -1)
		return (uint64_t) -1;
	if (mode == OFFSET_CURRENT)
		target += oldpos;
	else if (mode == OFFSET_END)
		target += size;
	if (target > size && target == (LONG)target &&
	    _tiffAddGap(fh, (LONG)target))
		return (uint64_t) target;

	Seek(fh, oldpos, OFFSET_BEGINNING);
	return (uint64_t) -1;
}

static uint64_t
_tiffSeekProc(thandle_t fd, uint64_t off, int whence)
{
	bptr_as_handle_union_t fdh;
	_TIFF_off_t off_io = (_TIFF_off_t) off;
	LONG mode, gap;
	int64_t target;

    D(bug("[TIFF] %s(0x%p, %u, %u)\n", __func__, fd, off, whence);)
	
	if ((uint64_t) off_io != off)
	{
		errno=EINVAL;
		return (uint64_t) -1; /* this is really gross */
	}
	fdh.h = fd;
	
	switch(whence)
	{
		case SEEK_SET:
			mode = OFFSET_BEGINNING;
			break;
		case SEEK_CUR:
			mode = OFFSET_CURRENT;
			break;
		case SEEK_END:
			mode = OFFSET_END;
			break;
		default:
			mode = OFFSET_BEGINNING;
			break;
	}
	
	target = off_io;
	gap = _tiffTakeGap(fdh.doshandle);
	if (gap != -1 && mode == OFFSET_CURRENT)
	{
		target += gap;
		mode = OFFSET_BEGINNING;
	}
	if (target != (LONG)target)
		return (uint64_t) -1;

	if (Seek(fdh.doshandle, (LONG)target, mode) != -1)
		return (uint64_t) Seek(fdh.doshandle, 0, OFFSET_CURRENT);
	return _tiffSeekBeyond(fdh.doshandle, target, mode);
}

static int
_tiffCloseProc(thandle_t fd)
{
	bptr_as_handle_union_t fdh;
	fdh.h = fd;

    D(bug("[TIFF] %s(0x%p)\n", __func__, fd);)

	_tiffTakeGap(fdh.doshandle);
	return(Close(fdh.doshandle));
}

static uint64_t
_tiffSizeProc(thandle_t fd)
{
    struct FileInfoBlock *fib;
	bptr_as_handle_union_t fdh;
	uint64_t size = 0;

    D(bug("[TIFF] %s(0x%p)\n", __func__, fd);)

	fdh.h = fd;
    if ((fib = AllocDosObject(DOS_FIB, NULL))) {
		if (ExamineFH(fdh.doshandle, fib)) {
			size = (uint64_t)fib->fib_Size;
        }
        FreeDosObject(DOS_FIB, fib);
	}
	return (size);
}

static int
_tiffMapProc(thandle_t fd, void** pbase, toff_t* psize)
{
	(void) fd; (void) pbase; (void) psize;

    D(bug("[TIFF] %s(0x%p)\n", __func__, fd);)

	return (0);
}

static void
_tiffUnmapProc(thandle_t fd, void* base, toff_t size)
{
	(void) fd; (void) base; (void) size;

    D(bug("[TIFF] %s(0x%p)\n", __func__, fd);)
}

/*
 * Open a TIFF for read/writing.
 */
TIFF *TIFFBPTROpen(BPTR fhandle, const char *name, const char *mode)
{
    return TIFFBPTROpenExt(fhandle, name, mode, NULL);
}

TIFF *TIFFBPTROpenExt(BPTR fhandle, const char *name, const char *mode,
                    TIFFOpenOptions *opts)
{
	TIFF* tif = NULL;
	bptr_as_handle_union_t fdh;

    D(bug("[TIFF] %s(0x%p)\n", __func__, fhandle);)

	/* The handle may have been used by a TIFF that never closed it. */
	_tiffTakeGap(fhandle);

	fdh.doshandle = fhandle;
    tif = TIFFClientOpenExt(name, mode, fdh.h, _tiffReadProc, _tiffWriteProc,
                            _tiffSeekProc, _tiffCloseProc, _tiffSizeProc,
                            _tiffMapProc, _tiffUnmapProc, opts);
	if (!tif)
		_tiffTakeGap(fhandle);
#if (0)
	if (tif)
		tif->tif_fd = fhandle;
#endif
	return (tif);
}

/*
 * Open a TIFF file for read/writing.
 */
TIFF *TIFFOpen(const char *name, const char *mode)
{
    return TIFFOpenExt(name, mode, NULL);
}

TIFF *TIFFOpenExt(const char *name, const char *mode, TIFFOpenOptions *opts)
{
	static const char module[] = "TIFFOpen";
	BPTR fhandle;
	int m;
	TIFF* tif;

    D(bug("[TIFF] %s('%s')\n", __func__, name);)

    m = _TIFFgetMode(opts, NULL, mode, module);
	if (m == -1)
		return ((TIFF*)0);

	if (m & O_TRUNC)
		fhandle = Open(name, MODE_NEWFILE);
	else if (m & O_CREAT)
		fhandle = Open(name, MODE_READWRITE);
	else
		fhandle = Open(name, MODE_OLDFILE);
	if (!fhandle) {
		TIFFErrorExt(0, module, "%s: Cannot open", name);
		return ((TIFF *)0);
	}

	tif = TIFFBPTROpenExt(fhandle, name, mode, opts);
	if(!tif)
		Close(fhandle);
	return tif;
}

void*
_TIFFmalloc(tmsize_t s)
{
    D(bug("[TIFF] %s(%u)\n", __func__, s);)

        if (s == 0)
                return ((void *) NULL);

	return (malloc((size_t) s));
}

void* _TIFFcalloc(tmsize_t nmemb, tmsize_t siz)
{
    D(bug("[TIFF] %s(0x%p, %u)\n", __func__, nmemb, siz);)

    if( nmemb == 0 || siz == 0 )
        return ((void *) NULL);

    return calloc((size_t) nmemb, (size_t)siz);
}

void
_TIFFfree(void* p)
{
    D(bug("[TIFF] %s(0x%p)\n", __func__, p);)

	free(p);
}

void*
_TIFFrealloc(void* p, tmsize_t s)
{
    D(bug("[TIFF] %s(0x%p, %u)\n", __func__, p, s);)

	return (realloc(p, (size_t) s));
}

void
_TIFFmemset(void* p, int v, tmsize_t c)
{
    D(bug("[TIFF] %s(0x%p, %u, %u)\n", __func__, p, v, c);)

	memset(p, v, (size_t) c);
}

void
_TIFFmemcpy(void* d, const void* s, tmsize_t c)
{
    D(bug("[TIFF] %s(0x%p, 0x%p, %u)\n", __func__, d, s, c);)
	
	memcpy(d, s, (size_t) c);
}

int
_TIFFmemcmp(const void* p1, const void* p2, tmsize_t c)
{
    D(bug("[TIFF] %s(0x%p, 0x%p, %u)\n", __func__, p1, p2, c);)

	return (memcmp(p1, p2, (size_t) c));
}

static void
arosWarningHandler(const char* module, const char* fmt, va_list ap)
{
    D(bug("[TIFF] %s(%s, 0x%p)\n", __func__, module, fmt);)
	if (module != NULL)
		kprintf("%s: ", module);
	kprintf("Warning, ");
	vkprintf(fmt, ap);
	kprintf(".\n");
}
TIFFErrorHandler _TIFFwarningHandler = arosWarningHandler;

static void
arosErrorHandler(const char* module, const char* fmt, va_list ap)
{
    D(bug("[TIFF] %s(%s, 0x%p)\n", __func__, module, fmt);)

	if (module != NULL)
		kprintf("%s: ", module);
	vkprintf(fmt, ap);
	kprintf(".\n");
}
TIFFErrorHandler _TIFFerrorHandler = arosErrorHandler;
