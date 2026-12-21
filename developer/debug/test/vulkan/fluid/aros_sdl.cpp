/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    SDL3 subset for vkfluid on an Intuition window (see aros_sdl.h).

    Coordinates are relative to the window's inner area. The left and right
    mouse buttons are SDL_BUTTON_LEFT and SDL_BUTTON_RIGHT (the right one
    is trapped, so it does not bring up the menus). Keys that have a
    character report it, taken through the keymap without qualifiers, so
    letters are lower case whatever shift does; the cursor keys, keypad
    plus and minus, Escape, Return/Enter and Pause report SDL's codes.
*/

#include "aros_sdl.h"

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/keymap.h>
#include <intuition/intuition.h>
#include <devices/inputevent.h>
#include <devices/rawkeycodes.h>
#include <vulkan/vulkan_aros.h>

#include <string>

struct SDL_Window {
    struct Window *win;
    std::string titles[2];
    int title_slot;
    float last_x, last_y;
};

static const char *sdl_error = "";
static SDL_Keymod sdl_mods;
static SDL_Window *event_window;     /* SDL polls all windows; there is one here */

bool SDL_Init(uint32_t)
{
    return true;
}

void SDL_Quit(void)
{
}

const char *SDL_GetError(void)
{
    return sdl_error;
}

SDL_Window *SDL_CreateWindow(const char *title, int w, int h, SDL_WindowFlags flags)
{
    SDL_Window *window = new SDL_Window();
    const bool sizable = (flags & SDL_WINDOW_RESIZABLE) != 0;

    window->titles[0] = title ? title : "";
    window->title_slot = 0;
    window->win = OpenWindowTags(NULL,
        WA_Title,       (IPTR)window->titles[0].c_str(),
        WA_InnerWidth,  w,
        WA_InnerHeight, h,
        WA_Left,        40,
        WA_Top,         40,
        WA_DragBar,     TRUE,
        WA_DepthGadget, TRUE,
        WA_CloseGadget, TRUE,
        WA_SizeGadget,  sizable,
        WA_SizeBBottom, sizable,
        WA_MinWidth,    160,
        WA_MinHeight,   120,
        WA_MaxWidth,    ~0,
        WA_MaxHeight,   ~0,
        WA_Activate,    TRUE,
        WA_RMBTrap,     TRUE,
        WA_ReportMouse, TRUE,
        WA_IDCMP,       IDCMP_CLOSEWINDOW | IDCMP_NEWSIZE | IDCMP_RAWKEY |
                        IDCMP_MOUSEBUTTONS | IDCMP_MOUSEMOVE,
        TAG_DONE);
    if (!window->win) {
        sdl_error = "cannot open the window";
        delete window;
        return NULL;
    }
    window->last_x = window->last_y = 0.0f;
    event_window = window;
    return window;
}

void SDL_DestroyWindow(SDL_Window *window)
{
    if (!window)
        return;
    if (event_window == window)
        event_window = NULL;
    if (window->win) {
        struct IntuiMessage *msg;

        Forbid();
        while ((msg = (struct IntuiMessage *)GetMsg(window->win->UserPort)))
            ReplyMsg(&msg->ExecMessage);
        CloseWindow(window->win);
        Permit();
    }
    delete window;
}

bool SDL_GetWindowSize(SDL_Window *window, int *w, int *h)
{
    struct Window *win = window->win;

    if (w)
        *w = win->Width - win->BorderLeft - win->BorderRight;
    if (h)
        *h = win->Height - win->BorderTop - win->BorderBottom;
    return true;
}

bool SDL_GetWindowSizeInPixels(SDL_Window *window, int *w, int *h)
{
    return SDL_GetWindowSize(window, w, h);
}

bool SDL_SetWindowTitle(SDL_Window *window, const char *title)
{
    /* Intuition keeps the pointer: alternate between two buffers so the
       title being replaced stays valid until the new one is set */
    window->title_slot ^= 1;
    window->titles[window->title_slot] = title ? title : "";
    SetWindowTitles(window->win, (CONST_STRPTR)window->titles[window->title_slot].c_str(),
                    (CONST_STRPTR)~0);
    return true;
}

static SDL_Keymod mods_from_qualifier(UWORD q)
{
    SDL_Keymod m = 0;

    if (q & IEQUALIFIER_LSHIFT) m |= SDL_KMOD_LSHIFT;
    if (q & IEQUALIFIER_RSHIFT) m |= SDL_KMOD_RSHIFT;
    if (q & IEQUALIFIER_LALT)   m |= SDL_KMOD_LALT;
    if (q & IEQUALIFIER_RALT)   m |= SDL_KMOD_RALT;
    return m;
}

