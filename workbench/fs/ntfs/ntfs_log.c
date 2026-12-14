/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

#include "ntfs_log.h"
#include "ntfs_log_memory.h"
#include "ntfs_record.h"

#define LOG_MAX_PAGE_BYTES 65536u
#define LOG_ERASED_CHUNK_BYTES 32768u
#define LOG_RESTART_HEADER_BYTES 30u
#define LOG_RESTART_AREA_BYTES 44u
#define LOG_CLIENT_BYTES 160u
#define LOG_RECORD_HEADER_BYTES 48u
#define LOG_RECORD_PAGE_HEADER_BYTES 40u
#define LOG_CHECKPOINT_BYTES 64u
#define LOG_PAGE_RECORD_END 1u
#define LOG_CLIENT_RECORD 1u
#define LOG_CLIENT_RESTART 2u
#define LOG_CLEAN_DISMOUNT 2u
#define LOG_NO_CLIENT 0xffffu

static int LogPageSize(uint32_t bytes)
{
    return bytes >= NTFS_LOG_SECTOR_BYTES && bytes <= LOG_MAX_PAGE_BYTES &&
        !(bytes & (bytes - 1));
}

static int LogBytesErased(const uint8_t *block, uint32_t bytes)
{
    uint32_t i, word;

    /* The probe reads whole sectors. */
    for (i = 0; i < bytes; i += sizeof(word)) {
        memcpy(&word, block + i, sizeof(word));
        if (word != UINT32_MAX)
            return 0;
    }
    return 1;
}

uint32_t NTFSLogScratchBytes(const uint8_t *header)
{
    uint32_t system_page, record_page;

    if (LogBytesErased(header, NTFS_LOG_SECTOR_BYTES))
        return LOG_ERASED_CHUNK_BYTES;
    if (memcmp(header, "RSTR", 4))
        return 0;
    system_page = NTFSGet32(header + 16);
    record_page = NTFSGet32(header + 20);
    if (!LogPageSize(system_page) || !LogPageSize(record_page))
        return 0;
    return (system_page > record_page ? system_page : record_page) + record_page;
}

/* A lost primary header gives no page size. Probe only possible
 * locations of the second restart header, never the log's records. */
int NTFSReadLogHeader(const struct NTFSLogSource *source, uint8_t *header)
{
    uint8_t candidate[NTFS_LOG_SECTOR_BYTES];
    uint32_t at;

    if (source->size < NTFS_LOG_SECTOR_BYTES ||
        !source->read(source->context, 0, header, NTFS_LOG_SECTOR_BYTES))
        return 0;
    if (!LogBytesErased(header, NTFS_LOG_SECTOR_BYTES))
        return 1;
    for (at = NTFS_LOG_SECTOR_BYTES; at <= LOG_MAX_PAGE_BYTES && 2 * at <= source->size; at *= 2) {
        if (!source->read(source->context, at, candidate, sizeof(candidate)))
            return 0;
        if (!memcmp(candidate, "RSTR", 4) && NTFSGet32(candidate + 16) == at &&
            NTFSLogScratchBytes(candidate)) {
            memcpy(header, candidate, sizeof(candidate));
            break;
        }
    }
    return 1;
}

/* A torn or erased page can be replaced using a checked pending peer.
 * Other invalid structures may belong to a different log. */
int NTFSDecodeLogRestart(uint8_t *page, uint32_t bytes, uint64_t stream_bytes,
                            struct NTFSLogRestart *restart)
{
    uint32_t offset = NTFSGet16(page + 24), minor = NTFSGet16(page + 26);
    uint32_t fixups = NTFSGet16(page + 4), fixup_end = fixups + 2 * NTFSGet16(page + 6);
    const uint8_t *area, *entry;
    uint32_t length, clients, array;
    enum NTFSRecordResult fixup_result;

