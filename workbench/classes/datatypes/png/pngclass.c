/*
    Copyright  1995-2026, The AROS Development Team. All rights reserved.
*/

/**************************************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dostags.h>
#include <graphics/gfxbase.h>
#include <graphics/rpattr.h>
#include <cybergraphx/cybergraphics.h>
#include <intuition/imageclass.h>
#include <intuition/icclass.h>
#include <intuition/gadgetclass.h>
#include <intuition/cghooks.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>

#include <clib/alib_protos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/utility.h>
#include <proto/iffparse.h>
#include <proto/datatypes.h>

#include <aros/symbolsets.h>

#include <png.h>

#include <setjmp.h>

#include "debug.h"

#include "methods.h"

ADD2LIBS("SYS:Classes/datatypes/picture.datatype", 0, struct Library *, PictureBase);

/**************************************************************************************************/

#define HEADER_CHECK_SIZE 8 /* 1 .. 8 */

/**************************************************************************************************/

struct PNGStuff
{
    png_structp png_ptr;
    png_infop   png_info_ptr;
    png_infop   png_end_info_ptr;
    png_uint_32 png_width;
    png_uint_32 png_height;
    int         png_bits;
    int         png_type;
    int         png_lace;
    int         png_num_lace_passes;
    int         png_depth;
    int         dtbuffer_format;
};

/**************************************************************************************************/

/* Allocate storage for libpng through AllocVec. Report an allocation error
 * through libpng when a decoder context is available; otherwise return the
 * allocation result. The corresponding release callback uses FreeVec.
 */
png_voidp my_malloc_fn(png_structp png_ptr, png_size_t size)
{
    png_voidp ret;

    ret = (png_voidp)AllocVec(size, 0);
    if (ret == NULL)
    {
        if (png_ptr) png_error(png_ptr, "PNG: Out of memory!");
    }

    return ret;
}

/**************************************************************************************************/

/* Release a libpng allocation through FreeVec. The context parameter is
 * unused.
 */
void my_free_fn(png_structp png_ptr, png_voidp ptr)
{
    FreeVec(ptr);
}

/**************************************************************************************************/

/* Emit the libpng diagnostic when debugging is enabled. Jump to the
 * current libpng recovery frame if png_ptr and its jump buffer are
 * available; otherwise return. The caller must establish the recovery
 * frame before using this callback for error recovery.
 */
void my_error_fn(png_structp png_ptr, png_const_charp error_msg)
{
    D(bug("PNG error: %s\n", error_msg ? error_msg : ""));

    if (png_ptr && png_jmpbuf(png_ptr)) longjmp(png_jmpbuf(png_ptr), 1);
}

/**************************************************************************************************/

/* Emit the supplied libpng warning through the module debug output when
 * enabled. No status is returned.
 */
void my_warning_fn(png_structp png_ptr, png_const_charp warning_msg)
{
    D(bug("PNG warning: %s\n", warning_msg ? warning_msg : ""));
}

/**************************************************************************************************/

/* Read the requested bytes through the DOS stream associated with the
 * libpng context. Report a libpng error if the requested read is not
 * completed. The callback does not own the stream.
 */
void my_read_fn(png_structp png_ptr, png_bytep data, png_size_t length)
{
    BPTR        file = MKBADDR(png_get_io_ptr(png_ptr));
    png_uint_32 count;

    count = Read(file, data, length);
    if (count != length)
    {
        png_error(png_ptr, "Read error!");
    }
}

/* Write the requested bytes through the DOS stream associated with the
 * libpng context. Report a libpng error if the requested write is not
 * completed. The callback does not own the stream.
 */
void my_write_fn(png_structp png_ptr, png_bytep data, png_size_t length)
{
    BPTR        file = MKBADDR(png_get_io_ptr(png_ptr));
    png_uint_32 count;

    count = Write(file, data, length);
    if (count != length)
    {
        png_error(png_ptr, "Write error!");
    }
}

/* Invoke DOS Flush on the associated output stream. The implementation
 * reports a libpng error when Flush returns nonzero.
 */
void my_flush_fn(png_structp png_ptr)
{
    BPTR        file = MKBADDR(png_get_io_ptr(png_ptr));

    if (Flush(file))
    {
        png_error(png_ptr, "Flush error!");
    }
}

