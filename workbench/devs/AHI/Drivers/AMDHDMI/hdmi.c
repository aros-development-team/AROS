/*
The contents of this file are subject to the AROS Public License Version 1.1 (the "License"); you may not use this file except in compliance with the License. You may obtain a copy of the License at
http://www.aros.org/license.html

Software distributed under the License is distributed on an "AS IS" basis, WITHOUT WARRANTY OF
ANY KIND, either express or implied. See the License for the specific language governing rights and
limitations under the License.

(C) Copyright 2026 The AROS Dev Team.

All Rights Reserved.

HDMI/DP display-audio codec setup for AMD GPU audio functions.
The codec follows the HD Audio specification; audio reaches the
monitor over the display cable. There are no amplifiers, no ADCs
and no jacks - just digital converters routed to HDMI/DP pins.
*/

#ifdef __AROS__
#include <aros/debug.h>
#endif

#include <config.h>

#include <exec/memory.h>
#include <devices/timer.h>

#include <proto/dos.h>
#include <proto/exec.h>

#include "library.h"
#include "interrupt.h"
#include "hdmi.h"
#include "hda_hidd.h"

#define MAX_NODES 32

int card_init(struct AMDHDMIChip *card);
static void determine_frequencies(struct AMDHDMIChip *card);
static void determine_bitsizes(struct AMDHDMIChip *card);
static void set_frequency_info(struct Freq *freq, UWORD bitnr);

struct Device *TimerBase = NULL;

#ifdef __AROS__
#define DebugPrintF bug
INTGW(static, void,  playbackinterrupt, PlaybackInterrupt);
#endif

void micro_delay(unsigned int val)
{
    struct MsgPort *replymp;
    struct timerequest *TimerIO;

    replymp = (struct MsgPort *) CreateMsgPort();
    if(!replymp) {
        D(bug("[AMDHDMI] Could not create the reply port!\n"));
        return;
    }

    TimerIO = (struct timerequest *) CreateIORequest(replymp, sizeof(struct timerequest));

    if(TimerIO == NULL) {
        D(bug("[AMDHDMI] Out of memory.\n"));
        DeleteMsgPort(replymp);
        return;
    }

    if(OpenDevice((CONST_STRPTR) "timer.device", UNIT_MICROHZ, (struct IORequest *) TimerIO, 0) != 0) {
        D(bug("[AMDHDMI] Unable to open 'timer.device'.\n"));
        DeleteIORequest((struct IORequest *) TimerIO);
        DeleteMsgPort(replymp);
        return;
    }

    TimerBase = (struct Device *) TimerIO->tr_node.io_Device;

    TimerIO->tr_node.io_Command = TR_ADDREQUEST;
    TimerIO->tr_time.tv_secs = 0;
    TimerIO->tr_time.tv_micro = val;
    DoIO((struct IORequest *) TimerIO);
    CloseDevice((struct IORequest *) TimerIO);
    DeleteIORequest((struct IORequest *) TimerIO);
    DeleteMsgPort(replymp);
}


ULONG get_parameter(UBYTE node, UBYTE parameter, struct AMDHDMIChip *card)
{
    return send_command_12(card->codecnr, node, VERB_GET_PARMS, parameter, card);
}


ULONG send_command_4(UBYTE codec, UBYTE node, UBYTE verb, UWORD payload, struct AMDHDMIChip *card)
{
    return hda_command(card->hda_ctrl, HDA_COMMAND_4(codec, node, verb, payload));
}


ULONG send_command_12(UBYTE codec, UBYTE node, UWORD verb, UBYTE payload, struct AMDHDMIChip *card)
{
    return hda_command(card->hda_ctrl, HDA_COMMAND_12(codec, node, verb, payload));
}


/******************************************************************************
** DriverData allocation ******************************************************
******************************************************************************/

struct AMDHDMIChip *AllocDriverData(APTR controller, struct DriverBase *AHIsubBase)
{
    struct AMDHDMIChip *card;

    D(bug("[AMDHDMI] %s()\n", __func__));

