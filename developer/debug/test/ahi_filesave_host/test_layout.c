/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#include <stddef.h>
#include <stdio.h>

#include <exec/types.h>

/* Fixed is defined by <devices/ahi.h> in the driver. */
typedef LONG Fixed;

#include "FileFormats.h"

_Static_assert(sizeof(void *) == 8 && sizeof(long) == 8, "LP64 host required");

#define SIZE(type, expected) { "sizeof(" #type ")", sizeof(type), expected }
#define OFFSET(type, field, expected) \
    { #type "." #field, offsetof(type, field), expected }

static const struct LayoutCheck
{
    const char *name;
    size_t actual;
    size_t expected;
} checks[] = {
    SIZE(Voice8Header, 20),
    OFFSET(Voice8Header, oneShotHiSamples, 0),
    OFFSET(Voice8Header, repeatHiSamples, 4),
    OFFSET(Voice8Header, samplesPerHiCycle, 8),
    OFFSET(Voice8Header, samplesPerSec, 12),
    OFFSET(Voice8Header, ctOctave, 14),
    OFFSET(Voice8Header, sCompression, 15),
    OFFSET(Voice8Header, volume, 16),

    SIZE(extended, 10),
    OFFSET(extended, exponent, 0),
    OFFSET(extended, mantissa, 2),
    OFFSET(extended, mantissa[1], 6),

    SIZE(CommonChunk, 18),
    OFFSET(CommonChunk, numChannels, 0),
    OFFSET(CommonChunk, numSampleFrames, 2),
    OFFSET(CommonChunk, sampleSize, 6),
    OFFSET(CommonChunk, sampleRate, 8),

    SIZE(ExtCommonChunk, 38),
    OFFSET(ExtCommonChunk, numChannels, 0),
    OFFSET(ExtCommonChunk, numSampleFrames, 2),
    OFFSET(ExtCommonChunk, sampleSize, 6),
    OFFSET(ExtCommonChunk, sampleRate, 8),
    OFFSET(ExtCommonChunk, compressionType, 18),
    OFFSET(ExtCommonChunk, compressionName, 22),

    SIZE(SampledSoundHeader, 8),
    OFFSET(SampledSoundHeader, offset, 0),
    OFFSET(SampledSoundHeader, blockSize, 4),

    SIZE(FormatVersionHeader, 4),
    OFFSET(FormatVersionHeader, timestamp, 0),

    SIZE(FormatChunk, 16),
    OFFSET(FormatChunk, formatTag, 0),
    OFFSET(FormatChunk, numChannels, 2),
    OFFSET(FormatChunk, samplesPerSec, 4),
    OFFSET(FormatChunk, avgBytesPerSec, 8),
    OFFSET(FormatChunk, blockAlign, 12),
    OFFSET(FormatChunk, bitsPerSample, 14),

    SIZE(struct WAVEheader, 44),
    OFFSET(struct WAVEheader, FORMid, 0),
    OFFSET(struct WAVEheader, FORMsize, 4),
    OFFSET(struct WAVEheader, WAVEid, 8),
    OFFSET(struct WAVEheader, FORMATid, 12),
    OFFSET(struct WAVEheader, FORMATsize, 16),
    OFFSET(struct WAVEheader, FORMATchunk, 20),
    OFFSET(struct WAVEheader, DATAid, 36),
    OFFSET(struct WAVEheader, DATAsize, 40),

    SIZE(struct AIFFheader, 54),
    OFFSET(struct AIFFheader, FORMid, 0),
    OFFSET(struct AIFFheader, FORMsize, 4),
    OFFSET(struct AIFFheader, AIFFid, 8),
    OFFSET(struct AIFFheader, COMMid, 12),
    OFFSET(struct AIFFheader, COMMsize, 16),
    OFFSET(struct AIFFheader, COMMchunk, 20),
    OFFSET(struct AIFFheader, SSNDid, 38),
    OFFSET(struct AIFFheader, SSNDsize, 42),
    OFFSET(struct AIFFheader, SSNDchunk, 46),

    SIZE(struct AIFCheader, 86),
    OFFSET(struct AIFCheader, FORMid, 0),
    OFFSET(struct AIFCheader, FORMsize, 4),
    OFFSET(struct AIFCheader, AIFCid, 8),
    OFFSET(struct AIFCheader, FVERid, 12),
    OFFSET(struct AIFCheader, FVERsize, 16),
    OFFSET(struct AIFCheader, FVERchunk, 20),
    OFFSET(struct AIFCheader, COMMid, 24),
    OFFSET(struct AIFCheader, COMMsize, 28),
    OFFSET(struct AIFCheader, COMMchunk, 32),
    OFFSET(struct AIFCheader, SSNDid, 70),
    OFFSET(struct AIFCheader, SSNDsize, 74),
    OFFSET(struct AIFCheader, SSNDchunk, 78),

    SIZE(struct EIGHTSVXheader, 48),
    OFFSET(struct EIGHTSVXheader, FORMid, 0),
    OFFSET(struct EIGHTSVXheader, FORMsize, 4),
    OFFSET(struct EIGHTSVXheader, EIGHTSVXid, 8),
    OFFSET(struct EIGHTSVXheader, VHDRid, 12),
    OFFSET(struct EIGHTSVXheader, VHDRsize, 16),
    OFFSET(struct EIGHTSVXheader, VHDRchunk, 20),
    OFFSET(struct EIGHTSVXheader, BODYid, 40),
    OFFSET(struct EIGHTSVXheader, BODYsize, 44),

    SIZE(struct STUDIO16FILE, 3690),
    OFFSET(struct STUDIO16FILE, S16F_ID, 0),
    OFFSET(struct STUDIO16FILE, S16F_RATE, 4),
    OFFSET(struct STUDIO16FILE, S16F_FILTER, 8),
    OFFSET(struct STUDIO16FILE, S16F_VOLUME, 12),
    OFFSET(struct STUDIO16FILE, S16F_SMPTE, 14),
    OFFSET(struct STUDIO16FILE, S16F_SMPTEFLOAT, 18),
    OFFSET(struct STUDIO16FILE, S16F_PAN, 22),
    OFFSET(struct STUDIO16FILE, S16F_FLAGS, 26),
    OFFSET(struct STUDIO16FILE, S16F_RESERVED, 30),
    OFFSET(struct STUDIO16FILE, S16F_SAMPLES0, 34),
    OFFSET(struct STUDIO16FILE, S16F_SAMPLES1, 38),
    OFFSET(struct STUDIO16FILE, S16F_0, 42),
    OFFSET(struct STUDIO16FILE, S16F_SAMPLES2, 46),
    OFFSET(struct STUDIO16FILE, S16F_EDITSTATUS, 50),
    OFFSET(struct STUDIO16FILE, S16F_1, 54),
};

int main(void)
{
    size_t failures = 0;

    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i)
    {
        const struct LayoutCheck *check = &checks[i];

        if (check->actual != check->expected)
        {
            fprintf(stderr, "%s: got %zu, expected %zu\n",
                    check->name, check->actual, check->expected);
            ++failures;
        }
    }

    return failures != 0;
}
