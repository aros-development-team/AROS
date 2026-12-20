/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kjit against Moira, one instruction at a time.

    Each case is one instruction with random extension words, random data
    and address registers, a random CCR and random memory. Moira, set up as
    m68kemu.library sets it up (68LC040), executes it; the engine gets the
    same state through its interface and runs it. Then the two are
    compared: D0-D7, A0-A7, the PC, the status register and every byte of
    the memory.

    - Where Moira completes the instruction, the engine either completes it
      with the same result, or declines it with nothing changed. Declining
      is what the interface lets an engine do: the host then executes the
      instruction, here Moira.
    - Where Moira takes an exception or stops, the engine must not have
      executed anything.

    One exception to Moira as the reference: what the divisions leave in
    the flags, and the signed division of 0x80000000 by -1. See "where the
    reference is the manual" below.

    In random mode half the opcodes come from all words, half from the
    groups whose results are easy to get wrong: shifts and rotates, bit
    fields, ADDX, SUBX and NEGX, CAS and CAS2, the long multiplications and
    divisions, the word ones, MOVEP, the decimal instructions, the bit
    instructions, MOVEM, CHK and CMP2, Scc and DBcc.

    usage: m68kjit_moira_compare [cases [seed [examples [names]]]]
    It prints the counts and returns 0 when no case differs. Of the cases
    that differ it prints the first ones of each mnemonic (one, or as many
    as the third argument says) and their number by mnemonic. With a
    fourth argument it also counts by mnemonic the cases that are the same
    and the ones the engine declined.

    m68kjit_moira_compare --sweep [cases-per-word] visits every first word.
    A-line words must stop the engine without executing anything.
*/
#include <algorithm>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <string>

#include "Moira/Moira.cpp"
#include "Moira/MoiraDebugger.cpp"

extern "C" {
#include "m68kjit_intern.h"
}

using namespace moira;

#define ARENA   0x10000u        /* guest memory of both */
#define CODE    0x8000u         /* where the instruction is */
#define WORDS   6               /* the opcode and five words after it */
#define ALINE   0xA000u         /* what ends the engine's run after the instruction */

/* ---- random numbers: xorshift64*, the same sequence for a seed everywhere ---- */

static uint64_t rng_state;
static bool sweep;

static uint64_t rnd64(void)
{
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1DULL;
}

static uint32_t rnd(void) { return (uint32_t)(rnd64() >> 32); }

/* ---- the state both start from ---- */

struct Regs
{
    uint32_t d[8], a[8], pc;
    uint16_t sr;
};

static uint8_t image[ARENA];        /* the memory a case starts with */
static uint8_t refmem[ARENA];       /* Moira's */
static uint8_t engmem[ARENA];       /* the engine's */

static void fill_image(uint64_t seed)
{
    rng_state = seed;
    std::generate(std::begin(image), std::end(image),
                  [] { return static_cast<uint8_t>(rnd()); });
}

/* ---- the reference: Moira as m68kemu.library configures it ---- */

/* Moira divides in C. Its DIVS.L of 0x8000000000000000 by -1 overflows
   the C division, and on a host whose division traps on that (x86) the
   host stops it with SIGFPE: such a case is one Moira cannot give a result
   for here, and is not used. */
static sigjmp_buf host_trap_at;

static void on_host_trap(int sig)
{
    (void)sig;
    siglongjmp(host_trap_at, 1);
}

class Ref : public Moira
{
public:
    int exception = 0;      /* the vector of an exception taken by the last instruction, or 0 */
    bool host_trap = false; /* the host stopped the last instruction (SIGFPE) */

    uint8_t *ram = refmem;
    u8 read8(u32 addr) const override { return (addr < ARENA) ? ram[addr] : 0; }
    u16 read16(u32 addr) const override { return (u16)(read8(addr) << 8 | read8(addr + 1)); }
    void write8(u32 addr, u8 val) const override { if (addr < ARENA) ram[addr] = val; }
    void write16(u32 addr, u16 val) const override { write8(addr, (u8)(val >> 8)); write8(addr + 1, (u8)val); }
    void willExecute(M68kException exc, u16 vector) override { (void)exc; exception = vector ? vector : 255; }

    void start(void)
    {
        setModel(Model::M68LC040);
        reset();
        flags = 0;
    }

