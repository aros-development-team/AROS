/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Author: Michele Dipace (@kaffeine1)
 */

/* At the fixture clock and period 200, 25 ms of sound is 443 bytes. */
enum { PERIOD_200_SEGMENT_BYTES = 443, FIVE_SEGMENT_CYCLE_BYTES = 5 * PERIOD_200_SEGMENT_BYTES };
static UBYTE long_sample[2 * FIVE_SEGMENT_CYCLE_BYTES];

static ULONG expected_segment_bytes(ULONG frequency)
{
    return frequency * 25 / 1000;
}

static struct IOAudio long_write(struct AudioFixture *fixture, ULONG length, UWORD cycles)
{
    struct IOAudio write = fixture_request(fixture, CMD_WRITE, 1, ADIOF_PERVOL);

    write.ioa_Data = long_sample;
    write.ioa_Length = length;
    write.ioa_Cycles = cycles;
    return write;
}

static unsigned in_flight(EUNIT *unit)
{
    return (unit->eu_ahireq.ahir_Std.io_Message.mn_Node.ln_Type == NT_MESSAGE) +
           (unit->eu_ahilink.ahir_Std.io_Message.mn_Node.ln_Type == NT_MESSAGE);
}

/* The AHI write sent at index, or an empty record if there is none. */
static struct WriteLog logged(unsigned index)
{
    struct WriteLog none = { 0 };

    return index < ahi_starts && index < 64 ? ahi_log[index] : none;
}

static BOOL logged_segment(unsigned index, ULONG start, ULONG length, ULONG frequency)
{
    struct WriteLog write = logged(index);

    return write.req && write.data == long_sample + start && write.length == length &&
           write.frequency == frequency;
}

static void test_segmented_cycle(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio write = long_write(&fixture, FIVE_SEGMENT_CYCLE_BYTES, 1);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    unsigned first = ahi_starts;
    ULONG frequency;

    init_fixture(&fixture);
    write.ioa_Request.io_Flags |= ADIOF_WRITEMESSAGE;
    frequency = unit->eu_clock / write.ioa_Period;
    _CMD_WRITE(&write, &fixture.eta, unit);
    CHECK(GetMsg(&fixture.starts) == &write.ioa_WriteMsg);
    CHECK(ahi_starts == first + 2 && in_flight(unit) == 2);
    CHECK(logged_segment(first, 0, PERIOD_200_SEGMENT_BYTES, frequency) &&
          logged(first).link == NULL);
    CHECK(logged(first).volume == 20 * 1024);
    CHECK(logged_segment(first + 1, PERIOD_200_SEGMENT_BYTES, PERIOD_200_SEGMENT_BYTES, frequency));
    CHECK(logged(first + 1).link == logged(first).req && logged(first + 1).req != logged(first).req);
    audio_WAITCYCLE(&wait);

    for (unsigned n = 2; n < 5; n++)
    {
        complete_cycle(&fixture, 0);
        CHECK(ahi_starts == first + n + 1 && in_flight(unit) == 2);
        CHECK(logged_segment(first + n, PERIOD_200_SEGMENT_BYTES * n,
                             PERIOD_200_SEGMENT_BYTES, frequency));
        CHECK(logged(first + n).link == logged(first + n - 1).req);
        CHECK(!CheckIO(&wait.ioa_Request) && GetMsg(&fixture.reply) == NULL);
    }
    complete_cycle(&fixture, 0);
    CHECK(ahi_starts == first + 5 && in_flight(unit) == 1);
    CHECK(unit->eu_actcycles == 1 && GetMsg(&fixture.reply) == NULL);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &write, 0);
    check_reply(&fixture.reply, &wait, 0);
    CHECK(ahi_starts == first + 5 && in_flight(unit) == 0 && unit->eu_usingme == NULL);
    CHECK(GetMsg(&fixture.reply) == NULL && GetMsg(&fixture.starts) == NULL);
}

