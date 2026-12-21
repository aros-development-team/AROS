/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit engine: the portable code generator (m68kjit_vemit.h). A
    processor's m68kjit_backend.c includes this file after it has defined
    the operations of m68kjit_vemit.h; it is not built by itself. It emits
    the code of the instructions the core decodes, the inline accesses and
    their slow paths, and the exits to the glue. The glue itself is the
    backend's.

    The semantics follow the AArch64 code generator
    (arch/aarch64-all/m68kjit), which the host checks and the comparison
    with Moira hold to the 68040.
*/

#ifndef M68KJIT_VEMIT_H
#error "m68kjit_vemit.c is included by a backend after m68kjit_vemit.h"
#endif

#define HJ_MAX_STUBS 1024u

struct VStub
{
    VFix fix[3];
    unsigned nfix, back;
    uint8_t kind, areg, yield_mode, yield_flags, flag_size;
    int8_t dst_reg, flag_src;
    int32_t disp;
    uint32_t pc, next_pc;
};

struct VTrans
{
    struct VEmit e;
    const struct HJGlue *g;
    uint32_t start;
    const struct HJInsn *in;
    struct VStub stub[HJ_MAX_STUBS];
    unsigned nstub;
    uint8_t can_yield;
};

/* ------------------------------------------------------------------
   Exits
   ------------------------------------------------------------------ */

/* Continue at a known guest address: a back edge to this block stays in
   it while the budget lasts, anything else goes through the lookup. */
static void emit_exit_to(struct VTrans *t, uint32_t target)
{
    struct VEmit *e = &t->e;

    if (target == t->start)
    {
        v_budget_loop(e, 0);
        v_movi(e, V_ADDR, target);
        v_jmp_glue(e, t->g->budget);
        return;
    }
    v_movi(e, V_ADDR, target);
    v_jmp_glue(e, t->g->lookup);
}

static void emit_exit_reason(struct VTrans *t, uint32_t pc, int reason)
{
    v_movi(&t->e, V_ADDR, pc);
    v_movi(&t->e, V_VAL, (uint32_t)reason);
    v_jmp_glue(&t->e, t->g->exit);
}

/* ------------------------------------------------------------------
   Guest accesses
   ------------------------------------------------------------------ */

static struct VStub *new_stub(struct VTrans *t)
{
    struct VStub *s;

    if (t->nstub >= HJ_MAX_STUBS)
    {
        t->e.bad = 1;
        return NULL;
    }
    s = &t->stub[t->nstub++];
    s->yield_mode = HJ_YIELD_NONE;
    s->yield_flags = HJ_YF_NONE;
    s->flag_size = 0;
    s->dst_reg = -1;
    s->flag_src = -1;
    s->disp = 0;
    s->next_pc = 0;
    return s;
}

static int kind_bytes(int kind)
{
    return (kind == SLOW_R8 || kind == SLOW_W8) ? 1 : (kind == SLOW_R16 || kind == SLOW_W16 || kind == SLOW_P16) ? 2 : 4;
}

/* One guest access through virtual register 'areg'. Loads leave the value
   in V_VAL; stores take it from V_VAL. The access is made inline only when
   it lies at or below mem_size - 4, inside one 4 KiB page, on a page whose
   flags in the state (host ranges and translated code) leave this
   kind of access direct. A store stub can branch back to the inline
   store for data beside code. Otherwise C handles ranges to the byte
   and longwords as two word accesses. */
static struct VStub *emit_access(struct VTrans *t, int kind, int areg)
{
    struct VStub *s = new_stub(t);

    if (!s)
        return NULL;
    s->nfix = v_access_fast(&t->e, kind >= SLOW_W8 ? V_STORE : V_LOAD, kind_bytes(kind), areg, s->fix);
    s->back = v_pos(&t->e);
    s->kind = (uint8_t)kind;
    s->areg = (uint8_t)areg;
    s->pc = t->in->pc;
    return s;
}

/* After a successful final store, the slow stub takes the yield exit only
   if the instruction can yield here and the yield word is set. It materializes
   any deferred flags, finishes any postincrement and exits at the next PC.
   Direct RAM accesses have no inline yield check. See flag_liveness() for
   the flags required at the store boundary. */
static void emit_store(struct VTrans *t, int kind, int areg,
                       const struct HJEA *post_ea, int post_size)
{
    struct VStub *s = emit_access(t, kind, areg);

    if (s && t->can_yield)
    {
        int yf = insn_stub_flags(t->in);

        s->yield_mode = HJ_YIELD_STORE;
        s->next_pc = t->in->next;
        if (insn_need_stub_flags(yf, t->in->need))
        {
            s->yield_flags = (uint8_t)yf;
            s->flag_size = t->in->size;
            if (t->in->kind == K_ALUM)
                s->flag_src = (int8_t)t->in->src.reg;
        }
        if (post_ea && post_ea->mode == EA_POST)
        {
            s->dst_reg = (int8_t)post_ea->reg;
            s->disp = step_of(post_size, post_ea->reg);
        }
    }
}

static void emit_add_const(struct VEmit *e, int rd, int rn, int32_t c);
static void flags_logic(struct VEmit *e, int reg, int size);
static void flags_const(struct VEmit *e, uint32_t nz);
static void emit_arith(struct VEmit *e, int sub, int size, int dval, int sval, int out,
                       unsigned want);
static void emit_addx_core(struct VEmit *e, int sub, int size, int dval, int sval, int want_flags);

static void emit_stub_flags(struct VEmit *e, const struct VStub *s)
{
    int sval;

    switch (s->yield_flags)
    {
    case HJ_YF_CLR:
        flags_const(e, HJF_Z);
        break;
    case HJ_YF_LOGIC:
        flags_logic(e, V_VAL, s->flag_size);
        break;
    case HJ_YF_ADD:
        sval = s->flag_src >= 0 ? VD(s->flag_src) : V_SRC;
        v_alu(e, V_SUB, V_RES, V_VAL, sval);
        emit_arith(e, 0, s->flag_size, V_RES, sval, -1, HJF_ALL);
        break;
    case HJ_YF_SUB:
        sval = s->flag_src >= 0 ? VD(s->flag_src) : V_SRC;
        v_alu(e, V_ADD, V_RES, V_VAL, sval);
        emit_arith(e, 1, s->flag_size, V_RES, sval, -1, HJF_ALL);
        break;
    case HJ_YF_NEG:
        v_alu(e, V_SUB, V_RES, V_ZERO, V_VAL);
        emit_arith(e, 1, s->flag_size, V_ZERO, V_RES, -1, HJF_ALL);
        break;
    case HJ_YF_ADDX:
        v_alui(e, V_SHR, V_F1, V_FLAGS, 4);
        v_alu(e, V_SUB, V_VAL, V_VAL, V_SRC);
        v_alu(e, V_SUB, V_VAL, V_VAL, V_F1);
        emit_addx_core(e, 0, s->flag_size, V_VAL, V_SRC, 1);
        break;
    case HJ_YF_SUBX:
        v_alui(e, V_SHR, V_F1, V_FLAGS, 4);
        v_alu(e, V_ADD, V_VAL, V_VAL, V_SRC);
        v_alu(e, V_ADD, V_VAL, V_VAL, V_F1);
        emit_addx_core(e, 1, s->flag_size, V_VAL, V_SRC, 1);
        break;
    case HJ_YF_NEGX:
        v_alui(e, V_SHR, V_F1, V_FLAGS, 4);
        v_alu(e, V_SUB, V_VAL, V_ZERO, V_VAL);
        v_alu(e, V_SUB, V_VAL, V_VAL, V_F1);
        emit_addx_core(e, 1, s->flag_size, V_ZERO, V_VAL, 1);
        break;
    default:
        break;
    }
}

static void patch_access(struct VEmit *e, const struct VStub *s)
{
    unsigned n = s->nfix;

    if (s->kind >= SLOW_W8 && s->kind <= SLOW_W32)
    {
        VFix page = s->fix[--n];

        v_patch(e, page, v_pos(e));
        v_store_probe(e, kind_bytes(s->kind), s->areg, page);
    }
    for (unsigned j = 0; j < n; j++)
        v_patch(e, s->fix[j], v_pos(e));
}

static void emit_stubs(struct VTrans *t)
{
    struct VEmit *e = &t->e;
    unsigned i;

    for (i = 0; i < t->nstub; i++)
    {
        const struct VStub *s = &t->stub[i];

        patch_access(e, s);
        if (s->areg != V_ADDR)
            v_mov(e, V_ADDR, s->areg);
        v_movi(e, V_F2, s->pc);
        v_call_glue(e, t->g->slow[s->kind]);
        if (s->yield_mode != HJ_YIELD_NONE)
        {
            VFix cont, more = V_NO_FIX;

            v_ld_state(e, V_F2, ST_YIELD);
            cont = v_bri(e, VC_EQ, V_F2, 0, 0);
            if (s->yield_mode == HJ_YIELD_BF_W32)
            {
                v_alui(e, V_AND, V_SCR, V_SRC, 7u);
                v_alu(e, V_ADD, V_SCR, V_SCR, V_F1);
                more = v_bri(e, VC_GTU, V_SCR, 32, 0);
            }
            if (s->yield_flags != HJ_YF_NONE)
                emit_stub_flags(e, s);
            if (s->yield_mode == HJ_YIELD_LINK)
            {
                if (s->dst_reg != 7)
                    v_mov(e, VA(s->dst_reg), VA(7));
                emit_add_const(e, VA(7), VA(7), s->disp);
            }
            else if (s->dst_reg >= 0)
                v_alui(e, V_ADD, VA(s->dst_reg), VA(s->dst_reg), (uint32_t)s->disp);
            emit_exit_reason(t, s->next_pc, HJ_EXIT_YIELD);
            v_patch(e, cont, v_pos(e));
            if (more != V_NO_FIX)
                v_patch(e, more, v_pos(e));
        }
        v_patch(e, v_jmp(e, 1), s->back);
    }
}