    if (NTFSGet32(page) == UINT32_MAX && LogBytesErased(page, bytes))
        return -1;
    restart->system_page = NTFSGet32(page + 16);
    restart->record_page = NTFSGet32(page + 20);
    restart->major = NTFSGet16(page + 28);
    if (restart->system_page != bytes || !LogPageSize(restart->record_page) ||
        !((restart->major == 1 && minor == 1) || (restart->major == 2 && minor == 0)) ||
        fixups < LOG_RESTART_HEADER_BYTES || offset < fixup_end || (offset & 7) ||
        offset > bytes - LOG_RESTART_AREA_BYTES)
        return 0;
    fixup_result = NTFSDecodeRecord(page, bytes, "RSTR");
    if (fixup_result == NTFS_RECORD_TORN) {
        /* The first sector's LSN raises the minimum replay endpoint even
         * when a later sector did not make it to disk. */
        if (offset > NTFS_LOG_SECTOR_BYTES - 2 - sizeof(restart->lsn))
            return 0;
        restart->lsn = NTFSGet64(page + offset);
        return -1;
    }
    if (fixup_result != NTFS_RECORD_OK)
        return 0;
    area = page + offset;
    length = NTFSGet16(area + 20);
    restart->size = NTFSGet64(area + 24);
    restart->client = NTFSGet16(area + 12);
    clients = restart->client_count = NTFSGet16(area + 8);
    restart->free_client = NTFSGet16(area + 10);
    if (length < LOG_RESTART_AREA_BYTES || length > bytes - offset ||
        restart->size < 2 * bytes + restart->record_page || restart->size > stream_bytes ||
        (restart->client != LOG_NO_CLIENT && restart->client >= clients))
        return 0;

    restart->lsn = NTFSGet64(area);
    restart->clean = (NTFSGet16(area + 14) & LOG_CLEAN_DISMOUNT) ||
        restart->client == LOG_NO_CLIENT;
    restart->sequence_bits = NTFSGet32(area + 16);
    restart->last_record_bytes = NTFSGet32(area + 32);
    restart->record_header = NTFSGet16(area + 36);
    restart->page_data = NTFSGet16(area + 38);
    array = NTFSGet16(area + 22);
    if (restart->client == LOG_NO_CLIENT || array < LOG_RESTART_AREA_BYTES || array > length ||
        restart->client >= (length - array) / LOG_CLIENT_BYTES)
        return 1;

    entry = area + array + LOG_CLIENT_BYTES * restart->client;
    if (NTFSGet16(entry + 16) == LOG_NO_CLIENT && NTFSGet16(entry + 18) == LOG_NO_CLIENT &&
        NTFSGet32(entry + 28) == 8 && !memcmp(entry + 32, "N\0T\0F\0S\0", 8)) {
        restart->ntfs_client = 1;
        restart->oldest = NTFSGet64(entry);
        restart->checkpoint = NTFSGet64(entry + 8);
        restart->client_sequence = NTFSGet16(entry + 20);
    }
    return 1;
}

static int LogGeometryMatches(const struct NTFSLogRestart *a, const struct NTFSLogRestart *b)
{
    return a->major == b->major && a->system_page == b->system_page &&
        a->record_page == b->record_page && a->size == b->size &&
        a->sequence_bits == b->sequence_bits && a->page_data == b->page_data &&
        a->record_header == b->record_header;
}

int NTFSDecodeLogPage(uint8_t *page, const struct NTFSLogRestart *restart)
{
    uint32_t fixup = NTFSGet16(page + 4);
    uint32_t fixup_end = fixup + 2 * NTFSGet16(page + 6);
    uint32_t end = NTFSGet16(page + 24);

    /* Windows leaves the next record offset zero on a page that no
     * record ends on, such as the middle of a large checkpoint dump. */
    return fixup >= LOG_RECORD_PAGE_HEADER_BYTES && fixup_end <= restart->page_data &&
        ((!end && !(NTFSGet32(page + 16) & LOG_PAGE_RECORD_END)) ||
         (end >= restart->page_data && end <= restart->record_page && !(end & 7))) &&
        NTFSDecodeRecord(page, restart->record_page, "RCRD") == NTFS_RECORD_OK;
}

uint64_t NTFSLogOffset(uint64_t lsn, uint32_t sequence_bits)
{
    return (lsn << sequence_bits) >> (sequence_bits - 3);
}

/* Analysis starts at the checkpoint's start LSN. Here we can prove the
 * window is empty, or contains one in-page no-op followed by the checkpoint.
 */
