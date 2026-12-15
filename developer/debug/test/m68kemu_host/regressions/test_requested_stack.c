/* Copyright (C) 2026, The AROS Development Team. All rights reserved.
   Recording standalone fixture adapted from test_memheader.c. Production
   constructors, heap functions, accessors and task-shadow writer are included
   verbatim. Native operations and context fields are controlled stand-ins;
   this is not a native ABI, lock, CPU or launch-translation-unit test. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef unsigned char *STRPTR;
typedef const unsigned char *CONST_STRPTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define CACRF_EnableI 1
#define CACRF_EnableD 2
#define CACRF_CopyBack 4
static void fixture_bug(const char *format,...){(void)format;}
#define bug(...) fixture_bug(__VA_ARGS__)
#include "constants.inc"
#include "test_process_stack_abi.h"

struct M68KEmuLibBase { unsigned unused; };
struct M68KHeapRegion { ULONG start,end,free,avail,mh; };
#define NT_PROCESS 13
struct Task { unsigned id; struct { UBYTE ln_Type; } tc_Node; };
struct M68KTaskState { struct Task *task; ULONG stk_lower,stk_upper; signed char semsig; void *cur_cpu,*run_cpu; };
struct M68KEmuContext {
    UBYTE *mem; ULONG mem_size;
    struct M68KEmuLibBase *emuBase;
    ULONG stack_top,stack_bottom,heap_start,heap_end,cacr;
    struct M68KHeapRegion rgn[2];
    unsigned more_tasks,gfx_owned;
    struct M68KTaskState orphan;
    BOOL classic_borders,low_guard,trace_calls;
    UWORD num_gobjs;
    UWORD num_own_rps;
    UWORD num_port_twins;
    ULONG m68k_proc;
    struct Task *emu_task;
    BOOL main_task_reused;
    BOOL eng_active;
    struct Task *eng_caller;
    UWORD num_shadows;
    struct {
        struct Task *native_ptr;
        ULONG child_stack_lower, child_stack_upper;
        UBYTE saved_addr_only;
    } shadow_map[1];
};
static struct { struct { UWORD lib_Version,lib_Revision; } LibNode; } execbase={{50,7}};
#define SysBase (&execbase)
static unsigned checks,failures,alloc_calls,free_calls,fail_at,gil_calls,hold_calls,list_calls,var_calls;
static struct { void *p; ULONG size; } blocks[8];
static unsigned live;
static struct Task current_task={1,{NT_PROCESS}},other_task={2,{NT_PROCESS}},third_task={3,{NT_PROCESS}};
/* the program's tasks with a state of their own; FindTask answers the running one */
static struct M68KTaskState states[2]={{.task=&current_task},{.task=&other_task}};
static struct Task *running=&current_task;
static unsigned find_calls;
static void check(int ok,const char *label) {
    ++checks;if(!ok){if(failures<32)printf("FAIL: %s\n",label);++failures;}
}
static void *record_alloc(ULONG size,ULONG flags) {
    void *p;unsigned i;++alloc_calls;
    if(alloc_calls==fail_at)return NULL;
    p=(flags&MEMF_CLEAR)?calloc(1,size):malloc(size);assert(p);
    for(i=0;i<8&&blocks[i].p;i++){}
    assert(i<8);blocks[i].p=p;blocks[i].size=size;++live;return p;
}
static void record_free(void *p,ULONG size) {
    unsigned i;for(i=0;i<8&&blocks[i].p!=p;i++){}
    assert(i<8&&blocks[i].size==size&&live);blocks[i].p=NULL;--live;++free_calls;free(p);
}
#define AllocMem(size,flags) record_alloc((size),(flags))
#define FreeMem(p,size) record_free((p),(size))
#define NEWLIST(p) ((void)(p),++list_calls)
static int GetVar(CONST_STRPTR name,STRPTR value,ULONG length,ULONG flags) {
    (void)name;(void)value;(void)length;(void)flags;++var_calls;return -1;
}
static void m68k_gil_init(struct M68KEmuContext *c){(void)c;++gil_calls;}
static void m68k_input_init(struct M68KEmuContext *c){(void)c;}
static void m68k_context_hold(struct M68KEmuContext *c){(void)c;++hold_calls;}
static struct Task *FindTask(const void *name){(void)name;++find_calls;return running;}
static void m68k_low_write_trap(struct M68KEmuContext *c,ULONG a,const char *s){(void)c;(void)a;(void)s;}
static void M68KEmu_GuestObjectsFreed(struct M68KEmuContext *c,ULONG s,ULONG e){(void)c;(void)s;(void)e;}
static void m68k_own_rps_freed(struct M68KEmuContext *c,ULONG s,ULONG e){(void)c;(void)s;(void)e;}
static void m68k_port_twins_freed(struct M68KEmuContext *c,ULONG s,ULONG e){(void)c;(void)s;(void)e;}
static void m68k_heap_track_add(struct M68KEmuContext *c,ULONG b,ULONG a,ULONG s){(void)c;(void)b;(void)a;(void)s;}
static void m68k_heap_track_del(struct M68KEmuContext *c,ULONG b){(void)c;(void)b;}
static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *c,struct Task *t){
    (void)c;for(unsigned i=0;i<2;i++)if(states[i].task==t)return &states[i];return NULL;
}
static struct M68KTaskState *m68k_ts(struct M68KEmuContext *c){struct M68KTaskState *ts=m68k_ts_find(c,running);return ts?ts:&c->orphan;}
/* the guest Task of each task, refreshed as a FindTask() refresh does */
static ULONG mtask_of(struct Task *t){return t==&current_task?0x8000:t==&other_task?0x8100:0x8200;}
static void m68k_task_stack(struct M68KEmuContext *ctx,ULONG mtask,struct Task *task);
static ULONG m68k_process_of(struct M68KEmuContext *c,struct Task *t){m68k_task_stack(c,mtask_of(t),t);return mtask_of(t);}
struct Regs { ULONG a[8]; };
static ULONG M68KEmu_GetA(void *cpu,int n){return ((struct Regs *)cpu)->a[n];}
static void M68KEmu_SetA(void *cpu,int n,ULONG v){((struct Regs *)cpu)->a[n]=v;}
#define THUNK_A(n) M68KEmu_GetA(cpu,n)
#define THUNK_SET_A(n,v) M68KEmu_SetA(cpu,n,v)
#include "accessors.inc"
#include "production.inc"