    card = (struct AMDHDMIChip *) AllocVec(sizeof(struct AMDHDMIChip), MEMF_PUBLIC | MEMF_CLEAR);

    if(card == NULL) {
        Req("Unable to allocate driver structure.");
        return NULL;
    }

    card->ahisubbase = AHIsubBase;

    card->playback_interrupt.is_Node.ln_Type = IRQTYPE;
    card->playback_interrupt.is_Node.ln_Pri  = 0;
    card->playback_interrupt.is_Node.ln_Name = (char *) LibName;
#ifdef __AROS__
    card->playback_interrupt.is_Code         = (APTR)&playbackinterrupt;
#else
    card->playback_interrupt.is_Code         = PlaybackInterrupt;
#endif
    card->playback_interrupt.is_Data         = (APTR) card;

    card->hda_ctrl = controller;

    if(card_init(card) < 0) {
        D(bug("[AMDHDMI] Unable to initialize the codec.\n"));
        FreeDriverData(card, AHIsubBase);
        return NULL;
    }

    card->card_initialized = TRUE;
    card->output_volume = 0x10000; // 0dB, not adjustable

    return card;
}


void FreeDriverData(struct AMDHDMIChip *card, struct DriverBase *AHIsubBase)
{
    if(card != NULL) {
        if(card->hda_ctrl != NULL) {
            ahi_hda_release_controller(card->hda_ctrl);
        }

        if(card->frequencies) {
            FreeVec(card->frequencies);
        }
        if(card->bitsizes) {
            FreeVec(card->bitsizes);
        }

        FreeVec(card);
    }
}


/******************************************************************************
** Codec setup ****************************************************************
******************************************************************************/

static BOOL power_up_codec(struct AMDHDMIChip *card)
{
    ULONG node_count_response = get_parameter(0, VERB_GET_PARMS_NODE_COUNT, card);
    UBYTE node_count = node_count_response & 0xFF;
    UBYTE starting_node = (node_count_response >> 16) & 0xFF;
    BOOL audio_found = FALSE;
    int i, j;

    for(i = 0; i < node_count && !audio_found; i++) {
        ULONG function_group_response = get_parameter(starting_node + i, VERB_GET_PARMS_FUNCTION_GROUP_TYPE, card);
        UBYTE function_group = function_group_response & 0xFF;

        if(function_group == AUDIO_FUNCTION) {
            ULONG subnode_count_response = get_parameter(starting_node + i, VERB_GET_PARMS_NODE_COUNT, card);
            UBYTE subnode_count = subnode_count_response & 0xFF;
            UBYTE sub_starting_node = (subnode_count_response >> 16) & 0xFF;

            audio_found = TRUE;
            card->function_group = starting_node + i;

            send_command_12(card->codecnr, card->function_group, VERB_SET_POWER_STATE, 0, card);
            udelay(20000);

            for(j = 0; j < subnode_count; j++) {
                const UBYTE NID = j + sub_starting_node;
                ULONG widget_caps = get_parameter(NID, VERB_GET_PARMS_AUDIO_WIDGET_CAPS, card);

                if(AUDIO_WIDGET_POWER_CONTROL(widget_caps) == 1) {
                    send_command_12(card->codecnr, NID, VERB_SET_POWER_STATE, 0, card);
                }
            }
        }
    }

    return audio_found;
}


/* The sample rates the sink takes for stereo LPCM, as a mask of the HD Audio
   rate bits (32000 Hz is bit 4 .. 192000 Hz is bit 10); 0 when it says nothing */
static UWORD sink_rates(struct AMDHDMIChip *card)
{
    ULONG sad;
    UBYTE rates;

    send_command_12(card->codecnr, card->pin_nid, AMD_VERB_SET_AUDIO_DESCRIPTOR,
                    AMD_AUDIO_FORMAT_LPCM, card);
    sad = send_command_12(card->codecnr, card->pin_nid, AMD_VERB_GET_AUDIO_DESCRIPTOR, 0, card);

    /* bits 31-24: rates for stereo LPCM, bits 15-8: rates of the descriptor */
    rates = (sad >> 24) & 0x7F;
    if(rates == 0) {
        rates = (sad >> 8) & 0x7F;
    }
    D(bug("[AMDHDMI] LPCM audio descriptor = %08lx\n", sad));

    return (UWORD) rates << 4;
}


