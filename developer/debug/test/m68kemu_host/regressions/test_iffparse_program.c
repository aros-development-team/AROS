/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Exercise the iffparse thunks through the manual and generated tables.
    The stream, heap, shadow table and parser are simulated.
*/
#define _POSIX_C_SOURCE 200809L
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE; typedef uint16_t UWORD; typedef uint32_t ULONG; typedef int32_t LONG;
typedef uintptr_t IPTR; typedef intptr_t SIPTR; typedef int BOOL; typedef void *APTR;
typedef void *BPTR;                     /* AROS_FAST_BPTR, as on the targets m68kemu is built for */
typedef const char *CONST_STRPTR; typedef char *STRPTR;
#define TRUE 1
#define FALSE 0
#define BNULL ((BPTR)0)
#define MKBADDR(x) ((BPTR)(x))
#define BADDR(x) ((APTR)(x))
#define MEMF_ANY 0UL
#define MEMF_CLEAR (1UL << 16)
#define MODE_OLDFILE 1005
#define DOSFALSE 0
#define ERROR_NO_FREE_STORE 103
#define ERROR_OBJECT_IN_USE 202
#define ERROR_INVALID_LOCK 211
#define NT_MSGPORT 4
#define PA_IGNORE 2
#define IFFERR_EOF -1L
#define IFFERR_EOC -2L
#define IFFERR_NOSCOPE -3L
#define IFFERR_NOMEM -4L
#define IFFERR_READ -5L
#define IFFERR_WRITE -6L
#define IFFERR_NOHOOK -11L
#define IFFF_READ 0L
#define IFFF_WRITE (1L << 0)
#define IFFF_RWBITS (IFFF_READ | IFFF_WRITE)
#define IFFF_FSEEK (1L << 1)
#define IFFF_RSEEK (1L << 2)
#define IFFF_RESERVED 0xFFFF0000UL
#define IFFF_OPEN (1L << 16)            /* private to the library: any bit of its own */
#define IFFPARSE_SCAN 0L
#define IFFSIZE_UNKNOWN -1L
#define MAKE_ID(a, b, c, d) ((ULONG)(a) << 24 | (ULONG)(b) << 16 | (ULONG)(c) << 8 | (ULONG)(d))
#define ID_FORM MAKE_ID('F', 'O', 'R', 'M')
#define ID_ILBM MAKE_ID('I', 'L', 'B', 'M')
#define ID_BMHD MAKE_ID('B', 'M', 'H', 'D')
#define ID_CMAP MAKE_ID('C', 'M', 'A', 'P')
#define ID_BODY MAKE_ID('B', 'O', 'D', 'Y')
#define IFFSLI_ROOT 1L
#define IFFSLI_TOP 2L
#define IFFSLI_PROP 3L
#define IFFLCI_PROP MAKE_ID('p', 'r', 'o', 'p')
#define IFFLCI_COLLECTION MAKE_ID('c', 'o', 'l', 'l')
#define IFFLCI_ENTRYHANDLER MAKE_ID('e', 'n', 'h', 'd')
#define IFFLCI_EXITHANDLER MAKE_ID('e', 'x', 'h', 'd')
#define ID_USER MAKE_ID('u', 's', 'e', 'r')
#define ID_CRNG MAKE_ID('C', 'R', 'N', 'G')

#include "defines.inc"

struct MinNode { struct MinNode *mln_Succ, *mln_Pred; };
struct IFFHandle { IPTR iff_Stream; ULONG iff_Flags; LONG iff_Depth; };
struct ContextNode { struct MinNode cn_Node; LONG cn_ID, cn_Type, cn_Size, cn_Scan; };
struct StoredProperty { LONG sp_Size; APTR sp_Data; };
struct CollectionItem { struct CollectionItem *ci_Next; LONG ci_Size; APTR ci_Data; };
struct ClipboardHandle { int unit; };
struct Node;
struct Hook;
typedef IPTR (*HOOKFUNC)(struct Hook *, APTR, APTR);
struct Hook { HOOKFUNC h_Entry; };
struct LocalContextItem {
    LONG lci_ID, lci_Type, lci_Ident;
    struct IFFHandle *owner;
    struct ContextNode *scope;
    struct Hook *purge;
    APTR data;
};
#define AROS_UFH3(ret, name, a, b, c) ret name(a, b, c)
#define AROS_UFHA(type, name, reg) type name
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT
struct M68KStructLayout { const char *name; UWORD m68k_size; UWORD shadow_type; const void *fields; };

#include "file-record.inc"

struct M68KEmuContext {
    UBYTE *mem; ULONG mem_size; BOOL low_guard;
    ULONG pc_ring[512]; ULONG pc_ring_pos;
    struct M68KFileHandle *files, *files_closed; ULONG file_token; BOOL fh_refused_said;
    BPTR *handles; ULONG num_handles; UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    ULONG handle_releases[M68KEMU_MAX_HANDLES];
    struct {
        ULONG m68k_addr; void *native_ptr; UWORD type;
        UBYTE streams_valid;
        BPTR  stream_native[3];
        ULONG stream_handle[3];
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
};
struct M68KThunkEntry { ULONG lvo; IPTR (*thunk)(struct M68KEmuContext *ctx, void *cpu); };

#define MEM_SIZE 0x40000
/* room past the end: the old thunks hand a native call a pointer near it */
static UBYTE memory[MEM_SIZE + 64];
static struct M68KEmuContext emu;
static ULONG regs_a[8], regs_d[8];
#define THUNK_A(n) (regs_a[n])
#define THUNK_D(n) (regs_d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

static int checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void m68k_low_write_trap(struct M68KEmuContext *c, ULONG a, const char *w) { (void)c; (void)a; (void)w; }
static void bug(const char *f, ...) { (void)f; }
static APTR AllocVec(ULONG size, ULONG flags) { (void)flags; return calloc(1, size ? size : 1); }
static void FreeVec(APTR p) { free(p); }

#include "access.inc"
#include "runtime.inc"

/* heap double: freed blocks are given out again, so a later copy can get
   the address of one that went */
#define MAX_BLOCKS 256
static struct { ULONG addr, size, capacity; BOOL live; } blocks[MAX_BLOCKS];
static int nblocks, heap_errors;
static ULONG heap_top = 0x10000;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *c, ULONG size, ULONG req)
{
    (void)req;
    if (!size || size > c->mem_size)
        return 0;
    size = (size + 7) & ~7UL;
    for (int i = 0; i < nblocks; i++)
        if (!blocks[i].live && blocks[i].capacity >= size)
        {
            blocks[i].live = TRUE;
            blocks[i].size = size;
            memset(c->mem + blocks[i].addr, 0, size);
            return blocks[i].addr;
        }
    if (nblocks == MAX_BLOCKS || size > c->mem_size - heap_top)
        return 0;
    blocks[nblocks].addr = heap_top;
    blocks[nblocks].size = blocks[nblocks].capacity = size;
    blocks[nblocks++].live = TRUE;
    memset(c->mem + heap_top, 0, size);
    heap_top += size;
    return heap_top - size;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *c, ULONG addr, ULONG size)
{
    (void)c;
    for (int i = 0; i < nblocks; i++)
        if (blocks[i].live && blocks[i].addr == addr)
        {
            if (((size + 7) & ~7UL) != blocks[i].size)
                heap_errors++;
            blocks[i].live = FALSE;
            return;
        }
    heap_errors++;
}
static int heap_live(void)
{
    int n = 0;
    for (int i = 0; i < nblocks; i++)
        n += blocks[i].live;
    return n;
}
static BOOL heap_live_at(ULONG addr)
{
    for (int i = 0; i < nblocks; i++)
        if (blocks[i].live && blocks[i].addr == addr)
            return TRUE;
    return FALSE;
}

/* shadow table double, with the production table's rules */
static ULONG shadow_register(struct M68KEmuContext *c, ULONG a, void *n, UWORD t)
{
    if (c->num_shadows >= M68KEMU_MAX_SHADOWS)
        return 0;
    memset(&c->shadow_map[c->num_shadows], 0, sizeof(c->shadow_map[0]));
    c->shadow_map[c->num_shadows].m68k_addr = a;
    c->shadow_map[c->num_shadows].native_ptr = n;
    c->shadow_map[c->num_shadows++].type = t;
    return a;
}
static void shadow_remove(struct M68KEmuContext *c, ULONG a)
{
    for (UWORD i = 0; i < c->num_shadows; i++)
        if (c->shadow_map[i].m68k_addr == a)
        {
            c->shadow_map[i] = c->shadow_map[--c->num_shadows];
            return;
        }
}
#include "layouts.inc"
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    for (unsigned i = 0; i < sizeof(test_layouts) / sizeof(test_layouts[0]); i++)
        if (!strcmp(test_layouts[i].name, name))
            return &test_layouts[i];
    return NULL;
}
static ULONG shadow_create(struct M68KEmuContext *c, const struct M68KStructLayout *l, void *n)
{
    ULONG m;
    for (UWORD i = 0; i < c->num_shadows; i++)
        if (c->shadow_map[i].native_ptr == n && c->shadow_map[i].type == l->shadow_type)
            return c->shadow_map[i].m68k_addr;
    if (!(m = M68KEmu_HeapAlloc(c, l->m68k_size, 0)))
        return 0;
    if (!shadow_register(c, m, n, l->shadow_type))
    {
        M68KEmu_HeapFree(c, m, l->m68k_size);
        return 0;
    }
    return m;
}
static void shadow_destroy(struct M68KEmuContext *c, const struct M68KStructLayout *l, ULONG a)
{
    shadow_remove(c, a);
    M68KEmu_HeapFree(c, a, l->m68k_size);
}

