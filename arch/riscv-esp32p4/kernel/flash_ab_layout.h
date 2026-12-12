/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Resolve the two OTA app slots from an ESP-IDF partition table.
*/

#ifndef P4_FLASH_AB_LAYOUT_H
#define P4_FLASH_AB_LAYOUT_H

#include <stdint.h>
#include <stddef.h>

/* ESP-IDF partition table and OTA data used by the A/B layout. */
#define P4_AB_TABLE_OFFSET      0x20000UL
#define P4_AB_OTADATA_OFFSET    0x28000UL
#define P4_AB_OTADATA_SECTOR    0x1000UL

/*
 * Pure, read-only partition contract shared by the kernel and the host
 * tests. It refuses ambiguous or overlapping OTA app slots and does not
 * depend on the order of the entries. An app extent covers the kernel and
 * its embedded BSP. This is not a write backend, a package digest or an
 * OTA confirmation mechanism.
 */
struct P4ABExtent
{
    uint32_t offset;
    uint32_t size;
};

struct P4ABLayout
{
    struct P4ABExtent app[2];
    unsigned active_slot;
};

enum P4ABLayoutResult
{
    P4_AB_LAYOUT_OK = 1,
    P4_AB_LAYOUT_BAD_TABLE = -1,
    P4_AB_LAYOUT_BAD_RANGE = -2,
    P4_AB_LAYOUT_AMBIGUOUS = -3,
    P4_AB_LAYOUT_MISSING = -4,
    P4_AB_LAYOUT_WRONG_SLOT = -5
};

int p4_ab_layout_resolve(const unsigned char *table, size_t bytes,
    uint32_t table_offset, uint32_t flash_bytes, uint32_t mapped_bytes,
    uint32_t running_app_offset, struct P4ABLayout *out);

#endif /* P4_FLASH_AB_LAYOUT_H */