/* The codec builds the audio infoframe itself: it is told the channel
   allocation, and which stream channel goes into which slot */
static void setup_channels(struct AMDHDMIChip *card)
{
    UWORD slot;

    send_command_12(card->codecnr, card->pin_nid, AMD_VERB_SET_CHANNEL_ALLOCATION, 0, card); /* FL/FR */

    if(card->codec_rev3) {
        send_command_12(card->codecnr, card->pin_nid, AMD_VERB_SET_MULTICHANNEL_MODE, 1, card);

        for(slot = 0; slot < 8; slot++) {
            UWORD verb = ((slot & 1) ? AMD_VERB_SET_MULTICHANNEL_1 : AMD_VERB_SET_MULTICHANNEL_01) + slot / 2;

            send_command_12(card->codecnr, card->pin_nid, verb,
                            (slot < 2) ? ((slot << 4) | AMD_MULTICHANNEL_ENABLE) : 0, card);
        }
    } else {
        /* channels are mapped in pairs: slots 0/1 take channels 0/1 */
        send_command_12(card->codecnr, card->pin_nid, AMD_VERB_SET_MULTICHANNEL_01,
                        AMD_MULTICHANNEL_ENABLE, card);
    }
}


/* What has to be set each time a stream is started */
void setup_hdmi_stream(struct AMDHDMIChip *card)
{
    if(card->codec_rev3) {
        send_command_12(card->codecnr, card->dac_nid, AMD_VERB_SET_RAMP_RATE, AMD_RAMP_RATE_PCM, card);
    }
}


