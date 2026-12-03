/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_FORMAT_H
#define NTFS_FORMAT_H

#include <stdint.h>

#include "ntfs_journal_disk.h"

#define NTFS_FORMAT_MIN_MIB 16u
/* Twelve 4 KiB journal pages can cover this allocation bitmap. */
#define NTFS_FORMAT_MAX_MIB 1536u
#define NTFS_FORMAT_MIN_BYTES (NTFS_FORMAT_MIN_MIB * 1024u * 1024u)
#define NTFS_FORMAT_MAX_BYTES (NTFS_FORMAT_MAX_MIB * 1024u * 1024u)
#define NTFS_FORMAT_MAX_PARTITION_BYTES \
    (NTFS_FORMAT_MAX_BYTES + NTFS_JOURNAL_UNITS * NTFS_JOURNAL_SECTORS * 512u)
#define NTFS_FORMAT_MAX_LABEL 29u
#define NTFS_FORMAT_BUFFER_BYTES (65536u * 2)

struct NTFSFormatOutput {
    void *context;
    int (*write)(void *context, uint32_t offset, const void *data, uint32_t bytes);
    int (*flush)(void *context);
    uint8_t *buffer;
    uint64_t time;
    uint64_t serial;
};

int NTFSFormatLabel(const char *label);
int FormatNTFS(const struct NTFSFormatOutput *, uint32_t bytes, const char *label,
               uint64_t partition_start);

#endif
