/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_RECORD_H
#define NTFS_RECORD_H

#include <stdint.h>

/* On-disk $FILE_NAME namespaces. */
#define NTFS_NAME_POSIX 0u
#define NTFS_NAME_WIN32 1u

#define NTFS_REPARSE_MOUNT_POINT 0xa0000003u
#define NTFS_REPARSE_SYMLINK     0xa000000cu

static inline uint16_t NTFSGet16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t NTFSGet32(const uint8_t *p)
{
    return NTFSGet16(p) | ((uint32_t)NTFSGet16(p + 2) << 16);
}

static inline uint64_t NTFSGet64(const uint8_t *p)
{
    return NTFSGet32(p) | ((uint64_t)NTFSGet32(p + 4) << 32);
}

static inline void NTFSPut16(uint8_t *p, uint16_t value)
{
    p[0] = value;
    p[1] = value >> 8;
}

static inline void NTFSPut32(uint8_t *p, uint32_t value)
{
    NTFSPut16(p, value);
    NTFSPut16(p + 2, value >> 16);
}

static inline void NTFSPut64(uint8_t *p, uint64_t value)
{
    NTFSPut32(p, value);
    NTFSPut32(p + 4, value >> 32);
}

uint32_t NTFSSecurityHash(const uint8_t *, uint32_t);
int NTFSCompareFileNameValues(const uint8_t *, uint32_t, const uint8_t *, uint32_t);
int NTFSOrderFileNames(uint8_t *, uint8_t *, uint32_t);

enum NTFSRecordResult {
    NTFS_RECORD_OK,
    NTFS_RECORD_INVALID,
    NTFS_RECORD_TORN
};

int NTFSDecodeLoggedFile(void *, uint32_t, int *);
int NTFSLoggedFileImage(const void *, void *, uint32_t);
enum NTFSRecordResult NTFSDecodeRecord(void *, uint32_t, const char *);
void NTFSInitEmptyFileRecord(uint8_t *, unsigned, uint32_t);
enum NTFSRecordResult NTFSEncodeRecord(void *, void *, uint32_t, const char *);

#endif
