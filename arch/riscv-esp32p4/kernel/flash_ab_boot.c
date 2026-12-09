/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Validate the running OTA app and confirm an ESP-IDF trial boot.
*/

#include <exec/types.h>
#include <string.h>

#include "hardware.h"
#include "kernel_intern.h"
#include "flash_ab_layout.h"

#define TABLE_ADDRESS   0x20000UL
#define FLASH_BYTES     (P4_AB_FLASH_MIB * 1024UL * 1024UL)
#define OTA_ADDRESS     0x28000UL
#define SECTOR_BYTES    4096UL
#define OTA_PENDING     1U
#define OTA_UNDEFINED UINT32_MAX
#define OTA_VALID       2U
/* The bootloader arms its 120 s watchdog before verifying the pair. */
#define TRIAL_TICKS     (60U * P4_SYSTIMER_HZ)

struct OtaRecord
{
    unsigned char bytes[32];
};

static struct OtaRecord pending_record;
static unsigned long pending_address;
static unsigned int residents_ready, trial_failed;
/* Only the hart 0 canary attempts confirmation. */
static int retry_reported;
static uint32_t trial_start;

static uint32_t read_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t record_seq(const struct OtaRecord *record)
{
    uint32_t seq = read_le32(record->bytes);
    uint32_t state = read_le32(record->bytes + 24);
    uint32_t crc = 0;
    unsigned int i, bit;

    if (!seq || seq == UINT32_MAX ||
        (state != OTA_PENDING && state != OTA_VALID && state != OTA_UNDEFINED))
        return 0;
    /* IDF uses esp_rom_crc32_le(UINT32_MAX, record, 4). */
    for (i = 0; i < 4; i++)
    {
        crc ^= record->bytes[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320U : 0);
    }
    return read_le32(record->bytes + 28) == ~crc ? seq : 0;
}

static int has_otadata(const unsigned char *table, size_t size)
{
    size_t i;
    int count = 0;

    for (i = 0; i < size; i += 32)
    {
        const unsigned char *entry = table + i;
        if (entry[0] != 0xaa || entry[1] != 0x50)
            break;
        if (entry[2] == 1 && entry[3] == 0)
        {
            if (read_le32(entry + 4) != OTA_ADDRESS ||
                read_le32(entry + 8) != 2 * SECTOR_BYTES ||
                read_le32(entry + 28) != 0)
                return 0;
            count++;
        }
    }
    return count == 1;
}

int krnP4ABBoot(void)
{
    static unsigned char table[0xc00];
    struct P4ABLayout layout;
    struct OtaRecord records[2];
    uint32_t sequence[2];
    unsigned int latest, other;

    if (!krnP4FlashBootCopy(TABLE_ADDRESS, table, sizeof(table)) ||
        p4_ab_layout_resolve(table, sizeof(table), TABLE_ADDRESS,
                             FLASH_BYTES, P4_BOOT_FLASH_LIMIT, krnP4RunningFlashOffset(),
                             &layout) != P4_AB_LAYOUT_OK ||
        !has_otadata(table, sizeof(table)) ||
        !krnP4FlashBootCopy(OTA_ADDRESS, &records[0], sizeof(records[0])) ||
        !krnP4FlashBootCopy(OTA_ADDRESS + SECTOR_BYTES, &records[1], sizeof(records[1])))
        return -1;

    sequence[0] = record_seq(&records[0]);
    sequence[1] = record_seq(&records[1]);
    if (sequence[0] && sequence[0] == sequence[1])
        return -1;
    latest = sequence[1] > sequence[0];
    other = latest ^ 1U;
    if (sequence[latest] && ((sequence[latest] - 1) & 1) != layout.active_slot)
    {
        /* The bootloader can reject a candidate pair and load the old
         * confirmed slot before it clears the candidate's OTA record. */
        uint32_t other_state = read_le32(records[other].bytes + 24);

        if (!sequence[other] || (other_state != OTA_VALID && other_state != OTA_UNDEFINED) ||
            ((sequence[other] - 1) & 1) != layout.active_slot)
            return -1;
        latest = other;
    }

    if (sequence[latest] && read_le32(records[latest].bytes + 24) == OTA_PENDING)
    {
        if (!sequence[other] || read_le32(records[other].bytes + 24) != OTA_VALID ||
            ((sequence[other] - 1) & 1) == layout.active_slot ||
            !platform_boot_watchdog_armed())
            return -1;
        pending_record = records[latest];
        trial_start = (uint32_t)krnTimerCount();
        __atomic_store_n(&pending_address, OTA_ADDRESS + latest * SECTOR_BYTES,
                         __ATOMIC_RELEASE);
        krnP4PutStr("[ab] Trial boot, awaiting cold start and both harts\n");
    }
    else
        platform_boot_watchdog_off();

    krnP4PutStr(layout.active_slot ? "[ab] Slot B\n" : "[ab] Slot A\n");
    return 1;
}

void krnP4ABFail(const char *reason)
{
    if (__atomic_load_n(&pending_address, __ATOMIC_ACQUIRE) &&
        !__atomic_exchange_n(&trial_failed, 1, __ATOMIC_ACQ_REL))
        krnWdtStop(reason);
}

int krnP4ABFailed(void)
{
    return __atomic_load_n(&trial_failed, __ATOMIC_ACQUIRE);
}

void krnP4ABReady(int bsp_ready)
{
    if (!bsp_ready)
    {
        krnP4ABFail("A/B BSP did not publish bootloader.resource and expansion.library");
        return;
    }
    __atomic_store_n(&residents_ready, 1, __ATOMIC_RELEASE);
}

int krnP4ABExpired(uint64_t now)
{
    return __atomic_load_n(&pending_address, __ATOMIC_ACQUIRE) &&
           (uint32_t)((uint32_t)now - trial_start) >= TRIAL_TICKS;
}

int krnP4ABConfirm(void)
{
    struct OtaRecord confirmed;
    unsigned long address;

    address = __atomic_load_n(&pending_address, __ATOMIC_ACQUIRE);
    if (!address || krnP4ABFailed() ||
        !__atomic_load_n(&residents_ready, __ATOMIC_ACQUIRE) ||
        krnP4ABExpired(krnTimerCount()))
        return 0;
    confirmed = pending_record;
    confirmed.bytes[24] = OTA_VALID;
    switch (krnP4ConfirmOtaRecord(address, &pending_record, &confirmed))
    {
        case P4_OTA_RETRY:
            if (!retry_reported)
            {
                krnP4PutStr("[ab] Confirmation deferred before erase, will retry\n");
                retry_reported = 1;
            }
            return 0;
        case P4_OTA_FAILED:
            krnP4ABFail("A/B OTA record erase, write or verification failed");
            return 0;
        case P4_OTA_CONFIRMED:
            break;
    }

    __atomic_store_n(&pending_address, 0, __ATOMIC_RELEASE);
    platform_boot_watchdog_off();
    krnP4PutStr("[ab] Trial boot confirmed\n");
    return 1;
}