static void test_short_cycles(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio once = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio loop = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK);
    unsigned first = ahi_starts;
    BOOL bounded = TRUE;

    init_fixture(&fixture);
    /* Each 16-byte cycle is one write; the next cycle waits linked behind it. */
    _CMD_WRITE(&write, &fixture.eta, unit);
    CHECK(ahi_starts == first + 2 && in_flight(unit) == 2);
    CHECK(logged(first).data == fixture.sample && logged(first).length == sizeof(fixture.sample));
    CHECK(logged(first).link == NULL);
    CHECK(logged(first + 1).data == fixture.sample && logged(first + 1).length == sizeof(fixture.sample));
    CHECK(logged(first + 1).link == logged(first).req && logged(first + 1).req != logged(first).req);
    audio_WAITCYCLE(&wait);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &wait, 0);
    CHECK(unit->eu_actcycles == 2 && ahi_starts == first + 3 && in_flight(unit) == 2);
    CHECK(logged(first + 2).req == logged(first).req && logged(first + 2).link == logged(first + 1).req);
    complete_cycle(&fixture, 0);
    CHECK(unit->eu_actcycles == 1 && ahi_starts == first + 3 && in_flight(unit) == 1);
    CHECK(GetMsg(&fixture.reply) == NULL);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &write, 0);
    CHECK(in_flight(unit) == 0 && GetMsg(&fixture.reply) == NULL);

    /* A single cycle shorter than a segment stays a single write. */
    first = ahi_starts;
    once.ioa_Cycles = 1;
    _CMD_WRITE(&once, &fixture.eta, unit);
    CHECK(ahi_starts == first + 1 && in_flight(unit) == 1 && logged(first).link == NULL);
    CHECK(logged(first).length == sizeof(fixture.sample));
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &once, 0);

    /* An endless loop never has more than two writes in flight. */
    first = ahi_starts;
    loop.ioa_Cycles = 0;
    _CMD_WRITE(&loop, &fixture.eta, unit);
    for (unsigned n = 0; n < 6; n++)
    {
        bounded = bounded && in_flight(unit) == 2 && ahi_starts == first + 2 + n;
        complete_cycle(&fixture, 0);
    }
    CHECK(bounded && in_flight(unit) == 2 && GetMsg(&fixture.reply) == NULL);
    audio_FINISH(&finish);
    check_reply(&fixture.reply, &loop, IOERR_ABORTED);
    CHECK(in_flight(unit) == 0 && GetMsg(&fixture.reply) == NULL);
}

static void test_live_pervol(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio write = long_write(&fixture, sizeof(long_sample), 1);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, 0);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 1, IOF_QUICK);
    unsigned first = ahi_starts;
    ULONG frequency, new_frequency;

    init_fixture(&fixture);
    frequency = unit->eu_clock / write.ioa_Period;
    _CMD_WRITE(&write, &fixture.eta, unit);
    pervol.ioa_Period = 150;
    pervol.ioa_Volume = 40;
    new_frequency = unit->eu_clock / pervol.ioa_Period;
    audio_PERVOL(&pervol);
    check_reply(&fixture.reply, &pervol, 0);
    /* The writes already sent keep their values; the next one takes the new ones. */
    CHECK(ahi_starts == first + 2 && unit->eu_repfreq == new_frequency);
    CHECK(logged(first + 1).frequency == frequency && logged(first + 1).volume == 20 * 1024);
    complete_cycle(&fixture, 0);
    CHECK(ahi_starts == first + 3 && in_flight(unit) == 2);
    CHECK(logged_segment(first + 2, 2 * PERIOD_200_SEGMENT_BYTES,
                         expected_segment_bytes(new_frequency), new_frequency));
    CHECK(logged(first + 2).volume == 40 * 1024 && logged(first + 2).link == logged(first + 1).req);

    pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, IOF_QUICK);
    pervol.ioa_Period = 50;
    pervol.ioa_Volume = 64;
    audio_PERVOL(&pervol);
    complete_cycle(&fixture, 0);
    CHECK(ahi_starts == first + 4 && in_flight(unit) == 2);
    CHECK(logged_segment(first + 3, 2 * PERIOD_200_SEGMENT_BYTES +
                         expected_segment_bytes(new_frequency),
                         expected_segment_bytes(unit->eu_clock / 124), unit->eu_clock / 124));
    CHECK(logged(first + 3).volume == 64 * 1024);
    CHECK(unit->eu_usingme == &write && unit->eu_actcycles == 1);
    CHECK(!CheckIO(&write.ioa_Request) && GetMsg(&fixture.reply) == NULL);
    audio_FLUSH(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    CHECK(in_flight(unit) == 0 && GetMsg(&fixture.reply) == NULL);
}