BOOL setup_hdmi_codec(struct AMDHDMIChip *card)
{
    ULONG subnode_count_response = get_parameter(card->function_group,
                                                 VERB_GET_PARMS_NODE_COUNT, card);
    UBYTE subnode_count = subnode_count_response & 0xFF;
    UBYTE sub_starting_node = (subnode_count_response >> 16) & 0xFF;
    UBYTE converters[MAX_NODES], pins[MAX_NODES];
    ULONG pin_caps[MAX_NODES];
    UWORD nr_converters = 0, nr_pins = 0;
    UBYTE pin = 0, converter = 0;
    ULONG connections, entry;
    UWORD i, j;
    BOOL pin_has_presence = FALSE;
    ULONG chosen_caps = 0;

    /* Collect the digital output converters and the HDMI/DP pins */
    for(i = 0; i < subnode_count; i++) {
        const UBYTE NID = i + sub_starting_node;
        ULONG widget_caps = get_parameter(NID, VERB_GET_PARMS_AUDIO_WIDGET_CAPS, card);
        UBYTE type = AUDIO_WIDGET_CAPS(widget_caps);

        if(type == 0x0 && AUDIO_WIDGET_DIGITAL(widget_caps)) {
            if(nr_converters < MAX_NODES) {
                converters[nr_converters++] = NID;
            }
        } else if(type == 0x4) {
            ULONG caps = get_parameter(NID, VERB_GET_PARMS_PIN_CAPS, card);

            send_command_12(card->codecnr, NID, AMD_VERB_SET_DOWNMIX_INFO, 0, card);

            if((caps & (PIN_CAPS_HDMI | PIN_CAPS_DP)) &&
               (caps & PIN_CAPS_OUTPUT_CAPABLE) &&
               nr_pins < MAX_NODES) {
                pin_caps[nr_pins] = caps;
                pins[nr_pins++] = NID;
            }
        }
    }

    D(bug("[AMDHDMI] Found %u digital converters, %u HDMI/DP pins\n",
          nr_converters, nr_pins));

    if(nr_converters == 0 || nr_pins == 0) {
        bug("[AMDHDMI] No digital converter/pin pair found!\n");
        return FALSE;
    }

    /* Choose the pin the monitor is connected to. The display driver
       must have brought the link up for presence to be reported. */
    for(i = 0; i < nr_pins; i++) {
        ULONG sense;

        send_command_12(card->codecnr, pins[i], VERB_EXECUTE_PIN_SENSE, 0, card);
        udelay(2000);
        sense = send_command_12(card->codecnr, pins[i], VERB_GET_PIN_SENSE, 0, card);

        D(bug("[AMDHDMI] Pin %xh sense = %08lx\n", pins[i], sense));

        if(sense & PIN_SENSE_PRESENCE) {
            pin = pins[i];
            pin_has_presence = TRUE;
            chosen_caps = pin_caps[i];

            if(sense & PIN_SENSE_ELD_VALID) {
                /* Monitor with a valid ELD - best candidate */
                break;
            }
        }
    }

    if(pin == 0) {
        D(bug("[AMDHDMI] No pin reports presence, using first pin\n"));
        pin = pins[0];
        chosen_caps = pin_caps[0];
    }
    card->pin_nid = pin;

    /* Route: find a digital converter in the pin's connection list */
    connections = get_parameter(pin, VERB_GET_PARMS_CONNECTION_LIST_LENGTH,
                                card) & 0x7F;
    for(entry = 0; entry < connections && converter == 0; entry++) {
        ULONG list = send_command_12(card->codecnr, pin,
                                     VERB_GET_CONNECTION_LIST_ENTRY,
                                     entry & ~3, card);
        UBYTE connected = (list >> ((entry % 4) * 8)) & 0xFF;

        for(j = 0; j < nr_converters; j++) {
            if(converters[j] == connected) {
                converter = connected;
                send_command_12(card->codecnr, pin, VERB_SET_CONNECTION_SELECT,
                                entry, card);
                break;
            }
        }
    }

    if(converter == 0) {
        bug("[AMDHDMI] Pin %xh has no digital converter input!\n", pin);
        return FALSE;
    }

    card->dac_nid = converter;

    D(bug("[AMDHDMI] Using pin %xh, converter %xh%s\n", pin, converter,
          pin_has_presence ? "" : " (no presence!)"));

    /* Power up the chosen path */
    send_command_12(card->codecnr, pin, VERB_SET_POWER_STATE, 0, card);
    send_command_12(card->codecnr, converter, VERB_SET_POWER_STATE, 0, card);

    /* The codec has no ELD; it says what the sink is with a verb of its own */
    card->pin_is_dp = FALSE;
    {
        ULONG allocation = send_command_12(card->codecnr, pin, AMD_VERB_GET_SPEAKER_ALLOCATION, 0, card);

        if(allocation & AMD_SPEAKER_ALLOCATION_DP) {
            card->pin_is_dp = TRUE;
        } else if(!(allocation & AMD_SPEAKER_ALLOCATION_HDMI) && (chosen_caps & PIN_CAPS_DP) &&
                  !(chosen_caps & PIN_CAPS_HDMI)) {
            card->pin_is_dp = TRUE;
        }
        D(bug("[AMDHDMI] Speaker allocation = %08lx\n", allocation));
    }
    D(bug("[AMDHDMI] Sink type: %s\n", card->pin_is_dp ? "DisplayPort" : "HDMI"));

    /* Unmute the pin's output amplifier, if it has one */
    {
        ULONG widget_caps = get_parameter(pin, VERB_GET_PARMS_AUDIO_WIDGET_CAPS, card);

        if(widget_caps & 0x4) { /* OutAmpPre */
            send_command_4(card->codecnr, pin, VERB_SET_AMP_GAIN,
                           OUTPUT_AMP_GAIN | AMP_GAIN_LR, card);
        }
    }

    /* Enable the pin output */
    send_command_12(card->codecnr, pin, VERB_SET_PIN_WIDGET_CONTROL, 0x40, card);

    /* Enable the digital converter, stereo */
    send_command_12(card->codecnr, converter, VERB_SET_DIGITAL_CONVERTER_1,
                    DIGITAL_CONVERTER_DIGEN, card);
    send_command_12(card->codecnr, converter, VERB_SET_CONVERTER_CHANNEL_COUNT,
                    1, card); /* 2 channels */

    setup_channels(card);

    return TRUE;
}


