/*
 * sdl.hidd - SDL graphics/sound/keyboard for AROS hosted
 * Copyright (C) 2007 Robert Norris. All rights reserved.
 * Copyright (C) 2010-2025 The AROS Development Team. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 */

#include <exec/types.h>
#include <exec/semaphores.h>
#include <oop/oop.h>
#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/oop.h>

#include <hidd/hidd.h>
#include <hidd/input.h>
#include <hidd/keyboard.h>

#include <devices/inputevent.h>

#ifdef __THROW
#undef __THROW
#endif
#ifdef __CONCAT
#undef __CONCAT
#endif

#include "sdl_intern.h"

#define DEBUG 0
#include <aros/debug.h>

OOP_Object *SDLKbd__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg) {
    struct kbddata *kbddata;

    D(bug("[SDL:Kbd] SDLKbd::New\n"));

    /* we only support one instance ..*/
    if (xsd.kbdhidd)
        return NULL;

    if ((o = (OOP_Object *) OOP_DoSuperMethod(cl, o, (OOP_Msg) msg)) != NULL)
    {
        kbddata = OOP_INST_DATA(cl, o);

        kbddata->callback = (APTR)GetTagData(aHidd_Input_IrqHandler, 0, msg->attrList);
        OOP_GetAttr(o, aHidd_Input_IrqHandlerData, (IPTR *)&kbddata->callbackdata);
        D(bug("[SDL:Kbd] created keyboard hidd, callback 0x%08x, data 0x%08x\n", kbddata->callback, kbddata->callbackdata));

        xsd.kbdhidd = o;
    }

    return (OOP_Object *) o;
}

VOID SDLKbd__Hidd_Kbd_SDL__HandleEvent(OOP_Class *cl, OOP_Object *o, struct pHidd_Kbd_SDL_HandleEvent *msg) {
    struct kbddata *kbddata = OOP_INST_DATA(cl, o);
    struct pHidd_Kbd_Event kEvt;
    ULONG sym = (ULONG)msg->e->key.keysym.sym;

    D(bug("[SDL:Kbd] SDLKbd::HandleEvent\n"));

    D(bug("[SDL:Kbd] %s event for sdl key 0x%04x\n", msg->e->key.state == SDL_PRESSED ? "PRESS" : "RELEASE",
                                                 msg->e->key.keysym.sym));

    if (sym >= SDLK_LAST || xsd.keycode[sym] == 0xff)
        return;

    kEvt.flags = 0;
    kEvt.code = xsd.keycode[sym];

    D(bug("[SDL:Kbd] converted to raw key 0x%02x\n", kEvt.code));

    if (msg->e->key.state == SDL_RELEASED)
        kEvt.code |= IECODE_UP_PREFIX;

    if (kbddata->callback != NULL)
        kbddata->callback(kbddata->callbackdata, &kEvt);
}

VOID Hidd_Kbd_SDL_HandleEvent(OOP_Object *o, SDL_Event *e) {
    struct pHidd_Kbd_SDL_HandleEvent msg;
    static OOP_MethodID mid;

    if (!mid)
        mid = OOP_GetMethodID(IID_Hidd_Kbd_SDL, moHidd_Kbd_SDL_HandleEvent);

    msg.mID = mid;
    msg.e = e;

    OOP_DoMethod(o, (OOP_Msg) &msg);
}

static struct OOP_MethodDescr SDLKbd_Root_descr[] = {
    {(OOP_MethodFunc)SDLKbd__Root__New, moRoot_New},
    {NULL                             , 0         }
};
#define NUM_SDLKbd_Root_METHODS 1

static struct OOP_MethodDescr SDLKbd_Hidd_Kbd_SDL_descr[] = {
    {(OOP_MethodFunc)SDLKbd__Hidd_Kbd_SDL__HandleEvent, moHidd_Kbd_SDL_HandleEvent},
    {NULL, 0}
};
#define NUM_SDLKbd_Hidd_Kbd_SDL_METHODS 1

struct OOP_InterfaceDescr SDLKbd_ifdescr[] = {
    {SDLKbd_Root_descr       , IID_Root       , NUM_SDLKbd_Root_METHODS       },
    {SDLKbd_Hidd_Kbd_SDL_descr, IID_Hidd_Kbd_SDL, NUM_SDLKbd_Hidd_Kbd_SDL_METHODS},
    {NULL                    , NULL                                           }
};
