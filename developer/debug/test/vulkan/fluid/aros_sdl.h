/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The part of SDL3's API vkfluid's interactive mode uses, on an Intuition
    window: the window, its Vulkan surface (VK_AROS_surface), its size,
    input events, the qualifier state and the title. Names, types and
    semantics follow SDL3 for the subset given here.
*/

#ifndef AROS_SDL_H
#define AROS_SDL_H

#include <vulkan/vulkan.h>

#include <cstdint>

#define SDL_INIT_VIDEO                  0x00000020u

#define SDL_WINDOW_RESIZABLE            0x00000020ull
#define SDL_WINDOW_VULKAN               0x10000000ull
#define SDL_WINDOW_HIGH_PIXEL_DENSITY   0x00002000ull

typedef uint64_t SDL_WindowFlags;
typedef uint32_t SDL_Keycode;
typedef uint16_t SDL_Keymod;

#define SDL_KMOD_LSHIFT 0x0001u
#define SDL_KMOD_RSHIFT 0x0002u
#define SDL_KMOD_LALT   0x0100u
#define SDL_KMOD_RALT   0x0200u
#define SDL_KMOD_SHIFT  (SDL_KMOD_LSHIFT | SDL_KMOD_RSHIFT)
#define SDL_KMOD_ALT    (SDL_KMOD_LALT | SDL_KMOD_RALT)

#define SDL_BUTTON_LEFT     1
#define SDL_BUTTON_MIDDLE   2
#define SDL_BUTTON_RIGHT    3

/* Printable keys are their (unshifted) character, as in SDL3 */
#define SDLK_RETURN         0x0000000du
#define SDLK_ESCAPE         0x0000001bu
#define SDLK_SPACE          0x00000020u
#define SDLK_PLUS           0x0000002bu
#define SDLK_MINUS          0x0000002du
#define SDLK_PERIOD         0x0000002eu
#define SDLK_1              0x00000031u
#define SDLK_2              0x00000032u
#define SDLK_3              0x00000033u
#define SDLK_EQUALS         0x0000003du
#define SDLK_LEFTBRACKET    0x0000005bu
#define SDLK_RIGHTBRACKET   0x0000005du
#define SDLK_C              0x00000063u
#define SDLK_H              0x00000068u
#define SDLK_M              0x0000006du
#define SDLK_P              0x00000070u
#define SDLK_Q              0x00000071u
#define SDLK_R              0x00000072u
#define SDLK_T              0x00000074u
#define SDLK_V              0x00000076u
#define SDLK_X              0x00000078u
#define SDLK_PAUSE          0x40000048u
#define SDLK_DOWN           0x40000051u
#define SDLK_UP             0x40000052u
#define SDLK_KP_MINUS       0x40000056u
#define SDLK_KP_PLUS        0x40000057u

enum SDL_EventType {
    SDL_EVENT_FIRST = 0,
    SDL_EVENT_QUIT = 0x100,
    SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED = 0x207,
    SDL_EVENT_KEY_DOWN = 0x300,
    SDL_EVENT_KEY_UP,
    SDL_EVENT_MOUSE_MOTION = 0x400,
    SDL_EVENT_MOUSE_BUTTON_DOWN,
    SDL_EVENT_MOUSE_BUTTON_UP,
    SDL_EVENT_MOUSE_WHEEL
};

struct SDL_KeyboardEvent { SDL_Keycode key; SDL_Keymod mod; bool repeat; };
struct SDL_MouseButtonEvent { uint8_t button; float x, y; };
struct SDL_MouseMotionEvent { float x, y, xrel, yrel; };
struct SDL_MouseWheelEvent { float x, y; };

/* A struct rather than SDL's union: every member can be read whatever the type */
struct SDL_Event {
    uint32_t type;
    SDL_KeyboardEvent key;
    SDL_MouseButtonEvent button;
    SDL_MouseMotionEvent motion;
    SDL_MouseWheelEvent wheel;
};

struct SDL_Window;

bool SDL_Init(uint32_t flags);
void SDL_Quit(void);
const char *SDL_GetError(void);

SDL_Window *SDL_CreateWindow(const char *title, int w, int h, SDL_WindowFlags flags);
void SDL_DestroyWindow(SDL_Window *window);
bool SDL_GetWindowSize(SDL_Window *window, int *w, int *h);
bool SDL_GetWindowSizeInPixels(SDL_Window *window, int *w, int *h);
bool SDL_SetWindowTitle(SDL_Window *window, const char *title);

bool SDL_PollEvent(SDL_Event *event);
SDL_Keymod SDL_GetModState(void);

const char * const *SDL_Vulkan_GetInstanceExtensions(uint32_t *count);
bool SDL_Vulkan_CreateSurface(SDL_Window *window, VkInstance instance,
                              const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface);

#endif /* AROS_SDL_H */
