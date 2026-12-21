/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    AllocBitMap result projection and BitMap lifecycle: the actual manual
    allocation thunk, the FreeBitMap thunk registered for LVO -924, the shadow
    factory, destructor and registry and the bitmap converters of rom/m68kemu,
    extracted by run_bitmap_result.py, over a controlled native allocation
    and a guest heap that records every live block.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stddef.h>
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef int16_t WORD;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint64_t IPTR;
typedef uint64_t BPTR;
typedef int BOOL;
typedef void *APTR;
typedef UBYTE *PLANEPTR;
#define TRUE 1
#define FALSE 0
#define BNULL ((BPTR)0)
#define MKBADDR(p) ((BPTR)(uintptr_t)(p))
#define BADDR(p) ((void *)(uintptr_t)(p))
#include "constants.inc"
struct BitMap { UWORD BytesPerRow,Rows;UBYTE Flags,Depth;UWORD pad;PLANEPTR Planes[8]; };
struct RastPort { struct BitMap *BitMap; };
struct Screen {struct RastPort RastPort;};
struct Window {struct Screen *WScreen;};
struct DrawInfo {int unused;};struct TextFont {int unused;};struct IORequest {int unused;};
struct M68KBitMapView {ULONG bpr,rows,depth;ULONG planes[8];};
enum { SF_END, SF_BYTE, SF_WORD, SF_LONG, SF_PTR };
struct M68KFieldMap {
 UWORD m68k_off,native_off;UBYTE type;UWORD shadow_type,sub_alloc;
 const struct M68KStructLayout *sub_layout;
};
struct M68KStructLayout {const char *name;UWORD m68k_size,shadow_type;const struct M68KFieldMap *fields;};
#include "file-record.inc"

struct M68KEmuContext {
    struct M68KFileHandle *files;
 UBYTE *mem;ULONG mem_size,bump;UWORD num_shadows;BOOL shadow_full_logged;
 struct {
  ULONG m68k_addr; void *native_ptr; UWORD type;
  UBYTE saved_addr_only, streams_valid; BPTR stream_native[3]; ULONG stream_handle[3];
 } shadow_map[M68KEMU_MAX_SHADOWS];
 BPTR *handles;ULONG num_handles;UWORD num_libs;struct {ULONG m68k_addr;} libs[4];char program_name[32];
 UBYTE handle_lock[M68KEMU_MAX_HANDLES];
 struct {void *font;} fontnames[16];
 BOOL low_guard,trace_calls;struct M68KBitmapPlanes *bitmap_planes;
};
static unsigned checks,failures,alloc_calls,native_frees,bad_frees,live_native,guest_alloc_calls,guest_frees,syncs,logs;
static BOOL alloc_fail,heap_fail,missing_layout,record_vectors,vector_fail;
static unsigned heap_fail_at;
static struct BitMap actual_bitmap,other_bitmaps[2],friend_bitmap,screen_bitmap;
static struct Screen screen;
static struct BitMap *allocation_result,*last_freed,*seen_friend;
/* The guest heap records its live blocks. The native side hands out the one
   configured bitmap (pool_mode 0), a distinct bitmap of a pool per call (1)
   or the same pool bitmap again (2), and counts each bitmap's releases. */