/* -- dos double: two files, one after the other -- */
struct FileHandle { SIPTR fh_Func2; };
static struct FileHandle files[2] = {
    { MAKE_ID('F', 'h', 'n', 'd') }, { MAKE_ID('F', 'h', 'n', 'd') }
};
static BPTR cur_file;
static int opens;
static BOOL reuse_file_address;
static BPTR Open(CONST_STRPTR name, LONG mode)
{
    (void)name;
    (void)mode;
    return cur_file = &files[reuse_file_address ? 0 : (opens++ & 1)];
}
static LONG Close(BPTR fh) { if (fh == cur_file) cur_file = BNULL; return 1; }
static ULONG TypeOfMem(APTR addr)
{
    IPTR a = (IPTR)addr, start = (IPTR)files;

    return a >= start && a - start < sizeof(files);
}

/* -- iffparse.library double: one FORM ILBM with BMHD props, two CRNG
   collection items and a BODY of 40 bytes. The first ParseIFF stops at
   the BODY (depth 2), the second leaves it (the BODY node is freed,
   IFFERR_EOC), the third leaves the FORM (the FORM node, the property and
   the collection are freed, IFFERR_EOF). -- */
struct NIff { struct IFFHandle h; int hook, step; IPTR saved; struct ContextNode *stack[2]; };
static struct ClipboardHandle clip_native;
static BOOL clip_live, nested_collections;
static int buffer_stream;
static struct NIff *parsing;
static struct StoredProperty *n_sp;
static struct CollectionItem *n_ci[2], *n_ci_inner;
static BOOL want_bmhd, want_crng;
static IPTR freed_body, freed_form, freed_sp, freed_ci;
static int stream_bad, hook_missing, buffer_lost, bad_parent, absurd_pairs, null_pairs, frees_iff;
static int guest_hooks_seen, clip_closes, bad_io_calls, closes_iff;
static int native_close_calls, unsafe_closes, file_finishes, dead_hooks;
static int local_frees, local_store_calls, local_find_calls;
static int scalar_calls[4];
static ULONG scalar_args[4][2];
static ULONG pairs_seen[8][2];
static int npairs_seen;
static const UBYTE bmhd_data[20] = { 0, 64, 0, 32, 0, 0, 0, 0, 5, 0, 1, 0, 0, 0, 10, 11, 1, 64, 0, 200 };
static const UBYTE crng_one[8] = { 0, 0, 10, 0, 0, 1, 2, 9 }, crng_two[6] = { 0, 0, 20, 0, 0, 1 };
static const UBYTE crng_inner[3] = { 11, 12, 13 };
static UBYTE body_data[256];

static BOOL stream_ok(struct NIff *n)
{
    IPTR want = n->hook == 1 ? (IPTR)cur_file : n->hook == 2 && clip_live ? (IPTR)&clip_native : 0;
    return want && n->h.iff_Stream == want;
}
static struct ContextNode *new_cn(ULONG id, ULONG type, LONG size)
{
    struct ContextNode *cn = calloc(1, sizeof(*cn));
    cn->cn_ID = (LONG)id; cn->cn_Type = (LONG)type; cn->cn_Size = size;
    return cn;
}
static struct LocalContextItem *local_items[16];

static struct LocalContextItem *AllocLocalItem(LONG type, LONG id, LONG ident, ULONG bytes)
{
    for (unsigned i = 0; i < sizeof(local_items) / sizeof(local_items[0]); i++)
        if (!local_items[i])
        {
            struct LocalContextItem *item = calloc(1, sizeof(*item));

            item->lci_Type = type;
            item->lci_ID = id;
            item->lci_Ident = ident;
            item->data = calloc(1, bytes);
            return local_items[i] = item;
        }
    return NULL;
}

static APTR LocalItemData(struct LocalContextItem *item) { return item->data; }

static void FreeLocalItem(struct LocalContextItem *item)
{
    for (unsigned i = 0; i < sizeof(local_items) / sizeof(local_items[0]); i++)
        if (local_items[i] == item && item)
        {
            CHECK(!item->owner, "native FreeLocalItem receives an unlinked item");
            free(item->data);
            free(item);
            local_items[i] = NULL;
            local_frees++;
            return;
        }
    bad_io_calls++;
}

static void Remove(struct Node *node)
{
    struct LocalContextItem *item = (struct LocalContextItem *)node;

    item->owner = NULL;
    item->scope = NULL;
}

static void purge_item(struct LocalContextItem *item)
{
    Remove((struct Node *)item);
    if (item->purge)
        item->purge->h_Entry(item->purge, item, NULL);
    else
        FreeLocalItem(item);
}

static void purge_scope(struct IFFHandle *iff, struct ContextNode *scope)
{
    for (unsigned i = 0; i < sizeof(local_items) / sizeof(local_items[0]); i++)
        if (local_items[i] && local_items[i]->owner == iff && local_items[i]->scope == scope)
            purge_item(local_items[i]);
}

static BOOL local_matches(const struct LocalContextItem *item, const struct IFFHandle *iff,
                          LONG type, LONG id, LONG ident)
{
    return item && item->owner == iff && item->lci_Type == type && item->lci_ID == id && item->lci_Ident == ident;
}

static struct LocalContextItem *FindLocalItem(struct IFFHandle *iff, LONG type, LONG id, LONG ident)
{
    struct LocalContextItem *root = NULL;

    local_find_calls++;
    for (unsigned i = 0; i < sizeof(local_items) / sizeof(local_items[0]); i++)
        if (local_matches(local_items[i], iff, type, id, ident))
        {
            if (local_items[i]->scope)
                return local_items[i];
            root = local_items[i];
        }
    return root;
}

static void StoreItemInContext(struct IFFHandle *iff, struct LocalContextItem *item, struct ContextNode *cn)
{
    local_store_calls++;
    for (unsigned i = 0; i < sizeof(local_items) / sizeof(local_items[0]); i++)
        if (local_matches(local_items[i], iff, item->lci_Type, item->lci_ID, item->lci_Ident) &&
            local_items[i]->scope == cn)
            purge_item(local_items[i]);
    item->owner = iff;
    item->scope = cn;
}

static LONG StoreLocalItem(struct IFFHandle *iff, struct LocalContextItem *item, LONG pos)
{
    struct NIff *n = (struct NIff *)iff;
    struct ContextNode *scope = NULL;

    if (pos == IFFSLI_PROP && !n->stack[0])
        return IFFERR_NOSCOPE;
    if (pos == IFFSLI_PROP)
        scope = n->stack[0];
    else if (pos == IFFSLI_TOP && iff->iff_Depth)
        scope = n->stack[iff->iff_Depth - 1];
    StoreItemInContext(iff, item, scope);
    return 0;
}

static void free_records(struct NIff *n, BOOL purge)
{
    if (n != parsing)
        return;
    for (int k = 0; k < 2; k++)
    {
        if (purge && n->stack[k])
            purge_scope(&n->h, n->stack[k]);
        free(n->stack[k]);
        n->stack[k] = NULL;
    }
    if (n_sp)
    {
        free(n_sp->sp_Data);
        free(n_sp);
        n_sp = NULL;
    }
    for (int k = 0; k < 2; k++)
    {
        if (n_ci[k])
            free(n_ci[k]->ci_Data);
        free(n_ci[k]);
        n_ci[k] = NULL;
    }
    if (n_ci_inner)
    {
        free(n_ci_inner->ci_Data);
        free(n_ci_inner);
        n_ci_inner = NULL;
    }
}