static int EmptyCheckpointWindow(const uint8_t *page, const struct NTFSLogRestart *restart,
                                 uint64_t home, uint32_t in_page, const uint8_t *checkpoint)
{
    uint64_t start = NTFSGet64(checkpoint + 8), offset;
    uint32_t at, size;
    const uint8_t *record, *data;

    if (!start || start == restart->lsn)
        return 1;
    offset = NTFSLogOffset(start, restart->sequence_bits);
    if (start >= restart->lsn || offset < home + restart->page_data ||
        offset >= home + in_page)
        return 0;
    at = offset - home;
    if (in_page - at < restart->record_header + 4u)
        return 0;
    record = page + at;
    size = NTFSGet32(record + 24);
    data = record + restart->record_header;
    return NTFSGet64(record) == start && NTFSGet32(record + 32) == LOG_CLIENT_RECORD &&
        NTFSGet16(record + 28) == restart->client_sequence && NTFSGet16(record + 30) == restart->client &&
        !NTFSGet16(record + 40) && !NTFSGet64(record + 16) &&
        size >= 4 && size <= in_page - at - restart->record_header &&
        ((size + 7u) & ~7u) == in_page - at - restart->record_header &&
        !NTFSGet16(data) && !NTFSGet16(data + 2);
}

/* A checkpoint whose dirty-page and transaction tables are empty can still
 * be followed by writes. Read the home and tail pages before trusting it.
 */
static int CheckpointClosesLog(const struct NTFSLogSource *source, const struct NTFSLogRestart *restart,
                               uint8_t *page, uint8_t *saved)
{
    uint32_t bytes = restart->record_page, header = restart->record_header;
    uint64_t tail = 2 * (uint64_t)restart->system_page;
    uint64_t first_record = tail + (restart->major == 1 ? NTFS_LOG1_TAIL_PAGES : NTFS_LOG2_TAIL_PAGES) * bytes;
    uint64_t offset, home, pos;
    uint32_t in_page, end, client_bytes;
    const uint8_t *record, *checkpoint;

    if (!restart->ntfs_client || !restart->lsn || restart->checkpoint != restart->lsn ||
        restart->sequence_bits < 3 || restart->sequence_bits >= 64 ||
        header < LOG_RECORD_HEADER_BYTES || header > bytes || (header & 7) ||
        restart->page_data < LOG_RECORD_PAGE_HEADER_BYTES || restart->page_data >= bytes ||
        (restart->page_data & 7) || tail % bytes || restart->size % bytes)
        return 0;
    offset = NTFSLogOffset(restart->checkpoint, restart->sequence_bits);
    if (offset < first_record || offset >= restart->size)
        return 0;
    home = offset & ~((uint64_t)bytes - 1);
    in_page = (uint32_t)(offset - home);
    if (in_page < restart->page_data || in_page > bytes - header ||
        !source->read(source->context, home, page, bytes) || !NTFSDecodeLogPage(page, restart))
        return 0;
    end = NTFSGet16(page + 24);
    record = page + in_page;
    client_bytes = NTFSGet32(record + 24);
    if (NTFSGet64(record) != restart->checkpoint || NTFSGet64(page + 32) != restart->lsn ||
        NTFSGet16(record + 28) != restart->client_sequence || NTFSGet16(record + 30) != restart->client ||
        NTFSGet32(record + 32) != LOG_CLIENT_RESTART || NTFSGet16(record + 40) ||
        client_bytes < LOG_CHECKPOINT_BYTES || end < in_page + header || client_bytes > end - in_page - header ||
        ((client_bytes + 7u) & ~7u) != end - in_page - header)
        return 0;
    checkpoint = record + header;
    if (NTFSGet64(checkpoint + 32) || NTFSGet64(checkpoint + 40) ||
        NTFSGet32(checkpoint + 56) || NTFSGet32(checkpoint + 60) ||
        !EmptyCheckpointWindow(page, restart, home, in_page, checkpoint))
        return 0;

    memcpy(saved, page + restart->page_data, end - restart->page_data);
    for (pos = tail; pos < restart->size; pos += bytes) {
        if (pos == home)
            continue;
        if (!source->read(source->context, pos, page, bytes))
            return 0;
        if (LogBytesErased(page, bytes))
            continue;
        if (!NTFSDecodeLogPage(page, restart) || NTFSGet64(page + 32) > restart->lsn)
            return 0;
        if (pos < first_record && restart->major == 1) {
            /* LFS 1.1 tail copies have the home byte offset at +8. */
            if (NTFSGet64(page + 8) != home || NTFSGet64(page + 32) != restart->lsn ||
                NTFSGet16(page + 24) != end || !(NTFSGet32(page + 16) & LOG_PAGE_RECORD_END) ||
                memcmp(saved, page + restart->page_data, end - restart->page_data))
                return 0;
        } else if (NTFSGet64(page + 8) > restart->lsn ||
                   (NTFSGet64(page + 8) == restart->lsn &&
                    (NTFSGet64(page + 32) != restart->lsn || NTFSGet16(page + 24) != end ||
                     !(NTFSGet32(page + 16) & LOG_PAGE_RECORD_END) ||
                     memcmp(saved, page + restart->page_data, end - restart->page_data)))) {
            return 0;
        }
    }
    return 1;
}

