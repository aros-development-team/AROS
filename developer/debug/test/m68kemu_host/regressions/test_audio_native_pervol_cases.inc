/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

static UBYTE long_sample[4096];

static struct IOAudio long_write(struct AudioFixture *fixture, UBYTE mask, UWORD cycles)
{
    struct IOAudio audio = fixture_request(fixture, CMD_WRITE, mask, ADIOF_PERVOL);

    for (unsigned i = 0; i < sizeof(long_sample); i++)
        long_sample[i] = i % 31 + 1;
    audio.ioa_Data = long_sample;
    audio.ioa_Length = sizeof(long_sample);
    audio.ioa_Cycles = cycles;
    return audio;
}

static void test_linked_mix(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 1);
    struct IOAudio cycle = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    ULONG end = ref_frames(&write, 1);

    init_fixture(&fixture);
    write.ioa_Request.io_Flags |= ADIOF_WRITEMESSAGE;
    device_submit(&write);
    CHECK(GetMsg(&fixture.starts) == &write.ioa_WriteMsg && model.pending == 1);
    CHECK(model.queue[0]->ahir_Std.io_Length == AUDIO_PRIMER_FRAMES * sizeof(model.pcm[0]));
    device_submit(&cycle);
    advance_to(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES - 1);
    CHECK(model.sent == 1);
    advance_to(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES);
    CHECK(model.pending == 2 && model.sent == 2);
    advance_to(end - 1);
    CHECK(!CheckIO(&write.ioa_Request) && !CheckIO(&cycle.ioa_Request));
    advance_to(end);
    check_reply(&fixture.reply, &write, 0);
    check_reply(&fixture.reply, &cycle, 0);
    end_fixture();

    for (ULONG i = 0; i < AUDIO_PRIMER_FRAMES; i++)
        CHECK(model.pcm[i][0] == 0 && model.pcm[i][1] == 0);
    for (ULONG i = 0; i < end; i++)
        CHECK(output_sample(i, 0) == ref_sample(&write, i) && output_sample(i, 1) == 0);
    CHECK(output_sample(end, 0) == 0);
}

static void test_short_cycles(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio cycle = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio loop = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK);
    ULONG end = ref_frames(&write, 3);

    init_fixture(&fixture);
    loop.ioa_Length = 2;
    loop.ioa_Cycles = 0;
    device_submit(&write);
    device_submit(&loop);
    device_submit(&cycle);
    advance_to(ref_frames(&write, 1));
    check_reply(&fixture.reply, &cycle, 0);
    advance_to(end);
    check_reply(&fixture.reply, &write, 0);
    advance_to(5 * AUDIO_MIX_FRAMES);
    CHECK(!CheckIO(&loop.ioa_Request) && model.pending == 2);
    device_submit(&finish);
    check_reply(&fixture.reply, &loop, IOERR_ABORTED);
    end_fixture();

    UQUAD prefix = (UQUAD)write.ioa_Length * write.ioa_Cycles * AUDIO_MIX_RATE;

    for (ULONG i = 0; i < 5 * AUDIO_MIX_FRAMES; i++)
    {
        LONG expected = ref_sample(&write, i);

        if (i >= end)
        {
            ULONG index = ((UQUAD)i * ref_rate(loop.ioa_Period) - prefix) / AUDIO_MIX_RATE;

            expected = ref_level((BYTE)loop.ioa_Data[index % loop.ioa_Length], loop.ioa_Volume);
        }
        CHECK(output_sample(i, 0) == expected);
    }
}

static void test_live_pervol(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 1);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, 0);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 1, IOF_QUICK);
    const ULONG first = 70, second = 260, cut = 400;
    const UWORD period = 150, clamped = AUDIO_MIN_PERIOD - 1;
    const UWORD volume = 40, max_volume = 64;

    init_fixture(&fixture);
    device_submit(&write);
    advance_to(first);
    pervol.ioa_Period = period;
    pervol.ioa_Volume = volume;
    device_submit(&pervol);
    check_reply(&fixture.reply, &pervol, 0);
    advance_to(second);
    pervol.ioa_Period = clamped;
    pervol.ioa_Volume = max_volume + 1;
    device_submit(&pervol);
    check_reply(&fixture.reply, &pervol, 0);
    advance_to(cut);
    device_submit(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    CHECK(!model.aborts && GetMsg(&fixture.reply) == NULL);
    end_fixture();

    ULONG phase = 0;

    for (ULONG i = 0; i < cut; i++)
    {
        UWORD current_volume = (i < first) ? write.ioa_Volume
                                           : ((i < second) ? volume : max_volume);
        UWORD current_period = (i < first) ? write.ioa_Period : ((i < second) ? period : clamped);
        BYTE sample = (BYTE)long_sample[phase / AUDIO_MIX_RATE];

        CHECK(output_sample(i, 0) == ref_level(sample, current_volume));
        phase += ref_rate(current_period);
    }
    CHECK(output_sample(cut, 0) == 0);
}