/* rd = rn + c, 32-bit wrap. */
static void emit_add_const(struct VEmit *e, int rd, int rn, int32_t c)
{
    if (c == 0)
    {
        if (rd != rn)
            v_mov(e, rd, rn);
    }
    else
        v_alui(e, V_ADD, rd, rn, (uint32_t)c);
}

static void emit_index(struct VTrans *t, int base, const struct HJEA *ea)
{
    struct VEmit *e = &t->e;
    int x = -1;

    if (!ea->index_suppressed)
    {
        x = ea->xreg;               /* 0-15: D0-D7, A0-A7 */
        if (!ea->xlong)
        {
            v_ext(e, V_SX16, V_SCR, x);
            x = V_SCR;
        }
        if (ea->scale)
        {
            v_alui(e, V_SHL, V_SCR, x, ea->scale);
            x = V_SCR;
        }
    }
    if (base < 0 || ea->base_suppressed)
    {
        v_movi(e, V_ADDR, base < 0 ? ea->value : (uint32_t)ea->disp);
        if (x >= 0)
            v_alu(e, V_ADD, V_ADDR, V_ADDR, x);
        return;
    }
    if (x < 0)
        emit_add_const(e, V_ADDR, base, ea->disp);
    else
    {
        v_alu(e, V_ADD, V_ADDR, base, x);
        emit_add_const(e, V_ADDR, V_ADDR, ea->disp);
    }
}

/* The register that holds the guest address of a memory operand. A
   predecrement happens here, a postincrement in emit_post(). */
static int emit_address(struct VTrans *t, const struct HJEA *ea, int size)
{
    struct VEmit *e = &t->e;
    int an = VA(ea->reg);

    switch (ea->mode)
    {
    case EA_IND:
    case EA_POST:
        return an;
    case EA_PRE:
        v_alui(e, V_SUB, an, an, (uint32_t)step_of(size, ea->reg));
        return an;
    case EA_DISP:
        emit_add_const(e, V_ADDR, an, ea->disp);
        return V_ADDR;
    case EA_IDX:
        emit_index(t, an, ea);
        return V_ADDR;
    case EA_PCIDX:
        emit_index(t, -1, ea);
        return V_ADDR;
    default:
        v_movi(e, V_ADDR, ea->value);
        return V_ADDR;
    }
}

static void emit_post(struct VTrans *t, const struct HJEA *ea, int size)
{
    if (ea->mode == EA_POST)
        v_alui(&t->e, V_ADD, VA(ea->reg), VA(ea->reg), (uint32_t)step_of(size, ea->reg));
}

static int read_kind(int size) { return size == 1 ? SLOW_R8 : size == 2 ? SLOW_R16 : SLOW_R32; }
static int write_kind(int size) { return size == 1 ? SLOW_W8 : size == 2 ? SLOW_W16 : SLOW_W32; }

/* The register with a source operand; its low 'size' bytes count. */
static int emit_read(struct VTrans *t, const struct HJEA *ea, int size)
{
    int areg;

    switch (ea->mode)
    {
    case EA_DN: return VD(ea->reg);
    case EA_AN: return VA(ea->reg);
    case EA_IMM:
        v_movi(&t->e, V_SRC, ea->value);
        return V_SRC;
    default:
        areg = emit_address(t, ea, size);
        emit_access(t, read_kind(size), areg);
        emit_post(t, ea, size);
        return V_VAL;
    }
}

static void emit_write(struct VTrans *t, const struct HJEA *ea, int size, int val)
{
    int areg;

    if (ea->mode == EA_DN)
    {
        v_insert(&t->e, VD(ea->reg), val, size);
        return;
    }
    areg = emit_address(t, ea, size);
    if (val != V_VAL)
        v_mov(&t->e, V_VAL, val);
    emit_store(t, write_kind(size), areg, ea, size);
    emit_post(t, ea, size);
}

/* ------------------------------------------------------------------
   Condition codes
   ------------------------------------------------------------------ */

static unsigned flag_shift(uint32_t mask)
{
    return mask == HJF_V ? 0 : mask == HJF_C ? 1 : mask == HJF_Z ? 2 : mask == HJF_N ? 3 : 4;
}

/* OR src (0 or 1) into the flag 'mask', which the caller cleared. src may
   be changed. */
static void flag_or(struct VEmit *e, uint32_t mask, int src)
{
    unsigned sh = flag_shift(mask);

    if (sh)
        v_alui(e, V_SHL, src, src, sh);
    v_alu(e, V_OR, V_FLAGS, V_FLAGS, src);
}

/* Set the flag 'mask' from src (0 or 1); src may be changed. */
static void flag_put(struct VEmit *e, uint32_t mask, int src)
{
    v_alui(e, V_AND, V_FLAGS, V_FLAGS, ~mask);
    flag_or(e, mask, src);
}

/* N and Z of the 32-bit value in v into the flags, which the caller
   cleared there. Uses V_F2; v is not V_F2. */
static void flags_nz32(struct VEmit *e, int v)
{
    v_setcc(e, VC_EQ, V_F2, v, V_ZERO);
    flag_or(e, HJF_Z, V_F2);
    v_alui(e, V_SHR, V_F2, v, 31);
    flag_or(e, HJF_N, V_F2);
}

/* N and Z of the low 'size' bytes of reg; V and C cleared; X kept. Uses
   V_F1 and V_F2. */
static void flags_logic(struct VEmit *e, int reg, int size)
{
    int v = reg;

    if (size < 4)
    {
        v_alui(e, V_SHL, V_F1, reg, 32 - 8 * size);
        v = V_F1;
    }
    v_alui(e, V_AND, V_FLAGS, V_FLAGS, HJF_X);
    flags_nz32(e, v);
}

static void flags_const(struct VEmit *e, uint32_t nz)
{
    v_alui(e, V_AND, V_FLAGS, V_FLAGS, HJF_X);
    if (nz)
        v_alui(e, V_OR, V_FLAGS, V_FLAGS, nz);
}

/* out = dval +/- sval on 'size' bytes, or no result for out < 0 (CMP), and
   the flags in 'want'. A D register out keeps its upper bytes; V_RES gets
   valid low bytes. Byte and word operands are compared at the top of 32
   bits, so that C and V come from bit 31. Uses V_SCR, V_F1 and V_F2; dval
   and sval are none of them. */
static void emit_arith(struct VEmit *e, int sub, int size, int dval, int sval, int out, unsigned want)
{
    int sh = 32 - 8 * size, d = dval, s = sval;

    if (!want)
    {
        if (out >= 0)
        {
            v_alu(e, sub ? V_SUB : V_ADD, V_SCR, dval, sval);
            v_insert(e, out, V_SCR, out == V_RES ? 4 : size);
        }
        return;
    }
    if (size < 4)
    {
        v_alui(e, V_SHL, V_F1, dval, sh);
        v_alui(e, V_SHL, V_F2, sval, sh);
        d = V_F1;
        s = V_F2;
    }
    v_alu(e, sub ? V_SUB : V_ADD, V_SCR, d, s);
    v_alui(e, V_AND, V_FLAGS, V_FLAGS, ~want);
    if (want & (HJF_C | HJF_X))
    {
        /* carry out of bit 31 of an add, borrow of a subtract */
        if (sub)
            v_setcc(e, VC_LTU, V_F2, d, s);
        else
            v_setcc(e, VC_LTU, V_F2, V_SCR, d);
        if (want & HJF_C)
        {
            v_alui(e, V_SHL, V_F2, V_F2, 1);
            v_alu(e, V_OR, V_FLAGS, V_FLAGS, V_F2);
            if (want & HJF_X)
            {
                v_alui(e, V_SHL, V_F2, V_F2, 3);
                v_alu(e, V_OR, V_FLAGS, V_FLAGS, V_F2);
            }
        }
        else
            flag_or(e, HJF_X, V_F2);
        if (size < 4)
            v_alui(e, V_SHL, V_F2, sval, sh);    /* s again */
    }
    if (want & HJF_V)
    {
        if (sub)
        {
            v_alu(e, V_XOR, V_F2, d, s);        /* d ^ s */
            v_alu(e, V_XOR, V_F1, d, V_SCR);    /* d ^ r */
        }
        else
        {
            v_alu(e, V_XOR, V_F1, d, V_SCR);    /* d ^ r */
            v_alu(e, V_XOR, V_F2, s, V_SCR);    /* s ^ r */
        }
        v_alu(e, V_AND, V_F1, V_F1, V_F2);
        v_alui(e, V_SHR, V_F1, V_F1, 31);
        flag_or(e, HJF_V, V_F1);
    }
    if (want & (HJF_N | HJF_Z))
    {
        if (want & HJF_Z)
        {
            v_setcc(e, VC_EQ, V_F2, V_SCR, V_ZERO);
            flag_or(e, HJF_Z, V_F2);
        }
        if (want & HJF_N)
        {
            v_alui(e, V_SHR, V_F2, V_SCR, 31);
            flag_or(e, HJF_N, V_F2);
        }
    }
    if (out >= 0)
    {
        if (size < 4)
            v_alui(e, V_SHR, V_SCR, V_SCR, sh);
        v_insert(e, out, V_SCR, out == V_RES ? 4 : size);
    }
}

/* out = dval OP sval on 'size' bytes. A D register out keeps its upper
   bytes; V_RES gets valid low bytes. CMP writes nothing. */
