/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Blitter DMA and graphics LVO regressions through the production bus callbacks.
*/
#include <bit>
#include <hardware/blit.h>
#define CHIPSET_BLITTER_BUS
#include "blitter_bus.inc"
#undef CHIPSET_BLITTER_BUS

static unsigned chipset_wakeups;
void m68k_chipset_wake_waiters(M68KEmuContext *) { ++chipset_wakeups; }

namespace reg
{
constexpr UWORD dma = 0x096, status = 0x002, irq = 0x01E, ena = 0x09A, req = 0x09C;
constexpr UWORD con0 = 0x040, con1 = 0x042, first = 0x044, last = 0x046;
constexpr UWORD a = 0x050, b = 0x04C, c = 0x048, d = 0x054;
constexpr UWORD amod = 0x064, bmod = 0x062, cmod = 0x060, dmod = 0x066;
constexpr UWORD adat = 0x074, bdat = 0x072, cdat = 0x070, ddat = 0x000;
constexpr UWORD size = 0x058, con0l = 0x05A, sizv = 0x05C, sizh = 0x05E;
}
constexpr UWORD busy = 0x4000, zero = 0x2000, master = 0x0200, blit_dma = 0x0040;
constexpr ULONG src = 0x18000, dst = 0x20000, gfx = 0x45000;

struct Fixture
{
    std::vector<UBYTE> mem;
    std::unique_ptr<M68KEmuContext> ctx;
    AROSMoira cpu;

    explicit Fixture(ULONG bytes = M68KEMU_CHIP_END + 128)
        : mem(bytes), ctx(std::make_unique<M68KEmuContext>()), cpu(ctx.get())
    {
        ctx->mem = mem.data();
        ctx->mem_size = mem.size();
        ctx->low_guard = TRUE;
        cpu.a6 = gfx;
        m68k_chipset_start(ctx.get());
        put(reg::first, 0xFFFF);
        put(reg::last, 0xFFFF);
    }

    ~Fixture() { m68k_chipset_close(ctx.get()); }
    void put(UWORD off, UWORD value) { cpu.write16(M68KEMU_CUSTOM_BASE + off, value); }
    UWORD get(UWORD off) const { return cpu.read16(M68KEMU_CUSTOM_BASE + off); }
    void ptr(UWORD off, ULONG value) { put(off, value >> 16); put(off + 2, value); }
    void start(unsigned words, unsigned rows) { put(reg::size, rows * 64 + words); }
    void word(ULONG addr, UWORD value) { m68k_write16(ctx.get(), addr, value); }
    UWORD word(ULONG addr) const { return m68k_read16(ctx.get(), addr); }
};

static UWORD truth(UBYTE table, UWORD a, UWORD b, UWORD c)
{
    UWORD out = 0;
    for (unsigned bit = 0; bit < 16; ++bit)
    {
        unsigned index = 4 * ((a >> bit) & 1) + 2 * ((b >> bit) & 1) + ((c >> bit) & 1);
        out |= ((table >> index) & 1) << bit;
    }
    return out;
}