static void test_synccycle_output(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 3);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio cycle = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio queued = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio now = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK);
    ULONG first = ref_frames(&write, 1);
    EUNIT *unit = &init_fixture(&fixture)->et_units[0];

    pervol.ioa_Period = 150;
    pervol.ioa_Volume = 40;
    device_submit(&write);
    device_submit(&pervol);
    device_submit(&cycle);
    device_submit(&queued);
    device_submit(&finish);
    advance_to(first - 1);
    CHECK(!CheckIO(&cycle.ioa_Request) && unit->eu_volume == write.ioa_Volume);
    advance_to(first);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    check_reply(&fixture.reply, &cycle, 0);
    CHECK(unit->eu_usingme == &queued && !model.aborts);
    device_submit(&now);
    check_reply(&fixture.reply, &queued, IOERR_ABORTED);
    end_fixture();
    CHECK(output_sample(first - 1, 0) == ref_sample(&write, first - 1));
    CHECK(output_sample(first, 0) == 0);
}

static void test_synccycle_pervol(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 2);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    ULONG end = ref_frames(&write, 1), suffix = 24;

    init_fixture(&fixture);
    pervol.ioa_Volume = 40;
    pervol.ioa_Period = 150;
    device_submit(&write);
    device_submit(&pervol);
    device_submit(&wait);
    advance_to(end);
    check_reply(&fixture.reply, &wait, 0);
    advance_to(end + suffix);
    audio_ABORTIO(&write);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    end_fixture();
    CHECK(output_sample(end - 1, 0) == ref_sample(&write, end - 1));
    for (ULONG i = 0; i < suffix; i++)
    {
        ULONG index = i * ref_rate(pervol.ioa_Period) / AUDIO_MIX_RATE;

        CHECK(output_sample(end + i, 0) == ref_level((BYTE)long_sample[index], pervol.ioa_Volume));
    }
}

static void test_period_change_at_boundary(BOOL sync)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio *last = (sync) ? &write : &next;
    ETASK *eta = init_fixture(&fixture);
    ULONG end, slow_cycle, first_sample;

    write.ioa_Length = next.ioa_Length = 2;
    write.ioa_Cycles = (sync) ? 2 : 1;
    next.ioa_Cycles = 1;
    write.ioa_Period = AUDIO_MIN_PERIOD;
    pervol.ioa_Period = next.ioa_Period = UINT16_MAX;
    end = ref_frames(&write, 1);
    slow_cycle = ref_frames(&next, 1);
    first_sample = (AUDIO_MIX_RATE + ref_rate(next.ioa_Period) - 1) / ref_rate(next.ioa_Period);
    device_submit(&write);
    device_submit((sync) ? &pervol : &next);
    if (sync)
        CHECK(channel_deadline(&eta->et_units[0]) == end + slow_cycle);
    else
    {
        advance_to(end);
        check_reply(&fixture.reply, &write, 0);
    }

    advance_to(end + slow_cycle - 1);
    CHECK(!CheckIO(&last->ioa_Request));
    advance_to(end + slow_cycle);
    check_reply(&fixture.reply, last, 0);
    end_fixture();
    CHECK(output_sample(end + first_sample - 1, 0) == ref_sample(&next, first_sample - 1));
}