static void emit_alu(struct VTrans *t, int op, int size, int dval, int sval, int out, unsigned need)
{
    struct VEmit *e = &t->e;
    unsigned want = need & (op == OP_CMP ? HJF_NZVC : HJF_ALL);
    int vop = op == OP_AND ? V_AND : op == OP_OR ? V_OR : V_XOR;

    if (op == OP_ADD || op == OP_SUB || op == OP_CMP)
    {
        emit_arith(e, op != OP_ADD, size, dval, sval, op == OP_CMP ? -1 : out, want);
        return;
    }
    if (size == 4)
    {
        v_alu(e, vop, out, dval, sval);
        if (want)
            flags_logic(e, out, 4);
        return;
    }
    v_alu(e, vop, V_SCR, dval, sval);
    if (want)
        flags_logic(e, V_SCR, size);
    v_insert(e, out, V_SCR, out == V_RES ? 4 : size);
}

/* A branch, still to be patched, taken when the 68k condition holds.
   V_NO_FIX for F. */
static VFix emit_cond_branch(struct VEmit *e, int cond)
{
    static const int8_t bit[16] = { -1, -1, -1, -1, 1, 1, 2, 2, 0, 0, 3, 3, -1, -1, -1, -1 };

    switch (cond)
    {
    case 0:
        return v_jmp(e, 0);
    case 1:
        return V_NO_FIX;
    case 2: case 3:
        v_alui(e, V_AND, V_F1, V_FLAGS, HJF_C | HJF_Z);
        return v_bri(e, cond == 2 ? VC_EQ : VC_NE, V_F1, 0, 0);
    case 12: case 13: case 14: case 15:
        v_alui(e, V_SHR, V_F1, V_FLAGS, 3);
        v_alu(e, V_XOR, V_F1, V_F1, V_FLAGS);           /* N ^ V in bit 0 */
        if (cond >= 14)
        {
            v_alui(e, V_SHR, V_F2, V_FLAGS, 2);
            v_alu(e, V_OR, V_F1, V_F1, V_F2);           /* | Z */
        }
        v_alui(e, V_AND, V_F1, V_F1, 1);
        return v_bri(e, (cond & 1) ? VC_NE : VC_EQ, V_F1, 0, 0);
    default:
        v_alui(e, V_AND, V_F1, V_FLAGS, 1u << bit[cond]);
        return v_bri(e, (cond & 1) ? VC_NE : VC_EQ, V_F1, 0, 0);
    }
}

static void emit_push(struct VTrans *t, uint32_t value)
{
    v_alui(&t->e, V_SUB, VA(7), VA(7), 4);
    v_movi(&t->e, V_VAL, value);
    emit_access(t, SLOW_W32, VA(7));
}

/* A RMW of 'ea' with the result in V_RES. */
static void emit_rmw(struct VTrans *t, const struct HJInsn *in, int op, int sval)
{
    int areg = emit_address(t, &in->dst, in->size);

    emit_access(t, read_kind(in->size), areg);
    emit_alu(t, op, in->size, V_VAL, sval, V_RES, in->need);
    if (op != OP_CMP)
    {
        v_mov(&t->e, V_VAL, V_RES);
        emit_store(t, write_kind(in->size), areg, &in->dst, in->size);
    }
    emit_post(t, &in->dst, in->size);
}

static void emit_addx_core(struct VEmit *e, int sub, int size, int dval, int sval, int want_flags)
{
    int w = 8 * size, aop = sub ? V_SUB : V_ADD;

    v_alui(e, V_SHR, V_F1, V_FLAGS, 4);                 /* X */
    if (size == 4)
    {
        v_ext64(e, 0, V_SCR, dval);
        v_ext64(e, 0, V_F2, sval);
        v_alu64(e, aop, V_SCR, V_SCR, V_F2);
        v_ext64(e, 0, V_F1, V_F1);
        v_alu64(e, aop, V_SCR, V_SCR, V_F1);
        if (want_flags)
        {
            v_alui64(e, V_SHR, V_F2, V_SCR, 32);
            v_alui64(e, V_AND, V_F2, V_F2, 1);
            v_trunc(e, V_F2, V_F2);                     /* C */
        }
        v_trunc(e, V_SCR, V_SCR);
    }
    else
    {
        v_ext(e, size == 1 ? V_ZX8 : V_ZX16, V_SCR, dval);
        v_ext(e, size == 1 ? V_ZX8 : V_ZX16, V_F2, sval);
        v_alu(e, aop, V_SCR, V_SCR, V_F2);
        v_alu(e, aop, V_SCR, V_SCR, V_F1);
        if (want_flags)
        {
            v_alui(e, V_SHR, V_F2, V_SCR, (uint32_t)w);
            v_alui(e, V_AND, V_F2, V_F2, 1);            /* C */
        }
        v_ext(e, size == 1 ? V_ZX8 : V_ZX16, V_SCR, V_SCR);
    }
    if (want_flags)
    {
        /* V into F1; Z, old Z kept only for a zero result, into RES */
        if (sub)
        {
            v_alu(e, V_XOR, V_F1, dval, sval);
            v_alu(e, V_XOR, V_RES, dval, V_SCR);
        }
        else
        {
            v_alu(e, V_XOR, V_F1, dval, V_SCR);
            v_alu(e, V_XOR, V_RES, sval, V_SCR);
        }
        v_alu(e, V_AND, V_F1, V_F1, V_RES);
        v_alui(e, V_SHR, V_F1, V_F1, (uint32_t)(w - 1));
        v_alui(e, V_AND, V_F1, V_F1, 1);
        v_setcc(e, VC_EQ, V_RES, V_SCR, V_ZERO);
        v_alui(e, V_SHL, V_RES, V_RES, 2);
        v_alu(e, V_AND, V_RES, V_RES, V_FLAGS);
        v_alu(e, V_OR, V_FLAGS, V_F1, V_RES);
        v_alui(e, V_SHL, V_F1, V_F2, 1);
        v_alu(e, V_OR, V_FLAGS, V_FLAGS, V_F1);
        v_alui(e, V_SHL, V_F1, V_F2, 4);
        v_alu(e, V_OR, V_FLAGS, V_FLAGS, V_F1);
        v_alui(e, V_SHR, V_F1, V_SCR, (uint32_t)(w - 1));
        if (size == 4)
            v_alui(e, V_AND, V_F1, V_F1, 1);
        flag_or(e, HJF_N, V_F1);
    }
}

/* ADDX, SUBX, NEGX: X in, Z cleared by a non-zero result and kept
   otherwise. The sum is made one bit wider than the operands, so that C is
   the bit above them. */
static void emit_addx(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int size = in->size, sub = in->op == OP_SUB;
    int dval, sval, areg = -1;

    if (in->count == 1)
    {
        dval = V_ZERO;
        if (in->dst.mode == EA_DN)
            sval = VD(in->dst.reg);
        else
        {
            areg = emit_address(t, &in->dst, size);
            emit_access(t, read_kind(size), areg);
            sval = V_VAL;
        }
    }
    else if (in->dst.mode == EA_DN)
    {
        sval = VD(in->src.reg);
        dval = VD(in->dst.reg);
    }
    else
    {
        int ay = VA(in->src.reg), ax = VA(in->dst.reg);

        v_alui(e, V_SUB, ay, ay, (uint32_t)step_of(size, in->src.reg));
        emit_access(t, read_kind(size), ay);
        v_mov(e, V_SRC, V_VAL);
        v_alui(e, V_SUB, ax, ax, (uint32_t)step_of(size, in->dst.reg));
        emit_access(t, read_kind(size), ax);
        sval = V_SRC;
        dval = V_VAL;
        areg = ax;
    }
    emit_addx_core(e, sub, size, dval, sval, in->need != 0);
    if (in->dst.mode == EA_DN)
        v_insert(e, VD(in->dst.reg), V_SCR, size);
    else
    {
        v_mov(e, V_VAL, V_SCR);
        emit_store(t, write_kind(size), areg, in->count == 1 ? &in->dst : NULL, size);
        if (in->count == 1)
            emit_post(t, &in->dst, size);
    }
}

static void emit_bit(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int v, areg;

    if (in->src.mode == EA_IMM)
    {
        unsigned bit = in->src.value & (in->dst.mode == EA_DN ? 31u : 7u);

        v_movi(e, V_RES, 1u << bit);
    }
    else
    {
        int sreg = VD(in->src.reg);

        if (in->dst.mode != EA_DN)
        {
            v_alui(e, V_AND, V_F1, sreg, 7u);
            sreg = V_F1;
        }
        v_movi(e, V_RES, 1u);
        v_alu(e, V_SHL, V_RES, V_RES, sreg);
    }
    if (in->op == BIT_TST)
    {
        v = emit_read(t, &in->dst, in->size);
        if (in->need & HJF_Z)
        {
            v_alu(e, V_AND, V_F1, v, V_RES);
            v_setcc(e, VC_EQ, V_F1, V_F1, V_ZERO);
            flag_put(e, HJF_Z, V_F1);
        }
        return;
    }
    v = in->dst.mode == EA_DN ? VD(in->dst.reg) : V_VAL;
    areg = in->dst.mode == EA_DN ? -1 : emit_address(t, &in->dst, 1);
    if (areg >= 0)
        emit_access(t, SLOW_R8, areg);
    if (in->need & HJF_Z)
    {
        v_alu(e, V_AND, V_F1, v, V_RES);
        v_setcc(e, VC_EQ, V_F1, V_F1, V_ZERO);
        flag_put(e, HJF_Z, V_F1);
    }
    if (in->op == BIT_CHG)
        v_alu(e, V_XOR, v, v, V_RES);
    else if (in->op == BIT_CLR)
        v_alu(e, V_ANDN, v, v, V_RES);
    else
        v_alu(e, V_OR, v, v, V_RES);
    if (areg >= 0)
    {
        emit_store(t, SLOW_W8, areg, &in->dst, 1);
        emit_post(t, &in->dst, 1);
    }
}