static void copy_and_irq()
{
    Fixture f;
    constexpr ULONG interrupt = 0x26000, handler = 0x27000, data = 0x28000;
    m68k_write32(f.ctx.get(), interrupt + 14, data);
    m68k_write32(f.ctx.get(), interrupt + 18, handler);
    m68k_chipset_set_int_vector(f.ctx.get(), INTB_BLIT, interrupt);
    m68k_write32_raw(f.ctx.get(), (24 + 3) * 4, M68KEMU_IRQ_STUB);
    f.put(reg::ena, INTF_SETCLR | INTF_BLIT);
    f.put(reg::con0, 0x09F0);
    f.put(reg::amod, 2);
    f.put(reg::dmod, 4);
    f.ptr(reg::a, src);
    f.ptr(reg::d, dst);
    for (unsigned y = 0; y < 2; ++y)
    {
        for (unsigned x = 0; x < 4; ++x)
            f.word(src + y * 8 + x * 2, 0xABCD ^ (y * 0x7755) ^ x);
        for (unsigned x = 0; x < 5; ++x)
            f.word(dst + y * 10 + x * 2, 0x7777);
    }
    const unsigned before_blit = chipset_wakeups;
    f.start(3, 2);
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 0; x < 5; ++x)
            expect("copy and modulo", f.word(dst + y * 10 + x * 2),
                   x < 3 ? f.word(src + y * 8 + x * 2) : 0x7777);
    expect("nonzero result and idle", f.get(reg::status) & (busy | zero), 0);
    expect("BLTDDAT retains the final result", f.get(reg::ddat), f.word(src + 12));
    expect("completion request", f.get(reg::irq) & INTF_BLIT, INTF_BLIT);
    expect("completion notifies chipset waiters", chipset_wakeups, before_blit + 1);
    expect("BLIT IPL", m68k_chipset_poll_irq(f.ctx.get(), FALSE, 0), 3);
    expect("BLIT uses level 3 dispatcher",
           m68k_chipset_irq_vector(f.ctx.get(), 27, M68KEMU_IRQ_STUB), M68KEMU_IRQ_STUB);
    M68KIrqCall call{};
    expect("parked CPU sees an immediate BLIT deadline", m68k_chipset_wait_us(f.ctx.get(), 0, 0), 0);
    expect("parked CPU respects IPL", m68k_chipset_wait_irq(f.ctx.get(), 0, 3), 0);
    expect("parked CPU dispatches BLIT", m68k_chipset_wait_irq(f.ctx.get(), 0, 0), 3);
    expect("BLIT vector called", m68k_chipset_irq_next(f.ctx.get(), 3, 0, &call), TRUE);
    expect("BLIT vector code", call.code, handler);
    expect("BLIT vector data", call.data, data);
    expect("BLIT vector mask", call.mask, INTF_BLIT);
    expect("BLIT vector finished", m68k_chipset_irq_next(f.ctx.get(), 3, 0, &call), FALSE);
    expect("BLIT acknowledged", f.get(reg::irq) & INTF_BLIT, 0);
    f.word(dst + 20, 0xBEEF);
    f.put(reg::con0, 0x0100);
    f.start(1, 1);
    expect("D pointer also advanced", f.word(dst + 20), 0);
    expect("zero result and idle", f.get(reg::status) & (busy | zero), zero);
    f.put(reg::req, INTF_BLIT);
    f.word(dst + 22, 0xBEEF);
    f.put(reg::con0, 0x00FF);
    f.start(1, 1);
    expect("BZERO tracks minterm even without D", f.get(reg::status) & zero, 0);
    expect("BLTDDAT tracks minterm even without D", f.get(reg::ddat), 0xFFFF);
    expect("D disabled leaves memory alone", f.word(dst + 22), 0xBEEF);
}

static void all_minterms()
{
    Fixture f;
    constexpr UWORD a = 0xF0F0, b = 0xCCCC, c = 0xAAAA;
    f.word(src, a);
    f.word(src + 2, b);
    f.word(src + 4, c);
    f.put(reg::con0, 0x0F00);
    for (unsigned term = 0; term <= 255; ++term)
    {
        f.ptr(reg::a, src);
        f.ptr(reg::b, src + 2);
        f.ptr(reg::c, src + 4);
        f.ptr(reg::d, dst);
        f.put(reg::con0l, term);
        f.start(1, 1);
        expect("minterm truth table", f.word(dst), truth(term, a, b, c));
    }
    f.ptr(reg::d, dst);
    f.put(reg::con0, 0x0196);
    f.put(reg::adat, a);
    f.put(reg::bdat, b);
    f.put(reg::cdat, c);
    f.start(1, 1);
    expect("disabled channels read DAT", f.word(dst), truth(0x96, a, b, c));
}

