/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_H
#define NTFS_LOG_H

#include <stdint.h>

#define NTFS_LOG_SECTOR_BYTES 512u
#define NTFS_LOG1_TAIL_PAGES 2u
#define NTFS_LOG2_TAIL_PAGES 32u
#define NTFS_LOG2_PAGE_FILE_OFFSET 60u
#define NTFS_LOG_SYSTEM_PAGE 4096u

/* Offsets refer to the unnamed $DATA stream of $LogFile. The size is
 * that of the log within it, which the restart area records. */
struct NTFSLogSource {
    void *context;
    uint64_t size;
    int (*read)(void *, uint64_t, void *, uint32_t);
};

/* LFS rounds $LogFile down to whole system pages and never uses the
 * rest. Small-cluster volumes can have such a tail. */
static inline uint64_t NTFSLogBytes(uint64_t stream_bytes)
{
    return stream_bytes & ~(uint64_t)(NTFS_LOG_SYSTEM_PAGE - 1);
}

enum NTFSLogState {
    NTFS_LOG_UNKNOWN,
    NTFS_LOG_CLEAN,
    NTFS_LOG_PENDING
};

struct NTFSLogRestart {
    uint64_t lsn;
    uint64_t checkpoint, oldest;
    uint64_t size;
    uint64_t replay_floor; /* nonzero when a pending restart lost its peer */
    uint32_t system_page;
    uint32_t restart_page_offset;
    uint32_t record_page;
    uint32_t sequence_bits;
    uint32_t last_record_bytes;
    uint16_t record_header;
    uint16_t page_data;
    uint16_t client;
    uint16_t client_count, free_client;
    uint16_t client_sequence;
    uint16_t major;
    int clean;
    int ntfs_client;
};

/* The restart area can be selected, unreadable (0), or contradictory (-1). */
int NTFSSelectLogRestart(const struct NTFSLogSource *, const uint8_t *, uint8_t *, uint32_t, struct NTFSLogRestart *);
int NTFSSelectRecoveryRestart(const struct NTFSLogSource *, const uint8_t *, uint8_t *, uint32_t, struct NTFSLogRestart *);
int NTFSReadLogHeader(const struct NTFSLogSource *, uint8_t *);
uint32_t NTFSBuildCleanLogRestart(const struct NTFSLogSource *, const uint8_t *,
                                  uint8_t *, uint32_t, uint64_t, uint32_t);
int NTFSBuildLogCloseSectors(const struct NTFSLogSource *, uint64_t, uint32_t,
                             uint8_t [2][NTFS_LOG_SECTOR_BYTES], uint32_t *,
                             uint8_t *, int *);
/* Returns 1 for a valid restart, -1 for a torn or erased page, 0 otherwise.
 * For a torn RSTR, the page geometry and first-sector LSN are available.
 * An erased page leaves the description untouched. */
int NTFSDecodeLogRestart(uint8_t *, uint32_t, uint64_t, struct NTFSLogRestart *);
int NTFSCloseLogRestartPage(uint8_t *, uint8_t *, uint32_t, uint64_t, uint64_t, uint32_t);
int NTFSDecodeLogPage(uint8_t *, const struct NTFSLogRestart *);
uint64_t NTFSLogOffset(uint64_t, uint32_t);

uint32_t NTFSLogScratchBytes(const uint8_t *);
enum NTFSLogState NTFSInspectLog(const struct NTFSLogSource *, const uint8_t *, void *, uint32_t);
enum NTFSLogState NTFSInspectRecoveryLog(const struct NTFSLogSource *, const uint8_t *, void *, uint32_t);

#endif