static void emit_mull(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int dl = VD(in->dst.reg), dh = VD(in->count & 7);
    int quad = (in->count >> 3) & 1, is_signed = in->op;
    int v = emit_read(t, &in->src, 4);

    v_ext64(e, is_signed, V_SCR, v);
    v_ext64(e, is_signed, V_F1, dl);
    v_alu64(e, V_MUL, V_SCR, V_SCR, V_F1);
    if (quad)
    {
        v_alui64(e, V_SHR, V_F1, V_SCR, 32);
        v_trunc(e, V_F1, V_F1);
        v_mov(e, dh, V_F1);
        v_trunc(e, dl, V_SCR);
        if (in->need & HJF_NZVC)
        {
            /* N and Z of the 64-bit product */
            v_trunc(e, V_F2, V_SCR);
            v_alu(e, V_OR, V_SCR, V_F1, V_F2);
            v_alui(e, V_AND, V_FLAGS, V_FLAGS, HJF_X);
            v_setcc(e, VC_EQ, V_SCR, V_SCR, V_ZERO);
            flag_or(e, HJF_Z, V_SCR);
            v_alui(e, V_SHR, V_F1, V_F1, 31);
            flag_or(e, HJF_N, V_F1);
        }
        return;
    }
    v_trunc(e, dl, V_SCR);
    if (in->need & HJF_NZVC)
    {
        flags_logic(e, dl, 4);
        /* V: the product does not fit in 32 bits */
        if (is_signed)
        {
            v_ext64(e, 1, V_F2, dl);
            v_setcc64(e, VC_NE, V_F2, V_SCR, V_F2);
        }
        else
        {
            v_alui64(e, V_SHR, V_F2, V_SCR, 32);
            v_setcc64(e, VC_NE, V_F2, V_F2, V_ZERO);
        }
        flag_or(e, HJF_V, V_F2);
    }
}

/* A zero divisor ends the block at the instruction with nothing of it
   done (STOP_EXCEPTION, vector 5): on that path only, the postincrement
   or predecrement emit_read() made to the source address register is
   undone. Other modes changed no register. */
static void emit_undo_step(struct VTrans *t, const struct HJEA *ea, int size)
{
    int an = VA(ea->reg);

    if (ea->mode == EA_POST)
        v_alui(&t->e, V_SUB, an, an, (uint32_t)step_of(size, ea->reg));
    else if (ea->mode == EA_PRE)
        v_alui(&t->e, V_ADD, an, an, (uint32_t)step_of(size, ea->reg));
}

/* Before a division reads its divisor from memory: when that read would
   reach the host (a READ_HOST range, or outside guest memory), the block
   ends at the division with nothing of it done and no host call made, as
   STOP_UNSUPPORTED, so that the host can execute the division itself,
   once. The inline test is the one of emit_access(); what it cannot decide
   goes to a probe in C, which applies the rule of the contract without an
   access. No mode of the subset reads memory to form the address. */
static void emit_div_probe(struct VTrans *t, const struct HJInsn *in, int size)
{
    struct VEmit *e = &t->e;
    const struct HJEA *ea = &in->src;
    struct VStub *s;
    VFix direct;
    int areg;

    if (ea->mode == EA_DN || ea->mode == EA_AN || ea->mode == EA_IMM)
        return;
    if (ea->mode == EA_PRE)
    {
        v_alui(e, V_SUB, V_ADDR, VA(ea->reg), (uint32_t)step_of(size, ea->reg));
        areg = V_ADDR;
    }
    else
        areg = emit_address(t, ea, size);   /* no guest register changes in these modes */
    s = new_stub(t);
    if (!s)
        return;
    v_movi(e, V_VAL, 0);
    s->nfix = v_access_fast(e, V_PROBE, size, areg, s->fix);
    s->back = v_pos(e);
    s->kind = (uint8_t)(size == 2 ? SLOW_P16 : SLOW_P32);
    s->areg = (uint8_t)areg;
    s->pc = in->pc;
    direct = v_bri(e, VC_EQ, V_VAL, 0, 0);
    emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
    v_patch(e, direct, v_pos(e));
}

/* Dn / <ea>.W into remainder:quotient. The division is made in 64 bits, so
   that 0x80000000 / -1 shows as a quotient that does not fit in a word,
   like any other. On overflow V is set and C cleared, and Dn, N and Z stay
   as they were. */
static void emit_divw(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int dn = VD(in->dst.reg), is_signed = in->op;
    VFix nz, ovf, done;
    int v;

    emit_div_probe(t, in, 2);
    v = emit_read(t, &in->src, 2);

    v_ext(e, is_signed ? V_SX16 : V_ZX16, V_SRC, v);
    nz = v_bri(e, VC_NE, V_SRC, 0, 0);
    emit_undo_step(t, &in->src, 2);
    emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
    v_patch(e, nz, v_pos(e));
    v_ext64(e, is_signed, V_RES, dn);
    v_ext64(e, is_signed, V_SRC, V_SRC);
    v_alu64(e, is_signed ? V_DIVS : V_DIVU, V_SCR, V_RES, V_SRC);
    v_alu64(e, is_signed ? V_REMS : V_REMU, V_F1, V_RES, V_SRC);
    if (is_signed)
    {
        v_trunc(e, V_F2, V_SCR);
        v_ext(e, V_SX16, V_F2, V_F2);
        v_ext64(e, 1, V_F2, V_F2);
        ovf = v_br64(e, VC_NE, V_SCR, V_F2, 0);
    }
    else
    {
        v_alui64(e, V_SHR, V_F2, V_SCR, 16);
        ovf = v_br64(e, VC_NE, V_F2, V_ZERO, 0);
    }
    v_trunc(e, V_SCR, V_SCR);
    v_trunc(e, V_F1, V_F1);
    v_ext(e, V_ZX16, V_SCR, V_SCR);
    v_alui(e, V_SHL, V_F1, V_F1, 16);
    v_alu(e, V_OR, dn, V_F1, V_SCR);
    if (in->need & HJF_NZVC)
        flags_logic(e, dn, 2);
    done = v_jmp(e, 0);
    v_patch(e, ovf, v_pos(e));
    if (in->need & HJF_C)
        v_alui(e, V_AND, V_FLAGS, V_FLAGS, ~HJF_C);
    if (in->need & HJF_V)
        v_alui(e, V_OR, V_FLAGS, V_FLAGS, HJF_V);
    v_patch(e, done, v_pos(e));
}

/* Dr:Dq / <ea>.L, or Dq / <ea>.L, into Dq with the remainder in Dr. Only
   the unsigned division of 32 bits by 32 cannot overflow; the others are
   made in 64 bits and their quotient checked. */
static void emit_divl(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int dq = VD(in->dst.reg), dr = VD(in->count & 7);
    int quad = (in->count >> 3) & 1, is_signed = in->op;
    VFix nz, ovf, done;
    int v;

    emit_div_probe(t, in, 4);
    v = emit_read(t, &in->src, 4);

    nz = v_bri(e, VC_NE, v, 0, 0);
    emit_undo_step(t, &in->src, 4);
    emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
    v_patch(e, nz, v_pos(e));
    if (!quad && !is_signed)
    {
        /* 32 bits by 32 bits, unsigned: the quotient always fits */
        v_ext64(e, 0, V_RES, dq);
        v_ext64(e, 0, V_F2, v);
        v_alu64(e, V_DIVU, V_SCR, V_RES, V_F2);
        v_alu64(e, V_REMU, V_F1, V_RES, V_F2);
        v_trunc(e, dr, V_F1);
        v_trunc(e, dq, V_SCR);
        if (in->need & HJF_NZVC)
            flags_logic(e, dq, 4);
        return;
    }
    if (quad)
    {
        v_ext64(e, 0, V_RES, dq);
        v_ext64(e, 0, V_F2, dr);
        v_alui64(e, V_SHL, V_F2, V_F2, 32);
        v_alu64(e, V_OR, V_RES, V_RES, V_F2);
    }
    else
        /* a signed dividend of 32 bits, divided in 64 like the long one:
           0x80000000 / -1 then shows as the quotient that does not fit */
        v_ext64(e, 1, V_RES, dq);
    v_ext64(e, is_signed, V_SRC, v);
    v_alu64(e, is_signed ? V_DIVS : V_DIVU, V_SCR, V_RES, V_SRC);
    v_alu64(e, is_signed ? V_REMS : V_REMU, V_F1, V_RES, V_SRC);
    if (is_signed)
    {
        v_trunc(e, V_F2, V_SCR);
        v_ext64(e, 1, V_F2, V_F2);
        ovf = v_br64(e, VC_NE, V_SCR, V_F2, 0);
    }
    else
    {
        v_alui64(e, V_SHR, V_F2, V_SCR, 32);
        ovf = v_br64(e, VC_NE, V_F2, V_ZERO, 0);
    }
    v_trunc(e, dr, V_F1);
    v_trunc(e, dq, V_SCR);
    if (in->need & HJF_NZVC)
        flags_logic(e, dq, 4);
    done = v_jmp(e, 0);
    v_patch(e, ovf, v_pos(e));
    /* overflow, as in the word division: V set and C cleared; the
       registers, N and Z stay as they were */
    if (in->need & HJF_C)
        v_alui(e, V_AND, V_FLAGS, V_FLAGS, ~HJF_C);
    if (in->need & HJF_V)
        v_alui(e, V_OR, V_FLAGS, V_FLAGS, HJF_V);
    v_patch(e, done, v_pos(e));
}

/* N and Z of the 32-bit field value in V_SCR, V and C cleared, X kept. */
static void bf_flags(struct VTrans *t, const struct HJInsn *in)
{
    if (in->need & HJF_NZVC)
        flags_logic(&t->e, V_SCR, 4);
}

/* The field of a memory bit field: the 40 bits from the byte at V_ADDR in
   V_RES (the first byte at bits 39..32), shifted left by the offset's bit
   in its byte, and its first 32 bits in V_SCR as a 32-bit value. */
