/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Resolve the two OTA app slots from an ESP-IDF partition table.
*/

#include <string.h>

#include "flash_ab_layout.h"

static uint16_t ab_le16(const unsigned char *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t ab_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int p4_ab_layout_resolve(const unsigned char *table, size_t bytes,
    uint32_t table_offset, uint32_t flash_bytes, uint32_t mapped_bytes,
    uint32_t running_app_offset, struct P4ABLayout *out)
{
    static const char labels[2][16] = { "ota_0", "ota_1" };
    struct P4ABLayout result;
    struct P4ABExtent extents[2];
    unsigned seen = 0;
    size_t i, j;
    int ended = 0;

    if (!out)
        return P4_AB_LAYOUT_BAD_TABLE;
    memset(out, 0, sizeof(*out));
    memset(&result, 0, sizeof(result));
    memset(extents, 0, sizeof(extents));
    if (!table || bytes < 32 || bytes > 0xc00 || bytes % 32 ||
        !flash_bytes || !mapped_bytes ||
        table_offset > flash_bytes || 0x1000 > flash_bytes - table_offset ||
        (table_offset & 0xfff))
        return P4_AB_LAYOUT_BAD_TABLE;

    for (i = 0; i < bytes / 32; ++i)
    {
        const unsigned char *e = table + i * 32;
        uint16_t magic = ab_le16(e);
        uint32_t off;
        uint32_t size;

        if (magic == 0xebeb ||
            (magic == 0xffff && e[2] == 0xff && e[3] == 0xff))
        {
            ended = 1;
            break;
        }
        if (magic != 0x50aa)
            return P4_AB_LAYOUT_BAD_TABLE;
        off = ab_le32(e + 4);
        size = ab_le32(e + 8);
        if (!size || off < table_offset + 0x1000 || (off & 0xfff) ||
            (size & 0xfff) || off >= flash_bytes || size > flash_bytes - off)
            return P4_AB_LAYOUT_BAD_RANGE;
        if (e[2] == 0)
        {
            unsigned role;

            if ((off & 0xffff) || e[3] < 0x10 || e[3] > 0x11)
                return P4_AB_LAYOUT_BAD_TABLE;
            role = e[3] - 0x10;
            if (seen & (1U << role))
                return P4_AB_LAYOUT_AMBIGUOUS;
            if (memcmp(e + 12, labels[role], sizeof(labels[role])) != 0)
                return P4_AB_LAYOUT_BAD_TABLE;
            if (off >= mapped_bytes || size > mapped_bytes - off)
                return P4_AB_LAYOUT_BAD_RANGE;
            /*
             * App partitions may be read-only, but unknown flags are not
             * part of the partition-table contract accepted here.
             */
            if (ab_le32(e + 28) & ~2U)
                return P4_AB_LAYOUT_BAD_TABLE;
            extents[role].offset = off;
            extents[role].size = size;
            seen |= 1U << role;
        }
        else if (memcmp(e + 12, labels[0], sizeof(labels[0])) == 0 ||
                 memcmp(e + 12, labels[1], sizeof(labels[1])) == 0)
        {
            return P4_AB_LAYOUT_BAD_TABLE;
        }
        for (j = 0; j < i; ++j)
        {
            const unsigned char *old = table + j * 32;
            uint32_t old_off = ab_le32(old + 4);
            uint32_t old_size = ab_le32(old + 8);

            if (!memcmp(e + 12, old + 12, 16))
                return P4_AB_LAYOUT_AMBIGUOUS;
            if (off < old_off + old_size && old_off < off + size)
                return P4_AB_LAYOUT_BAD_RANGE;
        }
    }

    if (!ended)
        return P4_AB_LAYOUT_BAD_TABLE;
    if (seen != 3U)
        return P4_AB_LAYOUT_MISSING;
    if (running_app_offset == extents[0].offset)
        result.active_slot = 0;
    else if (running_app_offset == extents[1].offset)
        result.active_slot = 1;
    else
        return P4_AB_LAYOUT_WRONG_SLOT;
    result.app[0] = extents[0];
    result.app[1] = extents[1];
    *out = result;
    return P4_AB_LAYOUT_OK;
}