static void test_immediate_pervol_at_boundary(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, 0);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, IOF_QUICK);
    struct AudioControl control;
    ETASK *eta = init_fixture(&fixture);
    ULONG end, slow_cycle, first_sample, step;

    write.ioa_Length = next.ioa_Length = 2;
    write.ioa_Cycles = next.ioa_Cycles = 1;
    write.ioa_Period = AUDIO_MIN_PERIOD;
    pervol.ioa_Period = next.ioa_Period = UINT16_MAX;
    end = ref_frames(&write, 1);
    slow_cycle = ref_frames(&next, 1);
    step = ref_rate(next.ioa_Period);
    first_sample = (AUDIO_MIX_RATE + step - 1) / step;
    device_submit(&write);
    device_submit(&next);

    model_events_at(frame_time(end));
    enqueue_control(&control, ADCMD_PERVOL, &pervol);
    pump_worker();
    check_reply(&fixture.reply, &write, 0);
    CHECK(control.ack.done && channel_deadline(&eta->et_units[0]) == slow_cycle);
    advance_to(end + slow_cycle - 1);
    CHECK(!CheckIO(&next.ioa_Request));
    advance_to(end + slow_cycle);
    check_reply(&fixture.reply, &next, 0);
    end_fixture();
    CHECK(output_sample(end + first_sample - 1, 0) == ref_sample(&next, first_sample - 1));
}

static void test_abort_cut(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 0);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio right = long_write(&fixture, 2, 0);
    struct AudioControl abort;
    const ULONG cut = 100;
    ULONG end = cut + ref_frames(&next, 1);

    init_fixture(&fixture);
    next.ioa_Cycles = 1;
    device_submit(&write);
    device_submit(&right);
    device_submit(&next);
    model_events_at(frame_time(cut));
    enqueue_control(&abort, CMD_ABORTIO, &write);
    model_events_at(frame_time(end + 10));
    pump_worker();
    CHECK(abort.ack.done && !model.aborts);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    check_reply(&fixture.reply, &next, 0);
    advance_to(end + 20);
    audio_ABORTIO(&right);
    check_reply(&fixture.reply, &right, IOERR_ABORTED);
    end_fixture();

    CHECK(output_sample(cut - 1, 0) == ref_sample(&write, cut - 1));
    for (ULONG i = cut; i < end; i++)
        CHECK(output_sample(i, 0) == ref_sample(&next, i - cut));
    CHECK(output_sample(end, 0) == 0);
    CHECK(output_sample(end, 1) == ref_sample(&right, end));
}

static void test_stamp_order(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio cycle = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, 0);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, 0);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 1, 0);
    struct AudioControl commands[3];
    ULONG end = ref_frames(&write, 1);

    init_fixture(&fixture);
    write.ioa_Cycles = 1;
    device_submit(&write);
    device_submit(&cycle);

    /* A STOP already in the inbox wins over the timer wake for the old end. */
    model_events_at(frame_time(end - 1));
    enqueue_control(&commands[0], CMD_STOP, &stop);
    model_events_at(frame_time(end + 30));
    pump_worker();
    check_reply(&fixture.reply, &stop, 0);
    CHECK(!CheckIO(&write.ioa_Request) && !CheckIO(&cycle.ioa_Request));
    device_submit(&start);
    check_reply(&fixture.reply, &start, 0);

    /* At the new exclusive end, both boundary replies precede FIFO controls. */
    model_events_at(frame_time(end + 31));
    enqueue_control(&commands[0], CMD_STOP, &stop);
    enqueue_control(&commands[1], CMD_START, &start);
    enqueue_control(&commands[2], CMD_FLUSH, &flush);
    CHECK(commands[0].frame == commands[2].frame);
    pump_worker();
    CHECK(commands[0].ack.done && commands[1].ack.done && commands[2].ack.done);
    check_reply(&fixture.reply, &write, 0);
    check_reply(&fixture.reply, &cycle, 0);
    check_reply(&fixture.reply, &stop, 0);
    check_reply(&fixture.reply, &start, 0);
    check_reply(&fixture.reply, &flush, 0);
    CHECK(!(global_eta->et_units[0].eu_status & UNIT_STOP) && GetMsg(&fixture.reply) == NULL);
    end_fixture();
}