#define LIVE_MAX 2048
#define POOL_SIZE 4200
static ULONG live_addr[LIVE_MAX],live_size[LIVE_MAX];
static unsigned live_blocks,live_bytes,bad_guest_frees,pool_mode,pool_next;
static struct BitMap pool[POOL_SIZE];
static UBYTE pool_out[POOL_SIZE],pool_released[POOL_SIZE];
static struct BitMap *last_alloc;
/* The native DOS object behind an ExAll control, and what was released as one. */
struct ExAllControl {int unused;};
static struct ExAllControl exall_native;
static unsigned dos_allocs,dos_frees;
static void *dos_freed;
static ULONG dos_freed_type;
static struct BitMap friend_snapshot;
static ULONG seen_width,seen_height,seen_depth,seen_flags;
#include "bitmap-fields.inc"
#include "video-fields.inc"
static struct ColorMap video_cm;
static struct ViewPort video_vp;
static struct ViewPortExtra video_vpe;
static struct M68KStructLayout bitmap_layout={"BitMap",BITMAP_GUEST_SIZE,BITMAP_SHADOW_TYPE,shadow_fields_BitMap};
static void *plane_records[8];
static unsigned num_plane_records,bad_plane_restores,planes_restored;
static struct BitMap *restore_bitmap;
static PLANEPTR restore_planes[8];
static void fixture_bug(const char *fmt,...) {(void)fmt;}
#define bug(...) fixture_bug(__VA_ARGS__)
#define D(x) do {x;} while(0)
static void m68k_log(struct M68KEmuContext *ctx,const char *fmt,...) {(void)ctx;(void)fmt;++logs;}
static void *AllocVec(size_t n,ULONG flags) {
 void *p;(void)flags;if(record_vectors&&vector_fail)return NULL;p=calloc(1,n);assert(p);
 if(record_vectors){assert(num_plane_records<8);plane_records[num_plane_records++]=p;}return p;
}
static void FreeVec(void *p) {
 for(unsigned i=0;i<num_plane_records;i++)if(plane_records[i]==p){plane_records[i]=plane_records[--num_plane_records];break;}
 free(p);
}
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx,ULONG n,ULONG flags) {
 ULONG p=ctx->bump;(void)flags;++guest_alloc_calls;if(heap_fail||guest_alloc_calls==heap_fail_at)return 0;n=(n+3)&~3u;assert(p+n<=ctx->mem_size);ctx->bump+=n;
 assert(live_blocks<LIVE_MAX);live_addr[live_blocks]=p;live_size[live_blocks]=n;++live_blocks;live_bytes+=n;return p;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx,ULONG p,ULONG n) {
 unsigned i=0;(void)ctx;assert(p);++guest_frees;
 while(i<live_blocks&&live_addr[i]!=p)++i;
 /* a block that is not live, or freed with another size than it was allocated with: bad, and it stays */
 if(i==live_blocks||(n&&live_size[i]!=((n+3)&~3u))){++bad_guest_frees;return;}
 live_bytes-=live_size[i];--live_blocks;live_addr[i]=live_addr[live_blocks];live_size[i]=live_size[live_blocks];
}
BPTR m68k_bptr_in(struct M68KEmuContext *ctx,ULONG value);
static void m68k_low_write_trap(struct M68KEmuContext *ctx,ULONG p,const char *who) {(void)ctx;(void)p;(void)who;abort();}
#include "accessors.inc"
#include "registry.inc"
static const struct M68KFieldMap screen_fields[] = {{.type = SF_END}};
static struct M68KStructLayout screen_layout = {
    "Screen", SCREEN_GUEST_SIZE, SCREEN_SHADOW_TYPE, screen_fields
};
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    if (!strcmp(name, "Screen"))
        return &screen_layout;
    for (size_t i = 0; i < sizeof(video_layouts) / sizeof(video_layouts[0]); i++)
        if (!strcmp(name, video_layouts[i].name))
            return &video_layouts[i];
    assert(!strcmp(name, "BitMap"));
    return missing_layout ? NULL : &bitmap_layout;
}
#define sync_fields actual_sync_fields
#include "sync-fields.inc"
#undef sync_fields
static void sync_fields(struct M68KEmuContext *ctx, const struct M68KFieldMap *f,
                        ULONG p, void *native)
{
    assert(p && (native == last_alloc || native == &screen || native == &video_cm ||
                 native == &video_vp || native == &video_vpe));
    ++syncs;
    actual_sync_fields(ctx, f, p, native);
}
static void m68k_screen_extras(struct M68KEmuContext *ctx,ULONG p,struct Screen *s) {(void)ctx;assert(p && s == &screen);}
static void m68k_drawinfo_extras(struct M68KEmuContext *ctx,ULONG p,struct DrawInfo *s) {(void)ctx;(void)p;(void)s;assert(0);}
static void m68k_textfont_extras(struct M68KEmuContext *ctx,ULONG p,struct TextFont *s) {(void)ctx;(void)p;(void)s;assert(0);}
static void m68k_iorequest_extras(struct M68KEmuContext *ctx,ULONG p,struct IORequest *s) {(void)ctx;(void)p;(void)s;assert(0);}
#include "factory.inc"
#include "bitmap-consumer.inc"
#include "plane-snapshot.inc"
struct Cpu {ULONG d[8],a[8];};
#define THUNK_D(n) (((struct Cpu *)cpu)->d[n])
#define THUNK_A(n) (((struct Cpu *)cpu)->a[n])
static struct BitMap *record_alloc(ULONG w,ULONG h,ULONG depth,ULONG flags,struct BitMap *friend) {
 ++alloc_calls;seen_width=w;seen_height=h;seen_depth=depth;seen_flags=flags;seen_friend=friend;
 if(friend)friend_snapshot=*friend;
 if(alloc_fail)return NULL;
 if(pool_mode){unsigned k=pool_mode==1?pool_next++:0;assert(k<POOL_SIZE&&!pool_out[k]);pool_out[k]=1;last_alloc=&pool[k];}
 else last_alloc=allocation_result;
 ++live_native;return last_alloc;
}
static void record_free(struct BitMap *b,void *cpu) {
 uintptr_t at=(uintptr_t)b,first=(uintptr_t)pool;(void)cpu;++native_frees;last_freed=b;
 if(b==restore_bitmap){++planes_restored;for(unsigned i=0;i<8;i++)if(b->Planes[i]!=restore_planes[i])++bad_plane_restores;}
 if(pool_mode) {
  if(at>=first&&at<first+sizeof(pool)&&(at-first)%sizeof(pool[0])==0&&pool_out[(at-first)/sizeof(pool[0])]) {
   size_t k=(at-first)/sizeof(pool[0]);pool_out[k]=0;if(pool_released[k]<255)++pool_released[k];if(live_native)--live_native;
  }
  else ++bad_frees;
 }
 else if(b==allocation_result&&live_native)--live_native;else ++bad_frees;
}
#define AllocBitMap(w,h,d,f,b) record_alloc((w),(h),(d),(f),(b))
#define FreeBitMap(b) record_free((b),NULL)
#define CopyMem(s,d,n) memmove((d),(s),(n))
#include "owned-planes.inc"
#if !HAS_BITMAP_PLANES
static void m68k_bitmap_cleanup(struct M68KEmuContext *ctx) {(void)ctx;}
#endif
#include "allocation.inc"
#include "free-consumer.inc"
static void *record_dos_alloc(ULONG type,void *tags) {(void)tags;assert(type==DOS_EXALLCONTROL);++dos_allocs;return &exall_native;}
static void record_dos_free(ULONG type,void *object) {++dos_frees;dos_freed_type=type;dos_freed=object;}
#define AllocDosObject(type,tags) record_dos_alloc((type),(tags))
#define FreeDosObject(type,object) record_dos_free((type),(object))
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx,THUNK_A(n))
static void rda_free_object(struct M68KEmuContext *ctx, ULONG m)
{
    (void)ctx;
    (void)m;
    abort();
}
#include "dos-objects.inc"
static void check(int ok,const char *label) {++checks;if(!ok){if(failures<80)printf("FAIL: %s\n",label);++failures;}}
static void put16(struct M68KEmuContext *ctx,ULONG p,UWORD v) {ctx->mem[p]=(UBYTE)(v>>8);ctx->mem[p+1]=(UBYTE)v;}
static void put32(struct M68KEmuContext *ctx,ULONG p,ULONG v) {ctx->mem[p]=(UBYTE)(v>>24);ctx->mem[p+1]=(UBYTE)(v>>16);ctx->mem[p+2]=(UBYTE)(v>>8);ctx->mem[p+3]=(UBYTE)v;}
static void reset(struct M68KEmuContext *ctx) {
 m68k_bitmap_cleanup(ctx);
 free(ctx->handles);memset(ctx->mem,0,ctx->mem_size);memset(ctx->shadow_map,0,sizeof(ctx->shadow_map));ctx->handles=NULL;ctx->num_handles=ctx->num_shadows=ctx->num_libs=0;ctx->shadow_full_logged=FALSE;ctx->bump=0x1000;ctx->program_name[0]=0;
 alloc_calls=native_frees=bad_frees=live_native=guest_alloc_calls=guest_frees=syncs=logs=0;alloc_fail=heap_fail=missing_layout=FALSE;
 allocation_result=&actual_bitmap;last_freed=seen_friend=NULL;memset(&friend_snapshot,0,sizeof(friend_snapshot));memset(&friend_bitmap,0,sizeof(friend_bitmap));screen.RastPort.BitMap=&screen_bitmap;
 live_blocks=live_bytes=bad_guest_frees=pool_mode=pool_next=0;memset(pool_out,0,sizeof(pool_out));memset(pool_released,0,sizeof(pool_released));last_alloc=NULL;
 dos_allocs=dos_frees=0;dos_freed=NULL;dos_freed_type=0;
 ctx->low_guard=FALSE;ctx->bitmap_planes=NULL;heap_fail_at=0;
 record_vectors=vector_fail=FALSE;num_plane_records=bad_plane_restores=planes_restored=0;restore_bitmap=NULL;
 memset(&actual_bitmap,0,sizeof(actual_bitmap));memset(other_bitmaps,0,sizeof(other_bitmaps));
}
static ULONG prepare_friend(struct M68KEmuContext *ctx,unsigned mode) {
 switch(mode) {
 case 0:return 0;
 case 1:assert(shadow_register(ctx,0x8000,&friend_bitmap,BITMAP_SHADOW_TYPE));return 0x8000;
 case 2:assert(shadow_register(ctx,0x9000,&screen,5));return 0x9000+M68K_SCR_BITMAP;
 case 3:return m68k_bptr_out(ctx,(BPTR)(uintptr_t)&friend_bitmap);
 default:put16(ctx,0xA000,4);put16(ctx,0xA002,10);ctx->mem[0xA005]=2;put32(ctx,0xA008,0xB000);put32(ctx,0xA00C,UINT32_MAX);return 0xA000;
 }
}
static int friend_correct(struct M68KEmuContext *ctx,unsigned mode) {
 if(mode==0)return !seen_friend;
 if(mode==1||mode==3)return seen_friend==&friend_bitmap;
 if(mode==2)return seen_friend==&screen_bitmap;
 return seen_friend&&friend_snapshot.BytesPerRow==4&&friend_snapshot.Rows==10&&friend_snapshot.Depth==2&&friend_snapshot.Planes[0]==ctx->mem+0xB000&&friend_snapshot.Planes[1]==(PLANEPTR)-1;
}
static struct Cpu call_regs(void) {struct Cpu c={0};c.d[0]=820;c.d[1]=560;c.d[2]=8;c.d[3]=17;return c;}
static void test_contract(struct M68KEmuContext *ctx) {
 unsigned before=failures,mode,kind;
 for(mode=0;mode<5;mode++)for(kind=0;kind<3;kind++) {
  struct Cpu cpu=call_regs();struct BitMap scratch;IPTR result;UWORD initial;
  reset(ctx);if(kind)allocation_result=&other_bitmaps[kind-1];
  cpu.a[0]=prepare_friend(ctx,mode);initial=ctx->num_shadows;
  result=thunk_gfx_AllocBitMap_m(ctx,&cpu);
  check(result&&result<ctx->mem_size&&shadow_lookup(ctx,(ULONG)result)==allocation_result,"allocation publishes registered guest bitmap, never raw native pointer");
  check(m68k_bitmap_in(ctx,(ULONG)result,&scratch)==allocation_result,"own RastPort bitmap consumer resolves exact native allocation");
  check(alloc_calls==1&&seen_width==820&&seen_height==560&&seen_depth==8&&seen_flags==17,"native allocation dimensions depth and flags unchanged");
  check(friend_correct(ctx,mode),"null shadow screen handle and guest-planar friend conversion retained");
  check(!native_frees&&live_native==1,"successful result retains native allocation for caller");
  check(ctx->num_shadows==initial+1&&guest_alloc_calls==1&&syncs==1,"actual shadow factory registers and syncs exactly once");
  cpu.a[0]=(ULONG)result;(void)API_FREE(ctx,&cpu);
  check(native_frees==1&&last_freed==allocation_result&&!bad_frees&&!live_native,"FreeBitMap thunk registered for LVO -924 receives original native bitmap");
 }
 printf("GROUP contract: %u failed\n",failures-before);
}
static void test_failures(struct M68KEmuContext *ctx) {
 unsigned before=failures;struct Cpu cpu=call_regs();IPTR result;
 reset(ctx);alloc_fail=TRUE;result=thunk_gfx_AllocBitMap_m(ctx,&cpu);
 check(!result,"native allocation failure returns zero");check(alloc_calls==1&&!live_native&&!native_frees,"native failure owns nothing to free");check(!guest_alloc_calls&&!ctx->num_shadows,"native failure never creates a shadow");
 reset(ctx);heap_fail=TRUE;result=thunk_gfx_AllocBitMap_m(ctx,&cpu);
 check(!result,"guest allocation failure returns zero");check(native_frees==1&&!live_native&&!bad_frees,"guest allocation failure releases native bitmap once");check(guest_alloc_calls==1&&!guest_frees,"failed guest allocation has no guest block to release");check(!ctx->num_shadows,"failed guest allocation registers nothing");
 reset(ctx);ctx->num_shadows=M68KEMU_MAX_SHADOWS;result=thunk_gfx_AllocBitMap_m(ctx,&cpu);
 check(!result,"full shadow table returns zero");check(native_frees==1&&!live_native&&!bad_frees,"full shadow table releases native bitmap once");check(guest_alloc_calls==1&&guest_frees==1,"actual factory rolls back its guest block");check(ctx->num_shadows==M68KEMU_MAX_SHADOWS,"full shadow table remains unchanged");check(logs==1&&ctx->shadow_full_logged,"real full-table refusal remains observable");
 reset(ctx);missing_layout=TRUE;result=thunk_gfx_AllocBitMap_m(ctx,&cpu);
 check(!result,"missing bitmap layout returns zero");check(native_frees==1&&!live_native&&!bad_frees,"missing layout releases native bitmap once");check(!guest_alloc_calls,"missing layout does not allocate a guest block");check(!ctx->num_shadows,"missing layout registers nothing");
 printf("GROUP failures: %u failed\n",failures-before);
}
static void test_public_screen_friend(struct M68KEmuContext *ctx)
{
    struct Cpu cpu = call_regs();

    reset(ctx);
    check(shadow_register(ctx, 0x9000, &screen, SCREEN_SHADOW_TYPE) != 0,
          "register a public screen using the Screen layout");
    cpu.a[0] = 0x9000 + M68K_SCR_BITMAP;
    check(m68k_bitmap_in(ctx, cpu.a[0], NULL) == &screen_bitmap,
          "resolve the public screen's embedded bitmap");
    IPTR result = thunk_gfx_AllocBitMap_m(ctx, &cpu);
    check(alloc_calls == 1 && seen_friend == &screen_bitmap,
          "AllocBitMap receives the public screen's native friend");
    cpu.a[0] = (ULONG)result;
    (void)API_FREE(ctx, &cpu);
}

