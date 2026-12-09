/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Read-only flash access before secondary-hart startup.
*/

#include <inttypes.h>
#include <string.h>

#include <asm/cpu.h>

#include "hardware.h"
#include "kernel_intern.h"

#define FLASH_SIZE          (P4_BOARD_FLASH_MIB * 1024UL * 1024)
#define PARTITION_ENCRYPTED (1UL << 0)
#define PARTITION_OFFSET    0x8000UL
#define PARTITION_SIZE      0xc00UL
#define PARTITION_ENTRY     32UL
#define FLASH_PAGE_SIZE     0x10000UL
#define FLASH_XIP           0x40000000UL
#define FLASH_SCRATCH       0x41000000UL
#define FLASH_MMU_DATA      0x5008c37cUL
#define FLASH_MMU_INDEX     0x5008c380UL
#define FLASH_MMU_VALID     (1U << 12)
#define FLASH_MMU_SENSITIVE (1U << 13)

#define ROM_WRITEBACK_ALL   0x4fc00414UL
#define ROM_SUSPEND_L2      0x4fc00508UL
#define ROM_RESUME_L2       0x4fc0050cUL
#define L1_DATA             (1U << 4)
#define L2_CACHE            (1U << 5)
#define MHCR                0x7c1
#define PREDICTORS          ((1UL << 4) | (1UL << 5) | (1UL << 12))
/* ESP32-P4 pre-v3 ROM ABI, shared with the board profiles in board.mk. */
#define ROM_MD5_INIT        0x4fc005ecUL
#define ROM_MD5_UPDATE      0x4fc005f0UL
#define ROM_MD5_FINAL       0x4fc005f4UL
#define ROM_SHA_ENABLE      0x4fc00614UL
#define ROM_SHA_DISABLE     0x4fc00618UL
#define ROM_SHA_INIT        0x4fc00620UL
#define ROM_SHA_UPDATE      0x4fc0062cUL
#define ROM_SHA_FINISH      0x4fc00630UL
#define ROM_SHA2_256        2

struct RomMD5Context
{
    uint32_t state[4];
    uint32_t bits[2];
    uint8_t input[64];
};

struct RomSHAContext
{
    _Bool start;
    _Bool in_hardware;
    int type;
    uint32_t state[16];
    uint8_t buffer[128];
    uint32_t total_bits[4];
};

int krnP4BSPSHA256Matches(const void *data, unsigned long size,
                         const unsigned char expected[32])
{
    struct RomSHAContext ctx;
    _Alignas(4) unsigned char digest[32];
    int status;

    ((void (*)(void))ROM_SHA_ENABLE)();
    status = ((int (*)(struct RomSHAContext *, int))ROM_SHA_INIT)(&ctx, ROM_SHA2_256);
    if (status == 0)
    {
        ((void (*)(struct RomSHAContext *, const void *, uint32_t, _Bool))ROM_SHA_UPDATE)
            (&ctx, data, size, 0);
        status = ((int (*)(struct RomSHAContext *, unsigned char *))ROM_SHA_FINISH)(&ctx, digest);
    }
    ((void (*)(void))ROM_SHA_DISABLE)();
    return status == 0 && memcmp(digest, expected, sizeof(digest)) == 0;
}


static uint32_t read_entry(unsigned long page)
{
    p4_w32(FLASH_MMU_INDEX, page);
    return p4_r32(FLASH_MMU_DATA);
}

/* This window is used only by the boot hart. The stack and instructions
 * used while the cache is suspended must both be in internal SRAM. */
P4_SRAMCODE static void map_page(unsigned long page, uint32_t flags)
{
    unsigned long irq = csr_read(mstatus);
    unsigned long predictor;
    uint32_t autoload;

    csr_clear(mstatus, MSTATUS_MIE);
    asm volatile("csrr %0, %1" : "=r"(predictor) : "i"(MHCR) : "memory");
    asm volatile("csrc %0, %1" :: "i"(MHCR), "r"(PREDICTORS) : "memory");
    ((int (*)(uint32_t))ROM_WRITEBACK_ALL)(L1_DATA);
    ((int (*)(uint32_t))ROM_WRITEBACK_ALL)(L1_DATA);
    autoload = ((uint32_t (*)(void))ROM_SUSPEND_L2)();
    p4_w32(FLASH_MMU_INDEX, (FLASH_SCRATCH - FLASH_XIP) / FLASH_PAGE_SIZE);
    p4_w32(FLASH_MMU_DATA, flags | (uint32_t)page);
    ((void (*)(uint32_t))ROM_RESUME_L2)(autoload & 1);
    ((int (*)(uint32_t, uint32_t, uint32_t))P4_ROM_CACHE_INVALIDATE_ADDR)
        (L1_DATA | L2_CACHE, FLASH_SCRATCH, FLASH_PAGE_SIZE);
    asm volatile("csrs %0, %1" :: "i"(MHCR), "r"(predictor & PREDICTORS) : "memory");
    if (irq & MSTATUS_MIE)
        csr_set(mstatus, MSTATUS_MIE);
}

