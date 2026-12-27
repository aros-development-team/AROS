/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    libssh_window_aros.c - the channel window, sized to the machine.

    What the peer sends ahead within the window waits in the channel
    buffer until the program reads it, and that buffer grows by doubling
    in one block. libssh's 2 MB window then needs a free 2 MB block, which
    a small, fragmented memory does not have (sshd faulted on a 32 MB
    ESP32-P4 during scp uploads to RAM:). The window is 1/128 of the
    memory, between 256 kB and libssh's 2 MB.
*/

#include <stdint.h>

#include <proto/exec.h>

#define CHANNEL_MAX_PACKET 32768
#define WINDOW_MIN (8 * CHANNEL_MAX_PACKET)
#define WINDOW_MAX (64 * CHANNEL_MAX_PACKET)

uint32_t libssh_aros_channel_window(void)
{
    static uint32_t window;

    if (window == 0)
    {
        IPTR total = AvailMem(MEMF_ANY | MEMF_TOTAL) / 128;
        uint32_t w;

        if (total >= WINDOW_MAX)
            w = WINDOW_MAX;
        else if (total <= WINDOW_MIN)
            w = WINDOW_MIN;
        else
            w = (uint32_t)total & ~(uint32_t)(CHANNEL_MAX_PACKET - 1);
        window = w;
    }
    return window;
}