static void bf_window(struct VEmit *e)
{
    v_alui(e, V_AND, V_SCR, V_SRC, 7u);
    v_ext64(e, 0, V_SCR, V_SCR);
    v_alu64(e, V_SHL, V_SCR, V_RES, V_SCR);
    v_alui64(e, V_SHR, V_SCR, V_SCR, 8);
    v_trunc(e, V_SCR, V_SCR);
}

static void emit_bf(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    uint16_t ext = in->mask;
    int dn = (ext >> 12) & 7;
    int do_reg = (ext >> 11) & 1, of = (ext >> 6) & 31;
    int dw_reg = (ext >> 5) & 1, wi = ext & 31;
    int modifies = in->op == BF_CHG || in->op == BF_CLR ||
                   in->op == BF_SET || in->op == BF_INS;
    VFix no5, no5w;

    if (in->dst.mode != EA_DN)
    {
        int areg = emit_address(t, &in->dst, 1);

        if (areg != V_ADDR)
            v_mov(e, V_ADDR, areg);
    }
    /* SRC: the offset; F1: the width, 1 to 32; F2: 32 - width */
    if (do_reg)
        v_mov(e, V_SRC, VD(of & 7));
    else
        v_movi(e, V_SRC, (uint32_t)of);
    if (dw_reg)
    {
        v_alui(e, V_SUB, V_F1, VD(wi & 7), 1);
        v_alui(e, V_AND, V_F1, V_F1, 31u);
        v_alui(e, V_ADD, V_F1, V_F1, 1);
    }
    else
        v_movi(e, V_F1, wi ? (uint32_t)wi : 32u);
    v_movi(e, V_F2, 32u);
    v_alu(e, V_SUB, V_F2, V_F2, V_F1);

    if (in->dst.mode == EA_DN)
    {
        int dy = VD(in->dst.reg);

        /* RES: Dy rotated so that the field starts at bit 31 */
        v_alu(e, V_SUB, V_SCR, V_ZERO, V_SRC);
        v_alu(e, V_ROR, V_RES, dy, V_SCR);
        if (in->op == BF_INS)
        {
            v_alu(e, V_SHL, V_SCR, VD(dn), V_F2);
            v_movi(e, V_F1, 0xFFFFFFFFu);
            v_alu(e, V_SHL, V_F1, V_F1, V_F2);
            v_alu(e, V_ANDN, V_RES, V_RES, V_F1);
            v_alu(e, V_OR, V_RES, V_RES, V_SCR);
            v_alu(e, V_ROR, dy, V_RES, V_SRC);
            bf_flags(t, in);
            return;
        }
        v_alu(e, V_SHR, V_SCR, V_RES, V_F2);
        v_alu(e, V_SHL, V_SCR, V_SCR, V_F2);
        switch (in->op)
        {
        case BF_TST:
            break;
        case BF_EXTU:
            v_alu(e, V_SHR, VD(dn), V_RES, V_F2);
            break;
        case BF_EXTS:
            v_alu(e, V_SAR, VD(dn), V_RES, V_F2);
            break;
        case BF_FFO:
        {
            VFix lo;

            v_clz(e, V_F2, V_SCR);
            lo = v_br(e, VC_LTU, V_F2, V_F1, 0);
            v_mov(e, V_F2, V_F1);
            v_patch(e, lo, v_pos(e));
            v_alu(e, V_ADD, VD(dn), V_SRC, V_F2);
            break;
        }
        default:
            v_movi(e, V_F1, 0xFFFFFFFFu);
            v_alu(e, V_SHL, V_F1, V_F1, V_F2);
            if (in->op == BF_CHG)
                v_alu(e, V_XOR, V_RES, V_RES, V_F1);
            else if (in->op == BF_CLR)
                v_alu(e, V_ANDN, V_RES, V_RES, V_F1);
            else
                v_alu(e, V_OR, V_RES, V_RES, V_F1);
            v_alu(e, V_ROR, dy, V_RES, V_SRC);
            break;
        }
        bf_flags(t, in);
        return;
    }

    /* memory: ADDR moves to the byte of the offset */
    v_alui(e, V_SAR, V_SCR, V_SRC, 3);
    v_alu(e, V_ADD, V_ADDR, V_ADDR, V_SCR);
    emit_access(t, SLOW_R32, V_ADDR);
    v_ext64(e, 0, V_RES, V_VAL);
    v_alui64(e, V_SHL, V_RES, V_RES, 8);
    if (!modifies)
    {
        v_alui(e, V_AND, V_SCR, V_SRC, 7u);
        v_alu(e, V_ADD, V_SCR, V_SCR, V_F1);
        no5 = v_bri(e, VC_LEU, V_SCR, 32, 0);
        v_alui(e, V_ADD, V_ADDR, V_ADDR, 4);
        emit_access(t, SLOW_R8, V_ADDR);
        v_alui(e, V_SUB, V_ADDR, V_ADDR, 4);
        v_ext64(e, 0, V_VAL, V_VAL);
        v_alu64(e, V_OR, V_RES, V_RES, V_VAL);
        v_patch(e, no5, v_pos(e));
    }
    v_movi(e, V_F2, 32u);
    v_alu(e, V_SUB, V_F2, V_F2, V_F1);

    if (in->op == BF_TST || in->op == BF_EXTU || in->op == BF_EXTS || in->op == BF_FFO)
    {
        bf_window(e);
        v_alu(e, V_SHR, V_SCR, V_SCR, V_F2);
        if (in->op == BF_EXTU)
            v_mov(e, VD(dn), V_SCR);
        v_alu(e, V_SHL, V_SCR, V_SCR, V_F2);
        if (in->op == BF_EXTS)
            v_alu(e, V_SAR, VD(dn), V_SCR, V_F2);
        else if (in->op == BF_FFO)
        {
            VFix lo;

            v_clz(e, V_F2, V_SCR);
            lo = v_br(e, VC_LTU, V_F2, V_F1, 0);
            v_mov(e, V_F2, V_F1);
            v_patch(e, lo, v_pos(e));
            v_alu(e, V_ADD, VD(dn), V_SRC, V_F2);
        }
        bf_flags(t, in);
        return;
    }

    /* SCR: the new field (BFINS) or the old one, at the top of 32 bits */
    if (in->op == BF_INS)
        v_alu(e, V_SHL, V_SCR, VD(dn), V_F2);
    else
    {
        bf_window(e);
        v_alu(e, V_SHR, V_SCR, V_SCR, V_F2);
        v_alu(e, V_SHL, V_SCR, V_SCR, V_F2);
    }
    if (in->need & HJF_NZVC)
    {
        bf_flags(t, in);
        v_movi(e, V_F2, 32u);
        v_alu(e, V_SUB, V_F2, V_F2, V_F1);
    }
    /* VAL: the mask of the field in the 40 bits of RES */
    v_movi(e, V_VAL, 0xFFFFFFFFu);
    v_alu(e, V_SHL, V_VAL, V_VAL, V_F2);
    v_ext64(e, 0, V_VAL, V_VAL);
    v_alui64(e, V_SHL, V_VAL, V_VAL, 8);
    v_alui(e, V_AND, V_F2, V_SRC, 7u);
    v_ext64(e, 0, V_F2, V_F2);
    v_alu64(e, V_SHR, V_VAL, V_VAL, V_F2);
    if (in->op == BF_CHG)
        v_alu64(e, V_XOR, V_RES, V_RES, V_VAL);
    else if (in->op == BF_CLR)
        v_alu64(e, V_ANDN, V_RES, V_RES, V_VAL);
    else if (in->op == BF_SET)
        v_alu64(e, V_OR, V_RES, V_RES, V_VAL);
    else
    {
        v_ext64(e, 0, V_SCR, V_SCR);
        v_alui64(e, V_SHL, V_SCR, V_SCR, 8);
        v_alu64(e, V_SHR, V_SCR, V_SCR, V_F2);
        v_alu64(e, V_ANDN, V_RES, V_RES, V_VAL);
        v_alu64(e, V_OR, V_RES, V_RES, V_SCR);
    }
    {
        struct VStub *s;

        v_alui64(e, V_SHR, V_VAL, V_RES, 8);
        v_trunc(e, V_VAL, V_VAL);
        s = emit_access(t, SLOW_W32, V_ADDR);
        if (s && t->can_yield)
        {
            s->yield_mode = HJ_YIELD_BF_W32;
            s->next_pc = in->next;
        }
    }
    v_alui(e, V_AND, V_SCR, V_SRC, 7u);
    v_alu(e, V_ADD, V_SCR, V_SCR, V_F1);
    no5w = v_bri(e, VC_LEU, V_SCR, 32, 1);
    v_alui(e, V_ADD, V_ADDR, V_ADDR, 4);
    /* Moira commits the leading longword before it reads or writes the
       fifth byte. A callback fault here must preserve that completed
       prefix. The trailing byte also contributes to the original field's
       Z flag (or the inserted field for BFINS). */
    emit_access(t, SLOW_R8, V_ADDR);
    v_alui(e, V_AND, V_SCR, V_SRC, 7u);
    v_alu(e, V_ADD, V_SCR, V_SCR, V_F1);
    v_movi(e, V_F2, 40u);
    v_alu(e, V_SUB, V_F2, V_F2, V_SCR);
    /* RES: the mask of the field in the fifth byte */
    v_movi(e, V_RES, 0xFFFFFFFFu);
    v_alu(e, V_SHL, V_RES, V_RES, V_F2);
    v_alui(e, V_AND, V_RES, V_RES, 255u);
    if (in->op == BF_INS)
    {
        v_alu(e, V_SHL, V_SCR, VD(dn), V_F2);
        v_alui(e, V_AND, V_SCR, V_SCR, 255u);
    }
    else
        v_alu(e, V_AND, V_SCR, V_VAL, V_RES);
    if (in->need & HJF_Z)
    {
        VFix zero = v_bri(e, VC_EQ, V_SCR, 0, 0);

        v_alui(e, V_AND, V_FLAGS, V_FLAGS, ~HJF_Z);
        v_patch(e, zero, v_pos(e));
    }
    if (in->op == BF_CHG)
        v_alu(e, V_XOR, V_VAL, V_VAL, V_RES);
    else if (in->op == BF_CLR)
        v_alu(e, V_ANDN, V_VAL, V_VAL, V_RES);
    else if (in->op == BF_SET)
        v_alu(e, V_OR, V_VAL, V_VAL, V_RES);
    else
    {
        v_alu(e, V_ANDN, V_VAL, V_VAL, V_RES);
        v_alu(e, V_OR, V_VAL, V_VAL, V_SCR);
    }
    emit_store(t, SLOW_W8, V_ADDR, NULL, 1);
    v_patch(e, no5w, v_pos(e));
}