static int flash_boot_copy(unsigned long offset, void *target, unsigned long size,
                           int sensitive)
{
    static unsigned long mapped = ~0UL;
    static uint32_t mapped_flags;
    const unsigned long slot = (FLASH_SCRATCH - FLASH_XIP) / FLASH_PAGE_SIZE;
    uint32_t flags;
    unsigned char *dest = target;

    if (!target || offset >= FLASH_SIZE || size > FLASH_SIZE - offset ||
        (__atomic_load_n(&__p4_harts_online, __ATOMIC_ACQUIRE) & ~1UL))
        return 0;
    flags = read_entry(0);
    if (!(flags & FLASH_MMU_VALID) ||
        (mapped == ~0UL && read_entry(slot) & FLASH_MMU_VALID))
        return 0;
    flags &= FLASH_MMU_VALID | (sensitive ? FLASH_MMU_SENSITIVE : 0);

    while (size)
    {
        unsigned long page = offset / FLASH_PAGE_SIZE;
        unsigned long within = offset % FLASH_PAGE_SIZE;
        unsigned long count = FLASH_PAGE_SIZE - within;

        if (count > size)
            count = size;
        if (mapped != page || mapped_flags != flags)
        {
            map_page(page, flags);
            mapped = page;
            mapped_flags = flags;
        }
        memcpy(dest, (const void *)(FLASH_SCRATCH + within), count);
        dest += count;
        offset += count;
        size -= count;
    }
    return 1;
}

int krnP4FlashBootCopy(unsigned long offset, void *target, unsigned long size)
{
    return flash_boot_copy(offset, target, size, 0);
}

/* Partition tables follow the encryption state of the boot image.
 * The factory BSP partition itself must be unencrypted. */
static int read_partition_entry(unsigned long pos, unsigned char entry[PARTITION_ENTRY])
{
    return flash_boot_copy(PARTITION_OFFSET + pos, entry, PARTITION_ENTRY, 1);
}

static uint32_t read_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int krnP4BSPPartition(unsigned long *offset, unsigned long *size)
{
    static const char label[16] = "arosbsp";
    static const unsigned char md5_tag[16] = {
        0xeb, 0xeb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
    };
    _Alignas(4) unsigned char entry[PARTITION_ENTRY];
    _Alignas(4) unsigned char digest[16];
    struct RomMD5Context md5;
    unsigned long pos;
    int found = 0;
    int has_md5 = 0;

    ((void (*)(struct RomMD5Context *))ROM_MD5_INIT)(&md5);

    for (pos = 0; pos < PARTITION_SIZE; pos += PARTITION_ENTRY)
    {
        unsigned long start, bytes;

        if (!read_partition_entry(pos, entry))
            return -1;
        if (entry[0] == 0xff && entry[1] == 0xff)
        {
            for (unsigned int i = 2; i < sizeof(entry); i++)
                if (entry[i] != 0xff)
                    return -1;
            return pos && (!has_md5 || pos > PARTITION_ENTRY) ? found : -1;
        }
        if (has_md5)
            return -1;
        if (memcmp(entry, md5_tag, sizeof(md5_tag)) == 0)
        {
            ((void (*)(unsigned char *, struct RomMD5Context *))ROM_MD5_FINAL)(digest, &md5);
            if (memcmp(digest, entry + sizeof(md5_tag), sizeof(digest)) != 0)
            {
                krnP4PutStr("[bsp] Partition table MD5 mismatch\n");
                return -1;
            }
            has_md5 = 1;
            continue;
        }
        if (entry[0] != 0xaa || entry[1] != 0x50)
            return -1;
        ((void (*)(struct RomMD5Context *, const void *, uint32_t))ROM_MD5_UPDATE)
            (&md5, entry, sizeof(entry));

        start = read_le32(entry + 4);
        bytes = read_le32(entry + 8);
        if (!bytes || start >= FLASH_SIZE || bytes > FLASH_SIZE - start)
            return -1;
        if (entry[2] == 0x40 && entry[3] == 0 &&
            memcmp(entry + 12, label, sizeof(label)) == 0)
        {
            if (found || start < PARTITION_OFFSET + 0x1000 ||
                (start & 0xfff) || (bytes & 0xfff))
                return -1;
            if (read_le32(entry + 28) & PARTITION_ENCRYPTED)
            {
                krnP4PutStr("[bsp] Encrypted BSP partitions are unsupported\n");
                return -1;
            }
            *offset = start;
            *size = bytes;
            found = 1;
        }
    }
    return -1;
}
