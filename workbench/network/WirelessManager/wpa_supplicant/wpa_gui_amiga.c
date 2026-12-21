/*
 * WPA Supplicant - MUI GUI
 * Copyright (c) 2012-2016, Neil Cafferkey
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Alternatively, this software may be distributed under the terms of BSD
 * license.
 *
 * See README and COPYING for more details.
 */

#include "includes.h"

#include "common.h"
#include "rsn_supp/wpa.h"
#include "config.h"
#include "wpa_supplicant_i.h"
#include "driver_i.h"
#include "common/ieee802_11_defs.h"
#include "ibss_rsn.h"
#include "scan.h"

#include <exec/types.h>
#include <utility/hooks.h>
#include <libraries/mui.h>
#include <dos/dos.h>
#include <intuition/gadgetclass.h>
#include <intuition/icclass.h>

#include <proto/exec.h>
#include <proto/icon.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>


struct wpa_global *gui_global;
struct Task *main_task;
static struct wpa_supplicant *wpa_sup;
static Object *app, *window, *str1, *button1, *button2, *list;

static CONST_STRPTR enc_names[] =
{
    (STRPTR) "None",
    (STRPTR) "WEP",
    (STRPTR) "WPA",
    (STRPTR) "WPA2"
};

struct ScanEntry
{
    TEXT name[MAX_SSID_LEN + 1];
    UWORD enc;
};


static IPTR DestructFunc(struct Hook *hook, APTR pool, struct ScanEntry *entry)
{
    FreeVec(entry);
    return 0;
}


void wpa_gui_amiga_inspect_scan_results(struct wpa_supplicant *wpa_s,
    struct wpa_scan_results *scan_res)
{
    size_t i;

    /* NOGUI still receives scan results. */
    if (list == NULL)
        return;

    DoMethod(list, MUIM_List_Clear);

    for (i = 0; i < scan_res->num; i++)
    {
        struct wpa_scan_res *bss = scan_res->res[i];
        const u8 *ie = wpa_scan_get_ie(bss, WLAN_EID_SSID);
        struct ScanEntry *entry;

        if (ie == NULL || ie[1] > MAX_SSID_LEN)
            continue;

        /* Allocate before insertion. The list takes ownership only on
         * success and releases the whole row through its destruct hook. */
        entry = AllocVec(sizeof(*entry), MEMF_CLEAR);
        if (entry == NULL)
            continue;

        CopyMem(ie + 2, entry->name, ie[1]);
        if (wpa_scan_get_ie(bss, WLAN_EID_RSN) != NULL)
            entry->enc = 3;
        else if (wpa_scan_get_ie(bss, (u8) WPA_IE_VENDOR_TYPE) != NULL)
            entry->enc = 2;
        else if ((bss->caps & IEEE80211_CAP_PRIVACY) != 0)
            entry->enc = 1;

        if (DoMethod(list, MUIM_List_InsertSingle, entry,
            MUIV_List_Insert_Top) == (IPTR) -1)
            FreeVec(entry);
    }
}


static IPTR DisplayFunc(struct Hook *hook, STRPTR *columns,
    const struct ScanEntry *entry)
{
    if (entry == NULL)
    {
        columns[0] = "Name";
        columns[1] = "Encryption";
    }
    else
    {
        columns[0] = (STRPTR) entry->name;
        columns[1] = (STRPTR) enc_names[entry->enc];
    }
    return TRUE;
}


static IPTR ScanFunc(struct Hook *hook, Object * caller, void *data)
{
    wpa_supplicant_req_scan(wpa_sup, 0, 0);

    return TRUE;
}