static void project_window_screen(struct M68KEmuContext *ctx, ULONG mw, struct Window *w)
{
#define m68k_write32 put32
#include "window-screen.inc"
#undef m68k_write32
}

static void test_window_screen(struct M68KEmuContext *ctx)
{
    const ULONG window = 0x8000, rastport = 0x8800, alias = 0x9000, owned = 0x9800;
    struct Window native = {&screen};

    reset(ctx);
    put32(ctx, window + M68K_WIN_RPORT, rastport);
    shadow_register(ctx, alias, &screen, SCREEN_SHADOW_TYPE);
    project_window_screen(ctx, window, &native);
    check(m68k_read32(ctx, window + M68K_WIN_WSCREEN) == alias && ctx->num_shadows == 1,
          "a public window reuses the existing Screen layout shadow");

    shadow_register(ctx, owned, &screen, 5);
    project_window_screen(ctx, window, &native);
    check(m68k_read32(ctx, window + M68K_WIN_WSCREEN) == owned,
          "WScreen keeps the OpenScreen address when the layout alias comes first");
    check(m68k_read32(ctx, rastport + 4) == owned + M68K_SCR_BITMAP,
          "the window RastPort follows the same OpenScreen shadow");
}

static IPTR alloc_one(struct M68KEmuContext *ctx) {struct Cpu cpu=call_regs();return thunk_gfx_AllocBitMap_m(ctx,&cpu);}
static void free_one(struct M68KEmuContext *ctx,ULONG guest) {struct Cpu cpu=call_regs();cpu.a[0]=guest;(void)API_FREE(ctx,&cpu);}
static void dos_free_one(struct M68KEmuContext *ctx,ULONG guest) {struct Cpu cpu=call_regs();cpu.d[1]=DOS_EXALLCONTROL;cpu.d[2]=guest;(void)thunk_dos_FreeDosObject(ctx,&cpu);}
static unsigned released_wrong(unsigned count) {unsigned i,wrong=0;for(i=0;i<count;i++)if(pool_out[i]||pool_released[i]!=1)++wrong;return wrong;}
/* No check stands inside a loop here: a loop feeds counters, and each
   counter is checked once. */
