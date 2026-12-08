
#include "lifecycle_harness.h"

static struct DWMACBase base;
static struct dwmac_hw hw = { .gmac3 = TRUE, .maxSpeed = 100 };
static struct DWMACUnit unit;
static struct MsgPort ports[REQUEST_QUEUE_COUNT];
static struct Task task;
static _Alignas(64) UBYTE descriptors[(GMAC3_TXDESC + GMAC3_RXDESC) * 64];
static _Alignas(64) UBYTE buffers[(GMAC3_TXDESC + GMAC3_RXDESC) * 1536];
static ULONG registers[0x1200 / sizeof(ULONG)];
static ULONG status_script[8], status_script_len, status_script_pos;
static ULONG status_reads, status_writes, tx_polls, replies, events_reported;
static ULONG last_events, rx_deliveries, rx_lengths[8], signals, signal_mask;
static ULONG hw_init_calls, free_calls, free_sizes[16];
static BOOL hw_init_ok = TRUE;
static ULONG cache_to_count, cache_from_count;
static BOOL dma_gate_held;

void DWMAC_SpinLock(struct DWMACBase *which, spinlock_t *lock)
{
    assert(which == &base && lock == &unit.dwu_DMAGate && !dma_gate_held);
    dma_gate_held = TRUE;
}

void DWMAC_SpinUnlock(struct DWMACBase *which, spinlock_t *lock)
{
    assert(which == &base && lock == &unit.dwu_DMAGate && dma_gate_held);
    dma_gate_held = FALSE;
}


APTR CachePreDMA(APTR address, ULONG *length, ULONG flags)
{
    assert(flags == DMA_ReadFromRAM);
    cache_to_count++;
    return address;
}

void CachePostDMA(APTR address, ULONG *length, ULONG flags)
{
    IPTR offset = (IPTR)address - (IPTR)descriptors;

    assert(flags == 0);
    if (offset < sizeof(descriptors)) {
        assert(offset % GMAC3_DESC_STRIDE == 0);
        assert(*length == GMAC3_DESC_STRIDE);
    }
    cache_from_count++;
}

ULONG DWMAC_Read(struct dwmac_hw *which, ULONG reg)
{
    assert(which == &hw);
    if (reg == GMAC3_DMA_STATUS) {
        status_reads++;
        if (status_script_len) {
            ULONG index = status_script_pos;
            if (index >= status_script_len)
                index = status_script_len - 1;
            else
                status_script_pos++;
            return status_script[index];
        }
    }
    return registers[reg / sizeof(ULONG)];
}

void DWMAC_Write(struct dwmac_hw *which, ULONG reg, ULONG value)
{
    assert(which == &hw);
    if (reg == GMAC3_DMA_STATUS) {
        status_writes++;
        registers[reg / sizeof(ULONG)] &= ~value; /* GMAC3 status is W1C */
    } else {
        registers[reg / sizeof(ULONG)] = value;
    }
    if (reg == GMAC3_DMA_TX_POLL)
        tx_polls++;
}

BOOL DWMAC_HWInit(struct dwmac_hw *which)
{
    assert(which == &hw);
    hw_init_calls++;
    if (!hw_init_ok)
        return FALSE;
    memset(registers, 0, sizeof(registers));
    status_script_len = status_script_pos = 0;
    return TRUE;
}

void DWMAC_SetMACAddress(struct dwmac_hw *which, const UBYTE *address)
{
    assert(which == &hw);
    (void)address;
}

void DWMAC_ReportEvents(struct DWMACBase *which, struct DWMACUnit *who,
                        ULONG events)
{
    assert(which == &base && who == &unit);
    last_events = events;
    events_reported++;
}

struct TypeStats *DWMAC_FindTypeStats(void *list, ULONG packet_type)
{
    (void)list;
    (void)packet_type;
    return NULL;
}