    /* Prime the queue once, even for a sequence. Stop on an exception
       or when the core leaves the running state. */
    bool step(const Regs &r, Regs &out, unsigned count = 1)
    {
        exception = 0;
        flags = 0;
        setSR(r.sr);
        flags = 0;
        for (int i = 0; i < 8; i++)
        {
            setD(i, r.d[i]);
            setA(i, r.a[i]);
        }
        setPC0(r.pc);
        setPC(r.pc);
        setIRD(read16(r.pc));
        setIRC(read16(r.pc + 2));
        host_trap = false;
        if (sigsetjmp(host_trap_at, 1))
        {
            host_trap = true;
            exception = 253;
        }
        else
        {
            try
            {
                for (unsigned i = 0; i < count && !exception && !flags; i++)
                    execute();
            }
            catch (...)
            {
                exception = 254;        /* Moira gave up on it (a double fault) */
                flags = 0;
            }
        }
        for (int i = 0; i < 8; i++)
        {
            out.d[i] = getD(i);
            out.a[i] = getA(i);
        }
        out.pc = getPC();
        out.sr = getSR();
        return !exception && !flags;
    }

    void text(char *str, u32 pc) { disassemble(str, pc); }
};

/* ---- the engine's host: memory outside the arena reads as 0 and takes no writes ---- */

static ULONG host_read(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG pc, ULONG *value)
{
    (void)host_domain; (void)host_cpu; (void)pc;
    ULONG hi = addr < ARENA ? engmem[addr] : 0;

    if (width == 1)
        *value = hi;
    else
    {
        ULONG next = addr + 1;

        *value = hi << 8 | (next < ARENA ? engmem[next] : 0);
    }
    return 0;
}

static ULONG host_write(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG value, ULONG pc)
{
    (void)host_domain; (void)host_cpu; (void)pc;
    if (width == 1)
    {
        if (addr < ARENA)
            engmem[addr] = (UBYTE)value;
    }
    else
    {
        ULONG next = addr + 1;

        if (addr < ARENA)
            engmem[addr] = (UBYTE)(value >> 8);
        if (next < ARENA)
            engmem[next] = (UBYTE)value;
    }
    return 0;
}

/* ---- the cases ---- */

static uint16_t pick_opcode(void)
{
    static const struct { uint16_t bits, free; } group[] =
    {
        { 0xE000, 0x0FFF },     /* shifts and rotates, registers and memory; bit fields */
        { 0xE8C0, 0x073F },     /* bit fields */
        { 0xD100, 0x0ECF },     /* ADDX */
        { 0x9100, 0x0ECF },     /* SUBX */
        { 0x4000, 0x00FF },     /* NEGX */
        { 0x08C0, 0x063F },     /* CAS */
        { 0x0CFC, 0x0200 },     /* CAS2 */
        { 0x4C00, 0x007F },     /* MULU.L, MULS.L, DIVU.L, DIVS.L */
        { 0xC0C0, 0x0F3F },     /* MULU.W, MULS.W */
        { 0x80C0, 0x0F3F },     /* DIVU.W, DIVS.W */
        { 0x0108, 0x0EC7 },     /* MOVEP */
        { 0xC100, 0x0E0F },     /* ABCD */
        { 0x8100, 0x0E0F },     /* SBCD */
        { 0x4800, 0x003F },     /* NBCD */
        { 0x8140, 0x0E8F },     /* PACK, UNPK */
        { 0x0100, 0x0EFF },     /* BTST, BCHG, BCLR, BSET by a register */
        { 0x0800, 0x00FF },     /* the same by a number */
        { 0x4880, 0x047F },     /* MOVEM, EXT */
        { 0x4100, 0x0EBF },     /* CHK, LEA */
        { 0x00C0, 0x063F },     /* CMP2, CHK2 */
        { 0x50C0, 0x0F3F },     /* Scc, DBcc, TRAPcc */
        { 0x4AC0, 0x003F },     /* TAS */
        { 0x4840, 0x003F },     /* SWAP, PEA */
        { 0x4E40, 0x003F },     /* TRAP, LINK, UNLK, MOVE USP, the 4E7x group */
    };
    const unsigned groups = sizeof(group) / sizeof(group[0]);
    uint32_t r = rnd();
    uint16_t op;

    do
    {
        if (r & 1)
            op = (uint16_t)(r >> 8);
        else
        {
            unsigned g = (r >> 1) % groups;

            op = (uint16_t)(group[g].bits | ((r >> 8) & group[g].free));
        }
        r = rnd();
    } while ((op & 0xF000) == 0xA000);      /* an A-line opcode is the host's by the interface */
    return op;
}