/**************************************************************************************************/

/* Set the current DOS error and optionally emit a diagnostic. The caller is
 * responsible for destroying library state and releasing allocations; the
 * context argument is not used for cleanup.
 */
static void PNG_Exit(struct PNGStuff *png, LONG errorcode)
{
    D(if (errorcode) bug("png.datatype/PNG_Exit(): IoErr %ld\n", errorcode));
    SetIoErr(errorcode);
}

/**************************************************************************************************/

/* Load file-backed PNG data into the picture superclass. Require width
 * and height in 1 through 65535, a transformed row size in 1 through
 * 0x7fffffff bytes, and, for interlaced images, a total row-buffer size
 * no greater than 0x7fffffff bytes. Report invalid sizes through libpng.
 * Retain the cleanup handles and current row-buffer pointer across
 * libpng's error jump; destroy the read structures and free the current
 * row buffer on that path. Leave the borrowed source stream open.
 * Return TRUE on success and FALSE on reported failure. A RAM object
 * with a bitmap header and no source handle also returns TRUE and sets
 * IoErr to zero. A short file-header read returns FALSE without
 * explicitly setting a new DOS error.
 */
static BOOL LoadPNG(struct IClass *cl, Object *o)
{
    struct PNGStuff         png;
    union {
        struct IFFHandle    *iff;
        BPTR                 bptr;
    } filehandle;
    struct BitMapHeader     *bmhd;
    UBYTE                   *volatile buffer = NULL;
    png_structp             cleanup_png;
    png_infop               cleanup_info, cleanup_end;
    IPTR                    sourcetype;
    STRPTR                  name;
    UBYTE                   fileheader[HEADER_CHECK_SIZE];

    D(bug("png.datatype/LoadPNG()\n"));

    if( GetDTAttrs(o,   DTA_SourceType    , (IPTR)&sourcetype ,
                        DTA_Handle        , (IPTR)&filehandle,
                        PDTA_BitMapHeader , (IPTR)&bmhd,
                        TAG_DONE) != 3 )
    {
        PNG_Exit(&png, ERROR_OBJECT_NOT_FOUND);
        return FALSE;
    }

    if ( sourcetype == DTST_RAM && filehandle.iff == NULL && bmhd )
    {
        D(bug("png.datatype/LoadPNG(): Creating an empty object\n"));
        PNG_Exit(&png, 0);
        return TRUE;
    }

    if ( sourcetype != DTST_FILE || !filehandle.bptr || !bmhd )
    {
        D(bug("png.datatype/LoadPNG(): unsupported mode\n"));
        PNG_Exit(&png, ERROR_NOT_IMPLEMENTED);
        return FALSE;
    }

    if (Read(filehandle.bptr, fileheader, sizeof(fileheader)) != sizeof(fileheader))
    {
        return FALSE;
    }

    if (png_sig_cmp(fileheader, 0, sizeof(fileheader)) != 0)
    {
        PNG_Exit(&png, ERROR_OBJECT_WRONG_TYPE);
        return FALSE;
    }

    memset(&png, 0, sizeof(png));

    png.png_ptr = png_create_read_struct_2(PNG_LIBPNG_VER_STRING,
                                           0,               /* error ptr */
                                           my_error_fn,     /* error function */
                                           my_warning_fn,   /* warning function */
                                           0,               /* mem ptr */
                                           my_malloc_fn,    /* malloc function */
                                           my_free_fn       /* free function */
                                           );

    if (!png.png_ptr)
    {
        D(bug("png.datatype/LoadPNG(): Can't create png read struct!"));
        PNG_Exit(&png, ERROR_NO_FREE_STORE);
        return FALSE;
    }

    png.png_info_ptr = png_create_info_struct(png.png_ptr);
    if (!png.png_info_ptr)
    {
        D(bug("png.datatype/LoadPNG():Can't create png info struct!\n"));
        png_destroy_read_struct(&png.png_ptr, NULL, NULL);
        PNG_Exit(&png, ERROR_NO_FREE_STORE);
        return FALSE;

    }

    png.png_end_info_ptr = png_create_info_struct(png.png_ptr);
    if (!png.png_end_info_ptr)
    {
        D(bug("png.datatype/LoadPNG():Can't create png end info struct!\n"));
        png_destroy_read_struct(&png.png_ptr, &png.png_info_ptr, NULL);
        PNG_Exit(&png, ERROR_NO_FREE_STORE);
        return FALSE;
    }

    png_set_read_fn(png.png_ptr, BADDR(filehandle.bptr), my_read_fn);

    png_set_sig_bytes(png.png_ptr, HEADER_CHECK_SIZE);

    /* The decoder changes png metadata after setjmp. Keep the cleanup
     * handles unchanged and the row allocation pointer volatile. */
    cleanup_png = png.png_ptr;
    cleanup_info = png.png_info_ptr;
    cleanup_end = png.png_end_info_ptr;

    if (setjmp(png_jmpbuf(png.png_ptr)))
    {
        D(bug("png.datatype/LoadPNG(): Error!\n"));
        png_destroy_read_struct(&cleanup_png, &cleanup_info, &cleanup_end);
        FreeVec(buffer);
        PNG_Exit(&png, ERROR_UNKNOWN);
        return FALSE;
    }

    png_read_info(png.png_ptr, png.png_info_ptr);
    png_get_IHDR(png.png_ptr, png.png_info_ptr,
                 &png.png_width, &png.png_height, &png.png_bits,
                 &png.png_type, &png.png_lace, NULL, NULL);

    /* BitMapHeader stores the dimensions as UWORDs. */
    if (!png.png_width || !png.png_height ||
        png.png_width > 0xffff || png.png_height > 0xffff)
        png_error(png.png_ptr, "Image dimensions out of range!");

    D(
        bug("[png.datatype] %s: PNG IHDR: %ldx%ldx  (type:%d, lace:%d)\n", __func__,
           png.png_width,
           png.png_height,
           png.png_type,
           png.png_lace);
        bug("[png.datatype] %s: PNG IHDR: %d bits per channel\n", __func__,
           png.png_bits);
    )

    if (png.png_bits == 16)
    {
        D(bug("[png.datatype] %s: set_strip_16\n", __func__);)
        png_set_strip_16(png.png_ptr);
    }

#if defined(PNGDATATYPE_ALWAYS_ARGB)
    if(png.png_type == PNG_COLOR_TYPE_PALETTE)
    {
        D(bug("[png.datatype] %s: set_palette_to_rgb\n", __func__);)
        png_set_palette_to_rgb(png.png_ptr);
        png.png_type = PNG_COLOR_TYPE_RGB_ALPHA;
    }
#endif

    if (png.png_bits < 8)
    {
        if (png.png_type == PNG_COLOR_TYPE_GRAY)
        {
            D(bug("[png.datatype] %s: set_expand_gray_1_2_4_to_8\n", __func__);)
            png_set_expand_gray_1_2_4_to_8(png.png_ptr);
        }
        else
        {
            D(bug("[png.datatype] %s: set_packing\n", __func__);)
            png_set_packing(png.png_ptr);
        }
    }

    if (png.png_type == PNG_COLOR_TYPE_PALETTE)
    {
        png_bytep trans;
        int       num_trans;
        if (png_get_tRNS(png.png_ptr, png.png_info_ptr, &trans, &num_trans, NULL))
        {
            if (num_trans > 1)
            {
                int i, num_nonopaque = 0;

                /* Check if there is more than one non-opaque color */
                for (i = 0; i < num_trans; i++)
                    if (trans[i] != 255) num_nonopaque++;

                if (num_nonopaque > 1)
                {
                    D(bug("[png.datatype] %s: converting palette with mixed-alpha to truecolor, nonopaque %d\n",
                        __func__, num_nonopaque));

                    png_set_tRNS_to_alpha(png.png_ptr);
                    png.png_type = PNG_COLOR_TYPE_RGB_ALPHA;
                }
            }
        }
    }
    else if (png.png_type == PNG_COLOR_TYPE_RGB)
    {
        if(png_get_valid(png.png_ptr, png.png_info_ptr, PNG_INFO_tRNS))
        {
            D(bug("[png.datatype] %s: set_tRNS_to_alpha\n", __func__));
            png_set_tRNS_to_alpha(png.png_ptr);
            png.png_type = PNG_COLOR_TYPE_RGB_ALPHA;
        }
    }

#if defined(PNGDATATYPE_ALWAYS_ARGB)
    /* the following would only be necessary if we treat/convert everything
     * as/to argb
     */
    if(
        png.png_type == PNG_COLOR_TYPE_RGB
        || png.png_type == PNG_COLOR_TYPE_GRAY
        || png.png_type == PNG_COLOR_TYPE_PALETTE
      )
    {
        D(bug("[png.datatype] %s: set_filler\n", __func__);)
        png_set_filler(png.png_ptr, 0xFF, PNG_FILLER_AFTER);
    }
#endif

    if(
#if defined(PNGDATATYPE_ALWAYS_ARGB)
        (png.png_type == PNG_COLOR_TYPE_GRAY) ||
#endif
        (png.png_type == PNG_COLOR_TYPE_GRAY_ALPHA)
      )
    {
        D(bug("[png.datatype] %s: set_gray_to_rgb\n", __func__);)
        png_set_gray_to_rgb(png.png_ptr);
    }

    {
        double png_file_gamma;
        double png_screen_gamma = 2.2;

        if (!(png_get_gAMA(png.png_ptr, png.png_info_ptr, &png_file_gamma)))
        {
            png_file_gamma = 0.45455;
        }
        D(bug("[png.datatype] %s: set_gamma\n", __func__);)
        png_set_gamma(png.png_ptr, png_file_gamma, png_screen_gamma);
    }

    png.png_num_lace_passes = png_set_interlace_handling(png.png_ptr);

    switch(png.png_type)
    {
        case PNG_COLOR_TYPE_GRAY:
#if !defined(PNGDATATYPE_ALWAYS_ARGB)
            png.png_depth = 8;
            png.dtbuffer_format = PBPAFMT_GREY8;
            break;
#endif
        case PNG_COLOR_TYPE_PALETTE:
#if !defined(PNGDATATYPE_ALWAYS_ARGB)
            png.png_depth = 8;
            png.dtbuffer_format = PBPAFMT_LUT8;
            break;
#endif
        case PNG_COLOR_TYPE_RGB:
#if !defined(PNGDATATYPE_ALWAYS_ARGB)
            png.png_depth = 24;
            png.dtbuffer_format = PBPAFMT_RGB;
            break;
#endif
        case PNG_COLOR_TYPE_GRAY_ALPHA:
        case PNG_COLOR_TYPE_RGB_ALPHA:
            png.png_depth = 32;
#if defined(PBPAFMT_RGBA)
            png.dtbuffer_format = PBPAFMT_RGBA;
#else
            png.dtbuffer_format = PBPAFMT_ARGB;
            png_set_swap_alpha(png.png_ptr);
#endif

            bmhd->bmh_Masking = mskHasAlpha;
            break;

        default:
            png_error(png.png_ptr, "Unknown PNG Color Type!");
            break;
    }

    png_read_update_info(png.png_ptr, png.png_info_ptr);

    D(
        bug("[png.datatype] %s: depth = %d\n", __func__, png.png_depth);
        bug("[png.datatype] %s: channels = %d\n", __func__, png_get_channels(png.png_ptr, png.png_info_ptr));
    )

    bmhd->bmh_Width = png.png_width;
    bmhd->bmh_Height = png.png_height;
    bmhd->bmh_Depth = png.png_depth;

    /* Mask? */
    if (png.png_type == PNG_COLOR_TYPE_PALETTE)
    {
        png_bytep trans;
        int       num_trans;

        D(bug("[png.datatype] %s: handling mask\n", __func__));

        if (png_get_tRNS(png.png_ptr, png.png_info_ptr, &trans, &num_trans, NULL))
        {
            D(bug("[png.datatype] %s: %d trans @ 0x%p\n", __func__, num_trans, trans));

            if (num_trans > 0)
            {
                int i, best_index = 0;

                /* We already checked above that there is either only one transparent entry
                   (num_trans == 1) or there is only one non-opaque color (non_opaque == 1) */
                bmhd->bmh_Masking = mskHasTransparentColor;
                for (i = 0; i < num_trans; i++)
                    if (trans[i] != 255) { best_index = i; break; }

                bmhd->bmh_Transparent = best_index;
            }
        }
    }

    /* Palette? */
    if ((png.png_type == PNG_COLOR_TYPE_PALETTE) ||
        (png.png_type == PNG_COLOR_TYPE_GRAY))
    {
        struct ColorRegister    *colorregs = 0;
        ULONG                   *cregs = 0;
        png_colorp              col = 0;
        int                     numcolors = 1L << png.png_depth;

        D(bug("[png.datatype] %s: reading palette\n", __func__);)

        if (png.png_type == PNG_COLOR_TYPE_PALETTE)
        {
            if (!png_get_PLTE(png.png_ptr, png.png_info_ptr, &col, &numcolors))
            {
                png_error(png.png_ptr, "PLTE chunk missing!");
            }
        }

        SetDTAttrs(o, NULL, NULL, PDTA_NumColors, numcolors, TAG_DONE);

        /* Gray images should in theory not require the following code,
           as picture.datatype should handle it automatically when
           we use PBPAFMT_GREY8. But just to be sure ... */

        if (GetDTAttrs(o, PDTA_ColorRegisters, (IPTR) &colorregs,
                          PDTA_CRegs         , (IPTR) &cregs     ,
                          TAG_DONE                                ) == 2)
        {
            int i;

            for(i = 0; i < numcolors; i++)
            {
                if (png.png_type == PNG_COLOR_TYPE_PALETTE)
                {
                    colorregs->red   = col->red;
                    colorregs->green = col->green;
                    colorregs->blue  = col->blue;

                    col++;
                }
                else
                {
                    colorregs->red =
                    colorregs->green =
                    colorregs->blue = i;
                }

                *cregs++ = ((ULONG)colorregs->red)   * 0x01010101;
                *cregs++ = ((ULONG)colorregs->green) * 0x01010101;
                *cregs++ = ((ULONG)colorregs->blue)  * 0x01010101;

                colorregs++;

            } /* for(i = 0; i < numcolors; i++) */

        } /* if (GetDTAttrs(o, ... */

    } /* if image needs palette */

    {
        ULONG buffersize, modulo, y;
        png_size_t rowbytes;
        UBYTE *buf;

        rowbytes = png_get_rowbytes(png.png_ptr, png.png_info_ptr);
        if (!rowbytes || rowbytes > 0x7fffffffUL)
            png_error(png.png_ptr, "Image row size out of range!");
        buffersize = rowbytes;
        if (png.png_lace == PNG_INTERLACE_NONE)
        {
            modulo = 0;
        }
        else
        {
            if (png.png_height > 0x7fffffffUL / buffersize)
                png_error(png.png_ptr, "Image buffer size out of range!");
            modulo = buffersize;
            buffersize *= png.png_height;
        }

        buffer = AllocVec(buffersize, 0);
        if (!buffer) png_error(png.png_ptr, "Out of memory!");

        while(png.png_num_lace_passes--)
        {
            for(y = 0, buf = buffer; y < png.png_height; y++, buf += modulo)
            {
                png_read_row(png.png_ptr, buf, NULL);

                if (png.png_num_lace_passes == 0)
                {
                    if(!DoSuperMethod(cl, o,
                                      PDTM_WRITEPIXELARRAY, /* Method_ID */
                                      (IPTR) buf,           /* PixelData */
                                      png.dtbuffer_format,  /* PixelFormat */
                                      0,                    /* PixelArrayMod (number of bytes per row) */
                                      0,                    /* Left edge */
                                      y,                    /* Top edge */
                                      png.png_width,        /* Width */
                                      1))                   /* Height (here: one line) */
                    {
                        png_error(png.png_ptr, "Out of memory!");
                    }

                }

            } /* for(y = 0, buf = buffer; y < png.png_height; y++, buf += modulo) */

        } /* while(png.png_num_lace_passes--) */

        FreeVec(buffer); buffer = NULL;

    } /**/

    png_read_end(png.png_ptr, png.png_end_info_ptr);
    png_destroy_read_struct(&png.png_ptr, &png.png_info_ptr, &png.png_end_info_ptr);

    /* Pass picture size to picture.datatype */
    GetDTAttrs( o, DTA_Name, (IPTR) &name, TAG_DONE );
    SetDTAttrs(o, NULL, NULL, DTA_NominalHoriz,        png.png_width,
                              DTA_NominalVert ,        png.png_height,
                              DTA_ObjName     , (IPTR) name,
                              TAG_DONE);

    D(bug("png.datatype/LoadPNG(): Normal Exit\n"));
    PNG_Exit(&png, 0);

    return TRUE;
}