static struct IFFHandle *AllocIFF(void) { return &((struct NIff *)calloc(1, sizeof(struct NIff)))->h; }
static void FreeIFF(struct IFFHandle *iff)
{
    if (!iff)
        return;
    purge_scope(iff, NULL);
    free_records((struct NIff *)iff, FALSE);
    if ((struct NIff *)iff == parsing)
        parsing = NULL;
    frees_iff++;
    free(iff);
}
/* the bridge's own hook for a stream the program closed (manual.inc) */
static struct Hook iff_dead_stream_hook;
static void InitIFF(struct IFFHandle *iff, LONG flags, struct Hook *hook)
{
    if (!iff)
        return;
    iff->iff_Flags |= (ULONG)flags;
    if (hook == &iff_dead_stream_hook)
    {
        dead_hooks++;
        if (flags || hook->h_Entry(hook, iff, NULL))
            bad_io_calls++;
        ((struct NIff *)iff)->hook = 4;
    }
    else if (hook)
    {
        guest_hooks_seen++;
        ((struct NIff *)iff)->hook = 3;
    }
    else
        ((struct NIff *)iff)->hook = 0;
}
static void InitIFFasDOS(struct IFFHandle *iff) { ((struct NIff *)iff)->hook = 1; iff->iff_Flags |= IFFF_RSEEK; }
static void InitIFFasClip(struct IFFHandle *iff) { ((struct NIff *)iff)->hook = 2; iff->iff_Flags |= IFFF_RSEEK; }
static struct ClipboardHandle *OpenClipboard(LONG unit)
{
    clip_native.unit = (int)unit;
    clip_live = TRUE;
    return &clip_native;
}
static void CloseClipboard(struct ClipboardHandle *clip)
{
    if (clip == &clip_native && clip_live)
    {
        clip_live = FALSE;
        clip_closes++;
    }
    else
        bad_io_calls++;
}
static LONG EntryHandler(struct IFFHandle *iff, LONG type, LONG id, LONG pos, struct Hook *h, APTR obj)
{
    (void)iff; (void)type; (void)id; (void)pos; (void)obj;
    if (h) guest_hooks_seen++;
    return 0;
}
static LONG ExitHandler(struct IFFHandle *iff, LONG type, LONG id, LONG pos, struct Hook *h, APTR obj)
{
    (void)iff; (void)type; (void)id; (void)pos; (void)obj;
    if (h) guest_hooks_seen++;
    return 0;
}
static void SetLocalItemPurge(struct LocalContextItem *item, struct Hook *h)
{
    for (unsigned i = 0; i < sizeof(local_items) / sizeof(local_items[0]); i++)
        if (local_items[i] == item && item)
        {
            item->purge = h;
            return;
        }
    if (h)
        guest_hooks_seen++;
}
static STRPTR IDtoStr(LONG id, STRPTR buf)
{
    for (unsigned i = 0; i < 4; i++)
        buf[i] = (char)((ULONG)id >> ((3 - i) * 8));
    buf[4] = '\0';
    return buf;
}
static LONG OpenIFF(struct IFFHandle *iff, LONG mode)
{
    struct NIff *n = (struct NIff *)iff;
    if (!n->hook) { hook_missing++; return IFFERR_NOHOOK; }
    if (!stream_ok(n)) { stream_bad++; return IFFERR_READ; }
    iff->iff_Flags = (iff->iff_Flags & ~(ULONG)IFFF_RWBITS) | (ULONG)mode | IFFF_OPEN;
    n->step = 0;
    return 0;
}
static void CloseIFF(struct IFFHandle *iff)
{
    struct NIff *n = (struct NIff *)iff;
    IPTR stream;

    native_close_calls++;
    if (!iff || !(iff->iff_Flags & IFFF_OPEN))
        return;
    stream = iff->iff_Stream == (IPTR)&buffer_stream ? n->saved : iff->iff_Stream;
    if ((n->hook == 2 && (!clip_live || stream != (IPTR)&clip_native)) ||
        (n->hook == 1 && (!cur_file || stream != (IPTR)cur_file)) ||
        (n->hook == 4 && iff->iff_Stream == (IPTR)&buffer_stream))   /* the buffer would go to the closed stream */
        unsafe_closes++;
    if (n->hook == 1 && (iff->iff_Flags & IFFF_WRITE) && iff->iff_Depth && stream == (IPTR)cur_file)
        file_finishes++;
    iff->iff_Flags &= ~(ULONG)IFFF_OPEN;
    free_records(n, TRUE);
    iff->iff_Depth = 0;
    closes_iff++;
}
static LONG ParseIFF(struct IFFHandle *iff, LONG mode)
{
    struct NIff *n = (struct NIff *)iff;
    (void)mode;
    if (!stream_ok(n)) { stream_bad++; return IFFERR_READ; }
    if (!(iff->iff_Flags & IFFF_OPEN))
        return IFFERR_NOSCOPE;
    switch (n->step++)
    {
    case 0:
        parsing = n;
        n->stack[0] = new_cn(ID_FORM, ID_ILBM, 100);
        n->stack[1] = new_cn(ID_BODY, ID_ILBM, 40);
        if (want_bmhd)
        {
            n_sp = calloc(1, sizeof(*n_sp));
            n_sp->sp_Size = sizeof(bmhd_data);
            n_sp->sp_Data = malloc(sizeof(bmhd_data));
            memcpy(n_sp->sp_Data, bmhd_data, sizeof(bmhd_data));
        }
        if (want_crng)
            for (int k = 1; k >= 0; k--)
            {
                n_ci[k] = calloc(1, sizeof(*n_ci[k]));
                n_ci[k]->ci_Next = k ? NULL : n_ci[1];
                n_ci[k]->ci_Size = k ? sizeof(crng_two) : sizeof(crng_one);
                n_ci[k]->ci_Data = malloc((size_t)n_ci[k]->ci_Size);
                memcpy(n_ci[k]->ci_Data, k ? crng_two : crng_one, (size_t)n_ci[k]->ci_Size);
            }
        iff->iff_Depth = 2;
        return 0;
    case 1:
        purge_scope(iff, n->stack[1]);
        freed_body = (IPTR)n->stack[1];
        free(n->stack[1]);
        n->stack[1] = NULL;
        n->stack[0]->cn_Scan += 48;
        if (nested_collections)
        {
            n->stack[1] = new_cn(ID_FORM, ID_ILBM, 20);
            n_ci_inner = calloc(1, sizeof(*n_ci_inner));
            n_ci_inner->ci_Next = n_ci[0];
            n_ci_inner->ci_Size = sizeof(crng_inner);
            n_ci_inner->ci_Data = malloc(sizeof(crng_inner));
            memcpy(n_ci_inner->ci_Data, crng_inner, sizeof(crng_inner));
            return 0;
        }
        iff->iff_Depth = 1;
        return IFFERR_EOC;
    case 2:
    case 3:
        if (nested_collections && n->step == 3)
        {
            purge_scope(iff, n->stack[1]);
            free(n->stack[1]);
            n->stack[1] = NULL;
            iff->iff_Depth = 1;
            return IFFERR_EOC;
        }
        freed_form = (IPTR)n->stack[0];
        freed_sp = (IPTR)n_sp;
        freed_ci = (IPTR)(n_ci_inner ? n_ci_inner : n_ci[0]);
        free_records(n, TRUE);
        iff->iff_Depth = 0;
        return IFFERR_EOF;
    default:
        return IFFERR_EOF;
    }
}
static LONG ReadChunkBytes(struct IFFHandle *iff, APTR buf, LONG len)
{
    struct NIff *n = (struct NIff *)iff;
    struct ContextNode *cn;
    LONG k;
    if (!stream_ok(n)) { stream_bad++; return IFFERR_READ; }
    if (iff->iff_Depth != 2 || !buf || len < 0)
        return IFFERR_EOC;
    cn = n->stack[1];
    k = len < cn->cn_Size - cn->cn_Scan ? len : cn->cn_Size - cn->cn_Scan;
    memcpy(buf, body_data + cn->cn_Scan, (size_t)k);
    cn->cn_Scan += k;
    return k;
}
/* write mode: a chunk of unknown size is written through a buffer stream
   the library puts in iff_Stream until it pops the chunk */
static LONG PushChunk(struct IFFHandle *iff, LONG type, LONG id, LONG size)
{
    struct NIff *n = (struct NIff *)iff;
    if (!stream_ok(n)) { stream_bad++; return IFFERR_WRITE; }
    parsing = n;
    n->stack[0] = new_cn((ULONG)id, (ULONG)type, size);
    if (size == IFFSIZE_UNKNOWN && !(iff->iff_Flags & IFFF_RSEEK))
    {
        n->saved = iff->iff_Stream;
        iff->iff_Stream = (IPTR)&buffer_stream;
    }
    iff->iff_Depth++;
    return 0;
}
static LONG WriteChunkBytes(struct IFFHandle *iff, APTR buf, LONG len)
{
    struct NIff *n = (struct NIff *)iff;

    (void)buf;
    if (n->saved && iff->iff_Stream != (IPTR)&buffer_stream) { buffer_lost++; return IFFERR_WRITE; }
    if (n->stack[0])
        n->stack[0]->cn_Scan += len;
    return len;
}
static LONG ReadChunkRecords(struct IFFHandle *iff, APTR buf, LONG bpr, LONG nr)
{
    LONG got;
    if (bpr <= 0 || nr <= 0 || bpr > 0x7FFFFFFFL / nr) { bad_io_calls++; return IFFERR_READ; }
    got = ReadChunkBytes(iff, buf, bpr * nr);
    return got < 0 ? got : got / bpr;
}
static LONG WriteChunkRecords(struct IFFHandle *iff, APTR buf, LONG bpr, LONG nr)
{
    LONG put;
    if (bpr <= 0 || nr <= 0 || bpr > 0x7FFFFFFFL / nr) { bad_io_calls++; return IFFERR_WRITE; }
    put = WriteChunkBytes(iff, buf, bpr * nr);
    return put < 0 ? put : put / bpr;
}
static LONG PopChunk(struct IFFHandle *iff)
{
    struct NIff *n = (struct NIff *)iff;
    if (n->saved)
    {
        if (iff->iff_Stream != (IPTR)&buffer_stream) { buffer_lost++; return IFFERR_WRITE; }
        iff->iff_Stream = n->saved;
        n->saved = 0;
    }
    purge_scope(iff, n->stack[0]);
    free(n->stack[0]);
    n->stack[0] = NULL;
    iff->iff_Depth--;
    return 0;
}
static LONG record_pairs(const LONG *array, LONG count, int kind)
{
    if (count > 8) { absurd_pairs++; return 0; }
    if (count > 0 && !array) { null_pairs++; return 0; }
    for (LONG i = 0; i < count; i++)
    {
        LONG pair[2];
        memcpy(pair, array + 2 * i, sizeof(pair));   /* the old thunks pass any alignment */
        if (npairs_seen < 8)
        {
            pairs_seen[npairs_seen][0] = (ULONG)pair[0];
            pairs_seen[npairs_seen++][1] = (ULONG)pair[1];
        }
        if (kind == 0 && (ULONG)pair[0] == ID_ILBM && (ULONG)pair[1] == ID_BMHD) want_bmhd = TRUE;
        if (kind == 2 && (ULONG)pair[0] == ID_ILBM && (ULONG)pair[1] == ID_CRNG) want_crng = TRUE;
    }
    return 0;
}
static LONG PropChunks(struct IFFHandle *iff, const LONG *a, LONG n) { (void)iff; return record_pairs(a, n, 0); }
static LONG StopChunks(struct IFFHandle *iff, const LONG *a, LONG n) { (void)iff; return record_pairs(a, n, 1); }
static LONG CollectionChunks(struct IFFHandle *iff, const LONG *a, LONG n) { (void)iff; return record_pairs(a, n, 2); }
static LONG scalar_chunk(LONG type, LONG id, int kind)
{
    const LONG pair[] = {type, id};

    scalar_calls[kind]++;
    scalar_args[kind][0] = (ULONG)type;
    scalar_args[kind][1] = (ULONG)id;
    return kind < 3 ? record_pairs(pair, 1, kind) : 0;
}
static LONG PropChunk(struct IFFHandle *iff, LONG type, LONG id) { (void)iff; return scalar_chunk(type, id, 0); }
static LONG StopChunk(struct IFFHandle *iff, LONG type, LONG id) { (void)iff; return scalar_chunk(type, id, 1); }
static LONG CollectionChunk(struct IFFHandle *iff, LONG type, LONG id) { (void)iff; return scalar_chunk(type, id, 2); }
static LONG StopOnExit(struct IFFHandle *iff, LONG type, LONG id) { (void)iff; return scalar_chunk(type, id, 3); }
static struct ContextNode *CurrentChunk(struct IFFHandle *iff)
{
    struct NIff *n = (struct NIff *)iff;
    return iff->iff_Depth > 0 && iff->iff_Depth <= 2 ? n->stack[iff->iff_Depth - 1] : NULL;
}
static struct ContextNode *FindPropContext(struct IFFHandle *iff)
{
    return iff->iff_Depth > 0 ? ((struct NIff *)iff)->stack[0] : NULL;
}
static struct ContextNode *ParentChunk(struct ContextNode *cn)
{
    if (parsing && cn && parsing->stack[1] == cn)
        return parsing->stack[0];
    if (parsing && cn && parsing->stack[0] == cn)
        return NULL;
    bad_parent++;
    return NULL;
}
static struct StoredProperty *FindProp(struct IFFHandle *iff, LONG type, LONG id)
{
    return (struct NIff *)iff == parsing && (ULONG)type == ID_ILBM && (ULONG)id == ID_BMHD ? n_sp : NULL;
}
static struct CollectionItem *FindCollection(struct IFFHandle *iff, LONG type, LONG id)
{
    return (struct NIff *)iff == parsing && (ULONG)type == ID_ILBM && (ULONG)id == ID_CRNG ? (n_ci_inner ? n_ci_inner : n_ci[0]) : NULL;
}