static void reset(void) {
    assert(!live);memset(blocks,0,sizeof(blocks));
    alloc_calls=free_calls=fail_at=gil_calls=hold_calls=list_calls=var_calls=find_calls=0;
}
/* The baseline has no sized constructor. Calling its real constructor while
   ignoring the request reproduces its launch behavior without editing it. */
static struct M68KEmuContext *requested(struct M68KEmuLibBase *b,ULONG bytes) {
#if HAVE_SIZED_CONTEXT
    return M68KEmu_CreateContextWithStack(b,bytes);
#else
    (void)bytes;return M68KEmu_CreateContext(b);
#endif
}
/* Fixture cleanup only; production destructor/lock semantics are not tested. */
static void cleanup(struct M68KEmuContext *c) {
    if(c){record_free(c->mem,c->mem_size);record_free(c,(ULONG)sizeof(*c));}
    check(!live,"no host allocation left by fixture cleanup");
}
static void geometry(struct M68KEmuContext *c,ULONG expected) {
    const ULONG starts[]={M68KEMU_CHIP_END,M68KEMU_CIA_END,M68KEMU_CUSTOM_END,M68KEMU_ROM_END};
    ULONG ends[]={M68KEMU_CIA_BASE,M68KEMU_CUSTOM_BASE,M68KEMU_ROM_BASE,M68KEMU_MEM_SIZE-expected};
    uint64_t total=0;unsigned i;
    check(c->stack_top==33554432u&&c->stack_bottom==33554432u-expected,"requested stack bounds");
    check(c->heap_end==33554432u-expected&&c->rgn[RGN_FAST].end==c->heap_end,"heap and fast region end below requested stack");
    check(!(c->stack_bottom&7u),"heap boundary stays eight-byte aligned");
    check(c->rgn[RGN_CHIP].start==M68KEMU_HEAP_BASE&&c->rgn[RGN_CHIP].end==M68KEMU_CHIP_END,"chip region unchanged");
    check(c->rgn[RGN_CHIP].free==M68KEMU_HEAP_BASE&&m68k_read32(c,M68KEMU_HEAP_BASE+FB_NEXT)==0,"chip free list unchanged");
    check(c->rgn[RGN_CHIP].avail==M68KEMU_CHIP_END-M68KEMU_HEAP_BASE,"chip free bytes unchanged");
    check(c->rgn[RGN_FAST].free==starts[0],"fast region starts at its first chunk");
    for(i=0;i<4;i++) {
        check(m68k_read32(c,starts[i]+FB_NEXT)==(i==3?0:starts[i+1]),"fast links skip reserved regions");
        check(m68k_read32(c,starts[i]+FB_SIZE)==ends[i]-starts[i],"fast chunk ends before hole or stack");
        total+=(uint64_t)ends[i]-starts[i];
    }
    check(c->rgn[RGN_FAST].avail==total,"exact fast free-byte accounting");
    check(c->stack_bottom>=M68KEMU_ROM_END+16u,"ROM and terminal free chunk remain below stack");
    check(m68k_read32(c,M68KEMU_ROM_BASE)==0x11144ef9u&&m68k_read32(c,M68KEMU_ROM_END-20)==M68KEMU_ROM_SIZE,"ROM header retained");
}
static void heap_and_shadow(struct M68KEmuContext *c,ULONG expected) {
    UBYTE rom[16],stack[64],task[80];ULONG fast=c->rgn[RGN_FAST].avail,chip=c->rgn[RGN_CHIP].avail,p,q;
    memcpy(rom,c->mem+M68KEMU_ROM_BASE,16);memset(c->mem+c->stack_bottom,0xA5,64);memcpy(stack,c->mem+c->stack_bottom,64);
    p=M68KEmu_HeapAlloc(c,17,MEMF_FAST|MEMF_CLEAR);q=M68KEmu_HeapAlloc(c,1,MEMF_CHIP);
    check(p&&q,"normal fast/chip allocations still succeed");
    check(p&&p>=M68KEMU_CHIP_END&&(uint64_t)p+17<=c->stack_bottom,"fast payload stays below stack");
    check(q&&q<M68KEMU_CHIP_END,"chip request stays in chip memory");
    if(p){unsigned i;for(i=0;i<17;i++)check(c->mem[p+i]==0,"MEMF_CLEAR payload is zero");}
    check(!M68KEmu_HeapAllocAbs(c,8,c->stack_bottom),"AllocAbs cannot enter root stack");
    check(!M68KEmu_HeapAllocAbs(c,8,M68KEMU_ROM_BASE),"AllocAbs cannot enter ROM");
    M68KEmu_HeapFree(c,c->stack_bottom+8,8);
    if(p)M68KEmu_HeapFree(c,p,17);
    if(q)M68KEmu_HeapFree(c,q,1);
    check(c->rgn[RGN_FAST].avail==fast&&c->rgn[RGN_CHIP].avail==chip,"allocation/free restores both region counts");
    check(!memcmp(rom,c->mem+M68KEMU_ROM_BASE,16)&&!memcmp(stack,c->mem+c->stack_bottom,64),"heap operations preserve ROM and stack sentinel");
    memset(c->mem+0x8000,0xCC,80);memcpy(task,c->mem+0x8000,80);
    m68k_task_stack(c,0x8000,&other_task);
    check(!memcmp(task,c->mem+0x8000,54)&&!memcmp(task+66,c->mem+0x8000+66,14),"other task's non-stack fields are preserved");
    m68k_task_stack(c,0x8000,&current_task);
    check(m68k_read32(c,0x8000+54)==33554432u-4&&m68k_read32(c,0x8000+58)==33554432u-expected&&m68k_read32(c,0x8000+62)==33554432u,"actual task shadow publishes requested bounds");
}
static void legacy(void) {
    struct M68KEmuLibBase b={0};struct M68KEmuContext *c;unsigned before=failures;
    reset();c=M68KEmu_CreateContext(&b);check(c!=NULL,"legacy constructor succeeds");
    if(c){geometry(c,65536u);check(alloc_calls==2&&gil_calls==1&&hold_calls==1&&list_calls==2&&var_calls==1,"legacy initialization unchanged");cleanup(c);}
    printf("GROUP legacy: %u failed\n",failures-before);
}
static void requests(void) {
    const ULONG cases[][2]={{0,65536},{1,65536},{65535,65536},{65536,65536},{65537,65544},
      {1048576,1048576},{1048577,1048584},{1048580,1048584},{1048583,1048584},{1048584,1048584},
      {16777197,16777200},{16777200,16777200}};
    struct M68KEmuLibBase b={0};unsigned i,before=failures;
    for(i=0;i<sizeof(cases)/sizeof(cases[0]);i++) {
        struct M68KEmuContext *c;reset();c=requested(&b,cases[i][0]);check(c!=NULL,"valid requested stack creates a context");
        if(!c)continue;
        geometry(c,cases[i][1]);heap_and_shadow(c,cases[i][1]);
        check(c->emuBase==&b&&c->classic_borders&&c->orphan.task==NULL,"non-stack constructor state preserved");cleanup(c);
    }
    printf("GROUP requests: %u failed\n",failures-before);
}
static void invalids(void) {
    const ULONG bad[]={16777201u,16777203u,16777216u,16777217u,33554432u,0x7FFFFFFFu,0x80000000u,0xFFFFFFFDu,0xFFFFFFFEu,0xFFFFFFFFu};
    struct M68KEmuLibBase b={0};unsigned i,before=failures;
    for(i=0;i<sizeof(bad)/sizeof(bad[0]);i++) {
        struct M68KEmuContext *c;reset();c=requested(&b,bad[i]);
        check(!c,"invalid requested stack refused");
        check(!alloc_calls&&!gil_calls&&!hold_calls&&!list_calls&&!var_calls,"invalid stack rejected before native allocations and hooks");cleanup(c);
    }
    printf("GROUP invalids: %u failed\n",failures-before);
}
static void allocation_failures(void) {
    struct M68KEmuLibBase b={0};unsigned n,before=failures;
    for(n=1;n<=2;n++) {
        struct M68KEmuContext *c;reset();fail_at=n;c=requested(&b,1048576u);
        check(!c&&alloc_calls==n&&free_calls==n-1&&!live,"failed arena/context allocation rolls back");
        check(!gil_calls&&!hold_calls&&!list_calls&&!var_calls,"failed allocation cannot initialize context state");
    }
    printf("GROUP allocation-failures: %u failed\n",failures-before);
}
/* StackSwap(): the bounds go with the pointer and a FindTask() refresh
   publishes them, per task; the second call puts everything back */