static uint32_t pick_data(void)
{
    uint32_t r = rnd();

    switch (r & 15)
    {
    case 0: return 0;
    case 1: return 0xFFFFFFFFu;
    case 2: return 0x80000000u;
    case 3: return 0x7FFFFFFFu;
    case 4: return rnd() & 63;                  /* a shift count, a bit number */
    case 5: return rnd() & 0xFFFF;
    case 6: return 0xFFFF0000u | (rnd() & 0xFFFF);
    case 7: return rnd() & 0xFF;
    case 8: return (uint32_t)1 << (rnd() & 31);
    default: return rnd();
    }
}

static void put16(uint8_t *mem, uint32_t at, uint16_t v)
{
    mem[at] = (uint8_t)(v >> 8);
    mem[at + 1] = (uint8_t)v;
}

/* Keep these division differences observable even in the shortest sweep. */
static void division_edges(Regs &r, uint16_t words[WORDS])
{
    if (words[0] == 0x80C1)        /* DIVU.W D1,D0: zero quotient */
    {
        r.d[0] = 0;
        r.d[1] |= 1;
    }
    if (words[0] == 0x4C41)        /* DIVS.L D1,Dr:D0: signed 32-bit overflow */
    {
        words[1] = 0x0800 | (words[1] & 7);
        r.d[0] = 0x80000000u;
        r.d[1] = 0xFFFFFFFFu;
    }
}

static void make_case(Regs &r, uint16_t words[WORDS], unsigned long n)
{
    int i;

    for (i = 0; i < 8; i++)
        r.d[i] = pick_data();
    for (i = 0; i < 7; i++)
    {
        r.a[i] = 0x1000u + (rnd() % 0xE000u);       /* inside the arena */
        if (rnd() & 7)
            r.a[i] &= ~1u;                          /* mostly even */
    }
    r.a[7] = (0xC000u + (rnd() % 0x2000u)) & ~1u;   /* the stack, always even */
    r.pc = CODE;
    r.sr = (uint16_t)(0x2700u | (rnd() & 0x1F));
    if (!sweep)
        words[0] = pick_opcode();
    for (i = 1; i < WORDS; i++)
        words[i] = (rnd() & 3) ? (uint16_t)rnd() : (uint16_t)(rnd() & 0x00FF);
    if (rnd() & 3)
    {
        /* most of the time, an extension word without the bits that the
           instruction reserves: with them set an engine may decline it */
        uint16_t op = words[0];

        if ((op & 0xFF80) == 0x4C00)                            /* MUL.L, DIV.L: 0 Dq s z 0000000 Dr */
            words[1] &= 0x7C07;
        else if ((op & 0xF8C0) == 0xE8C0)                       /* bit fields: 0 Dn o offset w width */
            words[1] &= 0x7FFF;
        else if ((op & 0xFDFF) == 0x0CFC)                       /* CAS2: two words, Rn 000 Du 000 Dc */
        {
            words[1] &= 0xF1C7;
            words[2] &= 0xF1C7;
        }
        else if ((op & 0xF9C0) == 0x08C0 && (op & 0x0600))      /* CAS: 0000000 Du 000 Dc */
            words[1] &= 0x01C7;
        else if ((op & 0xF9C0) == 0x00C0)                       /* CMP2, CHK2: Rn c 00000000000 */
            words[1] &= 0xF800;
    }
    if (sweep && n == 1)
        division_edges(r, words);
    /* some new memory around the registers and at random */
    for (i = 0; i < 64; i++)
        image[rnd() % ARENA] = (uint8_t)rnd();
    for (i = 0; i < WORDS; i++)
        put16(image, CODE + 2u * (uint32_t)i, words[i]);
}

/* ---- where the reference is the manual ---- */

/* Moira, built as m68kemu.library builds it (MOIRA_MIMIC_MUSASHI), departs
   from the 68040 in three things after DIVU.W and DIVS.W (divuMusashi()
   and divsMusashi() in MoiraALU_cpp.h):

   - it sets Z when the quotient is NOT zero and clears it when it is: it
     assigns the quotient to a flag that is a bool;
   - on overflow it leaves C as it was, where the processor clears it;
   - it takes 0x80000000 / -1 as a division that gives 0 with N, Z, V and C
     clear, where the processor reports the overflow it is and leaves the
     register alone.

   And after DIVU.L and DIVS.L (execDivlMusashi() in MoiraExec_cpp.h,
   divluMusashi() and divlsMusashi() in MoiraALU_cpp.h):

   - on overflow it leaves C as it was;
   - it takes 0x80000000 / -1 with a dividend of 32 bits as a division that
     gives 0x80000000 with no remainder, N set and V clear, where the
     processor reports the overflow.

   The engine follows the manual (M68000 Family Programmer's Reference
   Manual, DIVS and DIVU: Z set if the quotient is zero, C always cleared,
   operands unaffected on overflow), and on overflow it leaves N and Z as
   they were. So for the divisions the reference is worked out here, from
   the quotient that Moira gives. */
