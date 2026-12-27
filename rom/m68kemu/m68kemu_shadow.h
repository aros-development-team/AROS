/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
/* m68kemu_shadow.h — Generic struct shadow engine */
#ifndef M68KEMU_SHADOW_H
#define M68KEMU_SHADOW_H

#include <exec/types.h>
#include <dos/bptr.h>

/* Manual shadow types used by the Intuition open thunks. */
#define M68K_SHADOW_WINDOW 1
#define M68K_SHADOW_SCREEN 5
#define M68K_SHADOW_LAYER 30

/* Field types */
enum {
    SF_END = 0,  /* terminator */
    SF_BYTE,     /* UBYTE */
    SF_WORD,     /* WORD/UWORD (16-bit) */
    SF_LONG,     /* LONG/ULONG (32-bit) */
    SF_PTR,      /* pointer — create sub-shadow */
};

/* One field mapping */
struct M68KFieldMap {
    UWORD m68k_off;       /* offset in m68k struct */
    UWORD native_off;     /* offsetof() in native struct */
    UBYTE type;           /* SF_* */
    UWORD shadow_type;    /* for SF_PTR: type tag in shadow table */
    UWORD sub_alloc;      /* for SF_PTR: m68k alloc size for pointee */
    const struct M68KStructLayout *sub_layout; /* for SF_PTR: recursive sync (or NULL) */
};

/* Struct layout descriptor */
struct M68KStructLayout {
    const char *name;
    UWORD m68k_size;
    UWORD shadow_type;
    const struct M68KFieldMap *fields;
};

struct M68KEmuContext;
struct MsgPort;
struct Process;

#ifdef __cplusplus
extern "C" {
#endif

/* Create a shadow: alloc m68k space, register, sync all fields */
ULONG shadow_create(struct M68KEmuContext *ctx,
                    const struct M68KStructLayout *layout,
                    void *native);

/* Re-sync fields from native to m68k */
void shadow_sync(struct M68KEmuContext *ctx,
                 const struct M68KStructLayout *layout,
                 ULONG m68k_addr, void *native);

/* Destroy shadow and free m68k space */
void shadow_destroy(struct M68KEmuContext *ctx,
                    const struct M68KStructLayout *layout,
                    ULONG m68k_addr);

/* Track a CreateMsgPort() native port as owned and return its guest shadow */
ULONG m68k_msgport_own(struct M68KEmuContext *ctx, struct MsgPort *native);

/* Destroy an owned MsgPort and invalidate every shadow alias to it */
void m68k_msgport_destroy(struct M68KEmuContext *ctx, ULONG m68k_port);

/* True when m68k_addr is the pr_MsgPort inside a Process of the program's view */
BOOL msgport_is_embedded_proc_port(const struct M68KEmuContext *ctx, ULONG m68k_addr);

/* Find a generated layout by struct name (e.g. "Window", "Library") */
const struct M68KStructLayout *shadow_find_layout(const char *name);
void m68k_input_refresh_mouse(struct M68KEmuContext *ctx);

/* Create shadow by struct name — convenience wrapper */
ULONG shadow_create_by_name(struct M68KEmuContext *ctx,
                            const char *struct_name, void *native);

/* Init ExecBase shadow onto existing lib base */
ULONG shadow_init_execbase(struct M68KEmuContext *ctx, ULONG m68k_base, void *native_sysbase);


struct M68KAslPenState
{
    ULONG front_pens;
    ULONG back_pens;
    UWORD max_front;
    UWORD max_back;
};

/* m68k→native translation */
struct TagItem *m68k_to_native_taglist(struct M68KEmuContext *ctx, ULONG m68k_addr);
struct TagItem *m68k_to_native_taglist_typed(struct M68KEmuContext *ctx, ULONG m68k_addr,
                                          BOOL (*is_numeric)(ULONG tag));
struct TagItem *m68k_to_native_asl_taglist(struct M68KEmuContext *ctx, ULONG m68k_addr,
                                           struct M68KAslPenState *pens);
void free_native_taglist(struct TagItem *tags);
void *m68k_to_native_struct(struct M68KEmuContext *ctx,
                            const char *struct_name, ULONG m68k_addr);
void m68k_task_stack(struct M68KEmuContext *ctx, ULONG mtask, struct Task *task);
APTR m68k_windowptr_in(struct M68KEmuContext *ctx, ULONG mwin);
void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG mproc, struct Process *proc);
void m68k_set_child_stack(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task,
                          ULONG lower, ULONG upper);
void m68k_process_streams(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task);
void m68k_process_port(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task);
void m68k_process_stream_selected(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task,
                                  int which, BPTR stream);
void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task);
void m68k_process_curdir_selected(struct M68KEmuContext *ctx, struct Task *task, BPTR lock);
void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG ms, struct Screen *scr);
/* Repack a m68k RawDoFmt datastream into a native one - FreeMem() the result */
APTR m68k_to_native_fmt_stream(struct M68KEmuContext *ctx, const char *fmt,
                               ULONG m68k_args, ULONG *out_size);

#ifdef __cplusplus
}
#endif

#endif
