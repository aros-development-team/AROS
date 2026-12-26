#ifndef AMDD_AMDD_H
#define AMDD_AMDD_H
/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    The interface between the amdgpu display driver and its on-demand 3D
    driver libraries (radeonsi.amdd: gallium, radv.amdd: Vulkan).

    amdgpu.hidd OpenLibrary()s an .amdd the first time its display is asked
    for an object of its kind (CreateObject), and hands it the base class
    the caller asked for - an .amdd never opens gallium.hidd or vulkan.hidd
    itself - plus the services it needs from the driver (struct amdd_host).
*/

#include <exec/types.h>
#include <exec/libraries.h>
#include <aros/libcall.h>
#include <oop/oop.h>
#include <utility/tagitem.h>
#include <utility/hooks.h>

#define AMDD_INTERFACE_VERSION  1

struct amdd_buffer;
struct HIDD_DecodeCaps;
struct HIDD_DecodeInterface;

/* What amdgpu.hidd provides to the .amdd. Fields are only added at the end;
   size tells the .amdd how many there are. */
struct amdd_host
{
    ULONG       size;               /* sizeof(struct amdd_host) of the caller */
    ULONG       version;            /* AMDD_INTERFACE_VERSION */
    const void  *drm;               /* the DRM entry table (struct amdgpu_drm_entry, libdrm/drm_entry.h) */
    void        (*log)(const char *fmt, ...);   /* the driver's log */

    /* The .amdd has DRM clients of its own, so buffers cross between it and
     * the driver by GEM (flink) name. */
    /* The buffer of one of the driver's scan-out bitmaps, for the .amdd's
     * client to import: FALSE when `bm` is not such a bitmap. */
    BOOL        (*bitmap_buffer)(OOP_Object *bm, ULONG buffer, struct amdd_buffer *out);
    /* The driver's lock on a bitmap's pixels, held around engine work on
     * them; taking it also waits for the driver's own work on the bitmap */
    void        (*bitmap_lock)(OOP_Object *bm, BOOL lock);
    /* Wait for the next vertical blank when `bm` is the bitmap on screen;
     * FALSE at once when it is not */
    BOOL        (*wait_vblank)(OOP_Object *bm);
    /* The decode target (struct amdd_interface target_alloc) behind buffer
     * `buffer` of a decode-target video bitmap; NULL when `bm` is none */
    APTR        (*decode_target)(OOP_Object *bm, ULONG buffer);
    /* The bus ID of the card the driver's display is on (the DRM entry
     * table's open_busid): the driver may run more than one */
    const char  *(*display_busid)(void);
};

/* A shared buffer of the driver (struct amdd_host bitmap_buffer) */
struct amdd_buffer
{
    ULONG       name;           /* GEM flink name */
    ULONG       id;             /* the driver's number for the buffer: new for every buffer it makes */
    ULONG       pitch;          /* bytes per row */
    ULONG       width, height;
    ULONG       stdfmt;         /* vHidd_StdPixFmt_* */
};

/*
 * The .amdd's function table, which its one exported function returns
 * (LVO 5). Entries are only added at the end; size tells the driver which
 * there are.
 *
 * init_class(base, host): make (once) and return the .amdd's class, a
 *     subclass of `base` - the gallium or Vulkan base class the display's
 *     caller asked for. NULL when the interface does not fit.
 * new_object(display, attrs): a new object of that class (the caller's
 *     CreateObject attributes), NULL when the driver cannot serve the card.
 * free_class(): drop the class when no object is left; FALSE (class
 *     kept) while there still are objects.
 * decoder(profile, width, height, caps, datasize): NULL when the library
 *     has no decoder. For the driver's moHidd_Display_QueryDecode and
 *     GetDecodeInterface: fills `caps` for a stream of VAProfile `profile`
 *     and coded size width x height, and returns the decode vector table
 *     with the size of its per-session data in *datasize; NULL when it
 *     cannot decode the stream.
 * init(host): hand the library the driver's services before any other
 *     call that needs them; FALSE when the interface does not fit.
 * decoder_open(data, iface, profile, width, height, resolve): start a
 *     decode session in `data` (zeroed, the size decoder() gave). `iface`
 *     is the object of the resolve hook.
 * decoder_close(data): end the session; its decodes have finished when
 *     this returns.
 * target_alloc(videofmt, width, height): a buffer the decoder writes
 *     (vHidd_VideoFmt_*), for a decode-target video bitmap; NULL when it
 *     cannot be made. target_free(target) waits for a decode into it.
 * new_object_on(busid, display, attrs): new_object() for the card of that
 *     bus ID (the DRM entry table's card_busid), where the driver runs
 *     more than one; `display` may be NULL.
 * target_lock(target, addr, pitch, offsets): the CPU's linear view of the
 *     buffer, as moHidd_BitMap_LockBuffer returns it, after the decode into
 *     it has finished; target_unlock(target, written) ends it, `written`
 *     when the CPU changed the pixels.
 */
struct amdd_interface
{
    ULONG       size;               /* sizeof(struct amdd_interface) of the .amdd */
    ULONG       version;            /* AMDD_INTERFACE_VERSION */
    OOP_Class   *(*init_class)(OOP_Class *base, const struct amdd_host *host);
    OOP_Object  *(*new_object)(OOP_Object *display, struct TagItem *attrs);
    BOOL        (*free_class)(void);
    const struct HIDD_DecodeInterface *(*decoder)(LONG profile, ULONG width, ULONG height,
                                                  struct HIDD_DecodeCaps *caps, ULONG *datasize);
    BOOL        (*init)(const struct amdd_host *host);
    BOOL        (*decoder_open)(APTR data, APTR iface, LONG profile, ULONG width, ULONG height,
                                struct Hook *resolve);
    void        (*decoder_close)(APTR data);
    APTR        (*target_alloc)(ULONG videofmt, ULONG width, ULONG height);
    void        (*target_free)(APTR target);
    BOOL        (*target_lock)(APTR target, UBYTE **addr, ULONG *pitch, ULONG *offsets);
    void        (*target_unlock)(APTR target, BOOL written);
    OOP_Object  *(*new_object_on)(const char *busid, OOP_Object *display, struct TagItem *attrs);
};

#define AMDD_Interface(lib) \
    AROS_LC0(const struct amdd_interface *, AMDDInterface, \
        struct Library *, (lib), 5, AMDD)

#endif /* AMDD_AMDD_H */