static bool word_division(uint16_t op) { return (op & 0xF0C0) == 0x80C0; }
static bool long_division(const uint16_t w[]) { return (w[0] & 0xFFC0) == 0x4C40; }

/* DIVU.L and DIVS.L. False where the case cannot be used: a dividend of
   0x80000000 whose divisor, in memory, is 1 or -1, which Moira's result
   does not tell apart. */
static bool manual_long_division(const uint16_t w[], const Regs &before, Regs &want, bool &changed)
{
    const uint16_t X = 0x10, N = 0x08, Z = 0x04, V = 0x02, C = 0x01;
    unsigned dq = (w[1] >> 12) & 7, dr = w[1] & 7;
    bool signed32 = (w[1] & 0x0C00) == 0x0800;

    changed = false;
    if (signed32 && before.d[dq] == 0x80000000u && want.d[dq] == 0x80000000u && (dr == dq || want.d[dr] == 0) &&
        !(want.sr & V))
    {
        if (w[0] & 0x38)
            return false;
        if (before.d[w[0] & 7] == 0xFFFFFFFFu)
        {
            want.d[dr] = before.d[dr];
            want.d[dq] = before.d[dq];
            want.sr = (uint16_t)((want.sr & ~0x1F) | (before.sr & (X | N | Z)) | V);
            changed = true;
        }
        return true;
    }
    if ((want.sr & V) && (want.sr & C))
    {
        want.sr &= (uint16_t)~C;
        changed = true;
    }
    return true;
}

static void manual_word_division(uint16_t op, const Regs &before, Regs &want)
{
    const uint16_t X = 0x10, N = 0x08, Z = 0x04, V = 0x02;
    unsigned dn = (op >> 9) & 7;
    bool is_signed = (op & 0x0100) != 0;
    uint16_t ccr;

    if (is_signed && before.d[dn] == 0x80000000u && want.d[dn] == 0)
    {
        /* only 0x80000000 / -1 leaves 0 in the register */
        want.d[dn] = before.d[dn];
        ccr = (uint16_t)((before.sr & (X | N | Z)) | V);
    }
    else if (want.sr & V)
        ccr = (uint16_t)((before.sr & (X | N | Z)) | V);
    else
    {
        uint16_t q = (uint16_t)want.d[dn];

        ccr = (uint16_t)((before.sr & X) | ((q & 0x8000) ? N : 0) | (q ? 0 : Z));
    }
    want.sr = (uint16_t)((want.sr & ~0x1F) | ccr);
}

/* ---- comparing ---- */

static unsigned long cases_run, same, declined, exceptions, discarded, differ, by_the_manual;
static unsigned long same_by_line[16], declined_by_line[16];
static unsigned long aline_stops, interpreter_diff, both_differ;
static std::map<std::string, unsigned long> differ_by_name;    /* by mnemonic */
static std::map<std::string, unsigned long> same_by_name, declined_by_name;
static bool by_name;                                           /* count those two as well */

static std::string mnemonic(const char *str)
{
    std::string name(str);
    size_t end = name.find(' ');

    if (end != std::string::npos)
        name.resize(end);
    return name;
}
static unsigned long show_each = 1;                            /* examples printed for each mnemonic */

static void show(const char *what, Ref &ref, const Regs &before, const Regs &want, const Regs &got,
                 const struct M68KEngExit &x, const uint16_t words[WORDS])
{
    char str[128];
    int i;

    memcpy(refmem, image, ARENA);
    ref.text(str, before.pc);
    if (++differ_by_name[mnemonic(str)] > show_each)
        return;
    printf("DIFFERS: %s\n  %04x %04x %04x %04x %04x %04x   %s\n", what, words[0], words[1], words[2], words[3], words[4],
           words[5], str);
    printf("  before  SR %04x", before.sr);
    for (i = 0; i < 8; i++)
        printf(" D%d %08x", i, before.d[i]);
    printf("\n                 ");
    for (i = 0; i < 8; i++)
        printf(" A%d %08x", i, before.a[i]);
    printf("\n  Moira   SR %04x PC %08x", want.sr, want.pc);
    for (i = 0; i < 8; i++)
        if (want.d[i] != before.d[i] || got.d[i] != before.d[i])
            printf(" D%d %08x", i, want.d[i]);
    for (i = 0; i < 8; i++)
        if (want.a[i] != before.a[i] || got.a[i] != before.a[i])
            printf(" A%d %08x", i, want.a[i]);
    printf("\n  engine  SR %04x PC %08x", got.sr, got.pc);
    for (i = 0; i < 8; i++)
        if (want.d[i] != before.d[i] || got.d[i] != before.d[i])
            printf(" D%d %08x", i, got.d[i]);
    for (i = 0; i < 8; i++)
        if (want.a[i] != before.a[i] || got.a[i] != before.a[i])
            printf(" A%d %08x", i, got.a[i]);
    printf("\n          exit reason %u, retired %u, vector %u, text \"%s\"\n", (unsigned)x.reason, (unsigned)x.retired,
           (unsigned)x.vector, x.text);
}

