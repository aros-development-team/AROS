/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_VOLUME_IMAGE_H
#define NTFS_VOLUME_IMAGE_H

#include <stdio.h>

#include "ntfs_record.h"

/* First supported raw image profile. Offsets fit in a 32-bit signed long. */
#define IMAGE_SECTOR 512u
#define IMAGE_CLUSTER 4096u
#define IMAGE_RECORD 1024u
#define IMAGE_MAX_BYTES (1024u * 1024u * 1024u)
#define IMAGE_MAX_RECORDS 65536u

#define AT_STANDARD_INFORMATION 0x10u
#define AT_ATTRIBUTE_LIST 0x20u
#define AT_FILE_NAME 0x30u
#define AT_SECURITY_DESCRIPTOR 0x50u
#define AT_VOLUME_NAME 0x60u
#define AT_VOLUME_INFORMATION 0x70u
#define AT_DATA 0x80u
#define AT_INDEX_ROOT 0x90u
#define AT_INDEX_ALLOCATION 0xa0u
#define AT_BITMAP 0xb0u
#define AT_END UINT32_MAX

#define RECORD_USED 1u
#define RECORD_DIRECTORY 2u
#define RECORD_VIEW_INDEX 8u
#define ROOT_RECORD 5u
#define RESERVED_RECORDS 16u

#define FILE_REFERENCE_NUMBER 0xffffffffffffULL
#define FILE_NAME_FIXED 66u

static inline int BitmapTest(const uint8_t *bits, uint32_t number)
{
    return (bits[number / 8] >> (number % 8)) & 1u;
}

static inline void BitmapSet(uint8_t *bits, uint32_t number)
{
    bits[number / 8] |= 1u << (number % 8);
}

static inline uint32_t BitmapBytes(uint32_t count)
{
    return (count + 7) / 8;
}

/* A journal starts on a cluster boundary and uses 64-bit device byte offsets. */
static inline int JournalPartitionStartFits(uint64_t start, uint64_t image_bytes)
{
    const uint64_t sector_limit = UINT64_MAX / IMAGE_SECTOR + 1;

    return start % (IMAGE_CLUSTER / IMAGE_SECTOR) == 0 &&
        start <= sector_limit - image_bytes / IMAGE_SECTOR;
}

int CheckVolumeImage(FILE *);
int FormatVolumeImage(FILE *, unsigned mib, const char *label, uint64_t partition_start);

#endif