void DWMAC_RXPacket(struct DWMACBase *which, struct DWMACUnit *who,
                    struct eth_frame *frame, ULONG length)
{
    assert(which == &base && who == &unit);
    assert((UBYTE *)frame >= unit.dwu_RXBuf);
    assert((UBYTE *)frame < unit.dwu_RXBuf + GMAC3_RXDESC * unit.dwu_BufSize);
    if (rx_deliveries < sizeof(rx_lengths) / sizeof(rx_lengths[0]))
        rx_lengths[rx_deliveries] = length;
    rx_deliveries++;
}

void PutMsg(struct MsgPort *port, struct Message *message)
{
    struct Node *node = &message->mn_Node;
    node->next = NULL;
    if (port->mp_MsgList.tail)
        port->mp_MsgList.tail->next = node;
    else
        port->mp_MsgList.head = node;
    port->mp_MsgList.tail = node;
}

APTR GetMsg(struct MsgPort *port)
{
    return (APTR)RemHead(&port->mp_MsgList);
}

struct Node *RemHead(struct List *list)
{
    struct Node *node = list->head;
    if (node) {
        list->head = node->next;
        if (!list->head)
            list->tail = NULL;
        node->next = NULL;
    }
    return node;
}

void ReplyMsg(APTR message)
{
    assert(message != NULL && !dma_gate_held);
    replies++;
}

void Cause(struct Interrupt *interrupt)
{
    assert(interrupt == &unit.dwu_TXInt);
}

void Signal(struct Task *which, ULONG mask)
{
    assert(which == &task);
    signals++;
    signal_mask |= mask;
}

void ObtainSemaphore(struct SignalSemaphore *semaphore) { (void)semaphore; }
void ReleaseSemaphore(struct SignalSemaphore *semaphore) { (void)semaphore; }
struct Task *FindTask(APTR name) { (void)name; return &task; }
void Forbid(void) {}
void Permit(void) {}
ULONG Wait(ULONG mask) { (void)mask; return 0; }
void RemIntServer(ULONG number, struct Interrupt *interrupt)
{ (void)number; (void)interrupt; }

void FreeMem(APTR memory, ULONG size)
{
    assert(memory != NULL);
    if (free_calls < sizeof(free_sizes) / sizeof(free_sizes[0]))
        free_sizes[free_calls] = size;
    free_calls++;
}

void DWMAC_FlushUnit(struct DWMACBase *which, struct DWMACUnit *who,
                     UBYTE last_queue, BYTE error)
{
    assert(which == &base && who == &unit);
    (void)last_queue;
    (void)error;
}

void CopyMem(const APTR source, APTR destination, ULONG size)
{
    memcpy(destination, source, size);
}

static BOOL copy_payload(APTR destination, APTR source, ULONG length)
{
    assert(!dma_gate_held);
    memcpy(destination, source, length);
    return TRUE;
}

static void reset_fixture(void)
{
    ULONG i;
    assert(!dma_gate_held);
    memset(&unit, 0, sizeof(unit));
    memset(ports, 0, sizeof(ports));
    memset(descriptors, 0, sizeof(descriptors));
    memset(buffers, 0, sizeof(buffers));
    memset(registers, 0, sizeof(registers));
    status_script_len = status_script_pos = status_reads = status_writes = 0;
    tx_polls = replies = events_reported = last_events = 0;
    rx_deliveries = signals = signal_mask = hw_init_calls = 0;
    free_calls = cache_to_count = cache_from_count = 0;
    memset(rx_lengths, 0, sizeof(rx_lengths));
    memset(free_sizes, 0, sizeof(free_sizes));
    hw_init_ok = TRUE;
    hw.gmac3 = TRUE;
    unit.dwu_Base = &base;
    unit.dwu_HW = &hw;
    unit.dwu_Ops = &DWMAC_GMAC3_Ops;
    unit.dwu_Task = &task;
    unit.dwu_RequestPorts[WRITE_QUEUE] = &ports[WRITE_QUEUE];
    unit.dwu_RequestPorts[ADOPT_QUEUE] = &ports[ADOPT_QUEUE];
    unit.dwu_RequestPorts[EVENT_QUEUE] = &ports[EVENT_QUEUE];
    unit.dwu_RequestPorts[GENERAL_QUEUE] = &ports[GENERAL_QUEUE];
    for (i = 0; i < REQUEST_QUEUE_COUNT; i++)
        ports[i].mp_Flags = PA_IGNORE;
    unit.dwu_TXDesc = descriptors;
    unit.dwu_RXDesc = descriptors + GMAC3_TXDESC * 64;
    unit.dwu_TXBuf = buffers;
    unit.dwu_RXBuf = buffers + GMAC3_TXDESC * 1536;
    unit.dwu_BufSize = 1536;
    unit.dwu_MTU = ETH_MTU;
    unit.dwu_FrameMax = ETH_MTU + ETH_HEADERSIZE + ETH_CRCSIZE;
    unit.dwu_SpeedMbps = 100;
    unit.dwu_FullDuplex = TRUE;
    unit.dwu_DevAddr[0] = 0x02;
}