static bool same_regs(const Regs &a, const Regs &b)
{
    return memcmp(a.d, b.d, sizeof(a.d)) == 0 && memcmp(a.a, b.a, sizeof(a.a)) == 0 &&
           a.sr == b.sr && a.pc == b.pc;
}

/* Run the declined MOVES.W on Moira in the same RAM, then resume at
   the branch without invalidate. Only the first back edge compares. */
static bool fallback_patch(Ref &ref, const M68KEngOps *ops, const M68KEngDomain *domain,
                           M68KEngCPU *cpu)
{
    static const uint8_t code[] = {
        0x70, 0x01,                         // MOVEQ #1,D0
        0x51, 0xCA, 0xFF, 0xFC,             // DBF D2,start
        0x0E, 0x50, 0x18, 0x00,             // MOVES.W D1,(A0)
        0x60, 0xF4                          // BRA.S start
    };
    M68KEngExit x{};
    Regs in{}, out{};
    ULONG value = 0;

    memcpy(engmem + CODE, code, sizeof(code));
    x.size_of = sizeof(x);
    in.pc = CODE + 6;
    in.sr = M68KENG_SR_AT_CREATE;
    in.a[0] = CODE;
    in.d[1] = 0x7002;
    if (ops->set_reg(cpu, M68KENG_REG_PC, CODE) || ops->set_reg(cpu, M68KENG_REG_A0, CODE) ||
        ops->set_reg(cpu, M68KENG_REG_D0 + 1, in.d[1]) || ops->run(cpu, 16, &x) ||
        x.reason != M68KENG_STOP_UNSUPPORTED || x.pc != in.pc || x.retired != 2 ||
        ops->get_reg(cpu, M68KENG_REG_D0, &in.d[0]) || in.d[0] != 1 ||
        ops->get_reg(cpu, M68KENG_REG_D0 + 2, &in.d[2]))
        return false;
    ref.ram = engmem;
    bool ok = ref.step(in, out);
    ref.ram = refmem;
    if (!ok || out.pc != CODE + 10 || engmem[CODE + 1] != 2)
        return false;
    return !ops->set_reg(cpu, M68KENG_REG_PC, out.pc) && !ops->run(cpu, 5, &x) &&
           x.reason == M68KENG_STOP_BUDGET && x.retired == 5 && x.pc == CODE &&
           !ops->get_reg(cpu, M68KENG_REG_D0, &value) && value == 2 &&
           domain->epoch == 2 && domain->comparisons == 1;
}

struct Trial
{
    uint16_t words[WORDS] = {};
    Regs before = {}, want = {}, got = {};
    M68KEngExit x = {};
    bool completes = false, adjusted = false;

    bool aline() const { return (words[0] & 0xF000) == ALINE; }
    bool executed() const { return completes && x.retired != 0; }
};

/* Probe the next PC and, where possible, put the stop there and repeat. */
static bool reference_step(Ref &ref, const Regs &before, Regs &out)
{
    memcpy(refmem, image, ARENA);
    if (sweep)
        ref.reset();    /* no saved stack or control registers from another instruction */
    return ref.step(before, out);
}

static bool reference(Ref &ref, Trial &t)
{
    if (t.aline())
        return true;
    t.completes = reference_step(ref, t.before, t.want);
    if (ref.host_trap)
        return false;
    if (!t.completes)
        return true;
    uint32_t next = t.want.pc;
    if (!(next & 1) && next < ARENA - 1)
    {
        put16(image, next, ALINE);
        if (!reference_step(ref, t.before, t.want) || t.want.pc != next)
            return false;
    }

    Regs raw = t.want;
    if (word_division(t.words[0]))
    {
        manual_word_division(t.words[0], t.before, t.want);
        by_the_manual++;
    }
    else if (long_division(t.words))
    {
        bool changed;
        if (!manual_long_division(t.words, t.before, t.want, changed))
            return false;
        if (changed)
            by_the_manual++;
    }
    else
        return true;
    t.adjusted = !same_regs(raw, t.want);
    return true;
}

