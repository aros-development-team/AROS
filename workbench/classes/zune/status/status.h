#ifndef ZUNE_STATUS_H
#define ZUNE_STATUS_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <libraries/mui.h>

#define MUIC_Status "Status.mcc"
#define MUIB_Status (MUIB_AROS | 0x00001400UL)

#define MUIM_Status_SetMessage (MUIB_Status | 0x01)

#define MUIV_Status_Information 0UL
#define MUIV_Status_Success     1UL
#define MUIV_Status_Warning     2UL
#define MUIV_Status_Error       3UL

struct MUIP_Status_SetMessage
{
    STACKED ULONG MethodID;
    STACKED ULONG Type;
    STACKED CONST_STRPTR Text;
};

#define StatusObject MUIOBJMACRO_START(MUIC_Status)

#endif /* ZUNE_STATUS_H */