static void test_synccycle_segments(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio write = long_write(&fixture, FIVE_SEGMENT_CYCLE_BYTES, 2);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio queued = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio now = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK);
    unsigned first = ahi_starts, aborts;
    ULONG frequency;

    init_fixture(&fixture);
    frequency = unit->eu_clock / write.ioa_Period;
    _CMD_WRITE(&write, &fixture.eta, unit);
    pervol.ioa_Period = 150;
    pervol.ioa_Volume = 40;
    audio_PERVOL(&pervol);
    audio_WAITCYCLE(&wait);
    /* The rest of the cycle keeps its period; the next cycle starts with the new one. */
    for (unsigned n = 0; n < 3; n++)
        complete_cycle(&fixture, 0);
    CHECK(ahi_starts == first + 5 && logged_segment(first + 4, 4 * PERIOD_200_SEGMENT_BYTES,
                                                  PERIOD_200_SEGMENT_BYTES, frequency));
    CHECK(logged(first + 2).frequency == frequency && logged(first + 3).frequency == frequency);
    CHECK(!CheckIO(&wait.ioa_Request) && unit->eu_freq == frequency);
    complete_cycle(&fixture, 0);
    CHECK(ahi_starts == first + 6 && in_flight(unit) == 2);
    CHECK(logged_segment(first + 5, 0, expected_segment_bytes(unit->eu_clock / 150),
                         unit->eu_clock / 150));
    CHECK(logged(first + 5).volume == 40 * 1024 && logged(first + 5).link == logged(first + 4).req);
    CHECK(!CheckIO(&wait.ioa_Request) && unit->eu_actcycles == 2);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &wait, 0);
    CHECK(unit->eu_actcycles == 1 && GetMsg(&fixture.reply) == NULL);
    audio_FINISH(&now);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);

    /* FINISH with SYNCCYCLE ends the write with its cycle, and drops the queued next cycle. */
    write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    first = ahi_starts;
    _CMD_WRITE(&write, &fixture.eta, unit);
    _CMD_WRITE(&queued, &fixture.eta, unit);
    audio_FINISH(&finish);
    aborts = ahi_aborts;
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    CHECK(ahi_aborts == aborts + 1 && ahi_aborted[aborts] == (struct IORequest *)logged(first + 1).req);
    CHECK(unit->eu_usingme == &queued && logged(first + 2).link == NULL);
    CHECK(ahi_starts == first + 4 && in_flight(unit) == 2 && GetMsg(&fixture.reply) == NULL);
    audio_FINISH(&now);
    check_reply(&fixture.reply, &queued, IOERR_ABORTED);

    /* A pending FINISH keeps the next cycle from being queued at all. */
    write = long_write(&fixture, FIVE_SEGMENT_CYCLE_BYTES, 3);
    finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    first = ahi_starts;
    _CMD_WRITE(&write, &fixture.eta, unit);
    audio_FINISH(&finish);
    aborts = ahi_aborts;
    for (unsigned n = 0; n < 4; n++)
        complete_cycle(&fixture, 0);
    CHECK(ahi_starts == first + 5 && in_flight(unit) == 1 && GetMsg(&fixture.reply) == NULL);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    CHECK(ahi_aborts == aborts && in_flight(unit) == 0 && unit->eu_usingme == NULL);
    CHECK(GetMsg(&fixture.reply) == NULL);
}

static void test_abort_segments(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio write = long_write(&fixture, FIVE_SEGMENT_CYCLE_BYTES, 1);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    unsigned first = ahi_starts, aborts = ahi_aborts;

    init_fixture(&fixture);
    next.ioa_Cycles = 1;
    _CMD_WRITE(&write, &fixture.eta, unit);
    _CMD_WRITE(&next, &fixture.eta, unit);
    CHECK(in_flight(unit) == 2);
    audio_ABORTIO(&write, &fixture.eta);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    /* Aborting the playing write first lets ahi.device end the linked one too. */
    CHECK(ahi_aborts == aborts + 1 && ahi_aborted[aborts] == (struct IORequest *)&unit->eu_ahireq);
    CHECK(unit->eu_ahilink.ahir_Std.io_Message.mn_Node.ln_Type == NT_FREEMSG);
    CHECK(unit->eu_usingme == &next && ahi_starts == first + 3 && in_flight(unit) == 1);
    CHECK(logged(first + 2).req == &unit->eu_ahireq && logged(first + 2).link == NULL);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &next, 0);
    CHECK(in_flight(unit) == 0 && GetMsg(&fixture.reply) == NULL);
}

