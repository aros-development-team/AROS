#!/usr/bin/env python3
"""Exercise the production A/B boot policy without ESP32-P4 flash."""
import os

# The host test invokes the local compiler and its freshly built executable.
import subprocess  # nosec B404
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
KERNEL = ROOT / "kernel"
STUBS = """
#include <stddef.h>
#include <stdint.h>
#define P4_BOOT_FLASH_LIMIT (16UL << 20)
#define P4_SYSTIMER_HZ 16000000UL
uint64_t krnTimerCount(void);
void krnWdtStop(const char *text);
enum P4OtaConfirmResult { P4_OTA_RETRY, P4_OTA_CONFIRMED, P4_OTA_FAILED };
void krnP4PutStr(const char *text);
int krnP4FlashBootCopy(unsigned long offset, void *target, unsigned long size);
unsigned long krnP4RunningFlashOffset(void);
int platform_boot_watchdog_armed(void);
void platform_boot_watchdog_off(void);
int krnP4ConfirmOtaRecord(unsigned long address, const void *before, const void *after);
int krnP4ABStop(const char *reason);
"""

TEST = r"""
#include <assert.h>
#include <string.h>

static unsigned char flash[0x30000];
static uint32_t table_index;
static unsigned long active = 0x40000;
static uint32_t slot_a_offset, slot_a_size, slot_b_offset, slot_b_size;
static int watchdog = 1, attempts, writes;
static enum P4OtaConfirmResult result = P4_OTA_CONFIRMED;
static const char *stop_reason;
static uint64_t now = UINT32_MAX - 100U;

static void put32(unsigned char *p, uint32_t value)
{
    for (unsigned int i = 0; i < 4; i++)
        p[i] = (unsigned char)(value >> (8 * i));
}

static void part(const char *label, unsigned type, unsigned subtype,
                 uint32_t offset, uint32_t size)
{
    unsigned char *p = flash + 0x20000 + table_index++ * 32;
    memset(p, 0, 32);
    p[0] = 0xaa;
    p[1] = 0x50;
    p[2] = type;
    p[3] = subtype;
    put32(p + 4, offset);
    put32(p + 8, size);
    memcpy(p + 12, label, strlen(label));
}

static void fixture(void)
{
    memset(flash, 0xff, sizeof(flash));
    table_index = 0;
    slot_a_offset = 0x40000;
    slot_a_size = P4_BOARD_FLASH_MIB == 8 ? 0x280000 : 0x500000;
    slot_b_offset = slot_a_offset + slot_a_size;
    slot_b_size = slot_a_size;
    active = slot_a_offset;
    watchdog = 1;
    attempts = writes = 0;
    result = P4_OTA_CONFIRMED;
    stop_reason = NULL;
    now = UINT32_MAX - 100U;
    part("otadata", 1, 0, 0x28000, 0x2000);
    part("ota_0", 0, 0x10, slot_a_offset, slot_a_size);
    part("ota_1", 0, 0x11, slot_b_offset, slot_b_size);
    if (P4_BOARD_FLASH_MIB == 32)
        part("userdata", 1, 0x81, 0x1800000, 0x800000);
    if (P4_BOARD_FLASH_MIB == 16)
        part("recovery", 0x41, 0, 0xa40000, 0x5c0000);
    // Known ESP-IDF OTA CRC for sequences 3 and 2, respectively.
    put32(flash + 0x28000, 3);
    put32(flash + 0x28000 + 24, 1);
    put32(flash + 0x28000 + 28, 0xed4a5011);
    put32(flash + 0x29000, 2);
    put32(flash + 0x29000 + 24, 2);
    put32(flash + 0x29000 + 28, 0x55f63774);
}

void krnP4PutStr(const char *text) { (void)text; }
void krnWdtStop(const char *text) { assert(!stop_reason); stop_reason = text; }
uint64_t krnTimerCount(void) { return now; }
unsigned long krnP4RunningFlashOffset(void) { return active; }
int platform_boot_watchdog_armed(void) { return watchdog; }
void platform_boot_watchdog_off(void) { watchdog = 0; }

int krnP4FlashBootCopy(unsigned long offset, void *target, unsigned long size)
{
    assert(offset < sizeof(flash) && size <= sizeof(flash) - offset);
    memcpy(target, flash + offset, size);
    return 1;
}

int krnP4ConfirmOtaRecord(unsigned long offset, const void *before, const void *after)
{
    unsigned char expected[32];
    assert(offset == 0x28000);
    assert(memcmp(before, flash + offset, sizeof(expected)) == 0);
    memcpy(expected, before, sizeof(expected));
    expected[24] = 2;
    assert(memcmp(after, expected, sizeof(expected)) == 0);
    attempts++;
    if (result != P4_OTA_RETRY)
        writes++;
    return result;
}

static int invalid_fixture(const char *name)
{
    if (strcmp(name, "out-of-flash") == 0)
        part("extra", 1, 0x83, FLASH_BYTES, 0x1000);
    else if (strcmp(name, "unmapped-app") == 0)
        put32(flash + 0x20000 + 2 * 32 + 4, P4_BOOT_FLASH_LIMIT);
    else if (strcmp(name, "overlap") == 0)
        put32(flash + 0x20000 + 2 * 32 + 4, slot_a_offset + slot_a_size - 0x10000);
    else if (strcmp(name, "unaligned") == 0)
        put32(flash + 0x20000 + 32 + 4, slot_a_offset + 0x1000);
    else if (strcmp(name, "wrong-type") == 0)
        flash[0x20000 + 32 + 2] = 1;
    else if (strcmp(name, "duplicate-label") == 0)
    {
        part("extra", 1, 0x81, 0x30000, 0x1000);
        part("extra", 1, 0x82, 0x32000, 0x1000);
    }
    else if (strcmp(name, "missing-otadata") == 0)
    {
        flash[0x20000 + 2] = 1;
        flash[0x20000 + 3] = 1;
    }
    else if (strcmp(name, "missing-slot") == 0)
    {
        flash[0x20000 + 2 * 32] = 0xeb;
        flash[0x20000 + 2 * 32 + 1] = 0xeb;
    }
    else if (strcmp(name, "duplicate-slot") == 0)
        flash[0x20000 + 2 * 32 + 3] = 0x10;
    else if (strcmp(name, "duplicate-otadata") == 0)
        part("otadata2", 1, 0, 0x30000, 0x2000);
    else if (strcmp(name, "legacy-split") == 0)
    {
        unsigned char *a = flash + 0x20000 + 32 + 12;
        unsigned char *b = flash + 0x20000 + 2 * 32 + 12;
        memset(a, 0, 16); memcpy(a, "KERNEL_A", 8);
        memset(b, 0, 16); memcpy(b, "KERNEL_B", 8);
        part("BSP_A", 0x40, 0, 0x140000, 0x100000);
        part("BSP_B", 0x40, 1, 0x240000, 0x100000);
    }
    else
        return 0;
    return 1;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    fixture();

    if (invalid_fixture(argv[1]))
    {
        assert(krnP4ABBoot() == -1 && watchdog && !writes);
        /* The fixture is a trial boot: stop so that the reset rolls back. */
        assert(krnP4ABStop("unrecognised") && stop_reason && watchdog);
        return 0;
    }
    if (strcmp(argv[1], "stop-in-trial") == 0)
    {
        assert(krnP4ABStop("no PSRAM") && stop_reason && watchdog);
        return 0;
    }
    if (strcmp(argv[1], "stop-without-trial") == 0 ||
        strcmp(argv[1], "unrecognised-without-trial") == 0)
    {
        put32(flash + 0x28000 + 24, 2);
        if (strcmp(argv[1], "unrecognised-without-trial") == 0)
        {
            active = 0x20000;
            assert(krnP4ABBoot() == -1 && watchdog);
        }
        /* A reset would start the same slot again: continue headless. */
        assert(!krnP4ABStop("no PSRAM") && !stop_reason && !watchdog);
        return 0;
    }
    if (strcmp(argv[1], "custom-dynamic") == 0)
    {
        slot_a_offset = 0x50000;
        slot_a_size = 0x100000;
        slot_b_offset = 0x180000;
        slot_b_size = 0x200000;
        put32(flash + 0x20000 + 32 + 4, slot_a_offset);
        put32(flash + 0x20000 + 32 + 8, slot_a_size);
        put32(flash + 0x20000 + 2 * 32 + 4, slot_b_offset);
        put32(flash + 0x20000 + 2 * 32 + 8, slot_b_size);
        active = slot_b_offset;
        assert(krnP4ABBoot() == 1 && !watchdog && !writes);
        return 0;
    }
    if (strcmp(argv[1], "wrong-slot") == 0)
    {
        active = 0x20000;
        assert(krnP4ABBoot() == -1 && watchdog && !writes);
        return 0;
    }
    if (strcmp(argv[1], "reordered") == 0)
    {
        unsigned char entry[32];
        memcpy(entry, flash + 0x20000 + 32, sizeof(entry));
        memcpy(flash + 0x20000 + 32, flash + 0x20000 + 2 * 32, sizeof(entry));
        memcpy(flash + 0x20000 + 2 * 32, entry, sizeof(entry));
        active = slot_b_offset;
        assert(krnP4ABBoot() == 1 && !watchdog && !writes);
        return 0;
    }
    if (strcmp(argv[1], "selected-fallback") == 0 ||
        strcmp(argv[1], "selected-undefined-fallback") == 0)
    {
        active = slot_b_offset;
        if (strcmp(argv[1], "selected-undefined-fallback") == 0)
            put32(flash + 0x29000 + 24, UINT32_MAX);
        assert(krnP4ABBoot() == 1 && !watchdog && !writes);
        return 0;
    }
    if (strcmp(argv[1], "no-fallback") == 0)
    {
        flash[0x29000 + 28] ^= 1;
        assert(krnP4ABBoot() == -1 && watchdog && !writes);
        return 0;
    }
    if (strcmp(argv[1], "bad-otadata") == 0)
    {
        put32(flash + 0x20000 + 4, 0x2b000);
        assert(krnP4ABBoot() == -1 && watchdog && !writes);
        return 0;
    }

    if (strcmp(argv[1], "blank-otadata") == 0 || strcmp(argv[1], "undefined-ota") == 0)
    {
        if (strcmp(argv[1], "blank-otadata") == 0)
            memset(flash + 0x28000, 0xff, 0x2000);
        else
            put32(flash + 0x28000 + 24, UINT32_MAX);
        assert(krnP4ABBoot() == 1 && !watchdog);
        krnP4ABReady(1);
        assert(!krnP4ABConfirm() && !attempts && !stop_reason);
        return 0;
    }

    assert(krnP4ABBoot() == 1 && watchdog && !writes);
    assert(!krnP4ABConfirm() && watchdog && !writes);
    if (strcmp(argv[1], "missing-bsp-resident") == 0)
    {
        krnP4ABReady(0);
        assert(stop_reason && strstr(stop_reason, "BSP"));
        krnP4ABReady(1);
        assert(!krnP4ABConfirm() && !attempts && watchdog);
        return 0;
    }
    krnP4ABReady(1);
    if (strcmp(argv[1], "canary-failed") == 0)
    {
        krnP4ABFail("timer.device unavailable");
        krnP4ABFail("another canary failed");
        assert(stop_reason && strcmp(stop_reason, "timer.device unavailable") == 0);
        assert(!krnP4ABConfirm() && !attempts && watchdog);
        return 0;
    }
    if (strcmp(argv[1], "pre-erase-retry") == 0)
    {
        result = P4_OTA_RETRY;
        assert(!krnP4ABConfirm() && attempts == 1 && !writes && watchdog && !stop_reason);
        now += P4_SYSTIMER_HZ / 2;
        result = P4_OTA_CONFIRMED;
        assert(krnP4ABConfirm() && attempts == 2 && writes == 1 && !watchdog);
        assert(!krnP4ABConfirm() && attempts == 2 && !stop_reason);
        return 0;
    }
    if (strcmp(argv[1], "expired") == 0)
    {
        now += 60ULL * P4_SYSTIMER_HZ;
        assert(!krnP4ABExpired(now - 1) && krnP4ABExpired(now));
        assert(!krnP4ABConfirm() && !writes && watchdog);
        return 0;
    }
    if (strcmp(argv[1], "write-failed") == 0)
        result = P4_OTA_FAILED;
    const int confirmed = result == P4_OTA_CONFIRMED;
    assert(krnP4ABConfirm() == confirmed && watchdog == !confirmed && writes == 1);
    assert(!krnP4ABConfirm() && attempts == 1 && (stop_reason != NULL) == !confirmed);
    return 0;
}
"""