static void test_lifecycle(struct M68KEmuContext *ctx) {
 static ULONG guest[1100];static struct BitMap *native[1100];
 unsigned before=failures,t,i,k,base,refused,unmapped,occupied,leaked,stale,survivors_wrong,lo,hi,alias=0,declined=0,owner=0;
 int moved,clean;ULONG g,h;IPTR r;struct BitMap scratch,*n;UWORD slot;
 /* more turns than the registry has entries, a distinct native bitmap each */
 reset(ctx);pool_mode=1;if(!shadow_register(ctx,0x9000,&screen,5)||!shadow_register(ctx,0x9800,&friend_bitmap,0))abort();
 base=ctx->num_shadows;refused=unmapped=occupied=leaked=stale=0;
 for(t=0;t<4096;t++) {
  r=alloc_one(ctx);if(!r){++refused;continue;}
  if(shadow_lookup(ctx,(ULONG)r)!=(void *)last_alloc)++unmapped;
  free_one(ctx,(ULONG)r);
  if(ctx->num_shadows!=base)++occupied;
  if(live_blocks||live_bytes)++leaked;
  if(shadow_lookup(ctx,(ULONG)r))++stale;
 }
 check(!refused&&alloc_calls==4096,"4096 allocations, four times the registry, all succeed");
 check(!unmapped,"each allocation is registered for its own native bitmap");
 check(!occupied&&ctx->num_shadows==base,"the registry is at its baseline after every free");
 check(!leaked&&guest_alloc_calls==4096&&guest_frees==4096&&!bad_guest_frees,"every guest BitMap block is released: live blocks and bytes at their baseline after every free");
 check(!stale,"a freed guest address resolves to no native bitmap");
 check(native_frees==4096&&!bad_frees&&!live_native&&!released_wrong(4096),"each native bitmap is released exactly once");
 check(!logs&&!ctx->shadow_full_logged,"the full-registry refusal is never logged");
 /* the same native address comes back every time */
 reset(ctx);pool_mode=2;base=ctx->num_shadows;refused=occupied=leaked=stale=0;
 for(t=0;t<1100;t++) {
  r=alloc_one(ctx);if(!r){++refused;continue;}
  free_one(ctx,(ULONG)r);
  if(ctx->num_shadows!=base)++occupied;
  if(live_blocks||live_bytes)++leaked;
  if(shadow_lookup(ctx,(ULONG)r))++stale;
 }
 check(!refused&&alloc_calls==1100&&native_frees==1100&&!bad_frees&&!live_native,"1100 turns with a native address that returns: each allocates and releases once");
 check(!occupied&&!leaked&&!stale&&guest_alloc_calls==1100&&guest_frees==1100&&!bad_guest_frees,"a native address that returns leaves no entry and no guest block behind");
 /* 1000 alive together, freed first-in, last-in and alternating */
 reset(ctx);pool_mode=1;if(!shadow_register(ctx,0x9000,&screen,5))abort();
 base=ctx->num_shadows;refused=stale=survivors_wrong=0;
 for(i=0;i<1000;i++){r=alloc_one(ctx);if(!r)++refused;guest[i]=(ULONG)r;native[i]=last_alloc;}
 check(!refused&&ctx->num_shadows==base+1000&&live_blocks==1000,"1000 bitmaps are alive together beside another entry");
 lo=0;hi=1000;
 for(t=0;lo<hi;t++) {
  if(t<333)i=lo++;else if(t<666)i=--hi;else if(t&1)i=lo++;else i=--hi;
  free_one(ctx,guest[i]);
  if(shadow_lookup(ctx,guest[i]))++stale;
  /* every bitmap still alive, after every free: the ones from lo to hi-1 */
  for(k=lo;k<hi;k++)if(shadow_lookup(ctx,guest[k])!=(void *)native[k])++survivors_wrong;
  if(shadow_lookup(ctx,0x9000)!=(void *)&screen)++survivors_wrong;
 }
 check(!survivors_wrong,"after each free every live bitmap and the other entry still resolve to their own native objects");
 check(!stale&&ctx->num_shadows==base&&!live_blocks&&!live_bytes&&!bad_guest_frees,"all freed in mixed order: registry and guest heap at their baseline");
 check(native_frees==1000&&!bad_frees&&!live_native&&!released_wrong(1000),"each of the 1000 native bitmaps is released exactly once");
 /* the registry full, then one free makes room */
 reset(ctx);pool_mode=1;refused=0;
 for(i=0;i<M68KEMU_MAX_SHADOWS;i++){r=alloc_one(ctx);if(!r)++refused;if(i<1100)guest[i]=(ULONG)r;}
 r=alloc_one(ctx);
 check(!refused&&ctx->num_shadows==M68KEMU_MAX_SHADOWS&&!r&&logs==1,"with the registry full the next allocation is refused and logged once");
 check(native_frees==1&&!bad_frees&&live_native==M68KEMU_MAX_SHADOWS&&live_blocks==M68KEMU_MAX_SHADOWS&&!bad_guest_frees,"the refused allocation releases its native bitmap and its guest block");
 free_one(ctx,guest[0]);r=alloc_one(ctx);
 check(r&&shadow_lookup(ctx,(ULONG)r)==(void *)last_alloc&&ctx->num_shadows==M68KEMU_MAX_SHADOWS,"after one free the next allocation succeeds");
 /* a second free, and NULL */
 reset(ctx);pool_mode=1;g=(ULONG)alloc_one(ctx);n=last_alloc;base=ctx->num_shadows;
 free_one(ctx,g);free_one(ctx,g);
 check(g&&native_frees==1&&last_freed==n&&!bad_frees&&guest_frees==1&&!bad_guest_frees&&ctx->num_shadows==base-1,"a second free of the same guest address releases nothing again");
 free_one(ctx,0);
 check(native_frees==1&&guest_frees==1&&ctx->num_shadows==base-1,"NULL is not passed to the native call and changes nothing");
 /* arguments that are not the program's to free, then the owner's address */
 for(i=0;i<7;i++) {
  reset(ctx);pool_mode=1;g=(ULONG)alloc_one(ctx);n=last_alloc;
  if(i==0)h=m68k_bptr_out(ctx,(BPTR)(uintptr_t)&friend_bitmap);
  else if(i==1){screen.RastPort.BitMap=n;if(!shadow_register(ctx,0x9000,&screen,5))abort();h=0x9000+M68K_SCR_BITMAP;}
  else if(i==2){put16(ctx,0xA000,4);put16(ctx,0xA002,10);ctx->mem[0xA005]=2;put32(ctx,0xA008,0xB000);h=0xA000;}
  else if(i==3){if(!shadow_register(ctx,0x9000,&screen,5))abort();h=0x9000;}
  else if(i==4){if(!shadow_register(ctx,0x9800,&friend_bitmap,0))abort();h=0x9800;}
  else if(i==5)h=ctx->mem_size+64;
  else h=g+2;
  base=ctx->num_shadows;
  if(i==1&&m68k_bitmap_in(ctx,h,NULL)==n)++alias;
  free_one(ctx,h);
  if(g&&!native_frees&&!guest_frees&&ctx->num_shadows==base&&shadow_lookup(ctx,g)==(void *)n)++declined;
  free_one(ctx,g);
  if(native_frees==1&&last_freed==n&&!bad_frees&&guest_frees==1&&!bad_guest_frees&&ctx->num_shadows==base-1)++owner;
 }
 check(alias==1,"fixture: a Screen's embedded bitmap is a second address of an allocated native bitmap");
 check(declined==7,"a handle, a Screen's bitmap, a planar structure, entries of other types, an address outside the arena and one inside a guest BitMap are not passed to the native call");
 check(owner==7,"after each of them the owner's address still frees its bitmap exactly once");
 /* after a free the address resolves to nothing */
 reset(ctx);pool_mode=1;g=(ULONG)alloc_one(ctx);n=last_alloc;free_one(ctx,g);
 check(g&&!shadow_lookup(ctx,g)&&!m68k_bitmap_in(ctx,g,NULL),"a freed guest address is no registered bitmap any more");
 check(m68k_bitmap_in(ctx,g,&scratch)!=n,"with a scratch bitmap it is read as planes of the program, never as the freed native bitmap");
 /* the type cannot be verified without the layout */
 reset(ctx);pool_mode=1;g=(ULONG)alloc_one(ctx);n=last_alloc;missing_layout=TRUE;free_one(ctx,g);
 check(g&&!native_frees&&!guest_frees&&shadow_lookup(ctx,g)==(void *)n,"without the BitMap layout nothing is passed to the native call");
 missing_layout=FALSE;free_one(ctx,g);
 check(native_frees==1&&last_freed==n&&!bad_frees&&guest_frees==1&&!shadow_lookup(ctx,g),"with the layout again the bitmap is freed once");
 /* a free moves the last entry into the freed slot; a registration takes the slot the move vacated */
 reset(ctx);pool_mode=1;g=(ULONG)alloc_one(ctx);
 if(!shadow_register(ctx,0xC000,&screen,1))abort();
 slot=(UWORD)(ctx->num_shadows-1);ctx->shadow_map[slot].streams_valid=1;
 for(i=0;i<3;i++){ctx->shadow_map[slot].stream_native[i]=UINT64_C(0x100000010)*(i+1);ctx->shadow_map[slot].stream_handle[i]=(ULONG)(M68KEMU_HANDLE_BASE+4*i);}
 free_one(ctx,g);
 moved=g&&ctx->num_shadows==1&&ctx->shadow_map[0].m68k_addr==0xC000&&ctx->shadow_map[0].native_ptr==(void *)&screen&&ctx->shadow_map[0].type==1&&ctx->shadow_map[0].streams_valid==1;
 for(i=0;i<3;i++)if(ctx->shadow_map[0].stream_native[i]!=UINT64_C(0x100000010)*(i+1)||ctx->shadow_map[0].stream_handle[i]!=(ULONG)(M68KEMU_HANDLE_BASE+4*i))moved=0;
 check(moved,"the entry moved into a freed bitmap's slot keeps its address, native pointer, type and stream state");
 r=alloc_one(ctx);
 clean=r&&ctx->num_shadows==2&&ctx->shadow_map[1].m68k_addr==(ULONG)r&&!ctx->shadow_map[1].streams_valid;
 for(i=0;i<3;i++)if(ctx->shadow_map[1].stream_native[i]||ctx->shadow_map[1].stream_handle[i])clean=0;
 check(clean,"a registration into the slot that the move vacated starts with no stream state");
 /* an ExAll control, made and freed by the actual DOS object code, and a bitmap: each is freed by its own call only */
 reset(ctx);pool_mode=1;g=(ULONG)alloc_one(ctx);n=last_alloc;h=exall_control_new(ctx);base=ctx->num_shadows;
 check(g&&h&&dos_allocs==1&&live_blocks==2&&live_bytes==56,"fixture: a bitmap of 40 guest bytes and an ExAll control of 16 are alive");
 free_one(ctx,h);
 check(!native_frees&&!bad_frees&&!guest_frees&&!bad_guest_frees&&!dos_frees&&ctx->num_shadows==base&&exall_control(ctx,h)==&exall_native&&live_bytes==56,"an ExAll control is not freed as a bitmap: its entry, its native object and its 16 guest bytes stay");
 check(!exall_control(ctx,g),"a bitmap is not found as an ExAll control");
 dos_free_one(ctx,g);
 check(!dos_frees&&!guest_frees&&!bad_guest_frees&&shadow_lookup(ctx,g)==(void *)n&&ctx->num_shadows==base,"FreeDosObject for an ExAll control leaves a bitmap alone: its entry, its native bitmap and its 40 guest bytes stay");
 dos_free_one(ctx,h);
 check(dos_frees==1&&dos_freed==(void *)&exall_native&&dos_freed_type==DOS_EXALLCONTROL&&guest_frees==1&&!bad_guest_frees&&live_bytes==40&&!shadow_lookup(ctx,h),"the ExAll control's owner frees it once, with its 16 guest bytes");
 free_one(ctx,g);
 check(native_frees==1&&last_freed==n&&!bad_frees&&guest_frees==2&&!bad_guest_frees&&!live_blocks&&!live_bytes&&!shadow_lookup(ctx,g)&&ctx->num_shadows==base-2,"the bitmap's owner frees it once, with its 40 guest bytes");
 printf("GROUP lifecycle: %u failed\n",failures-before);
}