static ULONG rd(struct M68KEmuContext *c,ULONG a){return m68k_read32(c,a);}
static void sss_set(struct M68KEmuContext *c,ULONG s,ULONG l,ULONG u,ULONG p){m68k_write32(c,s,l);m68k_write32(c,s+4,u);m68k_write32(c,s+8,p);}
static int bounds(struct M68KEmuContext *c,struct Task *t,ULONG l,ULONG u){
    ULONG m=mtask_of(t);return rd(c,m+58)==l&&rd(c,m+62)==u;
}
static void swap(struct M68KEmuContext *c,struct Regs *r,ULONG s){r->a[0]=s;(void)thunk_exec_StackSwap(c,r);}
static void stackswap(void) {
    struct M68KEmuLibBase b={0};struct M68KEmuContext *c;unsigned before=failures;
    ULONG L0,U0,s1,s2,l1,l2,sp0;struct Regs r;
    reset();c=requested(&b,1048576u);check(c!=NULL,"context for the swaps");if(!c)return;
    memset(&r,0,sizeof(r));L0=c->stack_bottom;U0=c->stack_top;
    running=&current_task;states[0].stk_lower=states[0].stk_upper=states[1].stk_lower=states[1].stk_upper=0;
    c->emu_task=&current_task;
    c->m68k_proc=mtask_of(&current_task);   /* the program's own Process */
    m68k_process_of(c,&current_task);check(bounds(c,&current_task,L0,U0),"no swap: the root stack is published");
    l1=M68KEmu_HeapAlloc(c,4096,0);l2=M68KEmu_HeapAlloc(c,2048,0);s1=M68KEmu_HeapAlloc(c,12,0);s2=M68KEmu_HeapAlloc(c,12,0);
    check(l1&&l2&&s1&&s2,"the caller's stacks and StackSwapStructs");
    c->num_shadows=1;c->shadow_map[0].native_ptr=&other_task;
    c->shadow_map[0].child_stack_lower=l2;c->shadow_map[0].child_stack_upper=l2+2048;
    states[0].cur_cpu=&r;
    sp0=U0-64;sss_set(c,s1,l1,l1+4096,l1+4096);sss_set(c,s2,l2,l2+2048,l2+2048);
    r.a[7]=sp0;swap(c,&r,s1);
    check(r.a[7]==l1+4096,"the first StackSwap moves to the new stack");
    check(rd(c,s1)==L0&&rd(c,s1+4)==U0&&rd(c,s1+8)==sp0,"the structure now holds the old bounds and pointer");
    check(bounds(c,&current_task,l1,l1+4096),"the task publishes the new bounds");
    m68k_process_of(c,&current_task);check(bounds(c,&current_task,l1,l1+4096),"and keeps them through a FindTask refresh");
    running=&other_task;m68k_process_of(c,&other_task);check(bounds(c,&other_task,l2,l2+2048),"another task still publishes its own");
    running=&current_task;
    r.a[7]=l1+4000;swap(c,&r,s2);
    check(r.a[7]==l2+2048&&bounds(c,&current_task,l2,l2+2048),"a nested StackSwap moves on");
    r.a[7]=l2+2000;swap(c,&r,s2);
    check(r.a[7]==l1+4000&&bounds(c,&current_task,l1,l1+4096)&&rd(c,s2)==l2&&rd(c,s2+4)==l2+2048,"its second call returns to the first stack");
    r.a[7]=l1+4080;swap(c,&r,s1);
    check(r.a[7]==sp0&&bounds(c,&current_task,L0,U0),"the second call restores the pointer and the published bounds");
    check(rd(c,s1)==l1&&rd(c,s1+4)==l1+4096&&rd(c,s1+8)==l1+4080,"and the structure gets its own bounds back");
    m68k_process_of(c,&current_task);check(bounds(c,&current_task,L0,U0),"a refresh after it publishes the root stack");
    /* a task without a state of its own: the pointer only, as before */
    running=&third_task;sss_set(c,s1,l1,l1+4096,l1+4096);r.a[7]=sp0;swap(c,&r,s1);
    check(r.a[7]==l1+4096&&rd(c,s1)==l1&&rd(c,s1+4)==l1+4096&&!c->orphan.stk_upper,"the shared fallback state keeps no bounds");
    running=&current_task;
    r.a[7]=sp0;swap(c,&r,0);check(r.a[7]==sp0&&bounds(c,&current_task,L0,U0),"StackSwap(NULL) changes nothing");
    states[0].cur_cpu=NULL;
    cleanup(c);
    printf("GROUP stackswap: %u failed\n",failures-before);
}
int main(void) {
    check(sizeof(ULONG)==4,"guest byte count is exactly32-bit");
    check(M68KEMU_MEM_SIZE==33554432u&&M68KEMU_ROM_END==16777216u&&M68KEMU_STACK_SIZE==65536u&&M68KEMU_HEAP_MIN_SPLIT==16,"fixture policy values match actual source");
    legacy();requests();invalids();allocation_failures();stackswap();check(!live,"no live host allocations at test end");
    printf("requested root stack: %u checks, %u failed\n",checks,failures);return failures?1:0;
}