static UWORD stream_slice(const std::array<UWORD, 4> &words, int pos, bool reverse)
{
    UWORD result = 0;
    for (int i = 0; i < 16; ++i)
    {
        int bit = pos + i;
        if (bit < 0)
            continue;
        unsigned in_word = reverse ? bit % 16 : 15 - bit % 16;
        unsigned out_word = reverse ? i : 15 - i;
        result |= ((words[bit / 16] >> in_word) & 1) << out_word;
    }
    return result;
}

static void shifts(bool reverse)
{
    Fixture f;
    constexpr std::array<UWORD, 4> a{0x9E7C, 0x8B51, 0xFE56, 0x2BBF};
    constexpr std::array<UWORD, 4> b{0x16D3, 0x83C9, 0xAC01, 0xB003};
    auto masked = a;
    for (unsigned i = 0; i < 4; ++i)
    {
        unsigned index = reverse ? 3 - i : i;
        f.word(src + index * 2, a[i]);
        f.word(src + 8 + index * 2, b[i]);
        masked[i] &= (i & 1) ? 0x7FFC : 0xF3FE;
    }
    f.ptr(reg::a, src + (reverse ? 6 : 0));
    f.ptr(reg::b, src + 8 + (reverse ? 6 : 0));
    f.ptr(reg::d, dst + (reverse ? 6 : 0));
    f.put(reg::first, 0xF3FE);
    f.put(reg::last, 0x7FFC);
    f.put(reg::con0, 0x5D3C);  // A xor B, with both shifters running.
    f.put(reg::con1, 0x9000 | (reverse ? 2 : 0));
    f.start(2, 2);
    for (int i = 0; i < 4; ++i)
    {
        unsigned index = reverse ? 3 - i : i;
        expect(reverse ? "descending shift" : "ascending shift", f.word(dst + index * 2),
               stream_slice(masked, 16 * i - 5, reverse) ^ stream_slice(b, 16 * i - 9, reverse));
    }
}

static void descending_copy()
{
    Fixture f;
    constexpr std::array<UWORD, 4> source{0xFFFF, 0xABCD, 0xCDEF, 0x8765};
    for (unsigned i = 0; i < source.size(); ++i)
        f.word(src + 2 * i, source[i]);
    f.ptr(reg::a, src + 6);
    f.ptr(reg::d, src + 10);
    f.put(reg::con0, 0x09F0);
    f.put(reg::con1, 2);
    f.start(4, 1);
    for (unsigned i = 0; i < source.size(); ++i)
        expect("overlapping descending copy", f.word(src + 4 + 2 * i), source[i]);
}

static void fills()
{
    constexpr std::array<ULONG, 2> edge{0x40010002, 0x0500A500};
    for (bool inclusive : {false, true})
        for (bool fci : {false, true})
        {
            Fixture f;
            for (unsigned y = 0; y < edge.size(); ++y)
                m68k_write32(f.ctx.get(), src + y * 4, edge[y]);
            f.ptr(reg::a, src + 6);
            f.ptr(reg::d, dst + 6);
            f.put(reg::con0, 0x09F0);
            f.put(reg::con1, 2 | (fci ? 4 : 0) | (inclusive ? 8 : 16));
            f.start(2, 2);
            for (unsigned y = 0; y < edge.size(); ++y)
            {
                ULONG expected = 0;
                for (unsigned bit = 0; bit < 32; ++bit)
                {
                    ULONG mask = 1u << bit;
                    bool inside = (std::popcount(edge[y] & (mask - 1)) % 2) != fci;
                    bool boundary = (edge[y] & mask) != 0;
                    if (inclusive ? inside || boundary : inside != boundary)
                        expected |= mask;
                }
                expect("fill parity across words and FCI per row", m68k_read32(f.ctx.get(), dst + y * 4), expected);
            }
        }
}