static UBYTE sample_planes[8][8];

static void planar_bitmap(struct BitMap *bm)
{
 memset(bm,0,sizeof(*bm));
 bm->BytesPerRow=4;bm->Rows=2;bm->Depth=8;
 bm->Flags=BMF_STANDARD|BMF_DISPLAYABLE|0x40;
 for(unsigned i=0;i<8;i++) {
  for(unsigned j=0;j<8;j++)sample_planes[i][j]=(UBYTE)(17*i+j);
  bm->Planes[i]=sample_planes[i];
 }
}

static void expect_restored(struct BitMap *bm)
{
 restore_bitmap=bm;memcpy(restore_planes,bm->Planes,sizeof(restore_planes));
}

static int no_guest_planes(struct M68KEmuContext *ctx,ULONG m)
{
 if(!m)return 0;
 for(unsigned i=0;i<8;i++)if(m68k_read32(ctx,m+8+4*i))return 0;
 return 1;
}

static int shared_guest_planes(struct M68KEmuContext *ctx,ULONG m,struct BitMap *bm)
{
 ULONG first;
 if(!m)return 0;
 first=m68k_read32(ctx,m+8);
 if(!first||!m68k_in_mem(ctx,first,64))return 0;
 for(unsigned i=0;i<8;i++)
  if(m68k_read32(ctx,m+8+4*i)!=first+8*i||bm->Planes[i]!=ctx->mem+first+8*i)return 0;
 return 1;
}