static void test_stop_segments(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio write = long_write(&fixture, FIVE_SEGMENT_CYCLE_BYTES, 1);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, IOF_QUICK);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 1, IOF_QUICK);
    unsigned first = ahi_starts;
    ULONG frequency;

    init_fixture(&fixture);
    frequency = unit->eu_clock / write.ioa_Period;
    _CMD_WRITE(&write, &fixture.eta, unit);
    complete_cycle(&fixture, 0);
    /* Paused 10 bytes into the second segment: both writes in flight end. */
    playing_request(unit)->ahir_Std.io_Actual = 10;
    audio_STOP(&stop);
    CHECK(in_flight(unit) == 0 && unit->eu_usingme == &write && ahi_starts == first + 3);
    audio_START(&start);
    CHECK(ahi_starts == first + 5 && in_flight(unit) == 2);
    CHECK(logged_segment(first + 3, PERIOD_200_SEGMENT_BYTES + 10,
                         PERIOD_200_SEGMENT_BYTES, frequency) && logged(first + 3).link == NULL);
    CHECK(logged_segment(first + 4, 2 * PERIOD_200_SEGMENT_BYTES + 10,
                         PERIOD_200_SEGMENT_BYTES, frequency));
    CHECK(logged(first + 4).link == logged(first + 3).req);
    CHECK(GetMsg(&fixture.reply) == NULL);
    audio_FLUSH(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);

    /* A write that completed before the pause still ends its cycle. */
    write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    first = ahi_starts;
    _CMD_WRITE(&write, &fixture.eta, unit);
    audio_WAITCYCLE(&wait);
    playing_request(unit)->ahir_Std.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    playing_request(unit)->ahir_Std.io_Error = 0;
    audio_STOP(&stop);
    check_reply(&fixture.reply, &wait, 0);
    CHECK(unit->eu_actcycles == 2 && in_flight(unit) == 0 && GetMsg(&fixture.reply) == NULL);
    audio_START(&start);
    CHECK(ahi_starts == first + 4 && in_flight(unit) == 2);
    CHECK(logged(first + 2).data == fixture.sample && logged(first + 2).link == NULL);
    CHECK(logged(first + 3).link == logged(first + 2).req);
    audio_FLUSH(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    CHECK(in_flight(unit) == 0 && GetMsg(&fixture.reply) == NULL);
}

static void test_queued_pervol(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct MsgPort *port = &fixture.control;
    struct IOAudio write = long_write(&fixture, FIVE_SEGMENT_CYCLE_BYTES, 1);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, 0);
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 1, IOF_QUICK);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 1, IOF_QUICK);
    struct AudioControl change = { 0 }, query = { 0 };
    unsigned first = ahi_starts;

    init_fixture(&fixture);
    recipient.signals = 0;
    /* A placeholder period, then the real one already waiting on the port. */
    write.ioa_Period = 1;
    pervol.ioa_Period = 428;
    pervol.ioa_Volume = 32;
    change.command.ioa_Request.io_Command = ADCMD_PERVOL;
    change.target = &pervol;
    change.ack.task = &recipient;
    change.ack.signal = AllocSignal(-1);
    PutMsg(port, &change.command.ioa_Request.io_Message);
    _CMD_WRITE(&write, &fixture.eta, unit);
    CHECK(change.ack.done && (recipient.signals & (1UL << change.ack.signal)));
    FreeSignal(change.ack.signal);
    check_reply(&fixture.reply, &pervol, 0);
    CHECK(GetMsg(port) == NULL && ahi_starts == first + 2);
    CHECK(logged_segment(first, 0, expected_segment_bytes(unit->eu_clock / 428),
                         unit->eu_clock / 428));
    CHECK(logged(first).volume == 32 * 1024 && logged(first + 1).frequency == unit->eu_clock / 428);
    audio_FLUSH(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);

    /* A waiting command other than PERVOL keeps its place and what follows it. */
    write = long_write(&fixture, FIVE_SEGMENT_CYCLE_BYTES, 1);
    write.ioa_Period = 1;
    pervol = fixture_request(&fixture, ADCMD_PERVOL, 1, IOF_QUICK);
    pervol.ioa_Period = 428;
    change = (struct AudioControl){ 0 };
    change.command.ioa_Request.io_Command = ADCMD_PERVOL;
    change.target = &pervol;
    change.ack.signal = -1;
    query.command.ioa_Request.io_Command = CMD_READ;
    query.target = &read;
    query.ack.signal = -1;
    PutMsg(port, &query.command.ioa_Request.io_Message);
    PutMsg(port, &change.command.ioa_Request.io_Message);
    first = ahi_starts;
    _CMD_WRITE(&write, &fixture.eta, unit);
    CHECK(!query.ack.done && !change.ack.done && logged(first).frequency == unit->eu_clock / 124);
    /* The worker holds it for its main loop; what follows stays on the port. */
    CHECK(fixture.eta.et_heldcmd == &query.command);
    fixture.eta.et_heldcmd = NULL;
    CHECK(GetMsg(port) == &change.command.ioa_Request.io_Message && GetMsg(port) == NULL);
    process_UnitsCmd(&query.command, &fixture.eta);
    process_UnitsCmd(&change.command, &fixture.eta);
    CHECK(query.ack.done && change.ack.done && read.ioa_Data == (UBYTE *)&write);
    audio_FLUSH(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    CHECK(in_flight(unit) == 0 && GetMsg(&fixture.reply) == NULL);
}