int card_init(struct AMDHDMIChip *card)
{
    int i;
    BOOL codec_found = FALSE;

    card->codecbits = (UWORD)ahi_hda_get_attr(card->hda_ctrl,
                                              aHidd_HDA_CodecMask);

    if(card->codecbits == 0) {
        D(bug("[AMDHDMI] No codecs found!\n"));
        return -1;
    }

    D(bug("[AMDHDMI] codecs %08x\n", card->codecbits));

    /* Find the first codec with an audio function group */
    for(i = 0; i < 16; i++) {
        if(card->codecbits & (1 << i)) {
            card->codecnr = i;
            if(power_up_codec(card)) {
                codec_found = TRUE;
                break;
            }
        }
    }

    if(!codec_found) {
        D(bug("[AMDHDMI] No audio function group found!\n"));
        return -1;
    }

    {
        ULONG vendor_device = get_parameter(0x0, VERB_GET_PARMS_VENDOR_DEVICE, card);
        ULONG revision = get_parameter(0x0, VERB_GET_PARMS_REVISION_ID, card);

        card->codec_rev3 = (vendor_device == AMD_HDMI_CODEC) && AMD_HDMI_REV3(revision);
        D(bug("[AMDHDMI] codec %u: vendor = %x, device = %x, revision = %08lx\n", card->codecnr,
              (vendor_device >> 16), (vendor_device & 0xFFFF), revision));
    }

    if(!setup_hdmi_codec(card)) {
        return -1;
    }

    determine_frequencies(card);
    determine_bitsizes(card);

    if(card->nr_of_frequencies == 0 || card->nr_of_bitsizes == 0) {
        D(bug("[AMDHDMI] No usable sample rates/sizes!\n"));
        return -1;
    }

    D(bug("[AMDHDMI] card_init() was a success!\n"));

    return 0;
}


/******************************************************************************
** Format handling ************************************************************
******************************************************************************/

static void determine_bitsizes(struct AMDHDMIChip *card)
{
    ULONG verb = get_parameter(card->dac_nid, VERB_GET_PARMS_SUPPORTED_PCM_SIZE_RATE, card);
    UWORD bitsize_flags = (verb & PCM_SIZE_RATE_BITSIZE_MASK) >> 16;
    int i;
    ULONG bitsizes = 0;

    if(bitsize_flags == 0) {
        verb = get_parameter(card->function_group, VERB_GET_PARMS_SUPPORTED_PCM_SIZE_RATE, card);
        bitsize_flags = (verb & PCM_SIZE_RATE_BITSIZE_MASK) >> 16;
        D(bug("[AMDHDMI] converter has no sample size list, trying AFG node\n"));
    }

    for(i = 0; i < 5; i++) {
        if(bitsize_flags & (1 << i)) {
            bitsizes++;
        }
    }

    D(bug("[AMDHDMI] Bitsizes found = %lu\n", bitsizes));
    card->bitsizes = (ULONG *) AllocVec(sizeof(ULONG) * bitsizes, MEMF_PUBLIC | MEMF_CLEAR);
    card->nr_of_bitsizes = bitsizes;

    i = 0;
    if(bitsize_flags & 0x0001)
        card->bitsizes[i++] = 8;
    if(bitsize_flags & 0x0002) {
        /* First, select 16 bit */
        card->selected_bitsize_index = i;
        card->bitsizes[i++] = 16;
    }
    if(bitsize_flags & 0x0004)
        card->bitsizes[i++] = 20;
    if(bitsize_flags & 0x0008) {
        /* Use 24 bit where present */
        card->selected_bitsize_index = i;
        card->bitsizes[i++] = 24;
    }
    if(bitsize_flags & 0x0010)
        card->bitsizes[i++] = 32;

    if(card->nr_of_bitsizes) {
        D(bug("[AMDHDMI] Selected bitsize = %lu\n", card->bitsizes[card->selected_bitsize_index]));
    }
}