static void test_projection(struct M68KEmuContext *ctx)
{
 unsigned before=failures;
 const UBYTE depths[]={8,24,32};

 for(unsigned kind=0;kind<3;kind++) {
  ULONG m;int mapped;
  reset(ctx);planar_bitmap(&actual_bitmap);
  if(kind) {
   actual_bitmap.Depth=depths[kind];actual_bitmap.Flags=BMF_SPECIALFMT|BMF_DISPLAYABLE;
   actual_bitmap.pad=HIDD_BM_PAD_MAGIC;
   /* Opaque native planes must never be dereferenced or exported. */
   for(unsigned i=0;i<8;i++)actual_bitmap.Planes[i]=(PLANEPTR)(uintptr_t)(UINT64_C(0x1234567800001000)+i*256);
  }
  expect_restored(&actual_bitmap);record_vectors=TRUE;
  m=(ULONG)alloc_one(ctx);
  check(m&&ctx->mem[m+4]==actual_bitmap.Flags&&ctx->mem[m+5]==depths[kind],
        "allocation publishes native Flags and Depth, including native depths 24 and 32");
  check(m&&m68k_read16(ctx,m)==4&&m68k_read16(ctx,m+2)==2,
        "actual generated field synchronization retains native row size and rows");
  mapped=shared_guest_planes(ctx,m,&actual_bitmap);
  check(kind?no_guest_planes(ctx,m):mapped,
        "classic planar storage is guest-accessible; opaque deep bitmap planes stay zero");
  check(live_blocks==(kind?1u:2u)&&live_bytes==(kind?40u:104u)&&num_plane_records==(kind?0u:1u),
        "only classic planar results own a copied plane block and a native ownership record");
  if(!kind) {
   int coherent=0,contents=0;
   if(mapped) {
    ULONG first=m68k_read32(ctx,m+8);
    contents=!memcmp(ctx->mem+first,sample_planes,sizeof(sample_planes));
    ctx->mem[first]=0xc3;actual_bitmap.Planes[7][7]=0x5a;
    coherent=actual_bitmap.Planes[0][0]==0xc3&&ctx->mem[first+63]==0x5a;
   }
   check(contents,"all eight native planes are copied in order into the guest block");
   check(coherent&&m68k_bitmap_in(ctx,m,NULL)==&actual_bitmap,
         "guest and native pixel writes are immediately visible through the same native bitmap");
  }
  /* Ownership must not depend on guest-modifiable metadata or pointers. */
  if(m){ctx->mem[m+4]=ctx->mem[m+5]=0;put32(ctx,m+8,UINT32_MAX-7);}
  free_one(ctx,m);
  check(native_frees==1&&planes_restored==1&&!bad_plane_restores&&!bad_frees,
        "native FreeBitMap sees its original plane pointers exactly once");
  check(!ctx->num_shadows&&!ctx->bitmap_planes&&!live_blocks&&!live_bytes&&!bad_guest_frees&&!num_plane_records,
        "FreeBitMap releases the guest structure, its plane storage and its ownership record");
  free_one(ctx,m);
  check(native_frees==1&&!bad_guest_frees&&!num_plane_records,
        "a repeated FreeBitMap does not release plane storage again");
 }

 /* Preserve the snapshot helper's handling of constant zero/one planes. */
 reset(ctx);planar_bitmap(&actual_bitmap);
 actual_bitmap.Planes[1]=NULL;actual_bitmap.Planes[2]=(PLANEPTR)-1;
 expect_restored(&actual_bitmap);record_vectors=TRUE;
 {
  ULONG m=(ULONG)alloc_one(ctx);int constants=shared_guest_planes(ctx,m,&actual_bitmap);
  if(constants)for(unsigned i=0;i<8;i++)
   if(actual_bitmap.Planes[1][i]!=0||actual_bitmap.Planes[2][i]!=0xff)constants=0;
  check(constants,"constant zero and one planes become writable guest storage");
  free_one(ctx,m);
  check(planes_restored==1&&!bad_plane_restores&&!live_blocks&&!num_plane_records,
        "constant native plane sentinels are restored before freeing the allocation");
 }

 /* Unsupported representations never allocate or expose plane copies. */
 for(unsigned kind=0;kind<4;kind++) {
  ULONG m;
  reset(ctx);planar_bitmap(&actual_bitmap);
  if(kind==0)actual_bitmap.pad=HIDD_BM_PAD_MAGIC;
  if(kind==1)actual_bitmap.Flags|=BMF_INTERLEAVED;
  if(kind==2)actual_bitmap.Flags|=BMF_SPECIALFMT;
  if(kind==3){actual_bitmap.BytesPerRow=4094;actual_bitmap.Rows=32767;}
  record_vectors=TRUE;m=(ULONG)alloc_one(ctx);
  check(m&&ctx->mem[m+4]==actual_bitmap.Flags&&ctx->mem[m+5]==actual_bitmap.Depth&&no_guest_planes(ctx,m),
        "HIDD, interleaved, special and oversized planar results keep metadata with zero planes");
  check(live_blocks==1&&!num_plane_records&&!ctx->bitmap_planes,
        "unsupported representation owns only its guest BitMap structure");
  free_one(ctx,m);
  check(native_frees==1&&!live_blocks&&!bad_guest_frees,
        "unsupported representation still frees its native bitmap and guest structure");
 }

 /* A record failure or a plane allocation failure must roll back fully. */
 for(unsigned kind=0;kind<2;kind++) {
  ULONG m;
  reset(ctx);planar_bitmap(&actual_bitmap);expect_restored(&actual_bitmap);
  record_vectors=TRUE;vector_fail=kind==0;heap_fail_at=kind==1?2:0;
  m=(ULONG)alloc_one(ctx);
  check(!m,"an unavailable plane record or plane block refuses the allocation");
  check(native_frees==1&&planes_restored==1&&!bad_plane_restores&&!bad_frees,
        "plane projection failure frees the unchanged native bitmap once");
  check(!ctx->num_shadows&&!ctx->bitmap_planes&&!live_blocks&&!bad_guest_frees&&!num_plane_records,
        "plane projection failure leaves no guest block, registry entry or ownership record");
  if(m)free_one(ctx,m);
 }

 /* Remove the tail record while another projected bitmap remains alive. */
 reset(ctx);pool_mode=1;planar_bitmap(&pool[0]);planar_bitmap(&pool[1]);record_vectors=TRUE;
 {
  ULONG a=(ULONG)alloc_one(ctx),b=(ULONG)alloc_one(ctx);
  free_one(ctx,a);
  check(shared_guest_planes(ctx,b,&pool[1])&&live_blocks==2&&num_plane_records==1,
        "freeing one projected bitmap leaves the other's shared planes and record intact");
  free_one(ctx,b);
  check(native_frees==2&&!bad_frees&&!bad_guest_frees&&!live_blocks&&!num_plane_records&&!ctx->bitmap_planes,
        "two projected bitmaps release independently in allocation order");
 }

 reset(ctx);planar_bitmap(&actual_bitmap);expect_restored(&actual_bitmap);record_vectors=TRUE;
 {
  unsigned refused=0;
  for(unsigned i=0;i<32;i++) {
   ULONG m=(ULONG)alloc_one(ctx);if(!m)++refused;else free_one(ctx,m);
  }
  check(!refused&&native_frees==32&&planes_restored==32&&!bad_plane_restores,
        "a native bitmap address can be reused through 32 planar allocation/free cycles");
  check(!live_blocks&&!bad_guest_frees&&!num_plane_records&&!ctx->bitmap_planes,
        "repeated planar allocations leave no guest storage or ownership records");
 }

 reset(ctx);planar_bitmap(&actual_bitmap);expect_restored(&actual_bitmap);record_vectors=TRUE;
 {
  ULONG m=(ULONG)alloc_one(ctx);
  check(m&&shared_guest_planes(ctx,m,&actual_bitmap),"exit cleanup fixture owns projected planes");
  if(m)ctx->mem[m68k_read32(ctx,m+8)+3]=0xA5;
  m68k_bitmap_cleanup(ctx);
  {
   unsigned wrong=0;
   for(unsigned i=0;i<8;i++)if(actual_bitmap.Planes[i]!=restore_planes[i])++wrong;
   check(!wrong&&!native_frees&&!bad_frees,
         "context cleanup gives a bitmap the program left its own rasters and does not free it");
   check(sample_planes[0][3]==0xA5&&sample_planes[0][2]==2&&sample_planes[7][0]==119,
         "context cleanup copies what the program drew back into the native rasters");
  }
  check(!num_plane_records&&!ctx->bitmap_planes,
        "context cleanup releases the ownership record");
 }
 printf("GROUP projection: %u failed\n",failures-before);
}