/* A restart copy can keep its own update-sequence tag when only
 * its first sector changes. The saved sector trailers are unchanged. */
static void RetagRestart(uint8_t *page, uint32_t bytes, uint16_t tag)
{
    unsigned at;

    NTFSPut16(page + NTFSGet16(page + 4), tag);
    for (at = NTFS_LOG_SECTOR_BYTES; at <= bytes; at += NTFS_LOG_SECTOR_BYTES)
        NTFSPut16(page + at - 2, tag);
}

/* Closing the log can publish a clean copy at the pending copy's LSN.
 * Require the exact closure and verify that no later log record exists. */
static int MatchesClosedRestart(const struct NTFSLogSource *source, uint8_t *page,
                                 uint32_t scratch_bytes, uint32_t pending_offset,
                                 const struct NTFSLogRestart *closed)
{
    uint32_t bytes = closed->system_page, record_page = closed->record_page;
    unsigned tag_offset;
    uint64_t at = 2u * bytes, first_record = at + (closed->major == 1 ? NTFS_LOG1_TAIL_PAGES : NTFS_LOG2_TAIL_PAGES) * record_page;

    if (bytes > scratch_bytes / 2 || !source->read(source->context, pending_offset, page, bytes))
        return 0;
    if (!NTFSCloseLogRestartPage(page, page + bytes, bytes, source->size, closed->lsn, closed->last_record_bytes))
        return -1;
    if (!source->read(source->context, bytes - pending_offset, page, bytes))
        return 0;
    /* The two restart copies need not use the same fixup tag. Use the
     * checked closed copy's tag for the otherwise exact comparison. */
    tag_offset = NTFSGet16(page + bytes + 4);
    if (NTFSGet16(page + 4) != tag_offset)
        return -1;
    RetagRestart(page + bytes, bytes, NTFSGet16(page + tag_offset));
    if (memcmp(page, page + bytes, bytes) || closed->size != source->size ||
        first_record >= closed->size || at % record_page || closed->size % record_page)
        return -1;
    for (; at < closed->size; at += record_page) {
        unsigned last_offset = at < first_record && closed->major == 1 ? 32 : 8;

        if (!source->read(source->context, at, page, NTFS_LOG_SECTOR_BYTES))
            return 0;
        /* The first sector may report a newer LSN even if a later
         * sector of that page did not make it to disk. */
        if (!memcmp(page, "RCRD", 4) && (NTFSGet64(page + last_offset) > closed->lsn ||
            ((NTFSGet32(page + 16) & LOG_PAGE_RECORD_END) && NTFSGet64(page + 32) > closed->lsn)))
            return -1;
    }
    return 1;
}

static int SelectLogRestart(const struct NTFSLogSource *source, const uint8_t *header,
                            uint8_t *page, uint32_t scratch_bytes, struct NTFSLogRestart *latest,
                            int recover)
{
    struct NTFSLogRestart a = {0}, b = {0};
    uint32_t bytes = NTFSGet32(header + 16);
    int first, second;

    if (memcmp(header, "RSTR", 4) || !LogPageSize(bytes) || bytes > scratch_bytes ||
        2 * bytes > source->size || !source->read(source->context, 0, page, bytes))
        return 0;
    first = NTFSDecodeLogRestart(page, bytes, source->size, &a);
    if (!first || (!recover && first < 0) || !source->read(source->context, bytes, page, bytes))
        return 0;
    second = NTFSDecodeLogRestart(page, bytes, source->size, &b);
    if (recover && ((first == 1 && second == -1) || (second == 1 && first == -1))) {
        *latest = first > 0 ? a : b;
        if (latest->clean || !latest->ntfs_client || !latest->checkpoint ||
            latest->checkpoint > latest->lsn)
            return 0;
        latest->restart_page_offset = first > 0 ? 0 : bytes;
        latest->replay_floor = first > 0 ? b.lsn : a.lsn;
        if (latest->replay_floor < latest->lsn)
            latest->replay_floor = latest->lsn;
        return 1;
    }
    if (first != 1 || second != 1 || !LogGeometryMatches(&a, &b))
        return 0;
    if (a.lsn == b.lsn && a.clean != b.clean) {
        const struct NTFSLogRestart *closed = a.clean ? &a : &b;
        uint32_t pending_offset = a.clean ? bytes : 0;
        int matched = MatchesClosedRestart(source, page, scratch_bytes, pending_offset, closed);

        if (matched != 1)
            return matched;
        *latest = *closed;
        latest->restart_page_offset = bytes - pending_offset;
        return 1;
    }
    if (a.lsn == b.lsn && (a.client != b.client ||
                         a.client_sequence != b.client_sequence || a.checkpoint != b.checkpoint))
        return -1;
    *latest = a.lsn >= b.lsn ? a : b;
    latest->restart_page_offset = a.lsn >= b.lsn ? 0 : bytes;
    return 1;
}

