/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include "timecode_math.h"

/* Return the magnitude without negating the minimum signed value. */
static UQUAD Timecode_Magnitude(QUAD value)
{
    return value < 0 ? (UQUAD)(-(value + 1)) + 1 : (UQUAD)value;
}

/* Return the nominal non-drop-frame radix, or zero for an invalid rate.
 * Round the positive rational rate to the nearest integer, ties upward. */
ULONG Timecode_Radix(const struct TimecodeState *state, ULONG unit)
{
    UQUAD nominal;

    if (!state->FpsNumerator || !state->FpsDenominator)
        return 0;
    nominal = ((UQUAD)state->FpsNumerator + state->FpsDenominator / 2)
        / state->FpsDenominator;
    if (!nominal || nominal > 999)
        return 0;
    return unit == MUIV_Timecode_Unit_Milliseconds ? 1000 : (ULONG)nominal;
}

/* Validate the whole proposed state before any visible update. */
BOOL Timecode_ValidState(const struct TimecodeState *state, ULONG unit)
{
    if (unit != MUIV_Timecode_Unit_Milliseconds &&
        unit != MUIV_Timecode_Unit_Frames)
        return FALSE;
    if (state->Flags & ~(MUIF_Timecode_AllowNegative | MUIF_Timecode_ReadOnly))
        return FALSE;
    if (!(state->Flags & MUIF_Timecode_AllowNegative) && state->Minimum < 0)
        return FALSE;
    return Timecode_Radix(state, unit) != 0 &&
        state->Minimum <= state->Value && state->Value <= state->Maximum;
}

/* Write decimal digits with optional leading zeroes and one leading sign.
 * The caller provides TIMECODE_BUFSIZE bytes; at most 20 bytes plus NUL
 * are used for a signed 64-bit position. */
static void Timecode_Digits(char *dest, UQUAD magnitude, ULONG width,
    BOOL negative)
{
    char reversed[20];
    ULONG count = 0;

    do
    {
        reversed[count++] = '0' + (char)(magnitude % 10);
        magnitude /= 10;
    } while (magnitude);
    while (count < width)
        reversed[count++] = '0';
    if (negative)
        *dest++ = '-';
    while (count)
        *dest++ = reversed[--count];
    *dest = '\0';
}

/* Split one position into fixed fields. Hours are unbounded by a day.
 * The sign belongs to the entire position, including negative sub-hours. */
void Timecode_Format(QUAD value, ULONG radix, BOOL raw,
    char fields[TIMECODE_FIELDS][TIMECODE_BUFSIZE])
{
    UQUAD magnitude = Timecode_Magnitude(value);
    UQUAD seconds;
    ULONG i;

    for (i = 0; i < TIMECODE_FIELDS; i++)
        fields[i][0] = '\0';
    if (raw)
    {
        Timecode_Digits(fields[0], magnitude, 1, value < 0);
        return;
    }
    seconds = magnitude / radix;
    Timecode_Digits(fields[0], seconds / 3600, 2, value < 0);
    Timecode_Digits(fields[1], (seconds / 60) % 60, 2, FALSE);
    Timecode_Digits(fields[2], seconds % 60, 2, FALSE);
    Timecode_Digits(fields[3], magnitude % radix, radix > 100 ? 3 : 2, FALSE);
}

/* Parse bounded, nonempty decimal text without signed overflow or truncation.
 * The caller supplies NUL-terminated native field contents. */
static BOOL Timecode_ReadDigits(const char *text, UQUAD limit, UQUAD *value)
{
    UQUAD n = 0;
    ULONG i;

    if (!text || !text[0])
        return FALSE;
    for (i = 0; i < TIMECODE_BUFSIZE; i++)
    {
        char c = text[i];
        UQUAD digit;
        if (!c)
        {
            *value = n;
            return TRUE;
        }
        if (c < '0' || c > '9')
            return FALSE;
        digit = (UQUAD)(c - '0');
        if (digit > limit || n > (limit - digit) / 10)
            return FALSE;
        n = n * 10 + digit;
    }
    return FALSE;
}

/* Combine a partial magnitude and the next bounded field, checking first. */
static BOOL Timecode_Append(UQUAD *magnitude, UQUAD field, ULONG base,
    UQUAD limit)
{
    if (field > limit || *magnitude > (limit - field) / base)
        return FALSE;
    *magnitude = *magnitude * base + field;
    return TRUE;
}

/* Parse all segments as one transaction. Reject partial fields, invalid
 * subfields and out-of-range magnitudes; leave output unchanged on failure. */
BOOL Timecode_Parse(const char *const fields[TIMECODE_FIELDS], ULONG radix,
    BOOL raw, QUAD *value)
{
    const char *first = fields[0];
    BOOL negative = first && first[0] == '-';
    UQUAD limit = (UQUAD)TIMECODE_MAX + (negative ? 1 : 0);
    UQUAD magnitude;

    if (!radix || radix > 1000 || !value ||
        !Timecode_ReadDigits(negative ? first + 1 : first, limit, &magnitude))
        return FALSE;
    if (!raw)
    {
        ULONG i;
        for (i = 1; i < TIMECODE_FIELDS; i++)
        {
            ULONG base = i == 3 ? radix : 60;
            UQUAD part;
            if (!Timecode_ReadDigits(fields[i], base - 1, &part) ||
                !Timecode_Append(&magnitude, part, base, limit))
                return FALSE;
        }
    }
    if (negative && magnitude == (UQUAD)TIMECODE_MAX + 1)
        *value = TIMECODE_MIN;
    else
        *value = negative ? -(QUAD)magnitude : (QUAD)magnitude;
    return TRUE;
}

/* Step in the stored unit, carrying or borrowing across all segments.
 * Clamp to the configured interval without overflowing a signed value. */
QUAD Timecode_Step(const struct TimecodeState *state, ULONG radix,
    BOOL raw, ULONG field, BOOL increase)
{
    QUAD delta = 1, result;

    if (!raw)
    {
        switch (field)
        {
            case 0: delta = (QUAD)radix * 3600; break;
            case 1: delta = (QUAD)radix * 60; break;
            case 2: delta = radix; break;
        }
    }
    if (increase)
        result = state->Value > TIMECODE_MAX - delta ? TIMECODE_MAX :
            state->Value + delta;
    else
        result = state->Value < TIMECODE_MIN + delta ? TIMECODE_MIN :
            state->Value - delta;
    if (result > state->Maximum)
        return state->Maximum;
    if (result < state->Minimum)
        return state->Minimum;
    return result;
}
