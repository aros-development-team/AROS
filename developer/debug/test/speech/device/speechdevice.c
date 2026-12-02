/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

/*
    speech.device, run inside AROS. The narrator engine must report that it
    reads text as words, speak numbers, symbols and accented text through
    audio.device, and with SPEECHA_Literal refuse what translator.library
    cannot read. Malformed UTF-8 is an error either way. Silent on success;
    failures are reported with bug().
*/

#include <aros/debug.h>
#include <devices/speech.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <utility/tagitem.h>

#include <string.h>

static const struct TagItem Literal[] =
{
    { SPEECHA_Literal, TRUE },
    { TAG_DONE, 0 }
};

/* A string literal and its length. */
#define LITERAL(s) s, sizeof(s) - 1

static const struct
{
    CONST_STRPTR text;
    ULONG length;
    BOOL literal;
    BYTE error;
    ULONG error_at;
} Cases[] =
{
    /* "twenty pounds at three forty five pee em on March fifteenth, ..." */
    { LITERAL("\xC2\xA3" "20 at 3:45pm on 2024-03-15, Dr. Smith said the "
              "caf\xC3\xA9 was 50% full."), FALSE, 0, 0 },
    { LITERAL("Hello world."), TRUE, 0, 0 },
    { LITERAL("caf\xC3\xA9"), TRUE, SDERR_UNSUPPORTEDCHAR, 3 },
    { LITERAL("ab\xC3"), FALSE, SDERR_BADUTF8, 2 },
    { LITERAL("ab\xC3"), TRUE, SDERR_BADUTF8, 2 },
};

static int CheckQuery(struct IOSpeech *request)
{
    struct SpeechDeviceQuery query = { 0 };
    const ULONG wanted = SPEECHCAP_UTF8 | SPEECHCAP_NORMALISE;
    ULONG i;
    BYTE error;

    request->ios_Req.io_Command = SDCMD_QUERY;
    request->ios_Req.io_Data = &query;
    request->ios_Req.io_Length = sizeof(query);
    error = DoIO((struct IORequest *)request);
    if (error != 0)
    {
        bug("speechdevice: SDCMD_QUERY failed with %ld\n", (long)error);
        return 1;
    }
    for (i = 0; i < query.sdq_EngineCount; ++i)
    {
        const struct SpeechEngineInfo *engine = query.sdq_Engines[i];

        if (strcmp(engine->sei_Name, "narrator") != 0)
            continue;
        if ((engine->sei_Capabilities & wanted) == wanted)
            return 0;
        bug("speechdevice: narrator capabilities are 0x%lx, missing 0x%lx\n",
            (unsigned long)engine->sei_Capabilities,
            (unsigned long)(wanted & ~engine->sei_Capabilities));
        return 1;
    }
    bug("speechdevice: no narrator engine among %lu\n",
        (unsigned long)query.sdq_EngineCount);
    return 1;
}

static int CheckSpeak(struct IOSpeech *request)
{
    int failed = 0;
    ULONG i;

    for (i = 0; i < sizeof(Cases) / sizeof(Cases[0]); ++i)
    {
        BYTE error;

        request->ios_Req.io_Command = CMD_WRITE;
        request->ios_Req.io_Data = (APTR)Cases[i].text;
        request->ios_Req.io_Length = Cases[i].length;
        request->ios_APIVersion = SPEECH_API_VERSION;
        request->ios_Attrs = Cases[i].literal ? Literal : NULL;
        error = DoIO((struct IORequest *)request);
        if (error != Cases[i].error ||
            (error != 0 && request->ios_Req.io_Actual != Cases[i].error_at))
        {
            bug("speechdevice: case %lu gave %ld at byte %lu, expected %ld "
                "at byte %lu\n", (unsigned long)i, (long)error,
                (unsigned long)request->ios_Req.io_Actual,
                (long)Cases[i].error, (unsigned long)Cases[i].error_at);
            failed = 1;
        }
    }
    return failed;
}

int main(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct IOSpeech *request = NULL;
    int failed = 1;

    if (port != NULL)
        request = (struct IOSpeech *)CreateIORequest(port, sizeof(*request));
    if (request == NULL)
        bug("speechdevice: out of memory\n");
    else if (OpenDevice(SPEECHNAME, 0, (struct IORequest *)request, 0) != 0)
        bug("speechdevice: cannot open %s\n", SPEECHNAME);
    else
    {
        failed = CheckQuery(request);
        failed |= CheckSpeak(request);
        CloseDevice((struct IORequest *)request);
    }
    if (request != NULL)
        DeleteIORequest((struct IORequest *)request);
    if (port != NULL)
        DeleteMsgPort(port);
    return failed ? RETURN_FAIL : RETURN_OK;
}