/* the FileHandle that Open() builds in program memory, verbatim */
static LONG IsInteractive(BPTR fh) { (void)fh; return 0; }
static void SetIoErr(LONG code) { (void)code; }
static void m68k_log(struct M68KEmuContext *c, const char *f, ...) { (void)c; (void)f; }
/* no process keeps a closed handle's port as its console or file system port */
static BOOL m68k_port_remembered(struct M68KEmuContext *c, ULONG port) { (void)c; (void)port; return FALSE; }
#include "files.inc"
#include "dos.inc"
#include "gen.inc"
#include "manual.inc"

/* the lookup m68kemu_moira.cpp makes: the manual table first */
static IPTR call(ULONG lvo)
{
    for (ULONG i = 0; i < m68kemu_thunks_iffparse_manual_count; i++)
        if (m68kemu_thunks_iffparse_manual[i].lvo == lvo)
            return m68kemu_thunks_iffparse_manual[i].thunk(&emu, NULL);
    for (ULONG i = 0; m68kemu_thunks_iffparse_gen[i].thunk; i++)
        if (m68kemu_thunks_iffparse_gen[i].lvo == lvo)
            return m68kemu_thunks_iffparse_gen[i].thunk(&emu, NULL);
    CHECK(0, "no thunk at -%lu", (unsigned long)lvo);
    return 0;
}
static IPTR call_a0(ULONG lvo, ULONG a0) { regs_a[0] = a0; return call(lvo); }
static void *resolve(ULONG m) { return m68k_to_host_or_shadow(&emu, m); }
static ULONG rd(ULONG a) { return m68k_read32(&emu, a); }

#define NAME 0x2000
#define BUF 0x2100
#define PAIRS 0x2200

static ULONG dos_open(void)
{
    regs_d[1] = NAME;
    regs_d[2] = MODE_OLDFILE;
    return (ULONG)thunk_dos_Open(&emu, NULL);
}
static void dos_close(ULONG fh)
{
    regs_d[1] = fh;
    thunk_dos_Close(&emu, NULL);
}

/* the IFFHandle, the stream and the flags and depth */
static void test_handle(void)
{
    int live = heap_live(), bad = stream_bad, nohook;
    ULONG fh, fh2, iff, clip, iff2, cn;
    APTR native;
    LONG r;

    fh = dos_open();
    CHECK(fh != 0, "dos Open gives a file handle");
    iff = (ULONG)call(30);
    CHECK(m68k_in_mem(&emu, iff, 12), "AllocIFF gives an IFFHandle in the program's memory (got %#lx)", (unsigned long)iff);
    native = resolve(iff);
    CHECK(rd(iff) == 0 && rd(iff + 4) == IFFF_READ && rd(iff + 8) == 0, "a new IFFHandle has no stream, IFFF_READ, depth 0");
    m68k_write32(&emu, iff, fh);
    call_a0(234, iff);
    CHECK(rd(iff + 4) & IFFF_RSEEK, "InitIFFasDOS: the program sees IFFF_RSEEK in iff_Flags");
    m68k_write32(&emu, iff + 4, IFFF_RSEEK | IFFF_WRITE | 0x80000000UL);
    regs_d[0] = IFFF_READ;
    r = (LONG)call_a0(36, iff);
    CHECK(r == 0 && stream_bad == bad, "OpenIFF: the native handle has the file the program stored (rc %ld)", (long)r);
    CHECK(rd(iff + 4) == (IFFF_RSEEK | IFFF_OPEN),
          "OpenIFF uses its read mode and preserves seek flags without accepting private flags");
    regs_d[0] = IFFPARSE_SCAN;
    r = (LONG)call_a0(42, iff);
    CHECK(r == 0 && rd(iff + 8) == 2, "ParseIFF: rc %ld, iff_Depth %lu, want 0 and 2", (long)r, (unsigned long)rd(iff + 8));
    regs_a[1] = BUF;
    regs_d[0] = 10;
    r = (LONG)call_a0(60, iff);
    CHECK(r == 10 && !memcmp(memory + BUF, body_data, 10), "ReadChunkBytes reads the body through the stream (rc %ld)", (long)r);
    r = (LONG)call_a0(42, iff);
    CHECK(r == IFFERR_EOC && rd(iff + 8) == 1, "ParseIFF leaves the BODY: rc %ld, depth %lu", (long)r, (unsigned long)rd(iff + 8));
    r = (LONG)call_a0(42, iff);
    CHECK(r == IFFERR_EOF && rd(iff + 8) == 0, "ParseIFF leaves the FORM: rc %ld, depth %lu", (long)r, (unsigned long)rd(iff + 8));
    call_a0(48, iff);
    CHECK(!(rd(iff + 4) & IFFF_OPEN), "CloseIFF: iff_Flags shows the handle closed");

    /* the same handle value for another file is another stream */
    dos_close(fh);
    fh2 = dos_open();
    m68k_write32(&emu, iff, fh2);
    m68k_write32(&emu, iff + 4, IFFF_FSEEK);
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_FORM;
    CHECK(call_a0(150, iff) == 0 && (rd(iff + 4) & (IFFF_FSEEK | IFFF_RSEEK)) == IFFF_FSEEK,
          "chunk registration preserves guest seek flags before OpenIFF");
    regs_d[0] = IFFF_WRITE;
    r = (LONG)call_a0(36, iff);
    CHECK(r == 0 && stream_bad == bad, "OpenIFF after Close and Open: the native handle has the new file (rc %ld)", (long)r);
    CHECK((rd(iff + 4) & (IFFF_RWBITS | IFFF_FSEEK | IFFF_RSEEK)) == (IFFF_WRITE | IFFF_FSEEK),
          "OpenIFF uses its write mode and the program's DOS seek flags");
    regs_d[0] = ID_ILBM; regs_d[1] = ID_FORM; regs_d[2] = (ULONG)IFFSIZE_UNKNOWN;
    r = (LONG)call_a0(84, iff);
    CHECK(r == 0 && rd(iff + 8) == 1, "PushChunk: rc %ld, depth %lu", (long)r, (unsigned long)rd(iff + 8));
    cn = (ULONG)call_a0(174, iff);
    CHECK(cn && rd(cn + 20) == 0, "the write context starts with a zero scan count");
    regs_a[1] = BUF;
    regs_d[0] = 4;
    r = (LONG)call_a0(66, iff);
    CHECK(r == 4, "WriteChunkBytes: the parser's buffer stream stays in the native handle (rc %ld)", (long)r);
    CHECK(rd(cn + 20) == 4, "WriteChunkBytes updates the held context");
    regs_d[0] = 3;
    regs_d[1] = 2;
    CHECK(call_a0(78, iff) == 2 && rd(cn + 20) == 10, "WriteChunkRecords updates the held context by bytes written");
    r = (LONG)call_a0(90, iff);
    CHECK(r == 0 && rd(iff + 8) == 0, "PopChunk: rc %ld, depth %lu", (long)r, (unsigned long)rd(iff + 8));
    CHECK(!heap_live_at(cn), "PopChunk releases the write context copy");
    CHECK(buffer_lost == 0, "the buffer stream was replaced %d times", buffer_lost);
    CHECK(rd(iff) == fh2, "the program's iff_Stream is its own value");
    call_a0(48, iff);
    dos_close(fh2);
    call_a0(54, iff);
    CHECK(resolve(iff) != native, "FreeIFF: the program's IFFHandle no longer leads to the freed native one");
    CHECK(heap_live() == live, "FreeIFF: the IFFHandle's block went back (%d blocks live, %d before)", heap_live(), live);

    /* the clipboard */
    regs_d[0] = 0;
    clip = (ULONG)call(246);
    CHECK(clip != 0, "OpenClipboard gives a ClipboardHandle");
    iff2 = (ULONG)call(30);
    CHECK(m68k_in_mem(&emu, iff2, 12), "AllocIFF again gives an IFFHandle in the program's memory");
    m68k_write32(&emu, iff2, clip);
    call_a0(240, iff2);
    regs_d[0] = IFFF_READ;
    r = (LONG)call_a0(36, iff2);
    CHECK(r == 0 && stream_bad == bad, "OpenIFF: the native handle has the ClipboardHandle the program stored (rc %ld)", (long)r);
    call_a0(48, iff2);
    native = resolve(iff2);
    call_a0(54, iff2);
    CHECK(resolve(iff2) != native, "FreeIFF: the second IFFHandle no longer leads to its native one");
    call_a0(252, clip);
    call_a0(252, clip);
    CHECK(clip_closes == 1 && bad_io_calls == 0,
          "CloseClipboard closes once and drops handle (%d closes, %d bad)", clip_closes, bad_io_calls);
    CHECK(heap_live() == live, "all IFFHandle blocks went back");
    CHECK(frees_iff == 2, "both native handles were freed (%d)", frees_iff);

    /* Check hook refusal, buffer bounds and teardown. */
    iff = (ULONG)call(30);
    regs_d[0] = IFFF_RSEEK;
    regs_a[1] = BUF;
    call_a0(228, iff);
    regs_d[0] = IFFF_READ;
    nohook = hook_missing;
    r = (LONG)call_a0(36, iff);
    CHECK(r == IFFERR_NOHOOK && guest_hooks_seen == 0 && hook_missing == nohook + 1,
          "InitIFF refuses 68k streamHook (rc %ld, hooks %d)", (long)r, guest_hooks_seen);
    regs_d[0] = ID_ILBM; regs_d[1] = ID_BODY; regs_d[2] = 0; regs_a[1] = BUF; regs_a[2] = 0;
    CHECK((LONG)call_a0(102, iff) == IFFERR_NOHOOK && (LONG)call_a0(108, iff) == IFFERR_NOHOOK,
          "EntryHandler/ExitHandler refuse 68k hooks");
    regs_a[1] = BUF;
    call_a0(198, BUF);
    CHECK(guest_hooks_seen == 0, "no 68k hook reached native iffparse (%d)", guest_hooks_seen);

    fh = dos_open();
    m68k_write32(&emu, iff, fh);
    call_a0(234, iff);
    regs_d[0] = IFFF_READ;
    CHECK((LONG)call_a0(36, iff) == 0, "re-open for bounds/teardown check");
    regs_d[0] = IFFPARSE_SCAN;
    CHECK((LONG)call_a0(42, iff) == 0, "scan to BODY for bounds checks");
    regs_a[1] = MEM_SIZE - 4;
    regs_d[0] = 16;
    CHECK((LONG)call_a0(60, iff) == IFFERR_READ, "ReadChunkBytes past end of memory refused");
    emu.low_guard = TRUE;
    regs_a[1] = 0x100;
    regs_d[0] = 8;
    CHECK((LONG)call_a0(60, iff) == IFFERR_READ, "ReadChunkBytes into guarded low memory refused");
    parsing->stack[1]->cn_Size = sizeof(body_data);
    memory[0x100] = 0xA5;
    regs_a[1] = 0x6C;
    regs_d[0] = 0x95;
    CHECK((LONG)call_a0(60, iff) == IFFERR_READ, "ReadChunkBytes refuses a span crossing into guarded memory");
    regs_d[0] = 5;
    regs_d[1] = 30;
    CHECK((LONG)call_a0(72, iff) == IFFERR_READ, "ReadChunkRecords refuses a span crossing into guarded memory");
    CHECK(memory[0x100] == 0xA5 && parsing->stack[1]->cn_Scan == 0,
          "refused reads leave both memory and the stream position intact");
    parsing->stack[1]->cn_Size = 40;
    emu.low_guard = FALSE;
    regs_a[1] = BUF;
    regs_d[0] = 0x40000;
    regs_d[1] = 0x40000;
    CHECK((LONG)call_a0(72, iff) == IFFERR_READ, "ReadChunkRecords overflow refused");
    regs_a[1] = BUF;
    regs_d[0] = 4;
    regs_d[1] = 2;
    CHECK((LONG)call_a0(72, iff) == 2 && !memcmp(memory + BUF, body_data, 8),
          "ReadChunkRecords reads valid records");
    regs_a[1] = MEM_SIZE - 4;
    regs_d[0] = 16;
    CHECK((LONG)call_a0(66, iff) == IFFERR_WRITE, "WriteChunkBytes past end of memory refused");
    regs_a[1] = BUF;
    regs_d[0] = 0x40000;
    regs_d[1] = 0x40000;
    CHECK((LONG)call_a0(78, iff) == IFFERR_WRITE, "WriteChunkRecords overflow refused");

    /* Unfreed open IFFHandle is closed and freed at context teardown. */
    {
        int closes_before = closes_iff, frees_before = frees_iff;
        m68k_write32(&emu, iff, BUF);
        teardown_iffparse(&emu);
        CHECK(closes_iff == closes_before + 1 && frees_iff == frees_before + 1 &&
              heap_live() == live + 1,   /* the FileHandle of the open file */
              "teardown closes the originally opened stream and frees the leaked IFFHandle (%d/%d)", closes_iff, frees_iff);
    }
    dos_close(fh);
}