static void emit_cas(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int areg = emit_address(t, &in->dst, in->size);
    int dc = VD(in->src.reg), du = VD(in->count);
    VFix ne, done;

    emit_access(t, read_kind(in->size), areg);
    v_mov(e, V_RES, V_VAL);
    emit_arith(e, 1, in->size, V_RES, dc, -1, in->need & HJF_NZVC);
    if (in->size == 4)
        ne = v_br(e, VC_NE, V_RES, dc, 0);
    else
    {
        v_ext(e, in->size == 1 ? V_ZX8 : V_ZX16, V_F2, dc);
        ne = v_br(e, VC_NE, V_RES, V_F2, 0);
    }
    v_mov(e, V_VAL, du);
    emit_store(t, write_kind(in->size), areg, &in->dst, in->size);
    done = v_jmp(e, 0);
    v_patch(e, ne, v_pos(e));
    v_insert(e, dc, V_RES, in->size);
    v_patch(e, done, v_pos(e));
    emit_post(t, &in->dst, in->size);
}

static void emit_movep(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int dx = VD(in->dst.reg), size = in->size, i;

    emit_add_const(e, V_ADDR, VA(in->src.reg), in->src.disp);
    if (in->op)
    {
        for (i = 0; i < size; i++)
        {
            int shift = 8 * (size - 1 - i);

            if (shift)
                v_alui(e, V_SHR, V_VAL, dx, (uint32_t)shift);
            else
                v_mov(e, V_VAL, dx);
            if (i + 1 < size)
            {
                emit_access(t, SLOW_W8, V_ADDR);
                v_alui(e, V_ADD, V_ADDR, V_ADDR, 2);
            }
            else
                emit_store(t, SLOW_W8, V_ADDR, NULL, 1);
        }
        return;
    }
    for (i = 0; i < size; i++)
    {
        int shift = 8 * (size - 1 - i);

        emit_access(t, SLOW_R8, V_ADDR);
        if (i == 0)
            v_alui(e, V_SHL, V_RES, V_VAL, (uint32_t)shift);
        else
        {
            v_alui(e, V_SHL, V_F1, V_VAL, (uint32_t)shift);
            v_alu(e, V_OR, V_RES, V_RES, V_F1);
        }
        if (i + 1 < size)
            v_alui(e, V_ADD, V_ADDR, V_ADDR, 2);
    }
    v_insert(e, dx, V_RES, size);
}

static void emit_shift(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int dn = VD(in->dst.reg), n = in->count;
    unsigned need = in->need;

    if (in->size == 4 && in->src.mode == EA_IMM && in->dst.mode == EA_DN &&
        in->op != SH_ASL && in->op != SH_ROXL && in->op != SH_ROXR)
    {
        /* F2: the last bit shifted out */
        switch (in->op)
        {
        case SH_LSL:
            if (need)
            {
                v_alui(e, V_SHR, V_F2, dn, (uint32_t)(32 - n));
                v_alui(e, V_AND, V_F2, V_F2, 1);
            }
            v_alui(e, V_SHL, dn, dn, (uint32_t)n);
            break;
        case SH_LSR:
        case SH_ASR:
            if (need)
            {
                v_alui(e, V_SHR, V_F2, dn, (uint32_t)(n - 1));
                v_alui(e, V_AND, V_F2, V_F2, 1);
            }
            v_alui(e, in->op == SH_LSR ? V_SHR : V_SAR, dn, dn, (uint32_t)n);
            break;
        case SH_ROL:
            v_alui(e, V_ROR, dn, dn, (uint32_t)(32 - n));
            if (need)
                v_alui(e, V_AND, V_F2, dn, 1);
            break;
        default:
            v_alui(e, V_ROR, dn, dn, (uint32_t)n);
            if (need)
                v_alui(e, V_SHR, V_F2, dn, 31);
            break;
        }
        if (need & HJF_NZVC)
        {
            v_alui(e, V_AND, V_FLAGS, V_FLAGS, HJF_X);
            v_setcc(e, VC_EQ, V_F1, dn, V_ZERO);
            flag_or(e, HJF_Z, V_F1);
            v_alui(e, V_SHR, V_F1, dn, 31);
            flag_or(e, HJF_N, V_F1);
            v_mov(e, V_F1, V_F2);
            flag_or(e, HJF_C, V_F1);
        }
        if ((need & HJF_X) && in->op != SH_ROL && in->op != SH_ROR)
            flag_put(e, HJF_X, V_F2);
        return;
    }
    {
        int w = 8 * in->size, areg = -1, v;
        VFix zero, again;
        unsigned loop_top;

        if (in->dst.mode == EA_DN)
        {
            if (in->size == 4)
                v_mov(e, V_RES, dn);
            else
                v_ext(e, in->size == 1 ? V_ZX8 : V_ZX16, V_RES, dn);
        }
        else
        {
            areg = emit_address(t, &in->dst, 2);
            emit_access(t, SLOW_R16, areg);
            v_ext(e, V_ZX16, V_RES, V_VAL);
        }
        if (in->src.mode == EA_IMM)
            v_movi(e, V_SRC, in->count);
        else
            v_alui(e, V_AND, V_SRC, VD(in->src.reg), 0x3Fu);
        /* F1: the last bit shifted out, X for the rotates through it */
        if (in->op == SH_ROXL || in->op == SH_ROXR)
        {
            v_alui(e, V_SHR, V_F1, V_FLAGS, 4);
            v_alui(e, V_AND, V_F1, V_F1, 1);
        }
        else
            v_movi(e, V_F1, 0);
        if (in->op == SH_ASL)
            v_movi(e, V_F2, 0);         /* F2: the bits that changed the sign */
        zero = v_bri(e, VC_EQ, V_SRC, 0, 0);
        loop_top = v_pos(e);
        switch (in->op)
        {
        case SH_LSL:
            v_alui(e, V_SHR, V_F1, V_RES, (uint32_t)(w - 1));
            v_alui(e, V_AND, V_F1, V_F1, 1);
            v_alui(e, V_SHL, V_RES, V_RES, 1);
            break;
        case SH_ASL:
            v_alui(e, V_SHR, V_F1, V_RES, (uint32_t)(w - 1));
            v_alui(e, V_AND, V_F1, V_F1, 1);
            v_alui(e, V_SHL, V_SCR, V_RES, 1);
            v_alu(e, V_XOR, V_SCR, V_RES, V_SCR);
            v_alu(e, V_OR, V_F2, V_F2, V_SCR);
            v_alui(e, V_SHL, V_RES, V_RES, 1);
            break;
        case SH_ROL:
            v_alui(e, V_SHR, V_F1, V_RES, (uint32_t)(w - 1));
            v_alui(e, V_AND, V_F1, V_F1, 1);
            v_alui(e, V_SHL, V_RES, V_RES, 1);
            v_alu(e, V_OR, V_RES, V_RES, V_F1);
            break;
        case SH_ROXL:
            v_mov(e, V_SCR, V_F1);
            v_alui(e, V_SHR, V_F1, V_RES, (uint32_t)(w - 1));
            v_alui(e, V_AND, V_F1, V_F1, 1);
            v_alui(e, V_SHL, V_RES, V_RES, 1);
            v_alu(e, V_OR, V_RES, V_RES, V_SCR);
            break;
        case SH_LSR:
            v_alui(e, V_AND, V_F1, V_RES, 1);
            v_alui(e, V_SHR, V_RES, V_RES, 1);
            break;
        case SH_ASR:
            v_alui(e, V_AND, V_F1, V_RES, 1);
            v_alui(e, V_SHR, V_SCR, V_RES, (uint32_t)(w - 1));
            v_alui(e, V_SHL, V_SCR, V_SCR, (uint32_t)(w - 1));
            v_alui(e, V_SHR, V_RES, V_RES, 1);
            v_alu(e, V_OR, V_RES, V_RES, V_SCR);
            break;
        case SH_ROR:
            v_alui(e, V_AND, V_F1, V_RES, 1);
            v_alui(e, V_SHR, V_RES, V_RES, 1);
            v_alui(e, V_SHL, V_SCR, V_F1, (uint32_t)(w - 1));
            v_alu(e, V_OR, V_RES, V_RES, V_SCR);
            break;
        default:
            v_mov(e, V_SCR, V_F1);
            v_alui(e, V_AND, V_F1, V_RES, 1);
            v_alui(e, V_SHR, V_RES, V_RES, 1);
            v_alui(e, V_SHL, V_SCR, V_SCR, (uint32_t)(w - 1));
            v_alu(e, V_OR, V_RES, V_RES, V_SCR);
            break;
        }
        v_alui(e, V_SUB, V_SRC, V_SRC, 1);
        again = v_bri(e, VC_NE, V_SRC, 0, 0);
        v_patch(e, again, loop_top);
        if ((need & HJF_X) && in->op != SH_ROL && in->op != SH_ROR)
        {
            v_mov(e, V_SCR, V_F1);
            flag_put(e, HJF_X, V_SCR);
        }
        v_patch(e, zero, v_pos(e));
        if (need & HJF_NZVC)
        {
            v = V_RES;
            if (in->size < 4)
            {
                v_alui(e, V_SHL, V_SCR, V_RES, (uint32_t)(32 - w));
                v = V_SCR;
            }
            v_alui(e, V_AND, V_FLAGS, V_FLAGS, HJF_X);
            flag_or(e, HJF_C, V_F1);
            if (in->op == SH_ASL)
            {
                v_alui(e, V_SHR, V_F2, V_F2, (uint32_t)(w - 1));
                v_alui(e, V_AND, V_F2, V_F2, 1);
                flag_or(e, HJF_V, V_F2);
            }
            flags_nz32(e, v);
        }
        if (in->dst.mode == EA_DN)
            v_insert(e, dn, V_RES, in->size);
        else
        {
            v_mov(e, V_VAL, V_RES);
            emit_store(t, SLOW_W16, areg, &in->dst, 2);
            emit_post(t, &in->dst, 2);
        }
    }
}

