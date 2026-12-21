/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    egl.library window test.

    The part of EGL every GL implementation has to provide, including one
    without GLA drawables (HostGL): an OpenGL context current on a window
    surface. Two frames are cleared to their own colour, read back with
    glReadPixels(), presented with eglSwapBuffers() and read again from the
    window. Prints one line per check and ends with PASS or FAIL; the
    return code is RETURN_OK or RETURN_FAIL. Needs no input; a number as
    the argument keeps the last frame on the screen for that many seconds.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>

#include <EGL/egl.h>
#include <GL/gl.h>

#include <stdio.h>
#include <stdlib.h>

CONST_STRPTR version = "$VER: eglwindow 1.0 (08.12.2026) AROS";

static int failed;

static void check(BOOL ok, const char *what)
{
    if (!ok)
        failed++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

/* A colour channel of a window pixel, on a screen of 15 bits or more. */
static BOOL channel_is(ULONG value, BOOL full)
{
    return full ? value >= 0xf0 : value <= 0x0f;
}

int main(int argc, char **argv)
{
    static const EGLint config_attrs[] =
    {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_NONE
    };
    static const char *names[] = { "green", "blue" };
    EGLDisplay display;
    EGLConfig config;
    EGLint count = 0, value = 0;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    struct Window *win = NULL;
    char what[64];
    unsigned i;

    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    check(display != EGL_NO_DISPLAY && eglInitialize(display, NULL, NULL), "eglInitialize");
    if (failed)
        goto done;

    check(eglChooseConfig(display, config_attrs, &config, 1, &count) && count == 1,
        "an OpenGL configuration for windows");
    check(eglBindAPI(EGL_OPENGL_API), "eglBindAPI(EGL_OPENGL_API)");
    if (failed)
        goto done;
    if (eglGetConfigAttrib(display, config, EGL_SURFACE_TYPE, &value))
        printf("     surface types:%s%s\n", (value & EGL_WINDOW_BIT) ? " window" : "",
            (value & EGL_PBUFFER_BIT) ? " pbuffer" : "");
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, NULL);
    check(context != EGL_NO_CONTEXT, "OpenGL context");
    if (failed)
        goto done;

    win = OpenWindowTags(NULL,
        WA_Title,       (IPTR)"eglwindow",
        WA_InnerWidth,  128,
        WA_InnerHeight, 128,
        WA_DragBar,     TRUE,
        WA_DepthGadget, TRUE,
        WA_SmartRefresh, TRUE,
        WA_Activate,    TRUE,
        TAG_DONE);
    check(win != NULL, "window");
    if (!win)
        goto done;
    surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)win, NULL);
    check(surface != EGL_NO_SURFACE, "window surface");
    if (failed)
        goto done;

    check(eglMakeCurrent(display, surface, surface, context), "current on the window");
    if (failed)
        goto done;
    {
        const GLubyte *v = glGetString(GL_VERSION);
        const GLubyte *r = glGetString(GL_RENDERER);

        printf("     %s, %s\n", v ? (const char *)v : "(no version)", r ? (const char *)r : "(no renderer)");
        check(v != NULL, "an OpenGL version");
    }

    for (i = 0; i < 2; i++)
    {
        GLubyte px[4] = { 0, 0, 0, 0 };
        ULONG shown;
        GLenum err;

        if (i == 1)
        {
            /* The context leaves the task and comes back to the same window. */
            check(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) &&
                eglGetCurrentContext() == EGL_NO_CONTEXT, "no current context");
            check(eglMakeCurrent(display, surface, surface, context), "current on the window again");
        }
        glClearColor(0.0f, i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        err = glGetError();
        printf("     back buffer %u,%u,%u,%u, GL error 0x%x\n", px[0], px[1], px[2], px[3], (unsigned)err);
        snprintf(what, sizeof(what), "frame %u drawn: %s", i + 1, names[i]);
        check(err == GL_NO_ERROR && px[0] == 0 && px[1] == (i == 0 ? 255 : 0) &&
            px[2] == (i == 1 ? 255 : 0), what);

        check(eglSwapBuffers(display, surface), "eglSwapBuffers");
        shown = ReadRGBPixel(win->RPort, win->BorderLeft + 8, win->BorderTop + 8);
        printf("     window pixel 0x%06lx\n", (unsigned long)(shown & 0xffffff));
        snprintf(what, sizeof(what), "frame %u in the window: %s", i + 1, names[i]);
        check(channel_is((shown >> 16) & 0xff, FALSE) &&
            channel_is((shown >> 8) & 0xff, i == 0) &&
            channel_is(shown & 0xff, i == 1), what);
    }

    if (argc > 1 && atoi(argv[1]) > 0)
        Delay(atoi(argv[1]) * 50);

done:
    if (display != EGL_NO_DISPLAY)
    {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface != EGL_NO_SURFACE)
            eglDestroySurface(display, surface);
        if (context != EGL_NO_CONTEXT)
            eglDestroyContext(display, context);
        eglTerminate(display);
    }
    if (win)
        CloseWindow(win);

    printf("eglwindow: %s\n", failed ? "FAIL" : "PASS");
    return failed ? RETURN_FAIL : RETURN_OK;
}
