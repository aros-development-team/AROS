/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_JOURNAL_DISK_H
#define NTFS_JOURNAL_DISK_H

#include <stdint.h>

/* One ownership unit, a before/after pair per page, descriptor and token. */
#define NTFS_JOURNAL_V3_UNITS 5u
#define NTFS_JOURNAL_V4_UNITS 11u
#define NTFS_JOURNAL_SLOTS 16u
#define NTFS_JOURNAL_UNITS (3u + 2u * NTFS_JOURNAL_SLOTS)
/* Windows copies the boot sector to the last sector of a partition that is
 * longer than the volume, as ntfsfix also expects. The journal ends one
 * unit early so the format can leave that copy where Windows puts it. */
#define NTFS_JOURNAL_TAIL_UNITS (NTFS_JOURNAL_UNITS + 1u)
#define NTFS_JOURNAL_SECTORS 8
#define NTFS_JOURNAL_V3_OWNER "AROSNTF3"
#define NTFS_JOURNAL_V4_OWNER "AROSNTF4"
#define NTFS_JOURNAL_OWNER "AROSNTF5"
#define NTFS_JOURNAL_HEADER_BYTES 52
#define NTFS_JOURNAL_SERIAL_OFFSET 8
#define NTFS_JOURNAL_PARTITION_OFFSET 16
#define NTFS_JOURNAL_SECTORS_OFFSET 24
#define NTFS_JOURNAL_HOME_OFFSET 32
#define NTFS_JOURNAL_BEFORE_CRC_OFFSET 40
#define NTFS_JOURNAL_AFTER_CRC_OFFSET 44
#define NTFS_JOURNAL_HEADER_CRC_OFFSET 48

enum JournalPage {
    JOURNAL_MFT,
    JOURNAL_ROOT_INDEX,
    JOURNAL_MFT_BITMAP,
    JOURNAL_VOLUME_BITMAP,
    JOURNAL_PAGES
};

static inline uint32_t NTFSJournalCRC(const void *data, uint32_t length)
{
    const uint8_t *bytes = data;
    uint32_t crc = UINT32_MAX;
    unsigned bit;

    while (length--) {
        crc ^= *bytes++;
        for (bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}

#endif