static void emit_movem(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int r, an = VA(in->src.reg), step = in->size;
    int rkind = read_kind(step), wkind = write_kind(step);

    if (in->count == 0 && in->src.mode == EA_PRE)
    {
        for (r = 15; r >= 0; r--)
            if (in->mask & (1u << r))
            {
                v_alui(e, V_SUB, an, an, (uint32_t)step);
                v_mov(e, V_VAL, r);
                if ((in->mask & ((1u << r) - 1u)) == 0)
                    emit_store(t, wkind, an, NULL, step);
                else
                    emit_access(t, wkind, an);
            }
        return;
    }
    if (in->count == 1 && in->src.mode == EA_POST)
    {
        for (r = 0; r < 16; r++)
            if (in->mask & (1u << r))
            {
                emit_access(t, rkind, an);
                v_alui(e, V_ADD, an, an, (uint32_t)step);
                if (step == 2)
                    v_ext(e, V_SX16, r, V_VAL);
                else
                    v_mov(e, r, V_VAL);
            }
        return;
    }
    v_mov(e, V_RES, emit_address(t, &in->src, step));
    for (r = 0; r < 16; r++)
        if (in->mask & (1u << r))
        {
            if (in->count == 0)
            {
                v_mov(e, V_VAL, r);
                if (r == 15 || (in->mask >> (r + 1)) == 0)
                    emit_store(t, wkind, V_RES, NULL, step);
                else
                    emit_access(t, wkind, V_RES);
            }
            else
            {
                emit_access(t, rkind, V_RES);
                if (step == 2)
                    v_ext(e, V_SX16, r, V_VAL);
                else
                    v_mov(e, r, V_VAL);
            }
            v_alui(e, V_ADD, V_RES, V_RES, (uint32_t)step);
        }
}

/* The flags from a 68k CCR in src. */
static void emit_ccr_to_flags(struct VEmit *e, int src)
{
    v_alui(e, V_AND, V_F1, src, 0x1C);
    v_alui(e, V_AND, V_F2, src, 1);
    v_alui(e, V_SHL, V_F2, V_F2, 1);
    v_alu(e, V_OR, V_F1, V_F1, V_F2);
    v_alui(e, V_SHR, V_F2, src, 1);
    v_alui(e, V_AND, V_F2, V_F2, 1);
    v_alu(e, V_OR, V_FLAGS, V_F1, V_F2);
}