static struct IOSana2Req make_write_request(struct Opener *opener,
                                            UBYTE *payload, ULONG length,
                                            ULONG packet_number)
{
    struct IOSana2Req request;
    ULONG i;
    memset(&request, 0, sizeof(request));
    request.ios2_Req.io_Command = CMD_WRITE;
    request.ios2_DataLength = length;
    request.ios2_PacketType = 0x0800;
    request.ios2_BufferManagement = opener;
    request.ios2_Data = payload;
    request.ios2_DstAddr[0] = 0x02;
    request.ios2_DstAddr[5] = (UBYTE)packet_number;
    for (i = 0; i < length; i++)
        payload[i] = (UBYTE)(packet_number + i);
    return request;
}

static void queue_request(struct MsgPort *port, struct IOSana2Req *request)
{
    PutMsg(port, (struct Message *)request);
}

static void test_delayed_stop(void)
{
    const ULONG active = (1UL << 17) | (2UL << 20);
    reset_fixture();
    registers[GMAC3_DMA_OPMODE / 4] = GMAC3_DMA_OP_ST | GMAC3_DMA_OP_SR;
    registers[GMAC3_MAC_CONFIG / 4] = GMAC3_CONFIG_TE | GMAC3_CONFIG_RE;
    registers[GMAC3_DMA_STATUS / 4] = GMAC3_DMA_STAT_TI;
    status_script[0] = active;
    status_script[1] = active;
    status_script[2] = 0;
    status_script_len = 3;
    assert(DWMAC_GMAC3_Ops.stop(&unit));
    assert(status_reads == 3);
    assert(hw_init_calls == 0);
    assert(registers[GMAC3_DMA_INT_ENABLE / 4] == 0);
    assert((registers[GMAC3_DMA_OPMODE / 4] &
            (GMAC3_DMA_OP_ST | GMAC3_DMA_OP_SR)) == 0);
    assert((registers[GMAC3_MAC_CONFIG / 4] &
            (GMAC3_CONFIG_TE | GMAC3_CONFIG_RE)) == 0);
}

static void test_stuck_stop_reset_fallback(void)
{
    reset_fixture();
    status_script[0] = 1UL << 20;
    status_script_len = 1; /* stays active for all stop polls */
    assert(DWMAC_GMAC3_Ops.stop(&unit));
    assert(status_reads == 100000);
    assert(hw_init_calls == 1);
    assert(registers[GMAC3_DMA_STATUS / 4] == 0);
}

