/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_FORMAT_H
#define NTFS_FORMAT_H

#include <stdint.h>

#include "ntfs_journal_disk.h"

#define NTFS_FORMAT_MIN_MIB 16u
/* Keep the 512-byte block count representable by DOS InfoData. */
#define NTFS_FORMAT_MAX_MIB ((1u << 20) - 1u)
#define NTFS_FORMAT_MIN_BYTES (NTFS_FORMAT_MIN_MIB * 1024u * 1024u)
#define NTFS_FORMAT_MAX_BYTES (NTFS_FORMAT_MAX_MIB * UINT64_C(1024) * 1024)
#define NTFS_FORMAT_MAX_PARTITION_BYTES \
    (NTFS_FORMAT_MAX_BYTES + NTFS_JOURNAL_UNITS * NTFS_JOURNAL_SECTORS * 512u)
#define NTFS_PROFILE_MAX_MFT_RECORDS (1u << 20)
#define NTFS_FORMAT_MAX_LABEL 29u
#define NTFS_FORMAT_BUFFER_BYTES (65536u * 2)

struct NTFSFormatOutput {
    void *context;
    int (*write)(void *context, uint64_t offset, const void *data, uint32_t bytes);
    int (*flush)(void *context);
    /* Optional for a fresh image whose unwritten bytes read back as zero. */
    int (*extend)(void *context, uint64_t bytes);
    uint8_t *buffer;
    uint64_t time;
    uint64_t serial;
};

int NTFSFormatLabel(const char *label);
int FormatNTFS(const struct NTFSFormatOutput *, uint64_t bytes, const char *label,
               uint64_t partition_start);

#endif
