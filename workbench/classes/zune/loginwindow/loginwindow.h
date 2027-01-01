#ifndef ZUNE_LOGINWINDOW_H
#define ZUNE_LOGINWINDOW_H

/*
    Copyright (C) 2003-2026, The AROS Development Team. All rights reserved.
*/

#include <libraries/mui.h>

/*** Name *******************************************************************/
#define MUIC_LoginWindow                        "LoginWindow.mcc"

/*** Identifier base ********************************************************/
#define MUIB_LoginWindow                        (MUIB_AROS | 0x00000200)

/*** Public (Abstract) Methods **********************************************/
#define MUIM_LoginWindow_OK                     (MUIB_LoginWindow | 0x00000000)
#define MUIM_LoginWindow_Cancel                 (MUIB_LoginWindow | 0x00000001)

/*** Protected Attributes ***************************************************/
#define MUIA_LoginWindow_Title                  (MUIB_LoginWindow | 0x00000005) /* I--  CONST_STRPTR */
#define MUIA_LoginWindow_LoginLogo              (MUIB_LoginWindow | 0x00000006) /* I--  Object *     */
#define MUIA_LoginWindow_LogoFrame              (MUIB_LoginWindow | 0x00000007) /* I--  IPTR         */
#define MUIA_LoginWindow_DetailsFrame           (MUIB_LoginWindow | 0x00000008) /* I--  IPTR         */
#define MUIA_LoginWindow_UserName               (MUIB_LoginWindow | 0x00000009) /* ISG  CONST_STRPTR */
#define MUIA_LoginWindow_UserName_Status        (MUIB_LoginWindow | 0x0000000a) /* I--  ULONG        */
#   define  LWA_UNT_Input       0 /* default */
#   define  LWA_UNT_Read        1
#   define  LWA_UNT_Disabled    2
#   define  LWA_UNT_None        3
#define MUIA_LoginWindow_UserPass               (MUIB_LoginWindow | 0x0000000b) /* --G  CONST_STRPTR */
#define MUIA_LoginWindow_UserPass_Disabled      (MUIB_LoginWindow | 0x0000000c) /* ---               */
#define MUIA_LoginWindow_Method                 (MUIB_LoginWindow | 0x0000000d) /* I-G  CONST_STRPTR */
#define MUIA_LoginWindow_Method_Status          (MUIB_LoginWindow | 0x0000000e) /* I--  ULONG        */
#   define  LWA_METH_Input      0 /* default */
#   define  LWA_METH_Disabled   1
#   define  LWA_METH_None       2
#define MUIA_LoginWindow_LocalLogin_Disabled    (MUIB_LoginWindow | 0x0000000f) /* I--  BOOL         */
#define MUIA_LoginWindow_Cancel_Disabled        (MUIB_LoginWindow | 0x00000010) /* ISG  BOOL         */
#define MUIA_LoginWindow_Prompt                 (MUIB_LoginWindow | 0x00000011) /* I--  CONST_STRPTR */
#define MUIA_LoginWindow_SystemMode             (MUIB_LoginWindow | 0x00000012) /* I--  BOOL         */

/*** Macros *****************************************************************/
#define LoginWindowObject MUIOBJMACRO_START(MUIC_LoginWindow)

#define LWA_RV_CANCEL                           MUIV_Application_ReturnID_Quit
#define LWA_RV_OK                               (1)   /* MUIM_Application_NewInput ids */
#define LWA_RV_SHUTDOWN                         (2)   /* system mode: the caller shuts down */
#define LWA_RV_REBOOT                           (3)   /* system mode: the caller reboots */

#define LWRV_CANCEL                             MUIV_Application_ReturnID_Quit
#define LWRV_OK                                 LWA_RV_OK


#endif /* ZUNE_LOGINWINDOW_H */