static void test_queued_pervol(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 1);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, 0);
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 1, IOF_QUICK);
    struct AudioControl controls[3];
    ULONG cut = 200;

    init_fixture(&fixture);
    write.ioa_Period = 1;
    pervol.ioa_Period = 428;
    pervol.ioa_Volume = 32;
    enqueue_control(&controls[0], CMD_WRITE, &write);
    enqueue_control(&controls[1], CMD_READ, &read);
    enqueue_control(&controls[2], ADCMD_PERVOL, &pervol);
    model_events_at(frame_time(cut));
    pump_worker();
    CHECK(controls[0].ack.done && controls[1].ack.done && controls[2].ack.done);
    CHECK(read.ioa_Data == (UBYTE *)&write);
    check_reply(&fixture.reply, &pervol, 0);
    audio_ABORTIO(&write);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    end_fixture();

    ULONG index = (cut - 1) * ref_rate(pervol.ioa_Period) / AUDIO_MIX_RATE;

    CHECK(output_sample(cut - 1, 0) == ref_level((BYTE)long_sample[index], 32));
}

static void test_join(BOOL inside, BOOL observed)
{
    struct AudioFixture fixture = { 0 };
    UBYTE note[AUDIO_MIX_FRAMES];
    UBYTE sequel[8];
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 1, IOF_QUICK);
    struct AudioControl queued;
    ULONG end, arrival, start;
    const UBYTE original = 7, replacement = 83, follow = 17;

    init_fixture(&fixture);
    memset(note, original, sizeof(note));
    memset(sequel, follow, sizeof(sequel));
    first.ioa_Data = note;
    first.ioa_Length = (AUDIO_MIX_FRAMES - 3) * ref_rate(first.ioa_Period) / AUDIO_MIX_RATE;
    first.ioa_Cycles = next.ioa_Cycles = 1;
    next.ioa_Data = sequel;
    next.ioa_Length = sizeof(sequel);
    end = ref_frames(&first, 1);
    arrival = end + AUDIO_JOIN_FRAMES - ((inside) ? 1 : 0);
    start = (inside && !observed) ? end : arrival;

    device_submit(&first);
    advance_to(end - 1);
    device_submit(&read);
    CHECK(read.ioa_Data == (UBYTE *)&first && !CheckIO(&first.ioa_Request));
    advance_to(end);
    check_reply(&fixture.reply, &first, 0);
    memset(note, replacement, sizeof(note));
    if (observed)
    {
        advance_to(end + 1);
        device_submit(&read);
        CHECK(!read.ioa_Data);
    }

    /* Cross a block edge, then wake after its seal time with the refill already queued. */
    model_events_at(frame_time(arrival));
    enqueue_control(&queued, CMD_WRITE, &next);
    model_events_at(frame_time(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES + 30));
    pump_worker();
    CHECK(queued.ack.done);
    check_reply(&fixture.reply, &next, 0);
    end_fixture();
    CHECK(output_sample(end - 1, 0) == ref_level(original, first.ioa_Volume));
    CHECK(output_sample(start, 0) == ref_level(follow, next.ioa_Volume));
    if (start != end)
        CHECK(output_sample(end, 0) == 0 && output_sample(start - 1, 0) == 0);
}

static void test_short_refills(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio loop = fixture_request(&fixture, CMD_WRITE, 2, ADIOF_PERVOL);
    ULONG end = 0;

    init_fixture(&fixture);
    write.ioa_Length = loop.ioa_Length = 2;
    write.ioa_Period = loop.ioa_Period = AUDIO_MIN_PERIOD;
    write.ioa_Cycles = 1;
    loop.ioa_Cycles = 0;
    device_submit(&loop);
    for (unsigned i = 1; i <= 16; i++)
    {
        device_submit(&write);
        end = ref_frames(&write, i);
        advance_to(end);
        check_reply(&fixture.reply, &write, 0);
    }
    audio_ABORTIO(&loop);
    check_reply(&fixture.reply, &loop, IOERR_ABORTED);
    end_fixture();
    for (ULONG i = 0; i < end; i++)
        CHECK(output_sample(i, 0) == output_sample(i, 1));
}