static IPTR ConnectFunc(struct Hook *hook, Object * caller, void *data)
{
    LONG active = 0;
    struct ScanEntry *entry = NULL;
    STRPTR passphrase;

    get(list, MUIA_List_Active, &active);
    if (active == MUIV_List_Active_Off)
        return FALSE;

    DoMethod(list, MUIM_List_GetEntry, active, &entry);
    if (entry == NULL)
        return FALSE;

    /* Look for an existing configuration for this network */
    struct wpa_ssid *ssid = wpa_sup->conf->ssid;
    while (ssid != NULL
        && os_strncmp(ssid->ssid, entry->name, ssid->ssid_len) != 0)
    {
        ssid = ssid->next;
    }

    /* If not found, create a new configuration for this network */
    if (ssid == NULL)
    {
        passphrase = (STRPTR) XGET(str1, MUIA_String_Contents);
        ssid = wpa_config_add_network(wpa_sup->conf);
        if (ssid != NULL)
        {
            wpa_config_set_network_defaults(ssid);
            ssid->ssid = os_strdup(entry->name);
            ssid->ssid_len = os_strlen(entry->name);
            if (entry->enc == 2 || entry->enc == 3)
            {
                ssid->passphrase = os_strdup(passphrase);
                wpa_config_update_psk(ssid);
            }
            else if (entry->enc == 1)
            {
            }
        }
    }

    /* Connect to network */
    if (ssid != NULL)
        wpa_supplicant_select_network(wpa_sup, ssid);

    DoMethod(list, MUIM_List_Redraw, MUIV_List_Redraw_Active);

    return TRUE;
}


VOID MUIGUI(VOID)
{
    struct Hook scan_hook, display_hook, connect_hook;
    struct Hook destruct_hook;
    Object *scan_list;
    struct DiskObject *dobj;
    ULONG sigs = 0;

    wpa_sup = &gui_global->ifaces[0];

    scan_hook.h_Entry = HookEntry;
    scan_hook.h_SubEntry = (HOOKFUNC) ScanFunc;
    destruct_hook.h_Entry = HookEntry;
    destruct_hook.h_SubEntry = (HOOKFUNC) DestructFunc;
    display_hook.h_Entry = HookEntry;
    display_hook.h_SubEntry = (HOOKFUNC) DisplayFunc;
    connect_hook.h_Entry = HookEntry;
    connect_hook.h_SubEntry = (HOOKFUNC) ConnectFunc;

    app = ApplicationObject,
        MUIA_Application_Title, "Wireless Manager",
        MUIA_Application_DiskObject,
            (IPTR) (dobj = GetDiskObject("ENVARC:SYS/def_Wireless")),
        SubWindow, window = WindowObject,
            MUIA_Window_Title, "Wireless Manager",
            MUIA_Window_Activate, TRUE,
            MUIA_Window_CloseGadget, FALSE,
            MUIA_Window_Width, 256,
            WindowContents, VGroup,
                Child, ListviewObject, MUIA_Listview_List,
                    (scan_list = ListObject, MUIA_List_DisplayHook, &display_hook,
                        MUIA_List_DestructHook, &destruct_hook,
                        MUIA_List_Format, "WEIGHT=500 BAR, ",
                        MUIA_List_Title, TRUE,
                        End),
                    End,
                Child, HGroup,
                    Child, (IPTR) Label2("Passphrase"),
                    Child, (str1 = StringObject, StringFrame, End),
                    End,
                Child, HGroup,
                    Child, button1 = SimpleButton("Scan"),
                    Child, button2 = SimpleButton("Connect"),
                    End,
                End,
            End,
        End;

    if (app != NULL)
    {
        list = scan_list;
        DoMethod(button1, MUIM_Notify, MUIA_Pressed, FALSE,
            (IPTR) button1, 3, MUIM_CallHook, &scan_hook, list);

        DoMethod(button2, MUIM_Notify, MUIA_Pressed, FALSE,
            (IPTR) list, 3, MUIM_CallHook, &connect_hook, NULL);

        set(app, MUIA_Application_Iconified, TRUE);
        set(window, MUIA_Window_Open, TRUE);

        while ((sigs & SIGBREAKF_CTRL_C) == 0
            && DoMethod(app, MUIM_Application_NewInput,
                (IPTR) &sigs) != MUIV_Application_ReturnID_Quit)
        {
            if (sigs != 0)
                sigs = Wait(sigs | SIGBREAKF_CTRL_C);
        }

        list = NULL;
        MUI_DisposeObject(app);
        FreeDiskObject(dobj);
    }

    Signal(main_task, SIGF_SINGLE);
}