static void determine_frequencies(struct AMDHDMIChip *card)
{
    /* The converter does not list all it can do: the sink says what will play.
       Without a sink, HDMI's three basic rates */
    UWORD samplerate_flags = sink_rates(card);
    int i;
    ULONG freqs = 0;
    BOOL default_freq_found = FALSE;

    if(samplerate_flags == 0) {
        samplerate_flags = (1 << 4) | (1 << 5) | (1 << 6); /* 32000, 44100, 48000 */
        D(bug("[AMDHDMI] no audio descriptor from the sink, offering the basic rates\n"));
    }

    for(i = 0; i < 12; i++) {
        if(samplerate_flags & (1 << i)) {
            freqs++;
        }
    }

    D(bug("[AMDHDMI] Frequencies found = %lu\n", freqs));
    card->frequencies = (struct Freq *) AllocVec(sizeof(struct Freq) * freqs, MEMF_PUBLIC | MEMF_CLEAR);
    card->nr_of_frequencies = freqs;

    freqs = 0;
    for(i = 0; i < 12; i++) {
        if(samplerate_flags & (1 << i)) {
            set_frequency_info(&(card->frequencies[freqs]), i);

            if(card->frequencies[freqs].frequency == 48000 && !default_freq_found) {
                /* 48 kHz is HDMI's basic audio rate; make it the default */
                card->selected_freq_index = freqs;
                default_freq_found = TRUE;
            }

            freqs++;
        }
    }

    if(default_freq_found == FALSE && freqs > 0) {
        D(bug("[AMDHDMI] 48000 Hz is not supported! Using %lu\n",
              card->frequencies[0].frequency));
        card->selected_freq_index = 0;
    }
}


static void set_frequency_info(struct Freq *freq, UWORD bitnr)
{
    switch(bitnr) {
    case 0:
        freq->frequency = 8000;
        freq->base44100 = 0;
        freq->mult = 0;
        freq->div = 5;
        break;

    case 1:
        freq->frequency = 11025;
        freq->base44100 = 1;
        freq->mult = 0;
        freq->div = 3;
        break;

    case 2:
        freq->frequency = 16000;
        freq->base44100 = 0;
        freq->mult = 0;
        freq->div = 2;
        break;

    case 3:
        freq->frequency = 22050;
        freq->base44100 = 1;
        freq->mult = 0;
        freq->div = 1;
        break;

    case 4:
        freq->frequency = 32000;
        freq->base44100 = 0;
        freq->mult = 1;     /* 48000 * 2 / 3 */
        freq->div = 2;
        break;

    case 5:
        freq->frequency = 44100;
        freq->base44100 = 1;
        freq->mult = 0;
        freq->div = 0;
        break;

    case 6:
        freq->frequency = 48000;
        freq->base44100 = 0;
        freq->mult = 0;
        freq->div = 0;
        break;

    case 7:
        freq->frequency = 88200;
        freq->base44100 = 1;
        freq->mult = 1;
        freq->div = 0;
        break;

    case 8:
        freq->frequency = 96000;
        freq->base44100 = 0;
        freq->mult = 1;
        freq->div = 0;
        break;

    case 9:
        freq->frequency = 176400;
        freq->base44100 = 1;
        freq->mult = 3;
        freq->div = 0;
        break;

    case 10:
        freq->frequency = 192000;
        freq->base44100 = 0;
        freq->mult = 3;
        freq->div = 0;
        break;

    default:
        D(bug("[AMDHDMI] Unsupported frequency!\n"));
        break;
    }
}


UWORD get_hda_format(struct AMDHDMIChip *card)
{
    BYTE bitsize = FORMAT_16BITS;
    if(card->bitsizes[card->selected_bitsize_index] == 24)
        bitsize = FORMAT_24BITS;

    return ((card->frequencies[card->selected_freq_index].base44100 > 0) ? BASE44 : 0) | // base freq: 48 or 44.1 kHz
           (card->frequencies[card->selected_freq_index].mult << 11) | // multiplier
           (card->frequencies[card->selected_freq_index].div << 8) | // divisor
           bitsize | FORMAT_STEREO;
}