static bool run_engine(const M68KEngOps *ops, M68KEngDomain *domain, M68KEngCPU *cpu, Trial &t,
                       ULONG budget = 1)
{
    memcpy(engmem, image, ARENA);
    ops->invalidate(domain, 0, M68KENG_INVALIDATE_ALL);
    for (unsigned i = 0; i < 8; i++)
    {
        ops->set_reg(cpu, M68KENG_REG_D0 + i, t.before.d[i]);
        ops->set_reg(cpu, M68KENG_REG_A0 + i, t.before.a[i]);
    }
    ops->set_reg(cpu, M68KENG_REG_SR, t.before.sr);
    ops->set_reg(cpu, M68KENG_REG_PC, t.before.pc);
    t.x.size_of = sizeof(t.x);
    bool ok = ops->run(cpu, budget, &t.x) == M68KENG_OK;
    ULONG v = 0;
    for (unsigned i = 0; i < 8; i++)
    {
        ops->get_reg(cpu, M68KENG_REG_D0 + i, &v);
        t.got.d[i] = v;
        ops->get_reg(cpu, M68KENG_REG_A0 + i, &v);
        t.got.a[i] = v;
    }
    ops->get_reg(cpu, M68KENG_REG_PC, &v);
    t.got.pc = v;
    ops->get_reg(cpu, M68KENG_REG_SR, &v);
    t.got.sr = static_cast<uint16_t>(v);
    return ok;
}

/* With MOVEQ in between, and with the ADD opcode already in IRC.
   In both cases Moira fetches the immediate after MOVE.W writes it. */
static bool running_patch(Ref &ref, const M68KEngOps *ops, M68KEngDomain *domain,
                          M68KEngCPU *cpu, bool gap)
{
    Trial t{};
    uint32_t at = CODE;
    auto emit = [&](uint16_t word) {
        put16(image, at, word);
        at += 2;
    };

    emit(0x41FA); emit(gap ? 10 : 8);        // LEA .p+2(PC),A0
    emit(0x5241);                            // ADDQ.W #1,D1
    emit(0x3081);                            // MOVE.W D1,(A0)
    if (gap)
        emit(0x7800);                        // MOVEQ #0,D4
    emit(0xD47C); emit(0);                   // .p: ADD.W #0,D2
    emit(0x51CB); emit(gap ? 0xFFF0 : 0xFFF2); // DBF D3,start
    emit(ALINE);
    t.before.pc = CODE;
    t.before.sr = M68KENG_SR_AT_CREATE;
    t.before.d[3] = 3;
    unsigned count = gap ? 24 : 20;
    memcpy(refmem, image, ARENA);
    return ref.step(t.before, t.want, count) && t.want.d[2] == 10 && t.want.pc == at - 2 &&
           run_engine(ops, domain, cpu, t, 64) && t.x.reason == M68KENG_STOP_ALINE &&
           t.x.retired == count && t.x.pc == t.want.pc && same_regs(t.got, t.want) &&
           memcmp(engmem, refmem, ARENA) == 0;
}

static const char *difference(const Trial &t)
{
    const auto &x = t.x;
    if (t.aline() && (x.reason != M68KENG_STOP_ALINE || x.retired != 0 ||
                      x.pc != t.before.pc || x.opcode != t.words[0]))
        return "expected STOP_ALINE at the first word with zero retired";
    if (x.retired == 0)
    {
        if (memcmp(engmem, image, ARENA) != 0)
            return "the engine reports nothing executed, and memory changed";
        if (!same_regs(t.got, t.before) || x.reason == M68KENG_STOP_BUDGET ||
            x.reason == M68KENG_STOP_HOST || x.reason == M68KENG_STOP_FAULT)
            return "the engine reports nothing executed, and its registers or exit changed";
        return nullptr;
    }
    if (!t.completes)
        return "Moira takes an exception or stops, and the engine executed";
    if (x.retired != 1)
        return "expected one instruction retired";
    if (!same_regs(t.got, t.want))
        return "registers, PC or status register";
    if (memcmp(engmem, refmem, ARENA) != 0)
        return "memory";
    return nullptr;
}