int NTFSSelectLogRestart(const struct NTFSLogSource *source, const uint8_t *header,
                         uint8_t *page, uint32_t scratch_bytes, struct NTFSLogRestart *latest)
{
    return SelectLogRestart(source, header, page, scratch_bytes, latest, 0);
}

int NTFSSelectRecoveryRestart(const struct NTFSLogSource *source, const uint8_t *header,
                              uint8_t *page, uint32_t scratch_bytes, struct NTFSLogRestart *latest)
{
    return SelectLogRestart(source, header, page, scratch_bytes, latest, 1);
}

int NTFSCloseLogRestartPage(uint8_t *scratch, uint8_t *output, uint32_t bytes,
                            uint64_t stream_bytes, uint64_t lsn, uint32_t record_bytes)
{
    struct NTFSLogRestart restart = {0};
    uint8_t *area, *client;

    if (NTFSDecodeLogRestart(scratch, bytes, stream_bytes, &restart) != 1 ||
        restart.clean || !restart.ntfs_client || restart.client != 0 || lsn < restart.lsn)
        return 0;
    area = scratch + NTFSGet16(scratch + 24);
    if (NTFSGet16(area + 8) != 1)
        return 0;
    client = area + NTFSGet16(area + 22);
    NTFSPut64(area, lsn);
    NTFSPut16(area + 10, 0); /* the only client returns to the free list */
    NTFSPut16(area + 12, LOG_NO_CLIENT);
    NTFSPut16(area + 14, NTFSGet16(area + 14) | LOG_CLEAN_DISMOUNT);
    NTFSPut32(area + 32, record_bytes);
    NTFSPut64(client, 0);
    NTFSPut64(client + 8, 0);
    return NTFSEncodeRecord(scratch, output, bytes, "RSTR") == NTFS_RECORD_OK;
}

/* Build both replacements before the caller starts writing. Retaining
 * each copy's tag leaves its other sectors intact across publication. */
int NTFSBuildLogCloseSectors(const struct NTFSLogSource *source, uint64_t newest,
                             uint32_t record_bytes, uint8_t sectors[2][NTFS_LOG_SECTOR_BYTES],
                             uint32_t *peer_offset, uint8_t *pending, int *advance)
{
    uint8_t header[NTFS_LOG_SECTOR_BYTES], *work = NULL;
    struct NTFSLogRestart restart;
    uint32_t bytes, scratch_bytes, at;
    int ok = 0;

    *advance = 0;
    if (!NTFSReadLogHeader(source, header) || memcmp(header, "RSTR", 4) ||
        !(scratch_bytes = NTFSLogScratchBytes(header)))
        return 0;
    bytes = NTFSGet32(header + 16);
    work = malloc(2u * bytes > scratch_bytes ? 2u * bytes : scratch_bytes);
    if (!work || NTFSSelectLogRestart(source, header, work, scratch_bytes, &restart) != 1 ||
        restart.clean || restart.size != source->size ||
        !source->read(source->context, restart.restart_page_offset, work, bytes))
        goto done;
    if (pending && restart.lsn < newest) {
        unsigned area = NTFSGet16(work + 24), client = area + NTFSGet16(work + area + 22);

        /* Both forms must share the original trailing sectors. */
        if (area + 36u > NTFS_LOG_SECTOR_BYTES - 2 || client + 16u > NTFS_LOG_SECTOR_BYTES - 2)
            goto done;
        memcpy(pending, work, NTFS_LOG_SECTOR_BYTES);
        NTFSPut64(pending + area, newest);
        NTFSPut32(pending + area + 32, record_bytes);
        *advance = 1;
    }
    if (!NTFSCloseLogRestartPage(work, work + bytes, bytes, source->size, newest, record_bytes))
        goto done;

    for (at = 0; at < 2u * bytes; at += bytes) {
        uint8_t *before = work, *closed = work + bytes;
        unsigned tag_offset = NTFSGet16(closed + 4);

        if (!source->read(source->context, at, before, bytes) || NTFSGet16(before + 4) != tag_offset ||
            NTFSGet16(before + 6) != NTFSGet16(closed + 6))
            goto done;
        RetagRestart(closed, bytes, NTFSGet16(before + tag_offset));
        if (memcmp(before + NTFS_LOG_SECTOR_BYTES, closed + NTFS_LOG_SECTOR_BYTES,
                   bytes - NTFS_LOG_SECTOR_BYTES))
            goto done;
        memcpy(sectors[at / bytes], closed, NTFS_LOG_SECTOR_BYTES);
        if (*advance && at != restart.restart_page_offset)
            RetagRestart(pending, NTFS_LOG_SECTOR_BYTES, NTFSGet16(before + tag_offset));
    }
    *peer_offset = bytes - restart.restart_page_offset;
    ok = 1;
done:
    free(work);
    return ok;
}