static void lines()
{
    constexpr unsigned pitch = 8, rows = 32;
    constexpr UWORD pattern = 0xC58D;
    constexpr unsigned b_shift = 3;
    for (bool x_major : {false, true})
        for (int x_dir : {-1, 1})
            for (int y_dir : {-1, 1})
                for (bool one_dot : {false, true})
                {
                    Fixture f;
                    constexpr int major = 11, minor = 4, y0 = 15;
                    int x0 = x_dir > 0 ? 31 : 32;
                    ULONG start = dst + y0 * pitch + (x0 / 16) * 2;
                    int initial_error = 4 * minor - 2 * major;
                    f.ptr(reg::a, (UWORD)initial_error);
                    f.ptr(reg::c, start);
                    f.ptr(reg::d, start);
                    f.put(reg::amod, 4 * (minor - major));
                    f.put(reg::bmod, 4 * minor);
                    f.put(reg::cmod, pitch);
                    f.put(reg::dmod, 0x100);
                    f.put(reg::adat, 0x8000);
                    f.put(reg::bdat, pattern);
                    f.put(reg::con0, ((x0 % 16) << 12) | 0x0BEA);
                    f.put(reg::con1, (b_shift << 12) | 0x41 | (one_dot ? 2 : 0) |
                        (x_major ? 16 : 0) | ((x_major ? x_dir : y_dir) < 0 ? 4 : 0) |
                        ((x_major ? y_dir : x_dir) < 0 ? 8 : 0));
                    std::array<UWORD, pitch * rows / 2> expected{};
                    for (unsigned i = 0; i < expected.size(); i += 13)
                        f.word(dst + 2 * i, expected[i] = 1);
                    int last_y = -1;
                    for (int i = 0; i <= major; ++i)
                    {
                        int projected = (2 * i * minor + major) / (2 * major);
                        int x = x0 + x_dir * (x_major ? i : projected);
                        int y = y0 + y_dir * (x_major ? projected : i);
                        if ((!one_dot || y != last_y) && ((pattern >> ((b_shift + 16 - i) % 16)) & 1))
                            expected[y * pitch / 2 + x / 16] |= 0x8000 >> (x % 16);
                        last_y = y;
                    }
                    f.start(2, major + 1);
                    for (unsigned i = 0; i < expected.size(); ++i)
                        expect("line octant, texture, and single dot", f.word(dst + 2 * i), expected[i]);
                }
}

static void size_and_bounds()
{
    Fixture f;
    f.put(reg::con0, 0x01FF);
    f.ptr(reg::d, dst);
    f.put(reg::sizv, 1025);
    expect("BLTSIZV does not start DMA", f.word(dst), 0);
    expect("BLTSIZV does not raise BLIT", f.get(reg::irq) & INTF_BLIT, 0);
    f.put(reg::sizh, 65);
    expect("ECS width and height", f.word(dst + (65 * 1025 - 1) * 2), 0xFFFF);
    expect("ECS end guard", f.word(dst + 65 * 1025 * 2), 0);
    f.ptr(reg::d, src);
    f.start(0, 1);
    expect("OCS zero width encodes 64", f.word(src + 63 * 2), 0xFFFF);
    expect("OCS end guard", f.word(src + 64 * 2), 0);

    f.ptr(reg::d, M68KEMU_CHIP_END - 2);
    f.word(M68KEMU_CHIP_END, 0x1234);
    f.start(2, 1);
    expect("last chip word", f.word(M68KEMU_CHIP_END - 2), 0xFFFF);
    expect("fast RAM stays out of destination DMA", f.word(M68KEMU_CHIP_END), 0x1234);
    f.put(reg::con0, 0x09F0);
    f.ptr(reg::a, M68KEMU_CHIP_END);
    f.ptr(reg::d, src);
    f.start(1, 1);
    expect("fast RAM source reads zero", f.word(src), 0);

    f.put(reg::con0, 0x01FF);
    f.ptr(reg::d, 0xFFFFFFFE);
    f.ctx->low_guard = FALSE;
    f.start(2, 1);
    expect("address increment does not alias into vectors", f.word(0), 0);
    f.ctx->low_guard = TRUE;
    f.ptr(reg::d, 0);
    f.start(1, 1);
    expect("DMA respects protected vectors", f.word(0), 0);

    Fixture short_mem(dst + 1);
    short_mem.put(reg::con0, 0x01FF);
    short_mem.ptr(reg::d, dst - 2);
    short_mem.start(2, 1);
    expect("last mapped word", short_mem.word(dst - 2), 0xFFFF);
    expect("no partial word past mapped end", short_mem.mem.back(), 0);
}

