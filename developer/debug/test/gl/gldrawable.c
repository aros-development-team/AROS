/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    GLA drawable test (gl.library 20.4).

    - A context without a window renders offscreen.
    - glACreateDrawable() makes an offscreen drawable for a window
      context; glAMakeCurrentDrawables() draws to it, glAMakeCurrent()
      returns to the context's window, and the drawable keeps its pixels.
    - A context made with GLA_ShareScreen binds the same drawable and
      reads its pixels; a context on another screen is refused.
    - GLA_PROFILE_ES2 gives an OpenGL ES context.
    - glASetRast() answers TRUE for a valid window.
    - The drawable outlives the context it was made for.

    Prints one line per check and ends with PASS or FAIL; the return code
    is RETURN_OK or RETURN_FAIL. Needs no input.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <GL/gla.h>

#include <stdio.h>
#include <string.h>

CONST_STRPTR version = "$VER: gldrawable 1.0 (04.12.2026) AROS";

static struct Window *win;
static int failed;

static void check(BOOL ok, const char *what)
{
    if (!ok)
        failed++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

static GLAContext create_on_window(ULONG tag, IPTR value)
{
    struct TagItem tags[] =
    {
        { GLA_Window,   (IPTR)win           },
        { GLA_Left,     win->BorderLeft     },
        { GLA_Top,      win->BorderTop      },
        { GLA_Right,    win->BorderRight    },
        { GLA_Bottom,   win->BorderBottom   },
        { GLA_RGBMode,  GL_TRUE             },
        { tag,          value               },
        { TAG_DONE,     0                   }
    };

    return glACreateContext(tags);
}

static void clear(GLfloat r, GLfloat g, GLfloat b)
{
    glClearColor(r, g, b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
}

/* The pixel at 1,1 of the current read target. */
static BOOL pixel_is(GLubyte r, GLubyte g, GLubyte b)
{
    GLubyte px[4] = { 0, 0, 0, 0 };

    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("     pixel %u,%u,%u,%u\n", px[0], px[1], px[2], px[3]);
    return px[0] == r && px[1] == g && px[2] == b && px[3] == 255;
}

int main(void)
{
    struct TagItem offscreen[] =
    {
        { GLA_Width,    16          },
        { GLA_Height,   16          },
        { GLA_RGBMode,  GL_TRUE     },
        { TAG_DONE,     0           }
    };
    struct TagItem es2[] =
    {
        { GLA_Width,            16                  },
        { GLA_Height,           16                  },
        { GLA_RGBMode,          GL_TRUE             },
        { GLA_ContextProfile,   GLA_PROFILE_ES2     },
        { TAG_DONE,             0                   }
    };
    GLAContext a = NULL, b = NULL, c = NULL, o;
    GLADrawable d = NULL;

    win = OpenWindowTags(NULL,
        WA_Title,       (IPTR)"gldrawable",
        WA_InnerWidth,  64,
        WA_InnerHeight, 64,
        WA_DragBar,     TRUE,
        WA_DepthGadget, TRUE,
        WA_SmartRefresh, TRUE,
        TAG_DONE);
    if (!win)
    {
        printf("FAIL no window\n");
        return RETURN_FAIL;
    }

    o = glACreateContext(offscreen);
    check(o != NULL, "offscreen context");
    if (o)
    {
        glAMakeCurrent(o);
        clear(1.0f, 0.0f, 0.0f);
        check(pixel_is(255, 0, 0), "offscreen context: red");
        glAMakeCurrent(NULL);
        glADestroyContext(o);
    }

    o = glACreateContext(es2);
    check(o != NULL, "GLA_PROFILE_ES2 context");
    if (o)
    {
        const GLubyte *v;

        glAMakeCurrent(o);
        v = glGetString(GL_VERSION);
        printf("     %s\n", v ? (const char *)v : "(no version)");
        check(v && !strncmp((const char *)v, "OpenGL ES ", 10), "GLA_PROFILE_ES2: an OpenGL ES version");
        glAMakeCurrent(NULL);
        glADestroyContext(o);
    }

    a = create_on_window(TAG_IGNORE, 0);
    check(a != NULL, "context A on the window");
    if (a)
    {
        struct TagItem drawtags[] =
        {
            { GLA_Width,    8           },
            { GLA_Height,   8           },
            { TAG_DONE,     0           }
        };
        struct TagItem rast[] =
        {
            { GLA_Window,   (IPTR)win           },
            { GLA_Left,     win->BorderLeft     },
            { GLA_Top,      win->BorderTop      },
            { GLA_Right,    win->BorderRight    },
            { GLA_Bottom,   win->BorderBottom   },
            { TAG_DONE,     0                   }
        };

        check(glASetRast(a, rast), "glASetRast() on the same window: TRUE");
        d = glACreateDrawable(a, drawtags);
        b = create_on_window(GLA_ShareScreen, (IPTR)a);
        c = create_on_window(TAG_IGNORE, 0);
    }
    check(d != NULL, "drawable D, offscreen 8x8, for A");
    check(b != NULL, "context B, GLA_ShareScreen = A");
    check(c != NULL, "context C, its own screen");

    if (a && b && c && d)
    {
        check(glAMakeCurrentDrawables(a, d, d), "A bound to D");
        clear(0.0f, 0.0f, 1.0f);
        check(pixel_is(0, 0, 255), "A on D: blue");

        glAMakeCurrent(a);
        clear(0.0f, 1.0f, 0.0f);
        check(pixel_is(0, 255, 0), "A on the window: green");

        check(glAMakeCurrentDrawables(a, d, d), "A bound to D again");
        check(pixel_is(0, 0, 255), "D kept its pixels: blue");

        check(!glAMakeCurrentDrawables(a, d, NULL), "a draw drawable without a read one is refused");
        check(!glAMakeCurrentDrawables(c, d, d), "C, on another screen, is refused D");

        check(glAMakeCurrentDrawables(b, d, d), "B bound to D");
        check(pixel_is(0, 0, 255), "B reads the pixels A drew: blue");

        glAMakeCurrent(NULL);
        glADestroyContext(a);
        a = NULL;

        check(glAMakeCurrentDrawables(b, d, d), "B bound to D after A is destroyed");
        clear(1.0f, 1.0f, 0.0f);
        check(pixel_is(255, 255, 0), "B on D: yellow");
        check(glGetError() == GL_NO_ERROR, "B: no GL error");
        glAMakeCurrent(NULL);
    }

    if (a) glADestroyContext(a);
    if (b) glADestroyContext(b);
    if (c) glADestroyContext(c);
    /* the last user of the screen: frees it */
    if (d) glADestroyDrawable(d);

    a = create_on_window(TAG_IGNORE, 0);
    check(a != NULL, "a new context after all were destroyed");
    if (a)
    {
        glAMakeCurrent(a);
        check(glGetString(GL_VERSION) != NULL, "the new context answers");
        glAMakeCurrent(NULL);
        glADestroyContext(a);
    }

    CloseWindow(win);

    printf("gldrawable: %s\n", failed ? "FAIL" : "PASS");
    return failed ? RETURN_FAIL : RETURN_OK;
}