static void test_stereo_levels(void)
{
    struct AudioFixture fixture = { 0 };
    UBYTE left[] = { 127, 128 };
    UBYTE right[] = { 25, 30 };
    struct IOAudio write[4];
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, AUDIO_CHANNELS, IOF_QUICK);
    ETASK *eta = init_fixture(&fixture);

    eta->et_unitmask = AUDIO_CHANNELS;
    for (unsigned ch = 0; ch < 4; ch++)
    {
        BOOL left_side = ch == 0 || ch == 3;

        eta->et_units[ch].eu_allockey = 9;
        write[ch] = fixture_request(&fixture, CMD_WRITE, 1 << ch, ADIOF_PERVOL);
        write[ch].ioa_Data = (left_side) ? left : right;
        write[ch].ioa_Length = sizeof(left);
        write[ch].ioa_Volume = 64;
        write[ch].ioa_Cycles = 0;
        device_submit(&write[ch]);
    }
    advance_to(16);
    device_submit(&flush);
    for (unsigned ch = 0; ch < 4; ch++)
        check_reply(&fixture.reply, &write[ch], IOERR_ABORTED);
    end_fixture();
    CHECK(output_sample(0, 0) == 0x7f000000);
    CHECK(output_sample(3, 0) == INT32_MIN);
    CHECK(output_sample(0, 1) == 2 * ref_level(right[0], 64));
    CHECK(output_sample(3, 1) == 2 * ref_level(right[1], 64));
}

static void test_whole_mask(UWORD command)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio active = long_write(&fixture, 1, 0);
    struct IOAudio waiter = fixture_request(&fixture, ADCMD_ALLOCATE, 0, 0);
    struct IOAudio release = fixture_request(&fixture, command, 3, 0);
    UBYTE options[] = { 1, 2 };
    ETASK *eta = init_fixture(&fixture);

    waiter.ioa_Data = options;
    waiter.ioa_Length = sizeof(options);
    waiter.ioa_AllocKey = 0;
    waiter.ioa_Request.io_Message.mn_Node.ln_Pri = 5;
    eta->et_units[0].eu_pri = eta->et_units[1].eu_pri = 10;
    device_submit(&active);
    device_submit(&waiter);
    CHECK(!CheckIO(&waiter.ioa_Request));
    advance_to(100);
    watched_control = &release.ioa_Request;
    device_submit(&release);
    CHECK(!watched_control);
    watched_control = NULL;
    if (command == ADCMD_SETPREC)
        check_reply(&fixture.reply, &release, 0);
    check_reply(&fixture.reply, &active, IOERR_ABORTED);
    if (command == ADCMD_FREE)
        check_reply(&fixture.reply, &release, 0);
    check_reply(&fixture.reply, &waiter, 0);
    CHECK(audio_mask(&waiter) == 1 && !(release.ioa_Request.io_Flags & IOF_QUICK));
    CHECK(!model.aborts);
    end_fixture();
    CHECK(output_sample(99, 0) == ref_sample(&active, 99) && output_sample(100, 0) == 0);
}

static void test_zero_mask_abort(void)
{
    struct AudioFixture fixture = { 0 };
    UBYTE choice = 1;
    struct IOAudio note = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio lock = fixture_request(&fixture, ADCMD_LOCK, 1, IOF_QUICK);
    struct IOAudio waiter = fixture_request(&fixture, ADCMD_ALLOCATE, 0, 0);
    struct IOAudio release = fixture_request(&fixture, ADCMD_FREE, 1, IOF_QUICK);
    struct AudioControl commands[3];

    init_fixture(&fixture);
    waiter.ioa_AllocKey = 0;
    waiter.ioa_Data = &choice;
    waiter.ioa_Length = 1;
    waiter.ioa_Request.io_Message.mn_Node.ln_Pri = 10;
    note.ioa_Cycles = 1;
    device_submit(&note);
    device_submit(&lock);
    model_events_at(frame_time(ref_frames(&note, 1)));
    enqueue_control(&commands[0], ADCMD_ALLOCATE, &waiter);
    enqueue_control(&commands[1], CMD_ABORTIO, &waiter);
    enqueue_control(&commands[2], ADCMD_FREE, &release);
    pump_worker();
    check_reply(&fixture.reply, &note, 0);
    check_reply(&fixture.reply, &lock, ADIOERR_CHANNELSTOLEN);
    check_reply(&fixture.reply, &waiter, IOERR_ABORTED);
    CHECK(!audio_mask(&waiter) && !global_eta->et_allocated);
    CHECK(GetMsg(&fixture.reply) == NULL && !global_eta->et_units[0].eu_allockey);
    end_fixture();
}

static void test_key_wrap(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio allocate = fixture_request(&fixture, ADCMD_ALLOCATE, 0,
                                              IOF_QUICK | ADIOF_NOWAIT);
    ETASK *eta = init_fixture(&fixture);
    UBYTE option = 4;

    eta->et_units[1].eu_allockey = -1;
    eta->et_key = UINT16_MAX;
    allocate.ioa_Data = &option;
    allocate.ioa_Length = 1;
    allocate.ioa_AllocKey = 0;
    device_submit(&allocate);
    CHECK(allocate.ioa_AllocKey == 1 && audio_mask(&allocate) == option);
    end_fixture();
}