static void dma_gate()
{
    Fixture f;
    expect("Exec enables master and blitter DMA", f.get(reg::status) & (master | blit_dma), master | blit_dma);
    f.put(reg::dma, master | blit_dma);
    f.ptr(reg::d, dst);
    f.put(reg::con0, 0x01FF);
    M68KEmu_EngineWrite(nullptr, &f.cpu, M68KEMU_CUSTOM_BASE + reg::size, 2, 65, 0x4000);
    expect("DMA disabled leaves destination untouched", f.word(dst), 0);
    expect("DMA disabled leaves BBUSY set", f.get(reg::status) & busy, busy);
    expect("DMA disabled leaves BLIT clear", f.get(reg::irq) & INTF_BLIT, 0);
    f.put(reg::dma, INTF_SETCLR | blit_dma);
    expect("blitter enable needs the DMA master", f.word(dst), 0);
    f.put(reg::dma, INTF_SETCLR | master);
    expect("DMA enable completes the pending blit", f.word(dst), 0xFFFF);
    expect("BBUSY clears after DMA resumes", f.get(reg::status) & busy, 0);
    expect("BLIT is raised after DMA resumes", f.get(reg::irq) & INTF_BLIT, INTF_BLIT);
    f.cpu.write8(M68KEMU_CUSTOM_BASE + reg::con0l + 1, 0);
    f.start(1, 1);
    expect("byte write updates ECS minterm", f.get(reg::status) & zero, zero);
}

static unsigned native_blitter_calls, delays, releases, obtains, signals;
static void (*on_wait)();
static Fixture *wait_fixture;
static Task other_task;
static std::vector<ULONG> callback_order;
static constexpr ULONG node1 = 0x30000, node2 = 0x30100, node3 = 0x30200;
static constexpr ULONG code1 = 0x40000, code2 = 0x40010, code3 = 0x40020, cleanup = 0x40030;

// Native graphics stubs record an accidental call through the generated thunk.
static void OwnBlitter() { ++native_blitter_calls; }
static void DisownBlitter() { ++native_blitter_calls; }
static void WaitBlit() { ++native_blitter_calls; }
static void QBlit(APTR) { ++native_blitter_calls; }
static void QBSBlit(APTR) { ++native_blitter_calls; }

void m68k_gil_release(M68KEmuContext *) { ++releases; }

void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{
    m68k_gil_release(ctx);
}
void m68k_gil_obtain(M68KEmuContext *) { ++obtains; }
static void Signal(Task *task, ULONG mask)
{
    expect("owner handoff wakes waiter", task == &other_task, TRUE);
    expect("owner handoff uses emulator signal", mask, SIGF_M68KEMU);
    ++signals;
}
static ULONG Wait(ULONG mask)
{
    expect("contended owner waits on emulator signal", mask, SIGF_M68KEMU);
    if (!on_wait) std::abort();
    auto resume = on_wait;
    on_wait = nullptr;
    resume();
    return mask;
}
void m68k_delay_ticks(M68KEmuContext *ctx, ULONG ticks)
{
    expect("WaitBlit yields for paused DMA", ticks, 1);
    ++delays;
    m68k_chipset_write16(ctx, reg::dma, INTF_SETCLR | blit_dma);
}

static ULONG call68k(M68KEmuContext *ctx, AROSMoira *cpu, ULONG entry,
                      const ULONG regs[15], unsigned ipl, UWORD *return_sr);