static SDL_Keycode keycode_from_rawkey(UWORD code)
{
    struct InputEvent ie = {};
    char ch = 0;

    switch (code) {
        case RAWKEY_ESCAPE:   return SDLK_ESCAPE;
        case RAWKEY_RETURN:
        case RAWKEY_KP_ENTER: return SDLK_RETURN;
        case RAWKEY_SPACE:    return SDLK_SPACE;
        case RAWKEY_UP:       return SDLK_UP;
        case RAWKEY_DOWN:     return SDLK_DOWN;
        case RAWKEY_KP_PLUS:  return SDLK_KP_PLUS;
        case RAWKEY_KP_MINUS: return SDLK_KP_MINUS;
        case RAWKEY_PAUSE:    return SDLK_PAUSE;
    }
    ie.ie_Class = IECLASS_RAWKEY;
    ie.ie_Code = code;
    ie.ie_Qualifier = 0;
    if (MapRawKey(&ie, &ch, 1, NULL) == 1) {
        unsigned char c = (unsigned char)ch;

        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        return c;
    }
    return 0;
}

/* The next Intuition message of the window that is an event, translated */
static bool translate(SDL_Window *window, struct IntuiMessage *msg, SDL_Event *ev)
{
    struct Window *win = window->win;
    const float x = (float)(msg->MouseX - win->BorderLeft);
    const float y = (float)(msg->MouseY - win->BorderTop);

    *ev = SDL_Event();
    sdl_mods = mods_from_qualifier(msg->Qualifier);

    switch (msg->Class) {
        case IDCMP_CLOSEWINDOW:
            ev->type = SDL_EVENT_QUIT;
            return true;

        case IDCMP_NEWSIZE:
            ev->type = SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
            return true;

        case IDCMP_MOUSEBUTTONS:
            ev->button.x = x;
            ev->button.y = y;
            switch (msg->Code) {
                case SELECTDOWN: ev->type = SDL_EVENT_MOUSE_BUTTON_DOWN; ev->button.button = SDL_BUTTON_LEFT; break;
                case SELECTUP:   ev->type = SDL_EVENT_MOUSE_BUTTON_UP;   ev->button.button = SDL_BUTTON_LEFT; break;
                case MENUDOWN:   ev->type = SDL_EVENT_MOUSE_BUTTON_DOWN; ev->button.button = SDL_BUTTON_RIGHT; break;
                case MENUUP:     ev->type = SDL_EVENT_MOUSE_BUTTON_UP;   ev->button.button = SDL_BUTTON_RIGHT; break;
                case MIDDLEDOWN: ev->type = SDL_EVENT_MOUSE_BUTTON_DOWN; ev->button.button = SDL_BUTTON_MIDDLE; break;
                case MIDDLEUP:   ev->type = SDL_EVENT_MOUSE_BUTTON_UP;   ev->button.button = SDL_BUTTON_MIDDLE; break;
                default: return false;
            }
            window->last_x = x;
            window->last_y = y;
            return true;

        case IDCMP_MOUSEMOVE:
            ev->type = SDL_EVENT_MOUSE_MOTION;
            ev->motion.x = x;
            ev->motion.y = y;
            ev->motion.xrel = x - window->last_x;
            ev->motion.yrel = y - window->last_y;
            window->last_x = x;
            window->last_y = y;
            return true;

        case IDCMP_RAWKEY: {
            const UWORD code = msg->Code & ~IECODE_UP_PREFIX;
            const bool up = (msg->Code & IECODE_UP_PREFIX) != 0;

            if (code == RAWKEY_NM_WHEEL_UP || code == RAWKEY_NM_WHEEL_DOWN) {
                if (up)
                    return false;
                ev->type = SDL_EVENT_MOUSE_WHEEL;
                ev->wheel.y = (code == RAWKEY_NM_WHEEL_UP) ? 1.0f : -1.0f;
                return true;
            }
            ev->key.key = keycode_from_rawkey(code);
            if (!ev->key.key)
                return false;
            ev->type = up ? SDL_EVENT_KEY_UP : SDL_EVENT_KEY_DOWN;
            ev->key.mod = sdl_mods;
            ev->key.repeat = (msg->Qualifier & IEQUALIFIER_REPEAT) != 0;
            return true;
        }
    }
    return false;
}

bool SDL_PollEvent(SDL_Event *event)
{
    struct IntuiMessage *msg;

    if (!event_window)
        return false;
    while ((msg = (struct IntuiMessage *)GetMsg(event_window->win->UserPort))) {
        const bool got = translate(event_window, msg, event);

        ReplyMsg(&msg->ExecMessage);
        if (got)
            return true;
    }
    return false;
}

SDL_Keymod SDL_GetModState(void)
{
    return sdl_mods;
}

const char * const *SDL_Vulkan_GetInstanceExtensions(uint32_t *count)
{
    static const char * const exts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_AROS_SURFACE_EXTENSION_NAME };

    *count = 2;
    return exts;
}

bool SDL_Vulkan_CreateSurface(SDL_Window *window, VkInstance instance,
                              const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface)
{
    VkAROSSurfaceCreateInfoAROS ci = {};

    ci.sType = VK_STRUCTURE_TYPE_AROS_SURFACE_CREATE_INFO_AROS;
    ci.window = window->win;
    if (vkCreateAROSSurfaceAROS(instance, &ci, allocator, surface) != VK_SUCCESS) {
        sdl_error = "vkCreateAROSSurfaceAROS failed";
        return false;
    }
    return true;
}
