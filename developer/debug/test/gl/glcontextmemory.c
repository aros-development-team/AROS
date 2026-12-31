/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    GL test: destroying a context gives its memory back.

    The driver's screen belongs to all contexts that share it and goes with
    the last of them. The test creates and destroys contexts in five ways:
    one context, two independent ones and two that share their objects, the
    pairs in both orders of destruction. Every context draws and is read
    back, and the one that remains of a pair draws again after the other is
    gone.

    Each way first runs a few times unmeasured, because the first contexts
    load the driver and fill caches. Then the free memory is read after each
    of a number of cycles. Other programs allocate and free memory meanwhile,
    so a single difference says little. The test takes the loss per cycle
    between every two readings and judges by the median of these values. It
    ends early when half of the free memory is gone.

    Prints one line per way and ends with PASS or FAIL; the return code is
    RETURN_OK or RETURN_FAIL. Needs no input.
*/

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/intuition.h>

#include <GL/gl.h>
#include <GL/gla.h>

#include <stdio.h>

CONST_STRPTR version = "$VER: glcontextmemory 1.0 (30.12.2026) AROS";

/* llvmpipe compiles its shaders with LLVM on the stack of the program */
ULONG __stack = 1024 * 1024;

#define SIZE    64      /* of the window's inside */
#define WARMUP  2       /* unmeasured cycles */
#define CYCLES  10      /* measured cycles */
#define PAIRS   (CYCLES * (CYCLES + 1) / 2)
#define LIMIT   1024    /* bytes a cycle may lose */

static const struct
{
    const char *name;
    BOOL        pair;
    BOOL        share;
    BOOL        newest_first;
} ways[] =
{
    { "one context",                             FALSE, FALSE, FALSE },
    { "two contexts, first destroyed first",     TRUE,  FALSE, FALSE },
    { "two contexts, second destroyed first",    TRUE,  FALSE, TRUE  },
    { "shared contexts, first destroyed first",  TRUE,  TRUE,  FALSE },
    { "shared contexts, second destroyed first", TRUE,  TRUE,  TRUE  },
};

static struct Window *win;

static GLAContext create(GLAContext share)
{
    struct TagItem tags[] =
    {
        { GLA_Window,       (IPTR)win           },
        { GLA_Left,         win->BorderLeft     },
        { GLA_Top,          win->BorderTop      },
        { GLA_Right,        win->BorderRight    },
        { GLA_Bottom,       win->BorderBottom   },
        { GLA_RGBMode,      GL_TRUE             },
        { GLA_DoubleBuf,    GL_TRUE             },
        { share ? GLA_ShareContext : TAG_IGNORE, (IPTR)share },
        { TAG_DONE,         0                   }
    };

    return glACreateContext(tags);
}

/* Fills the window with a triangle on another background and reads a pixel
   of the triangle. */
static BOOL draw(GLAContext ctx, BOOL green)
{
    GLubyte px[4] = { 0, 0, 0, 0 };

    glAMakeCurrent(ctx);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(green ? 0.0f : 1.0f, green ? 1.0f : 0.0f, 0.0f);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1.0f, -1.0f);
    glVertex2f(3.0f, -1.0f);
    glVertex2f(-1.0f, 3.0f);
    glEnd();
    glReadPixels(SIZE / 2, SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glASwapBuffers(ctx);

    return glGetError() == GL_NO_ERROR &&
        px[0] == (green ? 0 : 255) && px[1] == (green ? 255 : 0) && px[2] == 0;
}

static void destroy(GLAContext ctx)
{
    glAMakeCurrent(NULL);
    glADestroyContext(ctx);
}

/* Returns NULL or what went wrong */
static const char *cycle(int way)
{
    const char *error = NULL;
    GLAContext a, b = NULL;

    if (!(a = create(NULL)))
        return "no context";
    if (!draw(a, FALSE))
        error = "wrong pixel in the first context";

    if (ways[way].pair)
    {
        GLAContext remains;

        if (!(b = create(ways[way].share ? a : NULL)))
        {
            destroy(a);
            return "no second context";
        }
        if (!draw(b, TRUE) && !error)
            error = "wrong pixel in the second context";

        remains = ways[way].newest_first ? a : b;
        destroy(ways[way].newest_first ? b : a);
        if (!draw(remains, ways[way].newest_first) && !error)
            error = "wrong pixel after the other context was destroyed";
        destroy(remains);
    }
    else
        destroy(a);

    return error;
}

static BOOL test(int way)
{
    const char *error = NULL;
    IPTR avail[CYCLES + 1];
    SIPTR loss[PAIRS], median;
    int count = 0;
    int i, j, k;

    for (i = 0; i < WARMUP && !error; i++)
        error = cycle(way);

    /* Nothing is printed between the readings: output into a file in RAM:
       takes memory, too. */
    avail[0] = AvailMem(MEMF_ANY);
    for (i = 1; i <= CYCLES && !error; i++)
    {
        error = cycle(way);
        avail[i] = AvailMem(MEMF_ANY);
    }

    if (error)
    {
        printf("FAIL %s: %s\n", ways[way].name, error);
        return FALSE;
    }

    /* the loss per cycle between every two readings, sorted */
    for (i = 0; i < CYCLES; i++)
    {
        for (j = i + 1; j <= CYCLES; j++)
        {
            SIPTR value = (SIPTR)(avail[i] - avail[j]) / (j - i);

            for (k = count++; k > 0 && loss[k - 1] > value; k--)
                loss[k] = loss[k - 1];
            loss[k] = value;
        }
    }
    median = loss[PAIRS / 2];

    printf("%s %s: %ld bytes lost per cycle, %ld in all %d cycles\n", median <= LIMIT ? "ok  " : "FAIL",
        ways[way].name, (long)median, (long)(avail[0] - avail[CYCLES]), CYCLES);

    return median <= LIMIT;
}

int main(void)
{
    GLAContext ctx;
    IPTR start;
    int failed = 0;
    int way;

    win = OpenWindowTags(NULL,
        WA_Title,       (IPTR)"glcontextmemory",
        WA_InnerWidth,  SIZE,
        WA_InnerHeight, SIZE,
        WA_DragBar,     TRUE,
        WA_DepthGadget, TRUE,
        TAG_DONE);
    if (!win)
    {
        printf("FAIL no window\n");
        return RETURN_FAIL;
    }

    if ((ctx = create(NULL)))
    {
        glAMakeCurrent(ctx);
        printf("renderer: %s\n", (const char *)glGetString(GL_RENDERER));
        destroy(ctx);
    }

    start = AvailMem(MEMF_ANY);
    for (way = 0; way < (int)(sizeof(ways) / sizeof(ways[0])); way++)
    {
        if (AvailMem(MEMF_ANY) < start / 2)
        {
            printf("FAIL stopped, half of the free memory is gone\n");
            failed++;
            break;
        }
        if (!test(way))
            failed++;
    }

    CloseWindow(win);

    printf("glcontextmemory: %s\n", failed ? "FAIL" : "PASS");
    return failed ? RETURN_FAIL : RETURN_OK;
}
