#ifndef ZUNE_QRCODE_H
#define ZUNE_QRCODE_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <exec/types.h>
#include <libraries/mui.h>

#define MUIC_QRCode "QRCode.mcc"
#define MUIB_QRCode (MUIB_AROS | 0x00000B00)

#define MUIA_QRCode_Text                (MUIB_QRCode | 0x01) /* IS-  CONST_STRPTR;                      */
#define MUIA_QRCode_Data                (MUIB_QRCode | 0x02) /* IS-  const struct MUI_QRCodePayload *   */
#define MUIA_QRCode_ECC                 (MUIB_QRCode | 0x03) /* ISG  ULONG                              */
#define MUIA_QRCode_Status              (MUIB_QRCode | 0x04) /* --G  ULONG                              */
#define MUIA_QRCode_ForegroundPenSpec   (MUIB_QRCode | 0x05) /* ISG  const struct MUI_PenSpec *         */
#define MUIA_QRCode_BackgroundPenSpec   (MUIB_QRCode | 0x06) /* ISG  const struct MUI_PenSpec *         */
#define MUIA_QRCode_Transparent         (MUIB_QRCode | 0x07) /* ISG  BOOL                               */

#define MUIV_QRCode_ECC_L 0
#define MUIV_QRCode_ECC_M 1
#define MUIV_QRCode_ECC_Q 2
#define MUIV_QRCode_ECC_H 3

#define MUIV_QRCode_Status_Empty      0
#define MUIV_QRCode_Status_Ready      1
#define MUIV_QRCode_Status_Invalid    2
#define MUIV_QRCode_Status_NoMemory   3
#define MUIV_QRCode_Status_NoCapacity 4

/* The payload pointer is borrowed only for the duration of OM_NEW/OM_SET. */
struct MUI_QRCodePayload
{
    const UBYTE *Bytes;
    ULONG Length;
};

#define QRCodeObject MUIOBJMACRO_START(MUIC_QRCode)

#endif /* ZUNE_QRCODE_H */
