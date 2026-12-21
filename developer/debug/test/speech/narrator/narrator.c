/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

/*
    translator.library and narrator.device, run inside AROS. The translator
    must give narrator-ts 0.3.0's pronunciations, and narrator.device must
    play its phonemes through audio.device and refuse what is not phonemes.
    Silent on success; failures are reported with bug().
*/

#include <aros/debug.h>
#include <devices/narrator.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/translator.h>

#include <string.h>

struct Library *TranslatorBase;

static const UBYTE ChannelMasks[] = { 3, 5, 10, 12 };

/* A string literal and its length. */
#define LITERAL(s) s, sizeof(s) - 1

static const struct
{
    CONST_STRPTR text;
    LONG text_length;
    CONST_STRPTR phonemes;
    ULONG phonemes_length;
} Cases[] =
{
    { LITERAL("ninety"), LITERAL("NAY4NTIY ") },    /* was NIH4NEHTIY */
    { LITERAL("oh"), LITERAL("OW4 ") },             /* was AA4 */
    { LITERAL("Hello world."), LITERAL("/HEH4LOW WER4LD. ") },
};

static int CheckTranslate(void)
{
    char output[128] = "";
    int failed = 0;
    ULONG i;

    for (i = 0; i < sizeof(Cases) / sizeof(Cases[0]); ++i)
    {
        LONG rc = Translate(Cases[i].text, Cases[i].text_length, output,
                            sizeof(output));

        if (rc != 0 || memcmp(output, Cases[i].phonemes,
                              Cases[i].phonemes_length + 1) != 0)
        {
            bug("narrator: Translate(\"%s\") gave %ld \"%s\", expected "
                "\"%s\"\n", Cases[i].text, (long)rc, output,
                Cases[i].phonemes);
            failed = 1;
        }
    }
    return failed;
}

static BYTE Speak(struct narrator_rb *request, CONST_STRPTR phonemes,
                  ULONG length)
{
    request->message.io_Command = CMD_WRITE;
    request->message.io_Data = (APTR)phonemes;
    request->message.io_Length = length;
    return DoIO((struct IORequest *)request);
}

static int CheckNarrator(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct narrator_rb *request = NULL;
    int failed = 1;

    if (port != NULL)
        request = (struct narrator_rb *)CreateIORequest(port,
                                                        sizeof(*request));
    if (request == NULL)
        bug("narrator: out of memory\n");
    else if (OpenDevice(NARRATORNAME, 0, (struct IORequest *)request, 0) != 0)
        bug("narrator: cannot open %s\n", NARRATORNAME);
    else
    {
        BYTE error;

        request->ch_masks = (UBYTE *)ChannelMasks;
        request->nm_masks = sizeof(ChannelMasks);
        failed = 0;

        error = Speak(request, Cases[2].phonemes, Cases[2].phonemes_length);
        if (error != 0)
        {
            bug("narrator: speaking \"%s\" failed with %ld\n",
                Cases[2].phonemes, (long)error);
            failed = 1;
        }

        error = Speak(request, LITERAL("HEH4LOW %."));
        if (error != ND_PhonErr)
        {
            bug("narrator: a bad phoneme gave %ld, expected %ld\n",
                (long)error, (long)ND_PhonErr);
            failed = 1;
        }

        CloseDevice((struct IORequest *)request);
    }
    if (request != NULL)
        DeleteIORequest((struct IORequest *)request);
    if (port != NULL)
        DeleteMsgPort(port);
    return failed;
}

int main(void)
{
    int failed;

    TranslatorBase = OpenLibrary("translator.library", 0);
    if (TranslatorBase == NULL)
    {
        bug("narrator: cannot open translator.library\n");
        return RETURN_FAIL;
    }
    failed = CheckTranslate();
    failed |= CheckNarrator();
    CloseLibrary(TranslatorBase);
    return failed ? RETURN_FAIL : RETURN_OK;
}
