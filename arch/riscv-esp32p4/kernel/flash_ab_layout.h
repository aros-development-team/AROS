#ifndef P4_FLASH_AB_LAYOUT_H
#define P4_FLASH_AB_LAYOUT_H

#include <stdint.h>
#include <stddef.h>

/* Pure, read-only partition contract shared by native and host tests.
 * It refuses ambiguous or overlapping OTA app slots and never relies on
 * listing order. The app extent includes both the kernel and embedded BSP.
 * It is not a write backend, package digest or OTA confirmation mechanism. */
struct P4ABExtent { uint32_t offset, size; };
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

#endif