static void test_fault(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio short_note = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio active = long_write(&fixture, 2, 0);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 2, ADIOF_PERVOL);
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 2, IOF_QUICK);
    struct IOAudio reset = fixture_request(&fixture, CMD_RESET, 2, 0);

    init_fixture(&fixture);
    short_note.ioa_Cycles = 1;
    device_submit(&short_note);
    device_submit(&active);
    device_submit(&next);
    advance_to(ref_frames(&short_note, 1));
    check_reply(&fixture.reply, &short_note, 0);
    finish_model_ahi(IOERR_UNITBUSY);
    pump_worker();
    check_reply(&fixture.reply, &active, IOERR_UNITBUSY);
    check_reply(&fixture.reply, &next, IOERR_UNITBUSY);

    device_submit(&reset);
    check_reply(&fixture.reply, &reset, IOERR_UNITBUSY);
    device_submit(&read);
    CHECK(read.ioa_Request.io_Error == IOERR_UNITBUSY && !read.ioa_Data);
    device_submit(&next);
    check_reply(&fixture.reply, &next, IOERR_UNITBUSY);
    CHECK(model.sent == 1 && !model.timer);
    end_fixture();

    init_fixture(&fixture);
    device_submit(&short_note);
    advance_to(ref_frames(&short_note, 1));
    check_reply(&fixture.reply, &short_note, 0);
    end_fixture();
}

static void test_fault_order(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio active = long_write(&fixture, 2, 0);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 1, IOF_QUICK);
    struct AudioControl control;
    ULONG end;

    init_fixture(&fixture);
    write.ioa_Cycles = 1;
    end = ref_frames(&write, 1);
    device_submit(&write);
    device_submit(&active);
    device_submit(&wait);
    model_events_at(frame_time(end - 1));
    enqueue_control(&control, CMD_READ, &read);
    model_events_at(frame_time(end + 1));
    finish_model_ahi(IOERR_UNITBUSY);
    pump_worker();

    CHECK(control.ack.done && read.ioa_Request.io_Error == 0 && read.ioa_Data == (UBYTE *)&write);
    check_reply(&fixture.reply, &write, 0);
    check_reply(&fixture.reply, &wait, 0);
    check_reply(&fixture.reply, &active, IOERR_UNITBUSY);
    end_fixture();
}

static void test_timer_reap_at_close(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 0);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    unsigned timer_waits;

    init_fixture(&fixture);
    device_submit(&write);
    device_submit(&wait);
    CHECK(model.timer && model.alarm == frame_time(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES));
    timer_waits = model.timer_waits;
    end_fixture();
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    check_reply(&fixture.reply, &wait, IOERR_ABORTED);
    CHECK(model.timer_waits > timer_waits && model.timer_aborts && !model.timer);
}

static void test_bounded_close(BOOL race)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    UQUAD start;

    init_fixture(&fixture);
    model.held = TRUE;
    write.ioa_Cycles = 1;
    device_submit(&write);
    advance_to(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES);
    check_reply(&fixture.reply, &write, 0);
    CHECK(model.pending == 2 && model.sent == 2);
    start = model.now;
    model.miss_abort = race;
    end_fixture();
    CHECK(model.now == start + AUDIO_CLOSE_US + ((race) ? AUDIO_ABORT_RETRY_US : 0));
    CHECK(model.aborts == ((race) ? 2 : 1) && model.waits == 2);
    CHECK(!model.timer && !model.pending && GetMsg(&fixture.reply) == NULL);
}

static void test_close_reused_slot(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 0);
    ETASK *eta = init_fixture(&fixture);

    device_submit(&write);
    advance_to(AUDIO_PRIMER_FRAMES);
    CHECK(model.pending == 2 && model.queue[0] == &eta->et_ahi[1]);
    CHECK(model.queue[1] == &eta->et_ahi[0]);
    model.held = TRUE;
    end_fixture();
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    CHECK(model.aborts == 1 && model.waits == 2);
}