static void test_rx_bounds(void)
{
    static const struct {
        ULONG wire_length;
        BOOL valid;
        ULONG delivered_length;
    } cases[] = {
        { 17, FALSE, 0 },
        { 18, TRUE, 14 },
        { 1518, TRUE, 1514 },
        { 1522, TRUE, 1518 },
        { 1536, TRUE, 1532 },
        { 1537, FALSE, 0 },
        { 4000, FALSE, 0 },
    };
    ULONG i;

    reset_fixture();
    DWMAC_GMAC3_Ops.init_rings(&unit);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        volatile struct gmac3_desc *desc = GMAC3_RXD(&unit, 0);
        ULONG before_deliveries = rx_deliveries;
        ULONG before_bad = unit.dwu_Stats.BadData;
        unit.dwu_RXCurrent = 0;
        desc->des0 = (cases[i].wire_length << GMAC3_RDES0_FL_SHIFT) |
                     GMAC3_RDES0_FS | GMAC3_RDES0_LS;
        DWMAC_GMAC3_Ops.rx_process(&unit);
        assert(unit.dwu_RXCurrent == 1);
        assert(desc->des0 == GMAC3_RDES0_OWN);
        if (cases[i].valid) {
            assert(rx_deliveries == before_deliveries + 1);
            assert(rx_lengths[before_deliveries] == cases[i].delivered_length);
            assert(unit.dwu_Stats.BadData == before_bad);
        } else {
            assert(rx_deliveries == before_deliveries);
            assert(unit.dwu_Stats.BadData == before_bad + 1);
        }
    }
}

static void test_offline_reopen_with_pending_ti(void)
{
    struct Opener opener = { .tx_function = copy_payload };
    struct IOSana2Req requests[15];
    UBYTE payloads[15][20];
    ULONG i;
    volatile struct gmac3_desc *desc;

    reset_fixture();
    assert(DWMAC_GoOnline(&base, &unit));
    assert(unit.dwu_DMARunning && (unit.dwu_Flags & IFF_UP));

    for (i = 0; i < 15; i++) {
        requests[i] = make_write_request(&opener, payloads[i],
                                         sizeof(payloads[i]), i);
        queue_request(&ports[WRITE_QUEUE], &requests[i]);
    }
    lifecycle_run_tx_softint(&unit);
    assert(unit.dwu_TXHead == 15 && unit.dwu_TXTail == 0);
    assert(IsListEmpty(&ports[WRITE_QUEUE].mp_MsgList));
    assert(replies == 15);
    assert(unit.dwu_Stats.PacketsSent == 15);

    /* DMA finished every slot, but no interrupt has serviced the pending TI. */
    for (i = 0; i < 15; i++) {
        desc = GMAC3_TXD(&unit, i);
        assert(desc->des0 & GMAC3_TDES0_OWN);
        desc->des0 = GMAC3_TDES0_TCH;
    }
    registers[GMAC3_DMA_STATUS / 4] |=
        GMAC3_DMA_STAT_TI | GMAC3_DMA_STAT_NIS;
    assert(registers[GMAC3_DMA_STATUS / 4] & GMAC3_DMA_STAT_TI);
    assert(DWMAC_GoOffline(&base, &unit));
    assert(!(unit.dwu_Flags & IFF_UP));
    assert(!unit.dwu_DMARunning);
    assert(unit.dwu_TXHead == 15 && unit.dwu_TXTail == 0);
    assert(registers[GMAC3_DMA_STATUS / 4] & GMAC3_DMA_STAT_TI);

    /* Reopen resets the stale TI and cursors. No incoming IRQ is delivered. */
    assert(DWMAC_GoOnline(&base, &unit));
    assert(unit.dwu_TXHead == 0 && unit.dwu_TXTail == 0);
    assert(unit.dwu_RequestPorts[WRITE_QUEUE]->mp_Flags == PA_SOFTINT);
    assert(unit.dwu_DMARunning);
    assert((registers[GMAC3_DMA_STATUS / 4] & GMAC3_DMA_STAT_TI) == 0);

    {
        UBYTE payload[20];
        struct IOSana2Req first =
            make_write_request(&opener, payload, sizeof(payload), 99);
        ULONG polls_before = tx_polls;
        ULONG replies_before = replies;
        queue_request(&ports[WRITE_QUEUE], &first);
        lifecycle_run_tx_softint(&unit);
        assert(first.ios2_Req.io_Error == 0);
        assert(first.ios2_WireError == 0);
        assert(replies == replies_before + 1);
        assert(unit.dwu_TXHead == 1 && unit.dwu_TXTail == 0);
        assert(tx_polls == polls_before + 1);
        desc = GMAC3_TXD(&unit, 0);
        assert(desc->des0 & GMAC3_TDES0_OWN);
    }
}