#undef THUNK_A
#undef THUNK_D
#undef THUNK_PTR
#define THUNK_A(n) ((n) == 1 ? static_cast<AROSMoira *>(cpu)->a1 : static_cast<AROSMoira *>(cpu)->a6)
#define THUNK_D(n) (static_cast<AROSMoira *>(cpu)->d0)
#define THUNK_PTR(n) (m68k_to_host(ctx, THUNK_A(n)))
#include "blitter_slots.inc"

static IPTR graphics(Fixture &f, unsigned lvo, ULONG node = 0)
{
    f.cpu.a1 = node;
    for (const auto &slot : blitter_slots)
        if (slot.lvo == lvo)
            return slot.thunk(f.ctx.get(), &f.cpu);
    std::abort();
}

static ULONG call68k(M68KEmuContext *ctx, AROSMoira *cpu, ULONG entry,
                      const ULONG regs[15], unsigned ipl, UWORD *return_sr)
{
    expect("callback receives caller CPU", cpu != nullptr, TRUE);
    expect("callback IPL", ipl, cpu->sr == 0x2500 ? 5 : 3);
    expect("callback A0 custom base", regs[8], M68KEMU_CUSTOM_BASE);
    expect("callback A6 graphics base", regs[14], gfx);
    expect("callback A1 node", regs[9], entry == code3 ? node3 : entry == code2 ? node2 : node1);
    bool again = entry == code1 && (callback_order.empty() || callback_order.back() != code1);
    callback_order.push_back(entry);
    if (entry == code1)
    {
        cpu->write16(M68KEMU_CUSTOM_BASE + reg::size, 65);
        expect("queued callback completes register blit", m68k_read16(ctx, dst), 0xFFFF);
    }
    *return_sr = again ? 0 : 4;
    return again ? 0 : 1;   // Deliberately opposite to the continuation in Z.
}

static void node(Fixture &f, ULONG addr, ULONG next, ULONG entry, ULONG done = 0)
{
    m68k_write32(f.ctx.get(), addr, next);
    m68k_write32(f.ctx.get(), addr + 4, entry);
    f.mem[addr + 8] = done ? CLEANUP : 0;
    m68k_write32(f.ctx.get(), addr + 14, done);
}

static void queues()
{
    Fixture f;
    f.cpu.d0 = 0x87654321;
    expect("OwnBlitter preserves D0", graphics(f, 456), f.cpu.d0);
    f.put(reg::con0, 0x01FF);
    f.ptr(reg::d, dst);
    node(f, node1, node2, code1, cleanup);
    node(f, node2, 0, code2);
    node(f, node3, 0, code3);
    graphics(f, 276, node1);
    graphics(f, 294, node3);
    expect("owned blitter defers queue", callback_order.size(), 0);
    expect("WaitBlit preserves D0", graphics(f, 228), f.cpu.d0);
    expect("WaitBlit does not drain an owned queue", callback_order.size(), 0);

    wait_fixture = &f;
    on_wait = [] {
        m68kemu_host_task = &test_task;
        graphics(*wait_fixture, 462);
        m68kemu_host_task = &other_task;
    };
    m68kemu_host_task = &other_task;
    graphics(f, 456);
    expect("contended ownership releases the GIL", releases, 1);
    expect("contended ownership retakes the GIL", obtains, 1);
    expect("contended ownership signaled once", signals, 1);
    expect("beam queue, continuations, cleanup and next node", callback_order ==
           std::vector<ULONG>{code3, code1, code1, cleanup, code2}, TRUE);
    graphics(f, 462);
    m68kemu_host_task = &test_task;

    callback_order.clear();
    f.cpu.sr = 0x2500;
    graphics(f, 294, node3);
    expect("unowned beam queue runs immediately", callback_order == std::vector<ULONG>{code3}, TRUE);
    f.cpu.sr = 0;
    callback_order.clear();
    node(f, node1, node2, code1);
    node(f, node2, node1, code2);
    graphics(f, 276, node1);
    expect("cyclic guest list rejected as a unit", callback_order.size(), 0);
    node(f, node1, 0xFFFFFFFE, code1);
    graphics(f, 276, node1);
    expect("out-of-range link rejected as a unit", callback_order.size(), 0);
    node(f, node1, 0, M68KEMU_CUSTOM_BASE);
    graphics(f, 276, node1);
    expect("mapped I/O cannot be a callback", callback_order.size(), 0);

    f.put(reg::dma, blit_dma);
    f.ptr(reg::d, dst + 16);
    f.start(1, 1);
    graphics(f, 228);
    expect("WaitBlit waits once for DMA enable", delays, 1);
    expect("WaitBlit returns after destination update", f.word(dst + 16), 0xFFFF);
    expect("none of the five LVOs falls through to native graphics", native_blitter_calls, 0);
}