static void test_retired_streams(void)
{
    int live = heap_live(), close_calls = native_close_calls, unsafe = unsafe_closes;
    int clip_before = clip_closes, frees_before = frees_iff, finishes = file_finishes, dead = dead_hooks;
    ULONG clip, iff;

    regs_d[0] = 0;
    clip = (ULONG)call(246);
    iff = (ULONG)call(30);
    call_a0(240, iff);
    m68k_write32(&emu, iff, clip);
    regs_d[0] = IFFF_READ;
    CHECK(call_a0(36, iff) == 0, "open an IFF on a clipboard stream");
    call_a0(252, clip);
    teardown_iffparse(&emu);
    CHECK(native_close_calls == close_calls + 1 && dead_hooks == dead + 1 && frees_iff == frees_before + 1 &&
          clip_closes == clip_before + 1,
          "teardown after early CloseClipboard closes the IFF through the bridge's hook and frees it");

    for (int same_address = 0; same_address < 2; same_address++)
    {
        ULONG fh, replacement;
        BPTR original;

        reuse_file_address = same_address;
        fh = dos_open();
        original = m68k_bptr_in(&emu, fh);
        iff = (ULONG)call(30);
        call_a0(234, iff);
        m68k_write32(&emu, iff, fh);
        regs_d[0] = IFFF_WRITE;
        CHECK(call_a0(36, iff) == 0, "open an IFF on a DOS write stream");
        regs_d[0] = ID_ILBM;
        regs_d[1] = ID_FORM;
        regs_d[2] = (ULONG)IFFSIZE_UNKNOWN;
        CHECK(call_a0(84, iff) == 0 && rd(iff + 8) == 1, "leave an unknown-size chunk open");
        dos_close(fh);
        replacement = dos_open();
        CHECK(replacement == fh && (m68k_bptr_in(&emu, replacement) == original) == same_address,
              "the replacement reuses the guest slot, with native address reuse %d", same_address);
        teardown_iffparse(&emu);
        CHECK(native_close_calls == close_calls + 2 + same_address && dead_hooks == dead + 2 + same_address &&
              frees_iff == frees_before + 2 + same_address &&
              file_finishes == finishes && m68k_bptr_in(&emu, replacement) == cur_file,
              "teardown leaves the replacement DOS file untouched");
        dos_close(replacement);
    }
    reuse_file_address = FALSE;
    CHECK(unsafe_closes == unsafe && heap_live() == live, "retired streams cause no unsafe native cleanup or guest leaks");
}

/* CloseIFF after the program closed the stream: the contexts go through the
   bridge's own stream hook and the IFFHandle opens again on a new stream */
