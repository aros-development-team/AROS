/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

/*
 * SCNormaliseText() against expand.tsv, narrator-ts's specification for its
 * text rules (fixtures/corpus/expand.tsv in narrator-ts 0.3.0). narrator-ts
 * and narrator.device on Android are checked against the same file.
 */
#include "speechcore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *Normalise(const char *text, size_t length, long *rc,
                       size_t *error)
{
    size_t size = SCNormaliseSize(length);
    for (;;)
    {
        char *out = malloc(size);
        if (out == NULL)
            return NULL;
        *rc = SCNormaliseText((const uint8_t *)text, length, out, size, error);
        if (*rc != SC_ERR_NO_MEMORY || size > (1U << 26))
            return out;
        free(out);
        size *= 2;
    }
}

static int Case(const char *input, size_t length, const char *want)
{
    long rc;
    size_t error;
    char *got = Normalise(input, length, &rc, &error);
    int bad = got == NULL || rc < 0 || strcmp(got, want) != 0;
    if (bad)
        fprintf(stderr, "%s\n   want: %s\n    got: %s (%ld)\n", input, want,
                got != NULL && rc >= 0 ? got : "", rc);
    free(got);
    return bad;
}

static unsigned long Random(unsigned long *seed)
{
    *seed = *seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned long)(*seed >> 33);
}

int main(int argc, char **argv)
{
#define PIECE(s) { s, sizeof(s) - 1 }
    static const struct { const char *s; size_t n; } sample[] = {
        PIECE("1"), PIECE("12"), PIECE("0"), PIECE("£"), PIECE("€"),
        PIECE("½"), PIECE("°"), PIECE("℃"), PIECE("—"), PIECE("–"), PIECE("#"),
        PIECE("@"), PIECE("."), PIECE("-"), PIECE("x"), PIECE("A"), PIECE("Z"),
        PIECE("BBC"), PIECE("e.g."), PIECE("Mr."), PIECE("http://"),
        PIECE(".com"), PIECE(":"), PIECE("pm"), PIECE("\xc3\xa9"), PIECE(" "),
        PIECE("\n"), PIECE("\xef\xbc\x91"), PIECE("$"), PIECE("%"), PIECE("/"),
        PIECE("k"), PIECE("1,000"), PIECE("2024-"), PIECE("10:30"), PIECE("+44"),
        PIECE("("), PIECE(")"), PIECE("\xf0\x9f\x98\x80")
    };
    FILE *f = fopen(argc > 1 ? argv[1] : "expand.tsv", "r");
    char line[4096];
    int failures = 0, cases = 0, i;
    unsigned long seed = 1;
    int fuzz = argc > 2 ? atoi(argv[2]) : 2000;
    long rc;
    size_t error;
    char *out;

    if (f == NULL)
    {
        perror("expand.tsv");
        return 1;
    }
    while (fgets(line, sizeof(line), f) != NULL)
    {
        char *tab;
        line[strcspn(line, "\n")] = 0;
        if (line[0] == 0 || line[0] == '#' || (tab = strchr(line, '\t')) == NULL)
            continue;
        *tab = 0;
        failures += Case(line, (size_t)(tab - line), tab + 1);
        ++cases;
    }
    fclose(f);
    failures += Case("Heading\n\n  Body\ntext",
                     sizeof("Heading\n\n  Body\ntext") - 1, "Heading. Body text");
    failures += Case("", 0, "");

    out = Normalise("\xe2\x28\xa1", 3, &rc, &error);
    if (rc != SC_ERR_BAD_UTF8 || error != 0)
    {
        fprintf(stderr, "malformed UTF-8 was not reported\n");
        ++failures;
    }
    free(out);

    /* Random strings of the pieces the rules look for, and random bytes:
       always printable ASCII out, or a UTF-8 error. */
    for (i = 0; i < fuzz; ++i)
    {
        char text[512] = { 0 };
        size_t n = 0;
        int parts = 1 + (int)(Random(&seed) % 24);
        while (parts-- > 0 && n < 400)
        {
            size_t pick = Random(&seed) % (sizeof(sample) / sizeof(sample[0]));
            if (Random(&seed) % 8 == 0)
                text[n++] = (char)(Random(&seed) & 0xff);
            else
            {
                memcpy(text + n, sample[pick].s, sample[pick].n);
                n += sample[pick].n;
            }
        }
        out = Normalise(text, n, &rc, &error);
        if (out == NULL || (rc < 0 && rc != SC_ERR_BAD_UTF8))
        {
            fprintf(stderr, "fuzz case %d failed: %ld\n", i, rc);
            ++failures;
        }
        else if (rc >= 0)
        {
            size_t j;
            for (j = 0; j < (size_t)rc; ++j)
                if (out[j] < ' ' || out[j] > '~')
                {
                    fprintf(stderr, "fuzz case %d: byte %02x out\n", i,
                            (unsigned char)out[j]);
                    ++failures;
                    break;
                }
        }
        free(out);
    }

    if (failures != 0)
    {
        fprintf(stderr, "%d of %d text cases failed\n", failures, cases + 3);
        return 1;
    }
    printf("text host tests passed: %d cases\n", cases + 3);
    return 0;
}
