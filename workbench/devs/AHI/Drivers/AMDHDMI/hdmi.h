#ifndef AHI_Drivers_AMDHDMI_hdmi_h
#define AHI_Drivers_AMDHDMI_hdmi_h

#include <config.h>

#include <devices/ahi.h>
#include <DriverData.h>
#include <stddef.h>


#define udelay micro_delay


struct AMDHDMIChip *AllocDriverData(APTR controller, struct DriverBase *AHIsubBase);
void FreeDriverData(struct AMDHDMIChip *dd, struct DriverBase *AHIsubBase);

void micro_delay(unsigned int val);

ULONG send_command_12(UBYTE codec, UBYTE node, UWORD verb, UBYTE payload, struct AMDHDMIChip *card);
ULONG send_command_4(UBYTE codec, UBYTE node, UBYTE verb, UWORD payload, struct AMDHDMIChip *card);
ULONG get_parameter(UBYTE node, UBYTE parameter, struct AMDHDMIChip *card);

UWORD get_hda_format(struct AMDHDMIChip *card);

/* Pick the HDMI/DP pin that has a sink on it and route a digital converter
   to it. Run at init AND at every playback start: the pins do not report
   presence or a valid ELD until the display link is up, and the HDA link
   reset this driver performs when it initialises clears what the display
   driver had programmed. Selecting once at init picks the wrong pin. */
BOOL setup_hdmi_codec(struct AMDHDMIChip *card);
void setup_hdmi_stream(struct AMDHDMIChip *card);

/* The codec of AMD display adapters and the revision from which it has per-channel mapping and a ramp rate */
#define AMD_HDMI_CODEC                      0x1002aa01
#define AMD_HDMI_REV3(revision)             (((revision) & 0xff00) >= 0x0300)
#define VERB_GET_PARMS_REVISION_ID          0x2

/* Vendor verbs of AMD HDMI/DP codecs */
#define AMD_VERB_SET_RAMP_RATE              0x770
#define AMD_VERB_SET_CHANNEL_ALLOCATION     0x771
#define AMD_VERB_SET_DOWNMIX_INFO           0x772
#define AMD_VERB_SET_AUDIO_DESCRIPTOR       0x776
#define AMD_VERB_SET_MULTICHANNEL_01        0x777   /* ..23, 45, 67: the even slots */
#define AMD_VERB_SET_MULTICHANNEL_1         0x785   /* ..3, 5, 7: the odd slots     */
#define AMD_VERB_SET_MULTICHANNEL_MODE      0x789
#define AMD_VERB_GET_SPEAKER_ALLOCATION     0xF70
#define AMD_VERB_GET_AUDIO_DESCRIPTOR       0xF76

#define AMD_MULTICHANNEL_ENABLE             0x01    /* with the stream channel in bits 7-4 */
#define AMD_SPEAKER_ALLOCATION_HDMI         0x100
#define AMD_SPEAKER_ALLOCATION_DP           0x200
#define AMD_AUDIO_FORMAT_LPCM               (1 << 3)
#define AMD_RAMP_RATE_PCM                   180

#endif /* AHI_Drivers_AMDHDMI_hdmi_h */