static void test_dead_streams(void)
{
    int live = heap_live(), close_calls = native_close_calls, closes = closes_iff, unsafe = unsafe_closes;
    int finishes = file_finishes, dead = dead_hooks, frees_before = frees_iff, nohook = hook_missing;
    ULONG fh = dos_open(), fh2, iff = (ULONG)call(30), clip, clip2;

    call_a0(234, iff);
    m68k_write32(&emu, iff, fh);
    m68k_write32(&emu, iff + 4, IFFF_FSEEK);
    regs_d[0] = IFFF_WRITE;
    CHECK(call_a0(36, iff) == 0, "open an IFF for writing on a DOS file");
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_FORM;
    regs_d[2] = 64;
    CHECK(call_a0(84, iff) == 0 && rd(iff + 8) == 1, "push a chunk of known size");
    dos_close(fh);
    CHECK(call_a0(48, iff) == 0 && native_close_calls == close_calls + 1 && closes_iff == closes + 1 &&
          dead_hooks == dead + 1 && file_finishes == finishes && unsafe_closes == unsafe,
          "CloseIFF after Close pops the contexts through the bridge's hook, not the closed file");
    CHECK(rd(iff + 8) == 0 && !(rd(iff + 4) & IFFF_OPEN) && (rd(iff + 4) & (IFFF_FSEEK | IFFF_RSEEK)) == IFFF_FSEEK &&
          ((struct NIff *)resolve(iff))->hook == 1,
          "the IFFHandle is closed, keeps the program's seek bits and has its DOS hook back");
    fh2 = dos_open();
    m68k_write32(&emu, iff, fh2);
    regs_d[0] = IFFF_READ;
    CHECK(call_a0(36, iff) == 0, "OpenIFF on a new file works after the early Close");
    CHECK(call_a0(48, iff) == 0 && closes_iff == closes + 2 && dead_hooks == dead + 1 && unsafe_closes == unsafe,
          "the new file closes through the DOS hook");
    call_a0(54, iff);
    dos_close(fh2);

    regs_d[0] = 0;
    clip = (ULONG)call(246);
    iff = (ULONG)call(30);
    call_a0(240, iff);
    m68k_write32(&emu, iff, clip);
    regs_d[0] = IFFF_READ;
    CHECK(call_a0(36, iff) == 0, "open an IFF on a clipboard");
    call_a0(252, clip);
    CHECK(call_a0(48, iff) == 0 && closes_iff == closes + 3 && dead_hooks == dead + 2 && unsafe_closes == unsafe &&
          ((struct NIff *)resolve(iff))->hook == 2,
          "CloseIFF after CloseClipboard pops the contexts and puts the clipboard hook back");
    regs_d[0] = 0;
    clip2 = (ULONG)call(246);
    m68k_write32(&emu, iff, clip2);
    regs_d[0] = IFFF_READ;
    CHECK(call_a0(36, iff) == 0, "OpenIFF on a new clipboard works after the early CloseClipboard");
    CHECK(call_a0(48, iff) == 0 && closes_iff == closes + 4 && unsafe_closes == unsafe, "the new clipboard closes");
    call_a0(54, iff);
    call_a0(252, clip2);

    /* without IFFF_RSEEK the library buffers a chunk of unknown size; the
       pop that ends it writes the buffer to the stream, so nothing runs */
    fh = dos_open();
    iff = (ULONG)call(30);
    call_a0(234, iff);
    m68k_write32(&emu, iff, fh);
    m68k_write32(&emu, iff + 4, 0);
    regs_d[0] = IFFF_WRITE;
    CHECK(call_a0(36, iff) == 0, "open an IFF for writing without IFFF_RSEEK");
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_FORM;
    regs_d[2] = (ULONG)IFFSIZE_UNKNOWN;
    CHECK(call_a0(84, iff) == 0 && rd(iff + 8) == 1, "push a buffered chunk of unknown size");
    dos_close(fh);
    CHECK(call_a0(48, iff) == 0 && native_close_calls == close_calls + 4 && dead_hooks == dead + 2 && rd(iff + 8) == 1,
          "CloseIFF over a buffered chunk leaves the native contexts");
    {
        struct NIff *n = (struct NIff *)resolve(iff);
        struct ContextNode *top = n->stack[0];
        int bad = stream_bad;

        regs_d[0] = ID_ILBM;
        regs_d[1] = ID_BODY;
        regs_d[2] = 4;
        CHECK((LONG)call_a0(84, iff) == IFFERR_NOMEM && n->stack[0] == top && n->h.iff_Depth == 1 &&
              rd(iff + 8) == 1 && n->saved && stream_bad == bad,
              "PushChunk on that IFFHandle fails and leaves the native contexts and the buffer as they were");
        CHECK(call_a0(48, iff) == 0 && n->stack[0] == top && rd(iff + 8) == 1,
              "after the failed PushChunk, CloseIFF still leaves the native contexts");
    }
    fh2 = dos_open();
    m68k_write32(&emu, iff, fh2);
    regs_d[0] = IFFF_READ;
    CHECK((LONG)call_a0(36, iff) == IFFERR_NOMEM, "that IFFHandle stays refused until FreeIFF");
    call_a0(54, iff);
    dos_close(fh2);
    CHECK(frees_iff == frees_before + 3 && unsafe_closes == unsafe && hook_missing == nohook && heap_live() == live,
          "every IFFHandle is freed with nothing left behind");
}

static void test_stream_kinds_and_id(void)
{
    ULONG fh = dos_open(), iff = (ULONG)call(30), clip, lock;
    static ULONG native_lock;
    int bad = stream_bad, bad_io = bad_io_calls, clip_before = clip_closes, close_calls = closes_iff;
    ULONG end = MEM_SIZE - 5;

    lock = m68k_bptr_out(&emu, &native_lock);
    emu.handle_lock[(lock - M68KEMU_HANDLE_BASE) / 4] = 1;
    call_a0(252, fh);
    call_a0(252, lock);
    CHECK(m68k_bptr_in(&emu, fh) == cur_file && m68k_bptr_in(&emu, lock) == &native_lock && bad_io_calls == bad_io,
          "CloseClipboard refuses DOS files and locks without dropping them");
    regs_d[0] = 0;
    clip = (ULONG)call(246);
    call_a0(234, iff);
    m68k_write32(&emu, iff, lock);
    regs_d[0] = IFFF_READ;
    CHECK((LONG)call_a0(36, iff) == IFFERR_READ, "a lock is refused as a DOS stream");
    m68k_write32(&emu, iff, clip);
    CHECK((LONG)call_a0(36, iff) == IFFERR_READ, "a clipboard handle is refused as a DOS stream");
    call_a0(240, iff);
    m68k_write32(&emu, iff, fh);
    CHECK((LONG)call_a0(36, iff) == IFFERR_READ && stream_bad == bad, "a DOS file is refused as a clipboard stream");
    m68k_write32(&emu, iff, clip);
    CHECK(call_a0(36, iff) == 0, "a live clipboard stream opens");
    teardown_iffparse(&emu);
    CHECK(closes_iff == close_calls + 1 && clip_closes == clip_before + 1 && !clip_live &&
          m68k_bptr_in(&emu, clip) == BNULL && unsafe_closes == 0,
          "teardown closes an IFF before releasing its leaked clipboard handle");
    m68k_bptr_drop(&emu, lock);
    dos_close(fh);

    memset(memory + end, 0xA5, sizeof(memory) - end);
    regs_d[0] = ID_FORM;
    CHECK(call_a0(270, end + 1) == 0 && memory[end + 1] == 0xA5 && memory[MEM_SIZE] == 0xA5,
          "IDtoStr refuses a buffer with only four available bytes");
    CHECK(call_a0(270, end) == end && strnlen((const char *)memory + end, 5) == 4 &&
          !memcmp(memory + end, "FORM", 5), "IDtoStr fills five bytes and returns the guest buffer address");
    emu.low_guard = TRUE;
    memory[0x100] = 0xA5;
    CHECK(call_a0(270, 0xFC) == 0 && memory[0x100] == 0xA5,
          "IDtoStr refuses a buffer crossing into guarded memory");
    emu.low_guard = FALSE;
}

static void test_scalar_chunks(void)
{
    static const ULONG lvos[] = {114, 126, 138, 150};
    static const ULONG ids[] = {ID_BMHD, ID_BODY, ID_CRNG, ID_FORM};
    ULONG iff = (ULONG)call(30);

    for (unsigned i = 0; i < sizeof(lvos) / sizeof(lvos[0]); i++)
    {
        int before = scalar_calls[i];

        regs_d[0] = ID_ILBM;
        regs_d[1] = ids[i];
        CHECK((LONG)call_a0(lvos[i], BUF) == IFFERR_NOMEM && scalar_calls[i] == before,
              "scalar chunk call -%lu refuses a raw IFFHandle", (unsigned long)lvos[i]);
        CHECK(call_a0(lvos[i], iff) == 0 && scalar_calls[i] == before + 1 &&
              scalar_args[i][0] == ID_ILBM && scalar_args[i][1] == ids[i],
              "scalar chunk call -%lu passes the type and ID of an allocated IFFHandle", (unsigned long)lvos[i]);
    }
    call_a0(54, iff);
}

static void put_pairs(const ULONG *v, int n)
{
    for (int i = 0; i < 2 * n; i++)
        m68k_write32(&emu, PAIRS + 4 * (ULONG)i, v[i]);
}

/* the (type, id) arrays of PropChunks, StopChunks and CollectionChunks */
static void test_pairs(void)
{
    static const ULONG props[] = { ID_ILBM, ID_BMHD, ID_ILBM, ID_CMAP };
    static const ULONG stops[] = { ID_ILBM, ID_BODY }, colls[] = { ID_ILBM, ID_CRNG };
    int live = heap_live(), absurd = absurd_pairs;
    ULONG iff = (ULONG)call(30);
    LONG r;

    put_pairs(props, 2);
    npairs_seen = 0;
    regs_a[1] = PAIRS;
    regs_d[0] = 2;
    r = (LONG)call_a0(120, iff);
    CHECK(r == 0 && npairs_seen == 2 && pairs_seen[0][0] == ID_ILBM && pairs_seen[0][1] == ID_BMHD &&
          pairs_seen[1][0] == ID_ILBM && pairs_seen[1][1] == ID_CMAP,
          "PropChunks registers the program's pairs (rc %ld, first %#lx %#lx)", (long)r,
          (unsigned long)pairs_seen[0][0], (unsigned long)pairs_seen[0][1]);
    put_pairs(stops, 1);
    npairs_seen = 0;
    regs_a[1] = PAIRS;
    regs_d[0] = 1;
    r = (LONG)call_a0(132, iff);
    CHECK(r == 0 && npairs_seen == 1 && pairs_seen[0][0] == ID_ILBM && pairs_seen[0][1] == ID_BODY,
          "StopChunks registers the program's pair (%#lx %#lx)", (unsigned long)pairs_seen[0][0], (unsigned long)pairs_seen[0][1]);
    put_pairs(colls, 1);
    npairs_seen = 0;
    regs_a[1] = PAIRS;
    regs_d[0] = 1;
    r = (LONG)call_a0(144, iff);
    CHECK(r == 0 && npairs_seen == 1 && pairs_seen[0][0] == ID_ILBM && pairs_seen[0][1] == ID_CRNG,
          "CollectionChunks registers the program's pair (%#lx %#lx)", (unsigned long)pairs_seen[0][0], (unsigned long)pairs_seen[0][1]);

    /* as natively, a count below 1 registers nothing and is no error */
    npairs_seen = 0;
    regs_a[1] = PAIRS;
    regs_d[0] = 0;
    r = (LONG)call_a0(120, iff);
    CHECK(r == 0 && npairs_seen == 0, "PropChunks with no pairs: rc %ld, %d registered", (long)r, npairs_seen);
    regs_d[0] = (ULONG)-1;
    r = (LONG)call_a0(120, iff);
    CHECK(r == 0 && npairs_seen == 0, "PropChunks with a negative count: rc %ld, %d registered", (long)r, npairs_seen);

    /* an array that does not lie in the program's memory is refused */
    regs_d[0] = 0x10000000;
    r = (LONG)call_a0(120, iff);
    CHECK(r == IFFERR_NOMEM && absurd_pairs == absurd, "PropChunks with an absurd count is refused (rc %ld)", (long)r);
    regs_a[1] = MEM_SIZE - 8;
    regs_d[0] = 2;
    r = (LONG)call_a0(144, iff);
    CHECK(r == IFFERR_NOMEM && npairs_seen == 0, "CollectionChunks with pairs past the end of memory is refused (rc %ld)", (long)r);
    CHECK(null_pairs == 0, "a native call got no array %d times", null_pairs);

    call_a0(54, iff);
    CHECK(heap_live() == live, "PropChunks and the others leave no block behind");
}