uint32_t NTFSBuildCleanLogRestart(const struct NTFSLogSource *source, const uint8_t *header,
                                  uint8_t *scratch, uint32_t scratch_bytes, uint64_t lsn,
                                  uint32_t record_bytes)
{
    struct NTFSLogRestart restart;
    uint32_t bytes;

    if (NTFSSelectRecoveryRestart(source, header, scratch, scratch_bytes, &restart) != 1 ||
        lsn < restart.replay_floor)
        return 0;
    bytes = restart.system_page;
    if (bytes > scratch_bytes / 2 ||
        !source->read(source->context, restart.restart_page_offset, scratch, bytes) ||
        !NTFSCloseLogRestartPage(scratch, scratch + bytes, bytes, source->size, lsn, record_bytes))
        return 0;
    memcpy(scratch, scratch + bytes, bytes);
    return bytes;
}

static enum NTFSLogState InspectLog(const struct NTFSLogSource *source, const uint8_t *header,
                                    void *scratch, uint32_t scratch_bytes, int recover)
{
    struct NTFSLogRestart latest;
    uint32_t required = NTFSLogScratchBytes(header), page_bytes;
    int selected;
    uint8_t *page = scratch;
    uint64_t offset;

    if (!required || required > scratch_bytes ||
        source->size < 2 * NTFS_LOG_SECTOR_BYTES || source->size % NTFS_LOG_SECTOR_BYTES)
        return NTFS_LOG_UNKNOWN;
    if (LogBytesErased(header, NTFS_LOG_SECTOR_BYTES)) {
        for (offset = NTFS_LOG_SECTOR_BYTES; offset < source->size;) {
            uint64_t remaining = source->size - offset;
            uint32_t bytes = remaining < required ? (uint32_t)remaining : required;

            if (!source->read(source->context, offset, page, bytes) || !LogBytesErased(page, bytes))
                return NTFS_LOG_UNKNOWN;
            offset += bytes;
        }
        return NTFS_LOG_CLEAN;
    }

    selected = SelectLogRestart(source, header, page, scratch_bytes, &latest, recover);
    if (selected <= 0)
        return selected ? NTFS_LOG_PENDING : NTFS_LOG_UNKNOWN;
    if (latest.replay_floor)
        return NTFS_LOG_PENDING;
    page_bytes = latest.system_page > latest.record_page ? latest.system_page : latest.record_page;
    if (page_bytes + latest.record_page > scratch_bytes)
        return NTFS_LOG_UNKNOWN;
    if (latest.clean || CheckpointClosesLog(source, &latest, page, page + page_bytes))
        return NTFS_LOG_CLEAN;
    return NTFS_LOG_PENDING;
}

enum NTFSLogState NTFSInspectLog(const struct NTFSLogSource *source, const uint8_t *header,
                                void *scratch, uint32_t scratch_bytes)
{
    return InspectLog(source, header, scratch, scratch_bytes, 0);
}

enum NTFSLogState NTFSInspectRecoveryLog(const struct NTFSLogSource *source, const uint8_t *header,
                                        void *scratch, uint32_t scratch_bytes)
{
    return InspectLog(source, header, scratch, scratch_bytes, 1);
}