static void test_held_slots_keep_newest_pcm(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio note = long_write(&fixture, 1, 1);
    struct IOAudio writes[3];
    ETASK *eta = init_fixture(&fixture);
    const unsigned count = sizeof(writes) / sizeof(writes[0]);

    model.held = TRUE;
    note.ioa_Period = AUDIO_MIN_PERIOD;
    for (unsigned i = 0; i < count; i++)
    {
        writes[i] = note;
        writes[i].ioa_Volume += i;
        device_submit(&writes[i]);
    }
    for (unsigned i = 0; i < count - 1; i++)
    {
        ULONG end = ref_frames(&writes[i], i + 1);

        advance_to(end - 1);
        CHECK(!CheckIO(&writes[i].ioa_Request));
        advance_to(end);
        check_reply(&fixture.reply, &writes[i], 0);
    }

    struct IOAudio *last = &writes[count - 1];
    ULONG end = ref_frames(last, count);
    ULONG kept = ((end - 1 - AUDIO_RING_FRAMES + AUDIO_MIX_FRAMES - 1) / AUDIO_MIX_FRAMES)
                 * AUDIO_MIX_FRAMES;

    advance_to(end - 1);
    CHECK(!eta->et_fault && !CheckIO(&last->ioa_Request) && eta->et_pack == kept);
    model.held = FALSE;
    model_events_at(model.now);
    pump_worker();
    CHECK(model.pending == 2 && model.sent == 4 && global_eta == eta);
    advance_to(end);
    check_reply(&fixture.reply, last, 0);
    end_fixture();
    CHECK(output_sample(AUDIO_MIX_FRAMES, 0) == ref_sample(last, kept));
    CHECK(output_sample(AUDIO_MIX_FRAMES + end - 1 - kept, 0) ==
          ref_sample(last, end - 1));
}

static void test_late_slot_releases(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 0);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct AudioControl control;
    ULONG cut = AUDIO_PRIMER_FRAMES + AUDIO_MIX_FRAMES + 10;

    init_fixture(&fixture);
    device_submit(&write);
    advance_to(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES);
    CHECK(model.pending == 2);
    model_events_at(frame_time(cut));
    CHECK(!model.pending);
    enqueue_control(&control, CMD_STOP, &stop);
    pump_worker();
    CHECK(control.ack.done && stop.ioa_Request.io_Error == 0 && !model.aborts);
    CHECK(global_eta->et_units[0].eu_status & UNIT_STOP);
    end_fixture();
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    for (ULONG i = AUDIO_MIX_FRAMES; i < cut; i++)
        CHECK(output_sample(i, 0) == ref_sample(&write, i));
    CHECK(output_sample(cut, 0) == 0);
}

static void test_late_ring_room(ULONG extra)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = long_write(&fixture, 1, 0);
    ETASK *eta = init_fixture(&fixture);

    device_submit(&write);
    advance_to(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES);
    model_events_at(frame_time(AUDIO_MIX_FRAMES + AUDIO_RING_FRAMES + extra));
    pump_worker();

    CHECK(!eta->et_fault && !CheckIO(&write.ioa_Request) && model.pending == 2);
    end_fixture();
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
}

static void test_join_before_late_snapshot(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio first = long_write(&fixture, 1, 1);
    struct IOAudio refill = long_write(&fixture, 1, 1);
    struct AudioControl control;
    ETASK *eta = init_fixture(&fixture);
    ULONG limit = AUDIO_MIX_FRAMES + AUDIO_RING_FRAMES;
    ULONG stamp = limit + 1, horizon = limit + 2 * AUDIO_MIX_FRAMES + 1;
    ULONG step = ref_rate(AUDIO_MIN_PERIOD);
    ULONG end;

    first.ioa_Period = refill.ioa_Period = AUDIO_MIN_PERIOD;
    first.ioa_Length = (limit - 1) * step / AUDIO_MIX_RATE;
    end = ((first.ioa_Length + refill.ioa_Length) * AUDIO_MIX_RATE + step - 1) / step;
    device_submit(&first);
    advance_to(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES);
    model_events_at(model.end[0]);
    model_events_at(model.end[0]);
    model_events_at(frame_time(stamp));
    enqueue_control(&control, CMD_WRITE, &refill);
    model_events_at(frame_time(horizon));
    pump_worker();

    check_reply(&fixture.reply, &first, 0);
    CHECK(control.ack.done && !eta->et_fault && !CheckIO(&refill.ioa_Request));
    advance_to(end - 1);
    CHECK(!CheckIO(&refill.ioa_Request));
    advance_to(end);
    check_reply(&fixture.reply, &refill, 0);
    end_fixture();
}