/* the records: ContextNode, StoredProperty, the CollectionItem chain */
static void test_records(void)
{
    static const ULONG props[] = { ID_ILBM, ID_BMHD }, colls[] = { ID_ILBM, ID_CRNG };
    int live = heap_live(), bp = bad_parent, bad = stream_bad;
    ULONG fh, iff, cn, par, sp, ci, next, data, tmp;
    APTR form;
    LONG r;

    want_bmhd = want_crng = FALSE;
    fh = dos_open();
    iff = (ULONG)call(30);
    m68k_write32(&emu, iff, fh);
    call_a0(234, iff);
    regs_d[0] = IFFF_READ;
    call_a0(36, iff);
    put_pairs(props, 1);
    regs_a[1] = PAIRS;
    regs_d[0] = 1;
    call_a0(120, iff);
    put_pairs(colls, 1);
    regs_a[1] = PAIRS;
    regs_d[0] = 1;
    call_a0(144, iff);
    regs_d[0] = IFFPARSE_SCAN;
    r = (LONG)call_a0(42, iff);
    CHECK(r == 0 && stream_bad == bad, "the parse for the records starts (rc %ld)", (long)r);

    cn = (ULONG)call_a0(174, iff);
    CHECK(m68k_in_mem(&emu, cn, 24), "CurrentChunk gives a ContextNode in the program's memory (got %#lx)", (unsigned long)cn);
    CHECK(rd(cn + 8) == ID_BODY && rd(cn + 12) == ID_ILBM && rd(cn + 16) == 40 && rd(cn + 20) == 0,
          "CurrentChunk: cn_ID %#lx cn_Type %#lx cn_Size %lu cn_Scan %lu", (unsigned long)rd(cn + 8),
          (unsigned long)rd(cn + 12), (unsigned long)rd(cn + 16), (unsigned long)rd(cn + 20));
    regs_a[1] = BUF;
    regs_d[0] = 4;
    regs_d[1] = 2;
    CHECK(call_a0(72, iff) == 2 && rd(cn + 20) == 8, "ReadChunkRecords updates the held context in bytes");
    for (unsigned i = 0; i < 5 && rd(cn + 20) < rd(cn + 16); i++)
    {
        regs_a[1] = BUF + rd(cn + 20);
        regs_d[0] = 8;
        if ((LONG)call_a0(60, iff) <= 0)
            break;
    }
    CHECK(rd(cn + 20) == rd(cn + 16) && rd(cn + 20) == 40 && !memcmp(memory + BUF, body_data, 40),
          "the held context tracks ReadChunkBytes through the end of the chunk");
    par = (ULONG)call_a0(180, cn);
    CHECK(m68k_in_mem(&emu, par, 24) && rd(par + 8) == ID_FORM && rd(par + 12) == ID_ILBM && rd(par + 16) == 100,
          "ParentChunk gives the FORM's ContextNode (got %#lx)", (unsigned long)par);
    form = resolve(par);
    CHECK(call_a0(180, par) == 0, "the FORM has no parent the program sees");
    CHECK((ULONG)call_a0(168, iff) == par, "FindPropContext gives the FORM's copy");

    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_BMHD;
    sp = (ULONG)call_a0(156, iff);
    data = rd(sp + 4);
    CHECK(m68k_in_mem(&emu, sp, 8) && rd(sp) == sizeof(bmhd_data), "FindProp gives a StoredProperty in the program's memory (got %#lx)", (unsigned long)sp);
    CHECK(m68k_in_mem(&emu, data, sizeof(bmhd_data)) && !memcmp(memory + data, bmhd_data, sizeof(bmhd_data)),
          "sp_Data points at the property in the program's memory");
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_BMHD;
    CHECK((ULONG)call_a0(156, iff) == sp, "FindProp again gives the same copy");
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_CMAP;
    CHECK(call_a0(156, iff) == 0, "FindProp of a property that is not there gives NULL");

    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_CRNG;
    ci = (ULONG)call_a0(162, iff);
    next = rd(ci);
    CHECK(m68k_in_mem(&emu, ci, 12) && rd(ci + 4) == sizeof(crng_one) && m68k_in_mem(&emu, rd(ci + 8), sizeof(crng_one)) &&
          !memcmp(memory + rd(ci + 8), crng_one, sizeof(crng_one)), "FindCollection gives the first item in the program's memory (got %#lx)",
          (unsigned long)ci);
    CHECK(m68k_in_mem(&emu, next, 12) && rd(next) == 0 && rd(next + 4) == sizeof(crng_two) &&
          m68k_in_mem(&emu, rd(next + 8), sizeof(crng_two)) && !memcmp(memory + rd(next + 8), crng_two, sizeof(crng_two)),
          "ci_Next leads to the second and last item");

    /* Keep the native addresses to exercise resizing an existing copy. */
    n_sp->sp_Size = 29;
    free(n_sp->sp_Data);
    n_sp->sp_Data = malloc((size_t)n_sp->sp_Size);
    memset(n_sp->sp_Data, 0xA5, (size_t)n_sp->sp_Size);
    regs_d[1] = ID_BMHD;
    tmp = (ULONG)call_a0(156, iff);
    data = rd(tmp + 4);
    CHECK(tmp && tmp != sp && !heap_live_at(sp) && rd(tmp) == 29 &&
          m68k_in_mem(&emu, data, 29) && memory[data + 28] == 0xA5,
          "FindProp replaces a copy that has grown, including its payload");
    sp = tmp;
    n_ci[1]->ci_Size = 13;
    free(n_ci[1]->ci_Data);
    n_ci[1]->ci_Data = malloc((size_t)n_ci[1]->ci_Size);
    memset(n_ci[1]->ci_Data, 0x5A, (size_t)n_ci[1]->ci_Size);
    regs_d[1] = ID_CRNG;
    tmp = (ULONG)call_a0(162, iff);
    next = rd(tmp);
    data = rd(next + 8);
    CHECK(tmp && tmp != ci && !heap_live_at(ci) && next == tmp + 20 && rd(next) == 0 && rd(next + 4) == 13 &&
          m68k_in_mem(&emu, data, 13) && memory[data + 12] == 0x5A,
          "FindCollection replaces a chain whose tail payload has grown");
    ci = tmp;

    /* the parser leaves the BODY and frees its node */
    regs_d[0] = IFFPARSE_SCAN;
    r = (LONG)call_a0(42, iff);
    CHECK(r == IFFERR_EOC, "ParseIFF leaves the BODY (rc %ld)", (long)r);
    CHECK(resolve(cn) != (void *)freed_body, "the BODY's copy no longer leads to its freed node");
    CHECK(m68k_in_mem(&emu, cn, 24) && !heap_live_at(cn), "the BODY's copy went back to the heap");
    CHECK(resolve(par) == form && rd(par + 8) == ID_FORM && rd(par + 20) == 48,
          "ParseIFF updates the surviving parent copy after dropping the child");
    CHECK((ULONG)call_a0(174, iff) == par, "CurrentChunk now gives the FORM's copy");
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_BMHD;
    CHECK((ULONG)call_a0(156, iff) == sp, "the property's copy stays while the FORM is there");
    /* a block given out again where the BODY's copy was is not taken for it */
    tmp = (ULONG)call(30);
    CHECK(call_a0(180, cn) == 0 && bad_parent == bp, "ParentChunk of the gone copy reaches no native node");
    call_a0(54, tmp);

    /* the parser leaves the FORM: the node, the property and the collection go */
    regs_d[0] = IFFPARSE_SCAN;
    r = (LONG)call_a0(42, iff);
    CHECK(r == IFFERR_EOF, "ParseIFF leaves the FORM (rc %ld)", (long)r);
    CHECK(resolve(par) != (void *)freed_form && m68k_in_mem(&emu, par, 24) && !heap_live_at(par), "the FORM's copy went");
    CHECK(resolve(sp) != (void *)freed_sp && m68k_in_mem(&emu, sp, 8) && !heap_live_at(sp), "the property's copy went");
    CHECK(resolve(ci) != (void *)freed_ci && m68k_in_mem(&emu, ci, 12) && !heap_live_at(ci), "the collection's copy went");
    CHECK(bad_parent == bp, "ParentChunk got only nodes on the parser's stack (%d others)", bad_parent - bp);

    call_a0(48, iff);
    dos_close(fh);
    call_a0(54, iff);
    CHECK(heap_live() == live, "no copy is left after FreeIFF (%d blocks live, %d before)", heap_live(), live);
}