static void show_registers(const Regs &want, const Regs &got)
{
    for (int i = 0; i < 8; i++)
    {
        if (want.d[i] != got.d[i])
            printf("  D%d %08x %08x\n", i, want.d[i], got.d[i]);
        if (want.a[i] != got.a[i])
            printf("  A%d %08x %08x\n", i, want.a[i], got.a[i]);
    }
    if (want.pc != got.pc)
        printf("  PC %08x %08x\n", want.pc, got.pc);
    if (want.sr != got.sr)
        printf("  SR %04x %04x\n", want.sr, got.sr);
    static const char *const flags[] = {
        "C", "V", "Z", "N", "X", "5", "6", "7", "I0", "I1", "I2", "11", "M", "S", "T0", "T1"
    };
    for (unsigned bit = 0; bit < 16; bit++)
        if ((want.sr ^ got.sr) & (1u << bit))
            printf("  SR.%s %u %u\n", flags[bit], (want.sr >> bit) & 1u, (got.sr >> bit) & 1u);
}

static void show_sweep(const Trial &t, unsigned long n, const char *why)
{
    printf("DIFFERENT word %04x case %lu: %s\n  bytes at PC:", t.words[0], n, why);
    /* Include even a MOVE with two full indexed operands, from the actual run image. */
    for (unsigned i = 0; i < 22; i++)
        printf(" %02x", image[CODE + i]);
    printf("\n  exit reason %u PC %08x opcode %04x retired %u vector %u\n",
           t.x.reason, t.x.pc, t.x.opcode, t.x.retired, t.x.vector);
    printf("  differences (expected, engine):\n");
    show_registers((t.executed()) ? t.want : t.before, t.got);
    const uint8_t *mem = (t.executed()) ? refmem : image;
    for (unsigned i = 0; i < ARENA; i++)
        if (mem[i] != engmem[i])
            printf("  memory[%04x] %02x %02x\n", i, mem[i], engmem[i]);
}

static void count_result(Ref &ref, const Trial &t)
{
    if (!t.completes)
    {
        exceptions++;
        if (t.aline())
            aline_stops++;
        return;
    }
    if (sweep && t.adjusted)
    {
        interpreter_diff++;
        return;
    }
    unsigned line = t.words[0] >> 12;
    if (t.x.retired)
    {
        same++;
        same_by_line[line]++;
    }
    else
    {
        declined++;
        declined_by_line[line]++;
    }
    if (by_name)
    {
        char str[128];
        memcpy(refmem, image, ARENA);
        ref.text(str, t.before.pc);
        auto &names = (t.x.retired) ? same_by_name : declined_by_name;
        names[mnemonic(str)]++;
    }
}

static void compare(Ref &ref, const M68KEngOps *ops, M68KEngDomain *domain, M68KEngCPU *cpu,
                    unsigned word, unsigned long n)
{
    Trial t{};
    if (sweep)
    {
        /* Nonzero prefix, first word, one-based case. Rebuild even the untouched bytes. */
        fill_image(0x6D68000000000000ULL | (uint64_t{word} << 32) | n);
        t.words[0] = static_cast<uint16_t>(word);
    }
    make_case(t.before, t.words, n);
    if (!reference(ref, t))
    {
        discarded++;
        return;
    }
    bool ok = run_engine(ops, domain, cpu, t);
    if (ok)
        cases_run++;
    const char *why = (ok) ? difference(t) : "run() refused the case";
    if (!why)
    {
        count_result(ref, t);
        return;
    }
    differ++;
    if (sweep)
    {
        if (t.adjusted)
            both_differ++;
        if (differ <= 5)
            show_sweep(t, n, why);
    }
    else if (!ok)
        printf("DIFFERS: run() refused case %lu\n", n);
    else
        show(why, ref, t.before, (t.completes) ? t.want : t.before, t.got, t.x, t.words);
}

static void sweep_summary()
{
    printf("translated and equal %lu, declined %lu, exceptions or stops %lu "
           "(interpreter %lu, required A-line stops %lu), discarded %lu, DIFFERENT %lu\n",
           same, declined, exceptions, exceptions - aline_stops, aline_stops, discarded, differ);
    printf("interpreter differs from expectation %lu\n", interpreter_diff);
    if (both_differ)
        printf("  including disagreements classified as DIFFERENT: %lu\n",
               interpreter_diff + both_differ);
    printf("line  translated  declined\n");
    for (unsigned i = 0; i < 16; i++)
        printf("  %X   %10lu  %8lu\n", i, same_by_line[i], declined_by_line[i]);
}

