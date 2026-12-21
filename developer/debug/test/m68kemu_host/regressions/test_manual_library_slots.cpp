/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Focused host regression test for 68k manual-resident library slot
    reservation when rt_Init performs nested library additions or loads, slot
    release when rt_Init fails or returns an invalid base, and base - 6
    Open-slot containment in manual library loading and AddLibrary(). No AROS
    SDK or Moira checkout is required; this is not an AROS image test.
*/
#include "library_slots_fixture.h"

static unsigned cases, failed;
static void run(const char *name, const std::function<void()> &fn)
{
    ++cases;
    try
    {
        fn();
    }
    catch (const Failure &f)
    {
        ++failed;
        std::fprintf(stderr, "FAIL [%s]: %s\n", name, f.what.c_str());
    }
}

int main()
{
    static constexpr ULONG OUTER_INIT = 0x20000, INNER_INIT = 0x20100, FAIL_INIT = 0x20200, OK_INIT = 0x20300;
    const ULONG OUTER_BASE = 0x24000, OUTER_NAME = 0x24100;
    const ULONG NESTED_BASE = 0x25000, NESTED_NAME = 0x25100;
    const ULONG THIRD_BASE = 0x26000, THIRD_NAME = 0x26100;

    run("15/16 slots: nested AddLibrary during rt_Init cannot steal outer library slot", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "nested.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        UWORD seen_reserved = 0;
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            seen_reserved = c.reserved_m68klibs;
            CHECK(M68KEmu_AddLibrary(&c, NESTED_BASE) == NESTED_BASE, "nested AddLibrary returns lib in D0");
            CHECK(c.num_m68klibs == 15, "nested AddLibrary did not steal the reserved 16th slot");
            CHECK(m68k_library_find_base(&c, NESTED_BASE) == -1, "nested library was not recorded while table reserved");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 2);
        CHECK(seen_reserved == 1, "one slot was reserved while rt_Init ran");
        CHECK(got == OUTER_BASE, "outer manual library loaded");
        CHECK(ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer committed into slot 15 and released reservation");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "outer base recorded at index 15");
        CHECK(std::strcmp(ctx.m68klibs[15].name, "outer.library") == 0, "outer recorded under its name");
        CHECK(ctx.task.tail_pc == ctx.m68klibs[15].reopen && ctx.task.tail_d0 == 2, "outer reopen queued with version");
        CHECK(count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0, "exactly one reopen block kept, no leaks");
        CHECK(!has_log_substring(ctx, "no room to record after init"), "no post-init recording failure logged");
    });

    run("15/16 slots: nested manual LoadM68KLibrary during rt_Init is refused before nested init", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, INNER_INIT); });
        unsigned inner_calls = 0;
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            if (entry == INNER_INIT)
            {
                ++inner_calls;
                return NESTED_BASE;
            }
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer holds the 16th slot");
            ULONG nested = M68KEmu_LoadM68KLibrary(&c, "inner.library", 1);
            CHECK(nested == 0, "nested manual load refused while 15+1 == 16");
            CHECK(c.num_m68klibs == 15 && c.reserved_m68klibs == 1, "table and reservation preserved after nested refusal");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 1);
        CHECK(inner_calls == 0 && ctx.calls68k == 1, "nested rt_Init never ran");
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer succeeded into slot 15");
        CHECK(count_image_blocks(ctx) == 1 && count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0,
              "nested image freed cleanly; only outer image and reopen block remain");
    });

    run("15/16 slots: nested RTF_AUTOINIT load during rt_Init cannot steal reserved slot", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            ULONG nested = M68KEmu_LoadM68KLibrary(&c, "auto.library", 1);
            CHECK(nested == 0, "nested autoinit load refused while 15+1 == 16");
            CHECK(c.num_m68klibs == 15 && c.reserved_m68klibs == 1, "autoinit refusal left outer slot intact");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 3);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer committed at slot 15");
        CHECK(count_image_blocks(ctx) == 1 && count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0,
              "nested autoinit hunks freed; only outer image and reopen block remain");
    });

    run("15/16 slots: self-AddLibrary(OUTER_BASE) inside rt_Init still records outer once in slot 15", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "self.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            CHECK(M68KEmu_AddLibrary(&c, OUTER_BASE) == OUTER_BASE, "self AddLibrary returns base");
            CHECK(c.mem[OUTER_BASE + 8] == NT_LIBRARY, "AddLibrary marked ln_Type");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "self.library", 1);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer recorded in slot 15");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "single record for outer base");
        CHECK(count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0, "single reopen block kept, zero leaks");
    });

    run("14/16 slots: one nested AddLibrary fits alongside outer reservation, a second is refused", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "nested.library");
        prepare_library_struct(ctx, THIRD_BASE, THIRD_NAME, "third.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer reserved one slot");
            M68KEmu_AddLibrary(&c, NESTED_BASE);
            CHECK(c.num_m68klibs == 15 && m68k_library_find_base(&c, NESTED_BASE) == 14,
                  "first nested library recorded into unreserved slot 14");
            M68KEmu_AddLibrary(&c, THIRD_BASE);
            CHECK(c.num_m68klibs == 15 && m68k_library_find_base(&c, THIRD_BASE) == -1,
                  "second nested library refused because slot 15 is reserved for outer");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 1);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "both nested and outer recorded");
        CHECK(m68k_library_find_base(&ctx, NESTED_BASE) == 14 && m68k_library_find_base(&ctx, OUTER_BASE) == 15,
              "nested at 14 and outer at 15");
        CHECK(count_non_image_blocks(ctx) == 2 && ctx.bad_frees == 0, "two reopen blocks kept, zero leaks");
    });

    run("14/16 slots: depth-2 nested manual loads reserve two slots and block a third", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "inner.library");
        prepare_library_struct(ctx, THIRD_BASE, THIRD_NAME, "third.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, INNER_INIT); });
        UWORD max_reserved = 0;
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            if (c.reserved_m68klibs > max_reserved)
                max_reserved = c.reserved_m68klibs;
            if (entry == INNER_INIT)
            {
                CHECK(c.reserved_m68klibs == 2, "two slots reserved at depth 2");
                M68KEmu_AddLibrary(&c, THIRD_BASE);
                CHECK(c.num_m68klibs == 14 && m68k_library_find_base(&c, THIRD_BASE) == -1,
                      "third library blocked while 14 + 2 == 16");
                return NESTED_BASE;
            }
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            ULONG inner = M68KEmu_LoadM68KLibrary(&c, "inner.library", 1);
            CHECK(inner == NESTED_BASE && c.num_m68klibs == 15 && c.reserved_m68klibs == 1,
                  "inner committed at slot 14 leaving outer's reservation");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 1);
        CHECK(max_reserved == 2, "peak reservation reached 2");
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
              "both depth-2 libraries committed cleanly");
        CHECK(m68k_library_find_base(&ctx, NESTED_BASE) == 14 && m68k_library_find_base(&ctx, OUTER_BASE) == 15,
              "inner at 14 and outer at 15");
        CHECK(count_non_image_blocks(ctx) == 2 && ctx.bad_frees == 0, "two reopen blocks, zero leaks");
    });

    run("15/16 slots: failed rt_Init returning 0 releases reserved slot and heap blocks", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "after_fail.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(c.reserved_m68klibs == 1, "slot reserved during init");
            return entry == FAIL_INIT ? 0u : OUTER_BASE;
        };

        ULONG first = M68KEmu_LoadM68KLibrary(&ctx, "failing.library", 1);
        CHECK(first == 0 && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
              "failed init released reserved slot");
        CHECK(ctx.task.tail_pc == 0 && ctx.live.empty() && ctx.bad_frees == 0,
              "failed init freed hunks and reopen block with nothing queued");

        ULONG second = M68KEmu_LoadM68KLibrary(&ctx, "after_fail.library", 1);
        CHECK(second == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
              "subsequent library can use the released 16th slot");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "recorded in slot 15");
    });

    run("failed rt_Init rolls back library registrations made by the init", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "failing.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "nested.library");
        prefill_table(ctx, 13);
        const ULONG existing_base = ctx.m68klibs[12].base;
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG, const ULONG *) -> ULONG {
            M68KEmu_AddLibrary(&c, OUTER_BASE);
            M68KEmu_AddLibrary(&c, NESTED_BASE);
            CHECK(c.num_m68klibs == 15, "both registrations are visible during init");
            return 0;
        };

        CHECK(M68KEmu_LoadM68KLibrary(&ctx, "failing.library", 1) == 0, "init failure returned");
        CHECK(ctx.num_m68klibs == 13 && ctx.reserved_m68klibs == 0, "table count rolled back");
        CHECK(m68k_library_find_base(&ctx, existing_base) == 12, "earlier library remains registered");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == -1 &&
              m68k_library_find_base(&ctx, NESTED_BASE) == -1, "init registrations no longer visible");
        CHECK(ctx.task.tail_pc == 0 && ctx.bad_frees == 0, "failed init queues no reopen and frees no invalid block");

        M68KEmu_AddLibrary(&ctx, NESTED_BASE);
        CHECK(ctx.num_m68klibs == 14 && m68k_library_find_base(&ctx, NESTED_BASE) == 13,
              "new registration can use the first rolled-back slot");
    });

    run("15/16 slots: invalid rt_Init result (odd or outside containment) releases reserved slot", [&] {
        for (ULONG bad_base : {ULONG(OUTER_BASE + 1), ULONG(ARENA + 0x100)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prefill_table(ctx, 15);
            prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "after_invalid.library");
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
                CHECK(c.reserved_m68klibs == 1, "slot reserved during init");
                return entry == FAIL_INIT ? bad_base : OUTER_BASE;
            };

            ULONG first = M68KEmu_LoadM68KLibrary(&ctx, "invalid.library", 1);
            CHECK(first == 0 && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
                  "invalid init return released reserved slot");
            CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                  "reopen block freed cleanly with nothing queued");

            ULONG second = M68KEmu_LoadM68KLibrary(&ctx, "after_invalid.library", 1);
            CHECK(second == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
                  "subsequent library succeeded into released 16th slot");
            CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "recorded in slot 15");
        }
    });

    run("16/16 full table: manual, RTF_AUTOINIT, and AddLibrary all refuse cleanly", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 16);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "extra.library");

        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        CHECK(M68KEmu_LoadM68KLibrary(&ctx, "manual17.library", 1) == 0, "manual load refused at 16/16");
        CHECK(ctx.calls68k == 0 && ctx.live.empty() && ctx.bad_frees == 0, "manual init never ran and hunks freed");

        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        CHECK(M68KEmu_LoadM68KLibrary(&ctx, "auto17.library", 1) == 0, "autoinit load refused at 16/16");
        CHECK(ctx.task.tail_pc == 0 && ctx.live.empty() && ctx.bad_frees == 0, "autoinit hunks freed, nothing queued");

        CHECK(M68KEmu_AddLibrary(&ctx, OUTER_BASE) == OUTER_BASE, "AddLibrary still returns lib in D0");
        CHECK(ctx.mem[OUTER_BASE + 8] == NT_LIBRARY, "AddLibrary still marks ln_Type");
        CHECK(ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0 && ctx.live.empty(),
              "table unchanged and no reopen block allocated at 16/16");
    });

    run("open-slot containment: manual rt_Init returning base <= 6 is refused and releases slot", [&] {
        for (ULONG bad_base : {ULONG(2), ULONG(4), ULONG(6)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prefill_table(ctx, 15);
            prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "after_low.library");
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
                CHECK(c.reserved_m68klibs == 1, "slot reserved during init");
                return entry == FAIL_INIT ? bad_base : OUTER_BASE;
            };

            ULONG first = M68KEmu_LoadM68KLibrary(&ctx, "lowbase.library", 1);
            CHECK(first == 0 && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
                  "low base with out-of-containment Open slot refused and reservation released");
            CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                  "reopen block freed cleanly with nothing queued");
            CHECK(has_log_substring(ctx, "not a library in memory"), "invalid base logged");

            ULONG second = M68KEmu_LoadM68KLibrary(&ctx, "after_low.library", 1);
            CHECK(second == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
                  "subsequent valid library succeeded into released 16th slot");
            CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "valid library recorded in slot 15");
        }
    });

    run("open-slot containment: AddLibrary refuses base <= 6 without writing header or recording", [&] {
        for (ULONG bad_base : {ULONG(2), ULONG(4), ULONG(6)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            std::memcpy(ctx.mem + OUTER_NAME, "lowadd.library", sizeof("lowadd.library"));
            put32(ctx, bad_base + M68K_LIB_LNNAME, OUTER_NAME);
            ctx.mem[bad_base + 8] = 0x5A;
            ctx.mem[bad_base + 14] = 0xA5;

            ULONG ret = M68KEmu_AddLibrary(&ctx, bad_base);
            CHECK(ret == bad_base, "AddLibrary still returns lib in D0");
            CHECK(ctx.mem[bad_base + 8] == 0x5A && ctx.mem[bad_base + 14] == 0xA5,
                  "low-memory header bytes left untouched");
            CHECK(ctx.num_m68klibs == 0 && ctx.live.empty() && ctx.bad_frees == 0,
                  "nothing recorded and no reopen block allocated");
            CHECK(has_log_substring(ctx, "not a library in memory"), "AddLibrary rejection logged");
        }
    });

    run("open-slot containment: rt_Init calling AddLibrary(4 or 6) and returning it records nothing", [&] {
        for (ULONG bad_base : {ULONG(4), ULONG(6)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            std::memcpy(ctx.mem + OUTER_NAME, "selflow.library", sizeof("selflow.library"));
            put32(ctx, bad_base + M68K_LIB_LNNAME, OUTER_NAME);
            ctx.mem[bad_base + 8] = 0x33;
            ctx.mem[bad_base + 14] = 0x44;
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &c, ULONG, const ULONG *) -> ULONG {
                CHECK(M68KEmu_AddLibrary(&c, bad_base) == bad_base, "nested AddLibrary returns bad_base");
                CHECK(c.num_m68klibs == 0, "nested AddLibrary refused low base");
                return bad_base;
            };

            ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "selflow.library", 1);
            CHECK(got == 0 && ctx.num_m68klibs == 0 && ctx.reserved_m68klibs == 0,
                  "manual loader refused low base and released reservation");
            CHECK(ctx.mem[bad_base + 8] == 0x33 && ctx.mem[bad_base + 14] == 0x44,
                  "low-memory header bytes untouched across AddLibrary and manual init");
            CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                  "reopen block freed and nothing queued");
        }
    });

    run("open-slot containment: exact lower (6 vs 8) and upper (ARENA-34 vs ARENA-32) boundaries", [&] {
        static constexpr ULONG MIN_VALID_BASE = M68K_JT_SLOT_SIZE + 2;
        static constexpr ULONG MAX_VALID_BASE = ARENA - M68K_SIZEOF_LIBRARY;

        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, 6, OUTER_NAME, "base6.library");
            CHECK(M68KEmu_AddLibrary(&ctx, 6) == 6 && ctx.num_m68klibs == 0,
                  "AddLibrary refuses base 6 whose Open slot starts at 0");
            CHECK(M68KEmu_AddLibrary(&ctx, 7) == 7 && ctx.num_m68klibs == 0,
                  "AddLibrary refuses odd base 7");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, MIN_VALID_BASE, OUTER_NAME, "minbase.library");
            CHECK(M68KEmu_AddLibrary(&ctx, MIN_VALID_BASE) == MIN_VALID_BASE && ctx.num_m68klibs == 1,
                  "AddLibrary accepts minimum valid base 8");
            ULONG r = ctx.m68klibs[0].reopen;
            CHECK(ctx.m68klibs[0].base == MIN_VALID_BASE && m68k_read32(&ctx, r + 6) == MIN_VALID_BASE,
                  "reopen stub embeds base 8");
            CHECK(m68k_read16(&ctx, r + 16) == 0x4EAE && m68k_read16(&ctx, r + 18) == 0xFFFA,
                  "reopen stub emits jsr -6(a6)");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &, ULONG entry, const ULONG *) -> ULONG {
                return entry == FAIL_INIT ? ULONG(6) : MIN_VALID_BASE;
            };
            CHECK(M68KEmu_LoadM68KLibrary(&ctx, "base6manual.library", 1) == 0 && ctx.num_m68klibs == 0,
                  "manual loader refuses base 6 whose Open slot starts at 0");
            ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "minmanual.library", 1);
            CHECK(got == MIN_VALID_BASE && ctx.num_m68klibs == 1 && ctx.reserved_m68klibs == 0,
                  "manual loader accepts minimum valid base 8");
            CHECK(m68k_read32(&ctx, ctx.m68klibs[0].reopen + 6) == MIN_VALID_BASE,
                  "manual reopen stub embeds base 8");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, MAX_VALID_BASE, OUTER_NAME, "maxbase.library");
            CHECK(M68KEmu_AddLibrary(&ctx, MAX_VALID_BASE + 2) == MAX_VALID_BASE + 2 && ctx.num_m68klibs == 0,
                  "AddLibrary refuses base past arena end");
            CHECK(M68KEmu_AddLibrary(&ctx, 0xFFFFFFFEu) == 0xFFFFFFFEu && ctx.num_m68klibs == 0,
                  "AddLibrary refuses wraparound base");
            CHECK(M68KEmu_AddLibrary(&ctx, MAX_VALID_BASE) == MAX_VALID_BASE && ctx.num_m68klibs == 1,
                  "AddLibrary accepts exact upper boundary base");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            for (ULONG bad_hi : {ULONG(MAX_VALID_BASE + 2), ULONG(0xFFFFFFFEu)})
            {
                ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
                ctx.on_call68k = [&](M68KEmuContext &, ULONG, const ULONG *) -> ULONG { return bad_hi; };
                ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "hibad.library", 1);
                CHECK(got == 0 && ctx.num_m68klibs == 0 && ctx.reserved_m68klibs == 0,
                      "manual loader refuses upper out-of-bounds base");
                CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                      "reopen block freed for upper out-of-bounds base");
            }
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &, ULONG, const ULONG *) -> ULONG { return MAX_VALID_BASE; };
            ULONG ok = M68KEmu_LoadM68KLibrary(&ctx, "maxmanual.library", 1);
            CHECK(ok == MAX_VALID_BASE && ctx.num_m68klibs == 1 && ctx.reserved_m68klibs == 0,
                  "manual loader accepts exact upper boundary base");
        }
    });

    run("open-slot containment: AddLibrary with low_guard enabled rejects base <= 6 before writing", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        ctx.low_guard = true;
        for (ULONG bad_base : {ULONG(2), ULONG(4), ULONG(6)})
        {
            CHECK(M68KEmu_AddLibrary(&ctx, bad_base) == bad_base,
                  "AddLibrary returns bad_base without triggering low_guard trap");
            CHECK(ctx.num_m68klibs == 0 && ctx.live.empty() && ctx.bad_frees == 0,
                  "nothing recorded or allocated under low_guard");
        }
    });

    run("reopen allocation: wild out-of-containment heap return refused cleanly in manual load and AddLibrary", [&] {
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prefill_table(ctx, 15);
            ctx.wild_call = 2; /* call 1 places image hunk, call 2 is m68k_reopen_alloc */
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
            ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "wildmanual.library", 1);
            CHECK(got == 0 && ctx.calls68k == 0, "manual load refused before rt_Init on wild reopen alloc");
            CHECK(ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0, "table unchanged and no slot left reserved");
            CHECK(ctx.live.empty() && ctx.bad_frees == 0 && ctx.task.tail_pc == 0,
                  "image freed cleanly and wild pointer never passed to HeapFree");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "wildadd.library");
            ctx.wild_call = 1;
            CHECK(M68KEmu_AddLibrary(&ctx, OUTER_BASE) == OUTER_BASE, "AddLibrary still returns base in D0");
            CHECK(ctx.mem[OUTER_BASE + 8] == NT_LIBRARY, "AddLibrary still marks ln_Type");
            CHECK(ctx.num_m68klibs == 0 && ctx.reserved_m68klibs == 0 && ctx.live.empty() && ctx.bad_frees == 0,
                  "nothing recorded and wild reopen pointer never passed to HeapFree");
        }
    });

    run("14/16 slots: nested RTF_AUTOINIT fits once alongside reservation, second is refused without leak", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer holds one reserved slot");
            ULONG first = M68KEmu_LoadM68KLibrary(&c, "auto1.library", 1);
            CHECK(first != 0 && c.num_m68klibs == 15 && c.reserved_m68klibs == 1,
                  "first nested RTF_AUTOINIT fits into unreserved slot 14");
            CHECK(std::strcmp(c.m68klibs[14].name, "auto1.library") == 0, "auto1 recorded at slot 14");
            std::size_t live_after_first = c.live.size();
            ULONG second = M68KEmu_LoadM68KLibrary(&c, "auto2.library", 1);
            CHECK(second == 0 && c.num_m68klibs == 15 && c.reserved_m68klibs == 1,
                  "second nested RTF_AUTOINIT refused while 15 + 1 == 16");
            CHECK(c.live.size() == live_after_first && c.bad_frees == 0,
                  "refused nested RTF_AUTOINIT leaked no hunks or heap blocks");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 2);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
              "outer committed cleanly into reserved slot 15");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15 && std::strcmp(ctx.m68klibs[15].name, "outer.library") == 0,
              "outer recorded at slot 15 alongside auto1 at slot 14");
        CHECK(ctx.task.tail_pc == ctx.m68klibs[15].reopen && ctx.task.tail_d0 == 2 && ctx.bad_frees == 0,
              "outer reopen queued cleanly with zero bad frees");
    });

    run("14/16 slots: self-AddLibrary(OUTER_BASE) under distinct ln_Name deduplicates by base", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "alias.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer holds one reserved slot");
            CHECK(M68KEmu_AddLibrary(&c, OUTER_BASE) == OUTER_BASE, "self AddLibrary returns base");
            CHECK(c.num_m68klibs == 15 && m68k_library_find_base(&c, OUTER_BASE) == 14,
                  "self AddLibrary recorded base at slot 14 under ln_Name");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "diskname.library", 4);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
              "outer deduplicated by base without allocating a second table slot");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 14 && std::strcmp(ctx.m68klibs[14].name, "alias.library") == 0,
              "AddLibrary record retained under its ln_Name");
        CHECK(ctx.task.tail_pc == ctx.m68klibs[14].reopen && ctx.task.tail_d0 == 4,
              "outer queues the existing reopen stub with requested version");
        CHECK(count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0,
              "preallocated loader reopen block freed cleanly; single reopen block kept");
    });

    std::printf("m68kemu manual library slots: %u cases, %u checks, %u failed\n", cases, checks, failed);
    return failed ? 1 : 0;
}