static void test_nested_collection(void)
{
    ULONG fh = dos_open(), iff = (ULONG)call(30), outer, head, next, data;
    int live = heap_live();

    nested_collections = TRUE;
    m68k_write32(&emu, iff, fh);
    call_a0(234, iff);
    regs_d[0] = IFFF_READ;
    CHECK(call_a0(36, iff) == 0, "open an IFF with nested forms");
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_CRNG;
    call_a0(138, iff);
    regs_d[0] = IFFPARSE_SCAN;
    CHECK(call_a0(42, iff) == 0, "parse the outer collection");
    regs_d[0] = ID_ILBM;
    outer = (ULONG)call_a0(162, iff);
    CHECK(outer && rd(outer + 4) == sizeof(crng_one), "the outer collection has its own chain");

    regs_d[0] = IFFPARSE_SCAN;
    CHECK(call_a0(42, iff) == 0, "parse an item in the inner form");
    regs_d[0] = ID_ILBM;
    head = (ULONG)call_a0(162, iff);
    next = rd(head);
    data = rd(head + 8);
    CHECK(head && head != outer && rd(head + 4) == sizeof(crng_inner) &&
          m68k_in_mem(&emu, data, sizeof(crng_inner)) && !memcmp(memory + data, crng_inner, sizeof(crng_inner)) &&
          next == head + 16 && rd(next + 4) == sizeof(crng_one) && rd(rd(next) + 4) == sizeof(crng_two) &&
          heap_live_at(outer), "the inner item precedes both outer items and the held tail remains valid");
    regs_d[0] = IFFPARSE_SCAN;
    CHECK((LONG)call_a0(42, iff) == IFFERR_EOC, "leave the inner context");
    regs_d[0] = ID_ILBM;
    CHECK((ULONG)call_a0(162, iff) == head && heap_live_at(outer),
          "the collection belongs to the outer scope after the inner context closes");
    regs_d[0] = IFFPARSE_SCAN;
    CHECK((LONG)call_a0(42, iff) == IFFERR_EOF && !heap_live_at(head) && !heap_live_at(outer),
          "leaving the outer scope drops both guest chains");

    call_a0(48, iff);
    call_a0(54, iff);
    dos_close(fh);
    nested_collections = FALSE;
    CHECK(heap_live() == live - 2, "nested collection leaves no guest copies");   /* nor the IFFHandle and FileHandle */
}

static void test_full_shadow_table(void)
{
    const ULONG filler = 0x5000;
    ULONG fh = dos_open(), iff = (ULONG)call(30), filled = 0;
    int live = heap_live(), frees_before = frees_iff, clips_before = clip_closes;

    m68k_write32(&emu, iff, fh);
    call_a0(234, iff);
    regs_d[0] = IFFF_READ;
    CHECK(call_a0(36, iff) == 0, "open an IFF before filling the shadow table");
    regs_d[0] = IFFPARSE_SCAN;
    CHECK(call_a0(42, iff) == 0, "parse records before filling the shadow table");
    while (emu.num_shadows < M68KEMU_MAX_SHADOWS)
    {
        if (!shadow_register(&emu, filler + filled * 4, &emu, 511))
            break;
        filled++;
    }
    CHECK(emu.num_shadows == M68KEMU_MAX_SHADOWS, "the shadow table is full");
    CHECK(call(30) == 0 && frees_iff == frees_before + 1, "AllocIFF rolls back its native allocation when shadows are full");
    regs_d[0] = 0;
    CHECK(call(246) == 0 && clip_closes == clips_before + 1, "OpenClipboard closes the native clipboard when shadows are full");

    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_BMHD;
    CHECK(call_a0(174, iff) == 0 && call_a0(156, iff) == 0, "context and property copies fail when shadows are full");
    regs_d[1] = ID_CRNG;
    CHECK(call_a0(162, iff) == 0 && heap_live() == live && emu.num_shadows == M68KEMU_MAX_SHADOWS,
          "a full table leaves no partial record or guest block");
    shadow_remove(&emu, filler);
    CHECK(call_a0(162, iff) != 0, "a collection copy succeeds when a slot is freed");
    for (ULONG i = 1; i < filled; i++)
        shadow_remove(&emu, filler + i * 4);
    call_a0(48, iff);
    call_a0(54, iff);
    dos_close(fh);
    CHECK(emu.num_shadows == 0 && heap_live() == live - 2, "closing the IFF releases its entries");   /* and the FileHandle goes */
}

static ULONG alloc_local(ULONG ident, ULONG bytes)
{
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_BODY;
    regs_d[2] = ident;
    regs_d[3] = bytes;
    return (ULONG)call(186);
}

static ULONG find_local(ULONG iff)
{
    regs_d[0] = ID_ILBM;
    regs_d[1] = ID_BODY;
    regs_d[2] = ID_USER;
    return (ULONG)call_a0(210, iff);
}

static void test_local_items(void)
{
    int live = heap_live(), frees = local_frees, stores = local_store_calls, finds = local_find_calls, dead;
    ULONG fh = dos_open(), iff = (ULONG)call(30), other = (ULONG)call(30), item, replacement, reserved, cn, data;

    item = alloc_local(ID_USER, 4);
    data = (ULONG)call_a0(192, item);
    CHECK(item && m68k_in_mem(&emu, data, 4) && rd(data) == 0, "AllocLocalItem gives a zeroed guest data area");
    m68k_write32(&emu, data, 0x12345678);
    reserved = alloc_local(IFFLCI_PROP, 0);
    CHECK(reserved && call_a0(192, reserved) == 0, "a zero-byte local item has no data");
    CHECK(find_local(BUF) == 0 && local_find_calls == finds, "FindLocalItem refuses a raw IFF address");
    call_a0(204, BUF);
    regs_d[0] = IFFSLI_ROOT;
    regs_a[1] = BUF;
    CHECK((LONG)call_a0(216, iff) == IFFERR_NOMEM, "StoreLocalItem refuses a raw item address");
    regs_a[1] = item;
    CHECK((LONG)call_a0(216, BUF) == IFFERR_NOMEM, "StoreLocalItem refuses a raw IFF address");
    regs_a[1] = reserved;
    CHECK((LONG)call_a0(216, iff) == IFFERR_NOMEM && local_store_calls == stores && local_frees == frees,
          "reserved identifiers and raw addresses cause no native store or free");
    call_a0(204, reserved);
    CHECK(local_frees == frees + 1, "FreeLocalItem releases an unlinked bridge item");

    regs_a[1] = item;
    CHECK(call_a0(216, iff) == 0 && find_local(iff) == item && rd(data) == 0x12345678,
          "a stored root item keeps its guest bytes and can be found");
    call_a0(204, item);
    CHECK(local_frees == frees + 1 && heap_live_at(item), "FreeLocalItem leaves a linked item for the parser to purge");
    replacement = alloc_local(ID_USER, 0);
    regs_d[0] = IFFSLI_ROOT;
    regs_a[1] = replacement;
    CHECK(call_a0(216, iff) == 0 && find_local(iff) == replacement && !heap_live_at(item),
          "a replacement purges the former root item and its shadow immediately");

    m68k_write32(&emu, iff, fh);
    call_a0(234, iff);
    regs_d[0] = IFFF_READ;
    CHECK(call_a0(36, iff) == 0, "open the parser for scoped local items");
    regs_d[0] = IFFPARSE_SCAN;
    CHECK(call_a0(42, iff) == 0, "parse to a child context");
    cn = (ULONG)call_a0(174, iff);
    item = alloc_local(ID_USER, 4);
    stores = local_store_calls;
    regs_a[1] = item;
    regs_a[2] = BUF;
    call_a0(222, iff);
    regs_a[2] = cn;
    call_a0(222, other);
    regs_a[1] = BUF;
    call_a0(222, iff);
    CHECK(local_store_calls == stores, "scoped stores refuse raw addresses and contexts belonging to a different IFF");
    regs_a[1] = item;
    call_a0(222, iff);
    CHECK(local_store_calls == stores + 1 && find_local(iff) == item, "a valid scoped store shadows the root item");
    regs_d[0] = IFFPARSE_SCAN;
    CHECK((LONG)call_a0(42, iff) == IFFERR_EOC && !heap_live_at(item) && find_local(iff) == replacement,
          "leaving the child purges its item and restores the root lookup");
    regs_a[1] = alloc_local(ID_USER, 4);
    regs_a[2] = cn;
    call_a0(222, iff);
    CHECK(local_store_calls == stores + 1, "scoped stores refuse a context after it is popped");
    call_a0(204, regs_a[1]);
    dead = dead_hooks;
    dos_close(fh);
    CHECK(call_a0(48, iff) == 0 && dead_hooks == dead + 1 && local_frees == frees + 4,
          "CloseIFF after Close purges through the bridge's hooks and keeps the root item");
    call_a0(54, iff);
    call_a0(54, other);
    CHECK(local_frees == frees + 5 && heap_live() == live, "freeing the IFF releases its remaining local item");
}

int main(void)
{
    emu.mem = memory;
    emu.mem_size = MEM_SIZE;
    for (unsigned i = 0; i < sizeof(body_data); i++)
        body_data[i] = (UBYTE)(i * 7 + 1);
    memcpy(memory + NAME, "pic.ilbm", 9);
    dos_close(dos_open());   /* Open() makes its message port once, for the whole run */
    test_handle();
    test_retired_streams();
    test_dead_streams();
    test_stream_kinds_and_id();
    test_scalar_chunks();
    test_pairs();
    test_records();
    test_nested_collection();
    test_full_shadow_table();
    test_local_items();
    CHECK(unsafe_closes == 0 && bad_io_calls == 0, "only valid arguments reached native cleanup and I/O");
    CHECK(heap_errors == 0, "the heap saw %d bad frees", heap_errors);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