enum CopyTransition {
    COPY_OFFLINE,
    COPY_REOPEN,
    COPY_FATAL
};
static enum CopyTransition transition;

static BOOL copy_across_dma_transition(APTR destination, APTR source, ULONG length)
{
    assert(copy_payload(destination, source, length));

    if (transition == COPY_FATAL)
    {
        registers[GMAC3_DMA_STATUS / 4] = GMAC3_DMA_STAT_FBE | GMAC3_DMA_STAT_AIS;
        lifecycle_run_irq(&unit);
    }
    else
    {
        assert(DWMAC_GoOffline(&base, &unit));
        if (transition == COPY_REOPEN)
            assert(DWMAC_GoOnline(&base, &unit));
    }

    return TRUE;
}

static void test_dma_transition_during_copy(enum CopyTransition mode)
{
    struct Opener opener = { .tx_function = copy_across_dma_transition };
    UBYTE payload[20];
    struct IOSana2Req request;

    reset_fixture();
    assert(DWMAC_GoOnline(&base, &unit));
    transition = mode;
    request = make_write_request(&opener, payload, sizeof(payload), 1);
    queue_request(&ports[WRITE_QUEUE], &request);
    lifecycle_run_tx_softint(&unit);

    assert(request.ios2_Req.io_Error == S2ERR_OUTOFSERVICE);
    assert(request.ios2_WireError == S2WERR_UNIT_OFFLINE);
    assert(tx_polls == 0 && replies == 1 && unit.dwu_TXHead == 0);
    assert(!(GMAC3_TXD(&unit, 0)->des0 & GMAC3_TDES0_OWN));
    assert(unit.dwu_DMARunning == (mode == COPY_REOPEN));

    if (mode == COPY_FATAL)
        assert(unit.dwu_DMAFault && DWMAC_GoOffline(&base, &unit));
    if (mode != COPY_REOPEN)
        assert(DWMAC_GoOnline(&base, &unit));

    opener.tx_function = copy_payload;
    request = make_write_request(&opener, payload, sizeof(payload), 2);
    queue_request(&ports[WRITE_QUEUE], &request);
    lifecycle_run_tx_softint(&unit);
    assert(request.ios2_Req.io_Error == 0 && replies == 2 && tx_polls == 1);
    assert(unit.dwu_TXHead == 1 && (GMAC3_TXD(&unit, 0)->des0 & GMAC3_TDES0_OWN));
}

static void test_tx_completion_cache_line(void)
{
    BOOL error;
    volatile struct gmac3_desc *desc;

    reset_fixture();
    DWMAC_GMAC3_Ops.init_rings(&unit);
    desc = GMAC3_TXD(&unit, 1);
    desc->des0 = GMAC3_TDES0_OWN;
    assert(!DWMAC_GMAC3_Ops.tx_complete(&unit, 1, &error));
    desc->des0 = GMAC3_TDES0_ES;
    assert(DWMAC_GMAC3_Ops.tx_complete(&unit, 1, &error));
    assert(error && cache_from_count == 2);
}