with tempfile.TemporaryDirectory() as output:
    temporary = Path(output)
    code = (KERNEL / "flash_ab_boot.c").read_text()
    code = code.replace("#include <exec/types.h>", "#include <stdint.h>")
    code = code.replace('#include "hardware.h"', "")
    code = code.replace('#include "kernel_intern.h"', STUBS)
    source = temporary / "test.c"
    source.write_text(code + TEST)
    executable = temporary / "test"
    for capacity in (8, 16, 32):
        # Build and run the local source with the developer's host compiler.
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",  # nosec B603
                        "-Werror", f"-DP4_BOARD_FLASH_MIB={capacity}", "-I", str(KERNEL),
                        str(source), str(KERNEL / "flash_ab_layout.c"), "-o", str(executable)], check=True)
        for case in ("confirmed", "expired", "write-failed", "wrong-slot", "selected-fallback",
                     "selected-undefined-fallback", "no-fallback", "bad-otadata",
                     "blank-otadata", "undefined-ota",
                     "missing-bsp-resident", "canary-failed", "pre-erase-retry",
                     "out-of-flash", "unmapped-app", "overlap", "unaligned", "wrong-type",
                     "duplicate-label", "missing-otadata", "missing-slot", "duplicate-slot",
                     "duplicate-otadata", "legacy-split", "reordered", "custom-dynamic",
                     "stop-in-trial", "stop-without-trial", "unrecognised-without-trial"):
            subprocess.run([str(executable), case], check=True)  # nosec B603
        print(f"PASS {capacity} MiB combined-app boot policy")