/* No program-defined BOOPSI objects in these lists. */
static IPTR M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG v, IPTR d)
{
    assert(v < ctx->mem_size && d == (IPTR)m68k_to_host_or_shadow(ctx, v));
    return d;
}

static ULONG video_answer(struct ColorMap *cm, struct TagItem *item)
{
    switch (item->ti_Tag)
    {
    case VTAG_VIEWPORTEXTRA_GET:
        *item = (struct TagItem){VTAG_VIEWPORTEXTRA_SET, (IPTR)cm->cm_vpe};
        break;
    case VTAG_VIEWPORTEXTRA_SET:
        cm->cm_vpe = (struct ViewPortExtra *)item->ti_Data;
        break;
    case VTAG_VPMODEID_GET:
        *item = (struct TagItem){VTAG_VPMODEID_SET, cm->VPModeID};
        break;
    case VTAG_ATTACH_CM_GET:
        *item = (struct TagItem){VTAG_ATTACH_CM_SET, (IPTR)cm->cm_vp};
        break;
    case VTAG_NORMAL_DISP_GET:
        *item = (struct TagItem){VTAG_NORMAL_DISP_SET, (IPTR)cm->NormalDisplayInfo};
        break;
    case VTAG_BATCH_ITEMS_GET:
        *item = (struct TagItem){VTAG_BATCH_ITEMS_SET, (IPTR)cm->cm_batch_items};
        break;
    default:
        return 1;
    }
    return 0;
}

static ULONG VideoControl(struct ColorMap *cm, struct TagItem *tags)
{
    ULONG status = 0;

    assert(cm == &video_cm && tags);
    for (; tags->ti_Tag != TAG_DONE; tags++)
        status |= video_answer(cm, tags);
    return status;
}

#include "video.inc"

static struct Cpu video_setup(struct M68KEmuContext *ctx)
{
    struct Cpu cpu = {0};

