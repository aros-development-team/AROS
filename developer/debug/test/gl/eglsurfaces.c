/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    egl.library 2.3 test.

    GL functions come from eglGetProcAddress(). One OpenGL ES 2 context is
    made current without a surface, then on a pbuffer, a window and the
    pbuffer again; each surface is cleared to its own colour and read back.
    Prints one line per check and ends with PASS or FAIL; the return code
    is RETURN_OK or RETURN_FAIL. Needs no input.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <EGL/egl.h>
#include <GL/gl.h>

#include <stdio.h>
#include <string.h>

CONST_STRPTR version = "$VER: eglsurfaces 1.0 (04.12.2026) AROS";

typedef const GLubyte *(*GetStringFn)(GLenum);
typedef void (*ClearColorFn)(GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (*ClearFn)(GLbitfield);
typedef void (*ReadPixelsFn)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *);
typedef GLenum (*GetErrorFn)(void);

static int failed;

static void check(BOOL ok, const char *what)
{
    if (!ok)
        failed++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

int main(void)
{
    static const EGLint config_attrs[] =
    {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_NONE
    };
    static const EGLint context_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    static const EGLint pbuffer_attrs[] = { EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE };
    static const char *names[] = { "pbuffer", "window", "pbuffer again" };
    EGLDisplay display;
    EGLConfig config;
    EGLint count = 0;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface pbuffer = EGL_NO_SURFACE, window_surface = EGL_NO_SURFACE;
    struct Window *win = NULL;
    GetStringFn getstring;
    ClearColorFn clearcolor;
    ClearFn clear;
    ReadPixelsFn readpixels;
    GetErrorFn geterror;
    char what[64];
    unsigned i;

    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    check(display != EGL_NO_DISPLAY && eglInitialize(display, NULL, NULL), "eglInitialize");
    if (failed)
        goto done;

    getstring  = (GetStringFn)eglGetProcAddress("glGetString");
    clearcolor = (ClearColorFn)eglGetProcAddress("glClearColor");
    clear      = (ClearFn)eglGetProcAddress("glClear");
    readpixels = (ReadPixelsFn)eglGetProcAddress("glReadPixels");
    geterror   = (GetErrorFn)eglGetProcAddress("glGetError");
    check(getstring && clearcolor && clear && readpixels && geterror,
        "eglGetProcAddress: glGetString, glClearColor, glClear, glReadPixels, glGetError");
    if (failed)
        goto done;

    check(eglChooseConfig(display, config_attrs, &config, 1, &count) && count == 1,
        "an ES2 configuration for windows and pbuffers");
    check(eglBindAPI(EGL_OPENGL_ES_API), "eglBindAPI(EGL_OPENGL_ES_API)");
    if (failed)
        goto done;
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attrs);
    check(context != EGL_NO_CONTEXT, "ES2 context");
    if (failed)
        goto done;

    check(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context), "current without a surface");
    if (!failed)
    {
        const GLubyte *v = getstring(GL_VERSION);
        const GLubyte *r = getstring(GL_RENDERER);

        printf("     %s, %s\n", v ? (const char *)v : "(no version)", r ? (const char *)r : "(no renderer)");
        check(v && !strncmp((const char *)v, "OpenGL ES ", 10), "an OpenGL ES version");
    }

    win = OpenWindowTags(NULL,
        WA_Title,       (IPTR)"eglsurfaces",
        WA_InnerWidth,  64,
        WA_InnerHeight, 64,
        WA_DragBar,     TRUE,
        WA_DepthGadget, TRUE,
        WA_SmartRefresh, TRUE,
        TAG_DONE);
    check(win != NULL, "window");
    if (!win)
        goto done;
    pbuffer = eglCreatePbufferSurface(display, config, pbuffer_attrs);
    check(pbuffer != EGL_NO_SURFACE, "pbuffer surface 8x8");
    window_surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)win, NULL);
    check(window_surface != EGL_NO_SURFACE, "window surface");
    if (failed)
        goto done;

    for (i = 0; i < 3; i++)
    {
        EGLSurface s = i == 1 ? window_surface : pbuffer;
        GLubyte want_r = i == 1 ? 0 : 255, want_g = i == 1 ? 255 : 0;
        GLubyte px[4] = { 0, 0, 0, 0 };
        GLenum err;

        snprintf(what, sizeof(what), "current on the %s", names[i]);
        check(eglMakeCurrent(display, s, s, context), what);
        clearcolor(want_r ? 1.0f : 0.0f, want_g ? 1.0f : 0.0f, 0.0f, 1.0f);
        clear(GL_COLOR_BUFFER_BIT);
        readpixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        err = geterror();
        printf("     pixel %u,%u,%u,%u, GL error 0x%x\n", px[0], px[1], px[2], px[3], (unsigned)err);
        snprintf(what, sizeof(what), "%s: %s", names[i], want_r ? "red" : "green");
        check(err == GL_NO_ERROR && px[0] == want_r && px[1] == want_g && px[2] == 0 && px[3] == 255, what);
        if (i == 1)
            check(eglSwapBuffers(display, window_surface), "eglSwapBuffers on the window");
    }

done:
    if (display != EGL_NO_DISPLAY)
    {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (window_surface != EGL_NO_SURFACE)
            eglDestroySurface(display, window_surface);
        if (pbuffer != EGL_NO_SURFACE)
            eglDestroySurface(display, pbuffer);
        if (context != EGL_NO_CONTEXT)
            eglDestroyContext(display, context);
        eglTerminate(display);
    }
    if (win)
        CloseWindow(win);

    printf("eglsurfaces: %s\n", failed ? "FAIL" : "PASS");
    return failed ? RETURN_FAIL : RETURN_OK;
}