static void random_summary(uint64_t seed)
{
    printf("m68kjit against Moira, seed %016llx: %lu cases; %lu the same, "
           "%lu declined by the engine with nothing changed, "
           "%lu exceptions or stops that the engine did not execute either, "
           "%lu not usable, %lu differ\n",
           static_cast<unsigned long long>(seed), cases_run, same, declined, exceptions,
           discarded, differ);
    printf("  %lu divisions had their flags, or their overflow, from the manual, "
           "where Moira departs from it\n", by_the_manual);
    printf("  declined, by the first four bits of the opcode:");
    for (unsigned i = 0; i < 16; i++)
        if (declined_by_line[i])
            printf(" %X:%lu", i, declined_by_line[i]);
    printf("\n");
    if (differ)
    {
        printf("  differ, by mnemonic:");
        for (const auto &e : differ_by_name)
            printf(" %s:%lu", e.first.c_str(), e.second);
        printf("\n");
    }
    if (by_name)
    {
        printf("  the same, by mnemonic:");
        for (const auto &e : same_by_name)
            printf(" %s:%lu", e.first.c_str(), e.second);
        printf("\n  declined, by mnemonic:");
        for (const auto &e : declined_by_name)
            printf(" %s:%lu", e.first.c_str(), e.second);
        printf("\n");
    }
}

static unsigned long sweep_count(int argc, char **argv)
{
    if (argc == 2)
        return 2;
    if (argc != 3 || argv[2][0] < '0' || argv[2][0] > '9')
        return 0;
    char *end;
    unsigned long count = strtoul(argv[2], &end, 10);
    return (*end || count > UINT32_MAX) ? 0 : count;
}

static void run_cases(Ref &ref, const M68KEngOps *ops, M68KEngDomain *domain, M68KEngCPU *cpu,
                      unsigned long cases, uint64_t seed)
{
    if (sweep)
    {
        for (unsigned word = 0; word <= UINT16_MAX; word++)
            for (unsigned long n = 0; n < cases; n++)
                compare(ref, ops, domain, cpu, word, n + 1);
        sweep_summary();
    }
    else
    {
        for (unsigned long n = 0; n < cases; n++)
            compare(ref, ops, domain, cpu, 0, n);
        random_summary(seed);
    }
}

int main(int argc, char **argv)
{
    sweep = argc > 1 && strcmp(argv[1], "--sweep") == 0;
    unsigned long cases = (sweep) ? sweep_count(argc, argv)
                                  : ((argc > 1) ? strtoul(argv[1], NULL, 0) : 1000000ul);
    if (sweep && !cases)
    {
        fprintf(stderr, "usage: %s --sweep [positive cases per word]\n", argv[0]);
        return 1;
    }
    uint64_t seed = (!sweep && argc > 2) ? strtoull(argv[2], NULL, 0) : 0x6D36386B6A697421ULL;
    const struct M68KEngOps *ops = M68KJit_GetEngineTable(M68KENG_ABI_MAJOR);
    if (!ops || !mj_tr_runs())
    {
        printf("SKIP: translated code cannot run on this host\n");
        return 1;
    }
    signal(SIGFPE, on_host_trap);
    if (!seed)
        seed = 1;
    fill_image(seed);
    M68KEngHost host{};
    host.size_of = sizeof(host);
    host.abi_major = M68KENG_ABI_MAJOR;
    host.abi_minor = M68KENG_ABI_MINOR;
    host.read = host_read;
    host.write = host_write;
    M68KEngMap map{};
    map.size_of = sizeof(map);
    map.generation = 1;
    map.base = engmem;
    map.size = ARENA;
    M68KEngDomain *domain = nullptr;
    M68KEngCPU *cpu = nullptr;
    if (ops->domain_create(&host, NULL, &map, M68KENG_CAP_BASE, &domain) != M68KENG_OK ||
        ops->cpu_create(domain, NULL, &cpu) != M68KENG_OK)
    {
        printf("no domain or no CPU\n");
        return 1;
    }
    Ref ref;
    memcpy(refmem, image, ARENA);
    ref.start();
    if (!fallback_patch(ref, ops, domain, cpu))
    {
        printf("Moira fallback patch failed\n");
        ops->cpu_destroy(cpu);
        ops->domain_destroy(domain);
        return 1;
    }

    bool with_moveq = running_patch(ref, ops, domain, cpu, true);
    bool adjacent = running_patch(ref, ops, domain, cpu, false);
    if (!with_moveq || !adjacent)
    {
        if (!with_moveq)
            printf("Moira running patch failed with MOVEQ\n");
        if (!adjacent)
            printf("Moira running patch failed without MOVEQ\n");
        ops->cpu_destroy(cpu);
        ops->domain_destroy(domain);
        return 1;
    }
    fill_image(seed);   // restore the image and random sequence after the loops
    if (argc > 3)
        show_each = strtoul(argv[3], NULL, 0);
    by_name = argc > 4;
    run_cases(ref, ops, domain, cpu, cases, seed);
    ops->cpu_destroy(cpu);
    ops->domain_destroy(domain);
    return (differ) ? 1 : 0;
}