    reset(ctx);
    ctx->bump = M68KEMU_HEAP_BASE;
    video_vpe = (struct ViewPortExtra){.ViewPort = &video_vp,
                                       .DisplayClip = {-37, -12, 731, 419}};
    video_cm = (struct ColorMap){.cm_vpe = &video_vpe, .cm_vp = &video_vp,
                                 .VPModeID = 0x92345678};
    cpu.a[0] = shadow_create_by_name(ctx, "ColorMap", &video_cm);
    cpu.a[1] = 0x8000;
    return cpu;
}

static void video_item(struct M68KEmuContext *ctx, ULONG p, Tag tag, ULONG data)
{
    put32(ctx, p, tag);
    put32(ctx, p + 4, data);
}

static void test_video_clip(struct M68KEmuContext *ctx)
{
    struct Cpu cpu = video_setup(ctx);
    ULONG p = cpu.a[1];
    const struct Rectangle *clip = &video_vpe.DisplayClip;

    video_item(ctx, p, VTAG_VIEWPORTEXTRA_GET, p + 64);
    video_item(ctx, p + 8, TAG_DONE, 0);
    IPTR status = thunk_gfx_VideoControl_m(ctx, &cpu);
    ULONG m = m68k_read32(ctx, p + 4);
    check(!status && m68k_read32(ctx, p) == VTAG_VIEWPORTEXTRA_SET &&
          m68k_in_mem(ctx, m, shadow_find_layout("ViewPortExtra")->m68k_size) &&
          shadow_lookup(ctx, m) == &video_vpe &&
          shadow_lookup(ctx, m68k_read32(ctx, m + VPE_ViewPort)) == &video_vp &&
          (WORD)m68k_read16(ctx, m + VPE_MinX) == clip->MinX &&
          (WORD)m68k_read16(ctx, m + VPE_MinY) == clip->MinY &&
          (WORD)m68k_read16(ctx, m + VPE_MaxX) == clip->MaxX &&
          (WORD)m68k_read16(ctx, m + VPE_MaxY) == clip->MaxY,
          "ViewPortExtra reply links the ViewPort and preserves signed DisplayClip bounds");

    /* Replay the answer as a SET-only list with a translated input pointer. */
    UBYTE saved[16];
    memcpy(saved, ctx->mem + p, sizeof(saved));
    video_cm.cm_vpe = NULL;
    status = thunk_gfx_VideoControl_m(ctx, &cpu);
    check(!status && video_cm.cm_vpe == &video_vpe &&
          !memcmp(saved, ctx->mem + p, sizeof(saved)),
          "the returned SET restores the native extra without rewriting the program list");
}

static void test_video_lists(struct M68KEmuContext *ctx)
{
    struct Cpu cpu = video_setup(ctx);
    ULONG p = cpu.a[1], tail = p + 128;
    UBYTE saved[32];

    video_item(ctx, p, VTAG_VPMODEID_GET, 0);
    video_item(ctx, p + 8, TAG_IGNORE, 7);
    video_item(ctx, p + 16, TAG_SKIP, 1);
    video_item(ctx, p + 24, VTAG_VPMODEID_GET, 42);
    video_item(ctx, p + 32, TAG_MORE, tail);
    video_item(ctx, tail, VTAG_ATTACH_CM_GET, 0);
    video_item(ctx, tail + 8, TAG_DONE, 0);
    memcpy(saved, ctx->mem + p + 8, sizeof(saved));
    IPTR status = thunk_gfx_VideoControl_m(ctx, &cpu);
    check(!status && m68k_read32(ctx, p) == VTAG_VPMODEID_SET &&
          m68k_read32(ctx, p + 4) == video_cm.VPModeID,
          "mode ID is returned intact as a scalar");
    check(!status && !memcmp(saved, ctx->mem + p + 8, sizeof(saved)) &&
          m68k_read32(ctx, tail) == VTAG_ATTACH_CM_SET &&
          shadow_lookup(ctx, m68k_read32(ctx, tail + 4)) == &video_vp,
          "TAG_MORE reaches the ViewPort reply without changing controls or skipped items");

    video_item(ctx, p, VTAG_DEFSPRITERESN_GET, 17);
    video_item(ctx, p + 8, VTAG_VIEWPORTEXTRA_GET, 42);
    video_item(ctx, p + 16, TAG_DONE, 0);
    video_cm.cm_vpe = NULL;
    status = thunk_gfx_VideoControl_m(ctx, &cpu);
    check(status == 1 && m68k_read32(ctx, p) == VTAG_DEFSPRITERESN_GET &&
          m68k_read32(ctx, p + 4) == 17 &&
          m68k_read32(ctx, p + 8) == VTAG_VIEWPORTEXTRA_SET && !m68k_read32(ctx, p + 12),
          "native error preserves the unanswered item and a later NULL answer");
}

static void test_video_pointers(struct M68KEmuContext *ctx)
{
    struct Cpu cpu = video_setup(ctx);
    ULONG p = cpu.a[1];
    static struct TagItem batch = {.ti_Tag = TAG_DONE};

    video_cm.NormalDisplayInfo = &video_cm;
    video_cm.cm_batch_items = &batch;
    video_item(ctx, p, VTAG_NORMAL_DISP_GET, 0);
    video_item(ctx, p + 8, VTAG_BATCH_ITEMS_GET, 42);
    video_item(ctx, p + 16, VTAG_VIEWPORTEXTRA_GET, 42);
    video_item(ctx, p + 24, TAG_DONE, 0);
    heap_fail = TRUE;
    IPTR status = thunk_gfx_VideoControl_m(ctx, &cpu);
    check(!status && m68k_read32(ctx, p) == VTAG_NORMAL_DISP_SET &&
          m68k_bptr_in(ctx, m68k_read32(ctx, p + 4)) == (BPTR)video_cm.NormalDisplayInfo,
          "display info returns a handle usable by GetDisplayInfoData");
    check(!status && m68k_read32(ctx, p + 8) == VTAG_BATCH_ITEMS_GET &&
          !m68k_read32(ctx, p + 12) && m68k_read32(ctx, p + 16) == VTAG_VIEWPORTEXTRA_GET &&
          !m68k_read32(ctx, p + 20),
          "unsupported list and failed shadow keep GET with zero data");
}

int main(void) {
 struct M68KEmuContext ctx={0};ctx.mem_size=32u*1024u*1024u;ctx.mem=calloc(1,ctx.mem_size);assert(ctx.mem);
 test_contract(&ctx);
 test_public_screen_friend(&ctx);
 test_window_screen(&ctx);
 test_failures(&ctx);
 test_lifecycle(&ctx);
 test_projection(&ctx);
 test_video_clip(&ctx);
 test_video_lists(&ctx);
 test_video_pointers(&ctx);
 free(ctx.handles);free(ctx.mem);
 printf("bitmap result: %u checks, %u failed\n",checks,failures);return failures?1:0;
}