static void test_silence_with_held_slots(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio refill = first;
    ETASK *eta = init_fixture(&fixture);
    ULONG stamp = AUDIO_MIX_FRAMES + AUDIO_RING_FRAMES + 1;
    ULONG end;

    first.ioa_Cycles = refill.ioa_Cycles = 1;
    model.held = TRUE;
    device_submit(&first);
    advance_to(AUDIO_MIX_FRAMES + AUDIO_JOIN_FRAMES);
    check_reply(&fixture.reply, &first, 0);
    advance_to(stamp);
    CHECK(model.pending == 2 && eta->et_pack == stamp && eta->et_tail == stamp);

    device_submit(&refill);
    end = stamp + ref_frames(&refill, 1);
    advance_to(end - 1);
    CHECK(!eta->et_fault && !CheckIO(&refill.ioa_Request));
    advance_to(end);
    check_reply(&fixture.reply, &refill, 0);
    model.held = FALSE;
    model_events_at(model.now);
    pump_worker();
    end_fixture();
    CHECK(output_sample(AUDIO_MIX_FRAMES, 0) == ref_sample(&refill, 0));
}

static void test_future_clock_rate(int skew)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 1, IOF_QUICK);
    struct AudioControl old, next;
    ETASK *eta = init_fixture(&fixture);
    UQUAD frame = AUDIO_MIX_FRAMES;
    UQUAD start = AUDIO_US_PER_SEC, elapsed = 0;

    /* Supply a run of individual linked releases with a one-percent cadence error. */
    eta->et_pending = 1;
    model_events_at(start);
    track_mix_rate(eta, model.now, 0);
    for (unsigned i = 1; i < AUDIO_CLOCK_CHUNKS; i++)
    {
        elapsed = frame_time(i * frame) * (100 + skew) / 100;
        model_events_at(start + elapsed);
        track_mix_rate(eta, model.now, i * frame);
    }
    elapsed = frame_time(AUDIO_CLOCK_CHUNKS * frame) * (100 + skew) / 100;
    model_events_at(start + elapsed);
    enqueue_control(&old, CMD_READ, &read);
    track_mix_rate(eta, model.now, AUDIO_CLOCK_CHUNKS * frame);
    CHECK(eta->et_clock_frame == old.frame);
    CHECK((skew > 0) ? eta->et_clock_rate < AUDIO_RATE_MILLIHZ
                     : eta->et_clock_rate > AUDIO_RATE_MILLIHZ);
    eta->et_pending = 0;
    pump_worker();
    model_events_at(model.now + AUDIO_US_PER_SEC);
    enqueue_control(&next, CMD_READ, &read);
    CHECK((skew > 0) ? next.frame - old.frame < AUDIO_MIX_RATE
                     : next.frame - old.frame > AUDIO_MIX_RATE);
    pump_worker();
    end_fixture();
}

static void test_mixer_cases(void)
{
    test_linked_mix();
    test_short_cycles();
    test_live_pervol();
    test_synccycle_output();
    test_synccycle_pervol();
    test_period_change_at_boundary(FALSE);
    test_period_change_at_boundary(TRUE);
    test_immediate_pervol_at_boundary();
    test_abort_cut();
    test_stamp_order();
    test_queued_pervol();
    test_join(TRUE, FALSE);
    test_join(FALSE, FALSE);
    test_join(TRUE, TRUE);
    test_short_refills();
    test_stereo_levels();
    test_whole_mask(ADCMD_FREE);
    test_whole_mask(ADCMD_SETPREC);
    test_zero_mask_abort();
    test_key_wrap();
    test_fault();
    test_fault_order();
    test_timer_reap_at_close();
    test_bounded_close(FALSE);
    test_bounded_close(TRUE);
    test_close_reused_slot();
    test_held_slots_keep_newest_pcm();
    test_late_slot_releases();
    test_late_ring_room(1);
    test_late_ring_room(2 * AUDIO_MIX_FRAMES + 1);
    test_join_before_late_snapshot();
    test_silence_with_held_slots();
    test_future_clock_rate(-1);
    test_future_clock_rate(1);
}