static void test_fatal_offline_restart(void)
{
    struct IOSana2Req write = {0};
    write.ios2_Req.io_Unit = &unit;
    write.ios2_Req.io_Command = CMD_WRITE;
    reset_fixture();
    assert(DWMAC_GoOnline(&base, &unit));
    registers[GMAC3_DMA_STATUS / 4] =
        GMAC3_DMA_STAT_FBE | GMAC3_DMA_STAT_NIS | GMAC3_DMA_STAT_AIS;
    lifecycle_run_irq(&unit);
    assert(unit.dwu_DMAFault);
    assert(!unit.dwu_DMARunning);
    assert(signals == 1 && (signal_mask & SIGBREAKF_CTRL_E));
    assert(unit.dwu_Flags & IFF_UP); /* The unit task has not run yet. */
    assert(lifecycle_cmd_write(&base, &write));
    assert(write.ios2_Req.io_Error == S2ERR_OUTOFSERVICE);
    assert(write.ios2_WireError == S2WERR_UNIT_OFFLINE);
    assert(IsListEmpty(&ports[WRITE_QUEUE].mp_MsgList));
    assert(DWMAC_GoOffline(&base, &unit));
    assert(!unit.dwu_DMAFault);
    assert(last_events & S2EVENT_OFFLINE);
    assert(last_events & S2EVENT_ERROR);
    assert(last_events & S2EVENT_HARDWARE);
    struct IOSana2Req online = {0};
    online.ios2_Req.io_Unit = &unit;
    unit.dwu_Flags |= IFF_CONFIGURED;
    hw_init_ok = FALSE;
    assert(lifecycle_cmd_online(&base, &online));
    assert(online.ios2_Req.io_Error == S2ERR_OUTOFSERVICE);
    assert(online.ios2_WireError == S2WERR_RCVRBLE_HDW_ERR);
    assert(!unit.dwu_DMARunning);
    hw_init_ok = TRUE;
    online.ios2_Req.io_Error = 0;
    online.ios2_WireError = 0;
    assert(lifecycle_cmd_online(&base, &online));
    assert(online.ios2_Req.io_Error == 0 && online.ios2_WireError == 0);
    assert(unit.dwu_DMARunning && (unit.dwu_Flags & IFF_UP));
}

static void test_delete_retries_failed_reset(void)
{
    reset_fixture();
    unit.dwu_Flags = IFF_UP;
    unit.dwu_TXInt.is_Node.ln_Type = NT_INTERRUPT;
    unit.dwu_RequestPorts[WRITE_QUEUE] = &ports[WRITE_QUEUE];
    unit.dwu_DescMem = descriptors;
    unit.dwu_DescMemSize = sizeof(descriptors);
    unit.dwu_BufMem = buffers;
    unit.dwu_BufMemSize = sizeof(buffers);
    status_script[0] = 1UL << 20;
    status_script_len = 1;
    hw_init_ok = FALSE;

    assert(!DWMAC_DeleteUnit(&base, &unit));
    assert(unit.dwu_DMAStopFailed);
    assert(free_calls == 0);

    /* Expunge retries the stop/reset and still must retain DMA memory. */
    assert(!DWMAC_DeleteUnit(&base, &unit));
    assert(unit.dwu_DMAStopFailed);
    assert(free_calls == 0);

    hw_init_ok = TRUE;
    assert(DWMAC_DeleteUnit(&base, &unit));
    assert(!unit.dwu_DMAStopFailed);
    assert(free_calls == REQUEST_QUEUE_COUNT + 3);
    assert(free_sizes[free_calls - 3] == sizeof(descriptors));
    assert(free_sizes[free_calls - 2] == sizeof(buffers));
    assert(free_sizes[free_calls - 1] == sizeof(unit));
}

int main(void)
{
    reset_fixture();
    assert(lifecycle_check_dma_range(0xfffff000UL, 4096));
    assert(!lifecycle_check_dma_range(0xfffff000UL, 4097));
#if UINTPTR_MAX > UINT32_MAX
    assert(!lifecycle_check_dma_range((IPTR)UINT64_C(0x100000000), 1));
#endif
    test_delayed_stop();
    test_stuck_stop_reset_fallback();
    test_rx_bounds();
    test_tx_completion_cache_line();
    test_offline_reopen_with_pending_ti();
    test_fatal_offline_restart();
    test_dma_transition_during_copy(COPY_OFFLINE);
    test_dma_transition_during_copy(COPY_REOPEN);
    test_dma_transition_during_copy(COPY_FATAL);
    test_delete_retries_failed_reset();
    puts("DWMAC lifecycle, DMA stop/recovery, RX bounds, and TX across DMA transitions: passed");
    return 0;
}