static void emit_insn(struct VTrans *t, const struct HJInsn *in)
{
    struct VEmit *e = &t->e;
    int v, an, size = in->size;
    VFix br, br2;

    t->in = in;
    switch (in->kind)
    {
    case K_NOP:
        break;
    case K_MOVEQ:
        v_movi(e, VD(in->dst.reg), in->src.value);
        if (in->need)
            flags_const(e, in->src.value == 0 ? HJF_Z : (in->src.value >> 31) ? HJF_N : 0);
        break;
    case K_MOVE:
        if (in->src.mode == EA_IMM && in->dst.mode == EA_DN && size == 4)
        {
            v_movi(e, VD(in->dst.reg), in->src.value);
            if (in->need)
                flags_const(e, in->src.value == 0 ? HJF_Z : (in->src.value >> 31) ? HJF_N : 0);
            break;
        }
        v = emit_read(t, &in->src, size);
        if (in->src.mode == EA_AN && (in->dst.mode == EA_PRE || in->dst.mode == EA_POST) &&
            in->dst.reg == in->src.reg)
        {
            v_mov(e, V_SRC, v);
            v = V_SRC;
        }
        if (in->need)
            flags_logic(e, v, size);
        emit_write(t, &in->dst, size, v);
        break;
    case K_MOVEA:
        v = emit_read(t, &in->src, size);
        an = VA(in->dst.reg);
        if (size == 2)
            v_ext(e, V_SX16, an, v);
        else
            v_mov(e, an, v);
        break;
    case K_LEA:
        an = emit_address(t, &in->src, 4);
        if (an != VA(in->dst.reg))
            v_mov(e, VA(in->dst.reg), an);
        break;
    case K_PEA:
        an = emit_address(t, &in->src, 4);
        v_mov(e, V_RES, an);
        v_alui(e, V_SUB, VA(7), VA(7), 4);
        v_mov(e, V_VAL, V_RES);
        emit_store(t, SLOW_W32, VA(7), NULL, 4);
        break;
    case K_LINK:
    {
        struct VStub *s;

        v_alui(e, V_SUB, VA(7), VA(7), 4);
        v_mov(e, V_VAL, VA(in->dst.reg));
        s = emit_access(t, SLOW_W32, VA(7));
        if (s && t->can_yield)
        {
            s->yield_mode = HJ_YIELD_LINK;
            s->dst_reg = (int8_t)in->dst.reg;
            s->disp = in->src.disp;
            s->next_pc = in->next;
        }
        if (in->dst.reg != 7)
            v_mov(e, VA(in->dst.reg), VA(7));
        emit_add_const(e, VA(7), VA(7), in->src.disp);
        break;
    }
    case K_UNLK:
        if (in->dst.reg != 7)
            v_mov(e, VA(7), VA(in->dst.reg));
        emit_access(t, SLOW_R32, VA(7));
        if (in->dst.reg != 7)
            v_alui(e, V_ADD, VA(7), VA(7), 4);
        v_mov(e, VA(in->dst.reg), V_VAL);
        break;
    case K_EXG:
        if (in->src.reg != in->dst.reg)
        {
            v_mov(e, V_SCR, in->src.reg);
            v_mov(e, in->src.reg, in->dst.reg);
            v_mov(e, in->dst.reg, V_SCR);
        }
        break;
    case K_CMPM:
    {
        int ay = VA(in->src.reg), ax = VA(in->dst.reg);

        emit_access(t, read_kind(size), ay);
        v_alui(e, V_ADD, ay, ay, (uint32_t)step_of(size, in->src.reg));
        v_mov(e, V_SRC, V_VAL);
        emit_access(t, read_kind(size), ax);
        v_alui(e, V_ADD, ax, ax, (uint32_t)step_of(size, in->dst.reg));
        emit_alu(t, OP_CMP, size, V_VAL, V_SRC, -1, in->need);
        break;
    }
    case K_ALU:
        v = emit_read(t, &in->src, size);
        emit_alu(t, in->op, size, VD(in->dst.reg), v, VD(in->dst.reg), in->need);
        break;
    case K_ALUM:
        if (in->dst.mode == EA_DN)
            emit_alu(t, in->op, size, VD(in->dst.reg), VD(in->src.reg), VD(in->dst.reg), in->need);
        else
            emit_rmw(t, in, in->op, VD(in->src.reg));
        break;
    case K_ALUI:
        v_movi(e, V_SRC, in->src.value);
        if (in->dst.mode == EA_DN)
            emit_alu(t, in->op, size, VD(in->dst.reg), V_SRC, VD(in->dst.reg), in->need);
        else
            emit_rmw(t, in, in->op, V_SRC);
        break;
    case K_QUICK:
        if (in->dst.mode == EA_AN)
        {
            an = VA(in->dst.reg);
            v_alui(e, in->op == OP_SUB ? V_SUB : V_ADD, an, an, in->count);
            break;
        }
        v_movi(e, V_SRC, in->count);
        if (in->dst.mode == EA_DN)
            emit_alu(t, in->op, size, VD(in->dst.reg), V_SRC, VD(in->dst.reg), in->need);
        else
            emit_rmw(t, in, in->op, V_SRC);
        break;
    case K_ADDX:
        emit_addx(t, in);
        break;
    case K_MULW:
        v = emit_read(t, &in->src, 2);
        an = VD(in->dst.reg);
        v_ext(e, in->op ? V_SX16 : V_ZX16, V_SCR, v);
        v_ext(e, in->op ? V_SX16 : V_ZX16, V_F1, an);
        v_alu(e, V_MUL, an, V_SCR, V_F1);
        if (in->need)
            flags_logic(e, an, 4);
        break;
    case K_MULL:
        emit_mull(t, in);
        break;
    case K_DIVW:
        emit_divw(t, in);
        break;
    case K_DIVL:
        emit_divl(t, in);
        break;
    case K_BIT:
        emit_bit(t, in);
        break;
    case K_BF:
        emit_bf(t, in);
        break;
    case K_CAS:
        emit_cas(t, in);
        break;
    case K_MOVEP:
        emit_movep(t, in);
        break;
    case K_TAS:
        if (in->dst.mode == EA_DN)
        {
            int dn = VD(in->dst.reg);

            if (in->need)
                flags_logic(e, dn, 1);
            v_alui(e, V_OR, dn, dn, 0x80u);
            break;
        }
        an = emit_address(t, &in->dst, 1);
        emit_access(t, SLOW_R8, an);
        if (in->need)
            flags_logic(e, V_VAL, 1);
        v_alui(e, V_OR, V_VAL, V_VAL, 0x80u);
        emit_store(t, SLOW_W8, an, &in->dst, 1);
        emit_post(t, &in->dst, 1);
        break;
    case K_ALUA:
        v = emit_read(t, &in->src, size);
        if (size == 2)
        {
            v_ext(e, V_SX16, V_SRC, v);
            v = V_SRC;
        }
        an = VA(in->dst.reg);
        if (in->op == OP_CMP)
            emit_arith(e, 1, 4, an, v, -1, in->need & HJF_NZVC);
        else
            v_alu(e, in->op == OP_SUB ? V_SUB : V_ADD, an, an, v);
        break;
    case K_CLR:
        if (in->dst.mode == EA_DN)
        {
            int dn = VD(in->dst.reg);

            if (size == 4)
                v_movi(e, dn, 0);
            else
                v_insert(e, dn, V_ZERO, size);
        }
        else
            emit_write(t, &in->dst, size, V_ZERO);
        if (in->need)
            flags_const(e, HJF_Z);
        break;
    case K_TST:
        v = emit_read(t, &in->dst, size);
        if (in->need)
            flags_logic(e, v, size);
        break;
    case K_NEG:
    case K_NOT:
    {
        int dn = in->dst.mode == EA_DN ? VD(in->dst.reg) : -1;
        int areg = -1, val;

        if (dn < 0)
        {
            areg = emit_address(t, &in->dst, size);
            emit_access(t, read_kind(size), areg);
            val = V_VAL;
        }
        else
            val = dn;
        if (in->kind == K_NEG)
            emit_alu(t, OP_SUB, size, V_ZERO, val, dn < 0 ? V_RES : dn, in->need);
        else
        {
            v_alui(e, V_XOR, V_SCR, val, 0xFFFFFFFFu);
            if (in->need)
                flags_logic(e, V_SCR, size);
            v_insert(e, dn < 0 ? V_RES : dn, V_SCR, dn < 0 ? 4 : size);
        }
        if (dn < 0)
        {
            v_mov(e, V_VAL, V_RES);
            emit_store(t, write_kind(size), areg, &in->dst, size);
            emit_post(t, &in->dst, size);
        }
        break;
    }
    case K_SWAP:
        v_alui(e, V_ROR, VD(in->dst.reg), VD(in->dst.reg), 16);
        if (in->need)
            flags_logic(e, VD(in->dst.reg), 4);
        break;
    case K_EXTW:
        v_ext(e, V_SX8, V_SCR, VD(in->dst.reg));
        v_insert(e, VD(in->dst.reg), V_SCR, 2);
        if (in->need)
            flags_logic(e, V_SCR, 4);
        break;
    case K_EXTL:
        v_ext(e, V_SX16, VD(in->dst.reg), VD(in->dst.reg));
        if (in->need)
            flags_logic(e, VD(in->dst.reg), 4);
        break;
    case K_EXTBL:
        v_ext(e, V_SX8, VD(in->dst.reg), VD(in->dst.reg));
        if (in->need)
            flags_logic(e, VD(in->dst.reg), 4);
        break;
    case K_SHIFT:
        emit_shift(t, in);
        break;
    case K_SCC:
        br = emit_cond_branch(e, in->cond);
        v_movi(e, V_RES, 0);
        br2 = v_jmp(e, 0);
        if (br != V_NO_FIX)
            v_patch(e, br, v_pos(e));
        v_movi(e, V_RES, 0xFF);
        v_patch(e, br2, v_pos(e));
        emit_write(t, &in->dst, 1, V_RES);
        break;
    case K_MOVEFROMSR:
    case K_MOVEFROMCCR:
        v_alui(e, V_AND, V_F1, V_FLAGS, 0x1C);
        v_alui(e, V_SHR, V_F2, V_FLAGS, 1);
        v_alui(e, V_AND, V_F2, V_F2, 1);
        v_alu(e, V_OR, V_F1, V_F1, V_F2);
        v_alui(e, V_AND, V_F2, V_FLAGS, 1);
        v_alui(e, V_SHL, V_F2, V_F2, 1);
        v_alu(e, V_OR, V_RES, V_F1, V_F2);
        if (in->kind == K_MOVEFROMSR)
        {
            v_ld_state(e, V_F2, ST_SRHI);
            v_alui(e, V_SHL, V_F2, V_F2, 8);
            v_alu(e, V_OR, V_RES, V_RES, V_F2);
        }
        emit_write(t, &in->dst, 2, V_RES);
        break;
    case K_MOVETOSR:
    case K_MOVETOCCR:
        v = emit_read(t, &in->src, 2);
        if (in->kind == K_MOVETOSR)
        {
            v_alui(e, V_SHR, V_F1, v, 8);
            v_alui(e, V_AND, V_F1, V_F1, 0xF7u);      /* no SR bit 11 */
            v_st_state(e, V_F1, ST_SRHI);
        }
        emit_ccr_to_flags(e, v);
        break;
    case K_LOGICSR:
    {
        int vop = in->op == OP_AND ? V_AND : in->op == OP_OR ? V_OR : V_XOR;
        uint32_t fmask = swap_cv(in->src.value & 0x1Fu);

        if (in->op == OP_AND)
            fmask |= ~0x1Fu;            /* the flags register holds nothing above them */
        v_alui(e, vop, V_FLAGS, V_FLAGS, fmask);
        if (size == 2)
        {
            uint32_t smask = (in->src.value >> 8) & 0xF7u;

            v_ld_state(e, V_F1, ST_SRHI);
            v_alui(e, vop, V_F1, V_F1, smask);
            v_alui(e, V_AND, V_F1, V_F1, 0xF7u);
            v_st_state(e, V_F1, ST_SRHI);
        }
        break;
    }
    case K_MOVEM:
        emit_movem(t, in);
        break;
    case K_BCC:
        if (in->cond == 0)
        {
            emit_exit_to(t, in->target);
            break;
        }
        br = emit_cond_branch(e, in->cond);
        emit_exit_to(t, in->next);
        if (br != V_NO_FIX)
        {
            v_patch(e, br, v_pos(e));
            emit_exit_to(t, in->target);
        }
        break;
    case K_BSR:
        emit_push(t, in->next);
        emit_exit_to(t, in->target);
        break;
    case K_DBCC:
    {
        int dn = VD(in->dst.reg);

        br = emit_cond_branch(e, in->cond);
        v_ext(e, V_ZX16, V_F2, dn);
        v_alui(e, V_SUB, V_F1, dn, 1);
        v_insert(e, dn, V_F1, 2);
        br2 = v_bri(e, VC_EQ, V_F2, 0, 0);
        emit_exit_to(t, in->target);
        if (br != V_NO_FIX)
            v_patch(e, br, v_pos(e));
        v_patch(e, br2, v_pos(e));
        emit_exit_to(t, in->next);
        break;
    }
    case K_JSR:
    case K_JMP:
        if (in->src.mode == EA_ABS || in->src.mode == EA_PCDISP)
        {
            if (in->kind == K_JSR)
                emit_push(t, in->next);
            emit_exit_to(t, in->src.value);
            break;
        }
        v_mov(e, V_RES, emit_address(t, &in->src, 4));
        if (in->kind == K_JSR)
            emit_push(t, in->next);
        v_mov(e, V_ADDR, V_RES);
        v_jmp_glue(e, t->g->lookup);
        break;
    case K_RTS:
        emit_access(t, SLOW_R32, VA(7));
        v_alui(e, V_ADD, VA(7), VA(7), 4);
        v_mov(e, V_ADDR, V_VAL);
        v_jmp_glue(e, t->g->lookup);
        break;
    case K_RTR:
        emit_access(t, SLOW_R16, VA(7));
        v_alui(e, V_ADD, VA(7), VA(7), 2);
        emit_ccr_to_flags(e, V_VAL);
        emit_access(t, SLOW_R32, VA(7));
        v_alui(e, V_ADD, VA(7), VA(7), 4);
        v_mov(e, V_ADDR, V_VAL);
        v_jmp_glue(e, t->g->lookup);
        break;
    case K_RTD:
        emit_access(t, SLOW_R32, VA(7));
        emit_add_const(e, VA(7), VA(7), 4 + in->src.disp);
        v_mov(e, V_ADDR, V_VAL);
        v_jmp_glue(e, t->g->lookup);
        break;
    case K_LINEA:
        emit_exit_reason(t, in->pc, HJ_EXIT_LINEA);
        break;
    default:
        emit_exit_reason(t, in->pc, HJ_EXIT_FAULT);
        break;
    }
}

/* ------------------------------------------------------------------
   The interface with the core (m68kjit_backend.h)
   ------------------------------------------------------------------ */

size_t hjb_trans_bytes(void)
{
    return sizeof(struct VTrans);
}

size_t hjb_block(void *trans, const struct HJGlue *g, const struct HJInsn *in, unsigned n,
                 uint32_t start, uint8_t *buf, size_t cap, uintptr_t origin)
{
    struct VTrans *t = trans;
    unsigned i;

    memset(&t->e, 0, sizeof(t->e));
    t->e.buf = buf;
    t->e.cap = (unsigned)cap;
    t->e.origin = origin;
    t->g = g;
    t->start = start;
    t->nstub = 0;
    for (i = 0; i < n; i++)
    {
        t->can_yield = (uint8_t)(i + 1 < n && in[i + 1].kind != K_LINEA &&
                                 in[i + 1].kind != K_FAULT);
        emit_insn(t, &in[i]);
    }
    if (!is_terminator(in[n - 1].kind))
        emit_exit_to(t, in[n - 1].next);
    emit_stubs(t);
    return t->e.bad ? 0 : t->e.n;
}