static void odd_vbr_wait_dispatch()
{
    Fixture f;
    constexpr ULONG interrupt = 0x26000, handler = 0x27000, data = 0x28000;
    constexpr ULONG vbr = 0x10000;
    constexpr ULONG slot3 = (24 + 3) * 4;
    m68k_write32(f.ctx.get(), interrupt + 14, data);
    m68k_write32(f.ctx.get(), interrupt + 18, handler);
    m68k_chipset_set_int_vector(f.ctx.get(), INTB_BLIT, interrupt);
    f.put(reg::ena, INTF_SETCLR | INTF_BLIT);
    f.put(reg::con0, 0x09F0);
    f.ptr(reg::a, src);
    f.ptr(reg::d, dst);
    f.start(1, 1);

    /* Odd VBR: Moira masks bit 0, so slot 27 is at vbr + 27 * 4. */
    m68k_write32(f.ctx.get(), vbr + slot3, M68KEMU_IRQ_STUB);
    m68k_write32(f.ctx.get(), vbr + slot3 + 4, 0);
    expect("odd VBR wait_us reads masked slot 27", m68k_chipset_wait_us(f.ctx.get(), vbr | 1, 0), 0);

    /* Shifted bytes one byte late spell M68KEMU_IRQ_STUB (0x00000140), while
       the true masked slot holds a program vector: must not claim ownership. */
    m68k_write32(f.ctx.get(), vbr + slot3, 0x11000001u);
    m68k_write32(f.ctx.get(), vbr + slot3 + 4, 0x40223344u);
    expect("odd VBR wait_us ignores unmasked shifted bytes",
           m68k_chipset_wait_us(f.ctx.get(), vbr | 1, 0), 0xFFFFFFFFu);
    expect("odd VBR wait_irq ignores unmasked shifted bytes",
           m68k_chipset_wait_irq(f.ctx.get(), vbr | 1, 0), 0);

    /* Odd VBR near end of RAM: masked slot 27 is the last 4 bytes [mem_size-4..mem_size-1];
       an unmasked read at mem_size - 3 would fall outside bounds. */
    const ULONG end_vbr = f.ctx->mem_size - slot3 - 3;
    m68k_write32(f.ctx.get(), f.ctx->mem_size - 4, M68KEMU_IRQ_STUB);
    expect("odd VBR at end-of-RAM boundary wait_us", m68k_chipset_wait_us(f.ctx.get(), end_vbr, 0), 0);
    expect("odd VBR at end-of-RAM boundary wait_irq", m68k_chipset_wait_irq(f.ctx.get(), end_vbr, 0), 3);
    M68KIrqCall call{};
    expect("odd VBR dispatched BLIT callback", m68k_chipset_irq_next(f.ctx.get(), 3, 0, &call), TRUE);
    expect("odd VBR BLIT callback finished", m68k_chipset_irq_next(f.ctx.get(), 3, 0, &call), FALSE);
}

int main()
{
    copy_and_irq();
    odd_vbr_wait_dispatch();
    all_minterms();
    shifts(false);
    shifts(true);
    descending_copy();
    fills();
    lines();
    size_and_bounds();
    dma_gate();
    queues();
    std::printf("Chipset blitter: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