/* Write the picture as raw PNG, selecting palette, RGB or alpha output from
 * the bitmap depth. A raw write with no file handle is a capability query.
 * Return TRUE on successful completion, FALSE on reported failures. The
 * output stream is borrowed. Some failure paths return without destroying
 * the write structures. Palette allocation is not checked for failure.
 */
static BOOL SavePNG(struct IClass *cl, Object *o, struct dtWrite *dtw)
{
    struct PNGStuff         png;
    ULONG                   width, height, numplanes, line;
    struct BitMapHeader     *bmhd;
    BPTR                    filehandle;
    ULONG                   *colorregs;
    UBYTE                   *linebuf = NULL;
    png_colorp              png_palette = NULL;

    D(bug("png.datatype/SavePNG()\n"));

    /* No filehandle is not an error, just NOP */
    if (dtw->dtw_Mode == DTWM_RAW && !dtw->dtw_FileHandle)
    {
        D(bug("png.datatype/SavePNG(): empty Filehandle - just testing\n"));
        PNG_Exit(&png, 0);
        return TRUE;
    }
    filehandle = dtw->dtw_FileHandle;

    /* Obtain most important information about the BitMap */
    if (GetDTAttrs(o,   PDTA_BitMapHeader,    (IPTR)&bmhd,
                        PDTA_CRegs,         (IPTR)&colorregs,
                        TAG_DONE) != 2UL ||
        !bmhd || !colorregs)
    {
        D(bug("png.datatype/SavePNG(): missing attributes\n"));
        PNG_Exit(&png, ERROR_OBJECT_WRONG_TYPE);
        return FALSE;
    }

    width = bmhd->bmh_Width;
    height = bmhd->bmh_Height;
    numplanes = bmhd->bmh_Depth;

    D(bug("png.datatype/SavePNG(): Picture size %d x %d (x %d bit)\n", width, height, numplanes));

    /* Setup. Clear PNGStuff structure. */
    memset(&png, 0, sizeof(png));

    /* PNG Write structure with custom stdio functions */
    png.png_ptr = png_create_write_struct_2(PNG_LIBPNG_VER_STRING,
                                           0,               /* error ptr */
                                           my_error_fn,     /* error function */
                                           my_warning_fn,   /* warning function */
                                           0,               /* mem ptr */
                                           my_malloc_fn,    /* malloc function */
                                           my_free_fn       /* free function */
                                           );

    if (!png.png_ptr)
    {
        D(bug("png.datatype/SavePNG(): Can't create png read struct!"));
        PNG_Exit(&png, ERROR_NO_FREE_STORE);
        return FALSE;
    }

    /* The procedure will enter this piece of code in case of any error */
    if (setjmp(png_jmpbuf(png.png_ptr)))
    {
        D(bug("png.datatype/SavePNG(): Error!\n"));
        png_destroy_write_struct(&png.png_ptr, &png.png_info_ptr);
        FreeVec(linebuf);
        FreeVec(png_palette);
        PNG_Exit(&png, ERROR_UNKNOWN);
        return FALSE;
    }

    /* Replace default write functions with our own */
    png_set_write_fn(png.png_ptr, BADDR(filehandle), my_write_fn, my_flush_fn);

    png.png_info_ptr = png_create_info_struct(png.png_ptr);
    if (!png.png_info_ptr)
    {
        D(bug("png.datatype/SavePNG(): Can't create png info struct!\n"));
        png_destroy_write_struct(&png.png_ptr, NULL);
        PNG_Exit(&png, ERROR_NO_FREE_STORE);
        return FALSE;
    }

    /* Now the png_info structure. Depending on the BitMap depth (either LUT or Truecolor),
       the proper type must be set. */
    if (numplanes > 24)
    {
        png.png_depth = 32;
        png.dtbuffer_format = PBPAFMT_ARGB;
        png.png_type = PNG_COLOR_TYPE_RGB_ALPHA;

        png_set_IHDR(png.png_ptr, png.png_info_ptr, width, height, 8, png.png_type,
                    PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    }
    else if (numplanes > 8)
    {
        png.png_depth = 24;
        png.dtbuffer_format = PBPAFMT_RGB;
        png.png_type = PNG_COLOR_TYPE_RGB;

        png_set_IHDR(png.png_ptr, png.png_info_ptr, width, height, 8, png.png_type,
                    PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    }
    else
    {
        int i;
        png.png_depth = 8;
        png.dtbuffer_format = PBPAFMT_LUT8;
        png.png_type = PNG_COLOR_TYPE_PALETTE;

        png_set_IHDR(png.png_ptr, png.png_info_ptr, width, height, 8, png.png_type,
                    PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);

        /* LUT images *MUST* have palette set */
        png_palette = AllocVec((1 << numplanes) * sizeof(png_color), MEMF_ANY);

        for (i=0; i < (1 << numplanes); i++) {
            png_palette[i].red = (*colorregs++) >> 24;
            png_palette[i].green = (*colorregs++) >> 24;
            png_palette[i].blue = (*colorregs++) >> 24;
        }

        png_set_PLTE(png.png_ptr, png.png_info_ptr, png_palette, (1 << numplanes));
    }

    /* Write info structure out */
    png_write_info(png.png_ptr, png.png_info_ptr);
    
    if (png.png_depth > 24)
        png_set_swap_alpha(png.png_ptr);

    /* Read the picture data line by line and write PNG */
    if (!(linebuf = AllocVec(width * 4, MEMF_ANY)))
    {
        D(bug("png.datatype/SavePNG(): No free store\n"));
        PNG_Exit(&png, ERROR_NO_FREE_STORE);
        return FALSE;
    }

    for (line = 0; line < height; line++)
    {
        /* Get single line of image */
        if (!DoSuperMethod(cl, o,
                PDTM_READPIXELARRAY,
                (IPTR)linebuf,
                png.dtbuffer_format,
                width,
                0,
                line,
                width,
                1))
        {
            D(bug("png.datatype/SavePNG(): READPIXELARRAY failed!\n"));
            FreeVec(linebuf);
            PNG_Exit(&png, ERROR_UNKNOWN);
            return FALSE;
        }
        
        /* png_write_line */
        png_write_row(png.png_ptr, linebuf);
    }

    /* cleanup */
    png_write_end(png.png_ptr, png.png_info_ptr);

    FreeVec(linebuf);
    FreeVec(png_palette);

    png_destroy_write_struct(&png.png_ptr, &png.png_info_ptr);

    D(bug("png.datatype/SavePNG() --- Normal Exit\n"));

    return TRUE;
}

/**************************************************************************************************/

/* Create the superclass object and load PNG state into it. Return the
 * resulting object as IPTR, or zero after creation failure or disposal of an
 * object whose load failed. The method does not explicitly save and restore
 * IoErr across disposal.
 */
IPTR PNG__OM_NEW(struct IClass *cl, Object *o, Msg msg)
{
    IPTR retval = DoSuperMethodA(cl, o, (Msg)msg);
    if (retval != (IPTR)0)
    {
        if (!LoadPNG(cl, (Object *)retval))
        {
            CoerceMethod(cl, (Object *)retval, OM_DISPOSE);
            return (IPTR)0;
        }
    }
    return retval;
}

/**************************************************************************************************/

/* Dispatch DTWM_RAW to the PNG writer and forward other modes to the
 * superclass. Return the selected method's result.
 */
IPTR PNG__DTM_WRITE(Class *cl, Object *o, struct dtWrite *dtw)
{
    D(bug("png.datatype/DT_Dispatcher: Method DTM_WRITE\n"));
    if( (dtw -> dtw_Mode) == DTWM_RAW )
    {
        /* Local data format requested */
        return SavePNG(cl, o, dtw );
    }
    else
    {
        /* Pass msg to superclass (which writes an IFF ILBM picture)... */
        return DoSuperMethodA( cl, o, (Msg)dtw );
    }
}

/**************************************************************************************************/
