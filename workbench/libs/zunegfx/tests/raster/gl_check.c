/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Draws antialiased shapes through the real GLSL rounded-rect shader (set
    up as opengl_drawing.c does) and polygons through the stage (as
    opengl_raster.c does), and compares the result with the CPU rasteriser
    pixel for pixel. macOS only: it needs a legacy OpenGL context
    for #version 110 and the fixed-function built-ins. Run with "make gl".
*/

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdlib.h>

#include "raster_test.h"
#include "zune_paint.h"
#include "zune_stage.h"

static const ULONG BG = 0xFF404040;

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    buf = malloc(n + 1);
    buf[fread(buf, 1, n, f)] = 0;
    fclose(f);
    return buf;
}

static GLuint compile(GLenum type, const char *path)
{
    const char *src = slurp(path);
    GLuint s = glCreateShader(type);
    GLint ok;
    char log[1024];

    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        printf("FAIL  %s does not compile:\n%s\n", path, log);
        exit(1);
    }
    return s;
}

/* Paint p's uniforms from a ZunePaint, as sdf_paint() in opengl_drawing.c */
static void set_paint(GLuint prog, int p, const struct ZunePaint *z, const struct ZuneRasterShape *s)
{
    char name[16];
    int i, n = z->kind == ZUNE_PAINT_SOLID ? 1 : z->stop_count;

#define C(v, sh) ((((v) >> (sh)) & 0xFF) / 255.0f)
    snprintf(name, sizeof name, "u_geom[%d]", p);
    if (z->kind == ZUNE_PAINT_SOLID)
        glUniform4f(glGetUniformLocation(prog, name), 0, 0, 0, 0);
    else
        glUniform4f(glGetUniformLocation(prog, name), z->x0 - s->x, z->y0 - s->y,
                    z->kind == ZUNE_PAINT_RADIAL ? z->inv_r : z->dx, z->dy);
    snprintf(name, sizeof name, "u_radial[%d]", p);
    glUniform1f(glGetUniformLocation(prog, name), z->kind == ZUNE_PAINT_RADIAL);
    snprintf(name, sizeof name, "u_count[%d]", p);
    glUniform1f(glGetUniformLocation(prog, name), n);
    for (i = 0; i < n; i++)
    {
        ULONG c = z->kind == ZUNE_PAINT_SOLID ? z->argb : z->stops[i].argb;

        snprintf(name, sizeof name, "u_pos[%d]", p * 8 + i);
        glUniform1f(glGetUniformLocation(prog, name), z->kind == ZUNE_PAINT_SOLID ? 0 : z->stops[i].position);
        snprintf(name, sizeof name, "u_col[%d]", p * 8 + i);
        glUniform4f(glGetUniformLocation(prog, name), C(c, 16), C(c, 8), C(c, 0), C(c, 24));
    }
#undef C
}

static void gpu_draw(GLuint p, const struct ZuneRasterShape *s, const struct ZunePaint *fill,
                     const struct ZunePaint *border)
{
    int x = s->x, y = s->y, w = s->width, h = s->height;

#define C(v, sh) ((((v) >> (sh)) & 0xFF) / 255.0f)
    glClearColor(C(BG, 16), C(BG, 8), C(BG, 0), 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
#undef C
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);    /* the shader writes premultiplied colour */
    glUseProgram(p);
    glUniform2f(glGetUniformLocation(p, "u_size"), w, h);
    glUniform1f(glGetUniformLocation(p, "u_radius"), fminf(s->radius, fminf(w, h) * 0.5f));
    glUniform1f(glGetUniformLocation(p, "u_ellipse"), s->ellipse);
    glUniform1f(glGetUniformLocation(p, "u_border_width"), s->border);
    glUniform1f(glGetUniformLocation(p, "u_has_fill"), fill != NULL);
    glUniform1f(glGetUniformLocation(p, "u_has_border"), border != NULL);
    glUniform1f(glGetUniformLocation(p, "u_fill_textured"), 0);
    if (fill)
        set_paint(p, 0, fill, s);
    if (border)
        set_paint(p, 1, border, s);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2i(x, y);
    glTexCoord2f(1, 0); glVertex2i(x + w, y);
    glTexCoord2f(1, 1); glVertex2i(x + w, y + h);
    glTexCoord2f(0, 1); glVertex2i(x, y + h);
    glEnd();
    glFinish();
}

static struct ZunePaint solid(ULONG c)
{
    struct ZunePaint z;

    memset(&z, 0, sizeof z);
    z.kind = ZUNE_PAINT_SOLID;
    z.argb = c;
    return z;
}

/* As ZuneResolvePaint() for a brush relative to the shape's top left */
static struct ZunePaint linear(const struct ZuneRasterShape *s, float sx, float sy, float ex, float ey,
                               const struct ZunePaintStop *stops, int n)
{
    struct ZunePaint z;
    float vx = ex - sx, vy = ey - sy, len2 = vx * vx + vy * vy;

    memset(&z, 0, sizeof z);
    z.kind = ZUNE_PAINT_LINEAR;
    z.x0 = s->x + sx;
    z.y0 = s->y + sy;
    z.dx = vx / len2;
    z.dy = vy / len2;
    z.stops = stops;
    z.stop_count = n;
    return z;
}

static struct ZunePaint radial(const struct ZuneRasterShape *s, float cx, float cy, float r,
                               const struct ZunePaintStop *stops, int n)
{
    struct ZunePaint z;

    memset(&z, 0, sizeof z);
    z.kind = ZUNE_PAINT_RADIAL;
    z.x0 = s->x + cx;
    z.y0 = s->y + cy;
    z.inv_r = 1.0f / r;
    z.stops = stops;
    z.stop_count = n;
    return z;
}

/* Opaque rectangles as opengl_raster.c draws them */
static void gl_fill_rect(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG c)
{
    (void)ctx;
    glColor4ub(c >> 16, c >> 8, c, 0xFF);
    glBegin(GL_QUADS);
    glVertex2i(x, y);
    glVertex2i(x + w, y);
    glVertex2i(x + w, y + h);
    glVertex2i(x, y + h);
    glEnd();
}

static void gradient(void *ctx, WORD x, WORD y, UWORD len, ULONG *out)
{
    UWORD i;

    (void)ctx;
    for (i = 0; i < len; i++)
        out[i] = argb(255, (UBYTE)(x + i) * 2, (UBYTE)(y * 3), (UBYTE)(255 - (x + i) * 2));
}

/* A polygon through the stage, uploaded and blended as opengl_raster.c does */
static void gpu_stage(const struct ZuneRasterPoint *pts, int n, const struct ZuneRasterPaint *paint, BOOL aa)
{
    static struct ZuneStage st;
    struct ZuneRasterSurface s;
    GLuint t;
    int bw, bh;

    glClearColor(0.25f, 0.25f, 0.25f, 1.0f);     /* BG */
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    st.fill_rect = paint->sample ? NULL : gl_fill_rect;
    ZuneStage_Surface(&st, &s);
    ZuneRaster_Polygon(&s, pts, n, paint, aa, NULL);
    if (ZuneStage_Finish(&st))
    {
        bw = st.bx1 - st.bx0 + 1;
        bh = st.by1 - st.by0 + 1;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, st.w);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, bw, bh, 0, GL_RGBA, GL_UNSIGNED_BYTE, ZuneStage_Box(&st));
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glEnable(GL_TEXTURE_2D);
        glColor4f(1, 1, 1, 1);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2i(st.bx0, st.by0);
        glTexCoord2f(1, 0); glVertex2i(st.bx1 + 1, st.by0);
        glTexCoord2f(1, 1); glVertex2i(st.bx1 + 1, st.by1 + 1);
        glTexCoord2f(0, 1); glVertex2i(st.bx0, st.by1 + 1);
        glEnd();
        glDisable(GL_TEXTURE_2D);
        glDeleteTextures(1, &t);
    }
    glFinish();
}

int main(void)
{
    CGLPixelFormatAttribute attrs[] = { kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_Legacy, 0 };
    CGLPixelFormatObj pf;
    CGLContextObj ctx;
    GLint npf, linked;
    GLuint p, fbo, tex;
    static unsigned char gpu[CH][CW][4];
    static struct Canvas c;
    const ULONG yellow = 0xFFFFFF00, red = 0xFFFF0000, white = 0xFFFFFFFF, blue60 = 0x991A33B3, half = 0x80FF8040;
    static const struct ZunePaintStop bw[] = { { 0.0f, 0xFF000000 }, { 1.0f, 0xFFFFFFFF } };
    static const struct ZunePaintStop three[] = { { 0.0f, 0xFFFF0000 }, { 0.3f, 0x8000FF00 },
                                                  { 1.0f, 0xFF0000FF } };
    static const struct ZunePaintStop step[] = { { 0.0f, 0xFF0000FF }, { 0.5f, 0xFF0000FF },
                                                 { 0.5f, 0xFFFF8000 }, { 1.0f, 0xFFFF8000 } };
    static const struct ZunePaintStop eight[] = { { 0.0f, 0xFF000000 }, { 0.1f, 0xFFFF0000 },
                                                  { 0.2f, 0xFF00FF00 }, { 0.35f, 0xFF0000FF },
                                                  { 0.5f, 0xFFFFFF00 }, { 0.7f, 0xFF00FFFF },
                                                  { 0.9f, 0xFFFF00FF }, { 1.0f, 0xFFFFFFFF } };
    static const struct ZuneRasterShape r12 = { 10, 10, 80, 50, 12, 3 }, r6 = { 10, 10, 80, 50, 6, 4 },
                                         r10 = { 10, 10, 80, 50, 10, 1 }, c30 = { 30, 15, 60, 60, 30, 3 };
    struct ZunePaint py = solid(yellow), pr = solid(red), pb = solid(blue60), pw = solid(white),
                     ph = solid(half);
    struct ZunePaint lin = linear(&r12, 0, 0, 80, 0, bw, 2), diag = linear(&r6, 0, 0, 80, 50, three, 3);
    struct ZunePaint vert = linear(&r12, 0, 0, 0, 50, step, 4), rad = radial(&c30, 30, 30, 30, three, 3);
    struct ZunePaint ring = linear(&r10, 0, 0, 80, 50, eight, 8), rb = radial(&r6, 20, 10, 60, bw, 2);
    struct
    {
        const char *name;
        struct ZuneRasterShape shape;
        const struct ZunePaint *fill, *border;
    } cases[] =
    {
        { "rect, fill, square",               { 10, 10, 80, 50,  0, 0 }, &py,   NULL  },
        { "rect, fill + 3 px border, r=12",   r12,                       &py,   &pr   },
        { "rect, fill + 60% border, r=12",    { 10, 10, 80, 50, 12, 2 }, &py,   &pb   },
        { "rect, 1 px outline, r=10",         r10,                       NULL,  &pw   },
        { "rect, 50% fill + border, r=8",     { 10, 10, 80, 50,  8, 2 }, &ph,   &pr   },
        { "circle, fill + 3 px border, r=30", c30,                       &py,   &pr   },
        { "circle, 1 px outline, r=15",       { 45, 30, 30, 30, 15, 1 }, NULL,  &pw   },
        { "rect, linear fill + border",       r12,                       &lin,  &pr   },
        { "rect, diagonal 3 stops, 50% stop", r6,                        &diag, &pw   },
        { "rect, fill + step-gradient border",r12,                       &py,   &vert },
        { "rect, both gradients",             r6,                        &diag, &rb   },
        { "rect, 8-stop gradient outline",    r10,                       NULL,  &ring },
        { "circle, radial fill + border",     c30,                       &rad,  &pr   },
        { "ellipse, fill + 3 px border",      { 10, 10, 80, 50, 0, 3, 1 }, &py, &pr   },
        { "ellipse, 1 px outline, odd size",  { 11, 15, 81, 41, 0, 1, 1 }, NULL, &pw  },
        { "ellipse, thin, 50% + 2 px border", { 5, 30, 110, 12, 0, 2, 1 }, &ph, &pb   },
        { "ellipse, tall, 8 px border",       { 40, 2, 30, 76, 0, 8, 1 }, &py, &pr    },
        { "ellipse, gradient fill + stroke",  { 10, 10, 80, 50, 0, 4, 1 }, &lin, &vert },
    };
    unsigned i;
    int failures = 0;

    if (CGLChoosePixelFormat(attrs, &pf, &npf) || !pf || CGLCreateContext(pf, NULL, &ctx))
    {
        puts("no legacy OpenGL context; skipping");
        return 0;
    }
    CGLSetCurrentContext(ctx);
    printf("GL %s, GLSL %s\n", glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION));

    p = glCreateProgram();
    glAttachShader(p, compile(GL_VERTEX_SHADER, "rounded_rect.vert"));
    glAttachShader(p, compile(GL_FRAGMENT_SHADER, "rounded_rect.frag"));
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked)
    {
        puts("FAIL  rounded-rect program does not link");
        return 1;
    }

    glGenFramebuffersEXT(1, &fbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, CW, CH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, tex, 0);
    glViewport(0, 0, CW, CH);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, CW, CH, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
    {
        struct ZunePaint fz, bz;
        struct ZuneRasterPaint fill, border;
        int x, y, worst = 0;

        gpu_draw(p, &cases[i].shape, cases[i].fill, cases[i].border);
        glReadPixels(0, 0, CW, CH, GL_RGBA, GL_UNSIGNED_BYTE, gpu);

        if (cases[i].fill)
        {
            fz = *cases[i].fill;
            ZunePaint_ForRaster(&fz, &fill);
        }
        if (cases[i].border)
        {
            bz = *cases[i].border;
            ZunePaint_ForRaster(&bz, &border);
        }
        canvas_clear(&c, BG);
        canvas_draw(&c, &cases[i].shape, cases[i].fill ? &fill : NULL,
                    cases[i].border ? &border : NULL, TRUE, NULL);

        for (y = 0; y < CH; y++)
            for (x = 0; x < CW; x++)
            {
                unsigned char *g = gpu[CH - 1 - y][x];
                int d = channel_diff(c.px[y][x], argb(255, g[0], g[1], g[2]));

                if (d > worst)
                    worst = d;
            }

        printf("%-4s  %-36s max |GPU - CPU| = %d/255\n", worst <= 2 ? "ok" : "FAIL", cases[i].name, worst);
        failures += worst > 2;
    }

    /* Shapes the GL backend has no shader for go through the stage */
    {
        static const struct ZuneRasterPoint star[] = { { 60, 5 }, { 85, 80 }, { 20, 30 }, { 100, 30 }, { 35, 80 } };
        static const struct ZuneRasterPoint arrow[] = { { 10, 10 }, { 100, 45 }, { 10, 80 }, { 40, 45 } };
        struct
        {
            const char *name;
            const struct ZuneRasterPoint *pts;
            int n;
            struct ZuneRasterPaint paint;
            BOOL aa;
        } staged[] =
        {
            { "staged polygon, star, 50%, AA",   star, 5,  { half, NULL, NULL },      TRUE  },
            { "staged polygon, arrow, AA",       arrow, 4, { yellow, NULL, NULL },    TRUE  },
            { "staged polygon, star, gradient",  star, 5,  { 0, gradient, NULL },     FALSE },
        };

        for (i = 0; i < sizeof staged / sizeof staged[0]; i++)
        {
            struct ZuneRasterSurface cs = { &c, cv_begin, cv_fill_rect, cv_composite_span, NULL };
            int x, y, worst = 0;

            gpu_stage(staged[i].pts, staged[i].n, &staged[i].paint, staged[i].aa);
            glReadPixels(0, 0, CW, CH, GL_RGBA, GL_UNSIGNED_BYTE, gpu);
            canvas_clear(&c, BG);
            ZuneRaster_Polygon(&cs, staged[i].pts, staged[i].n, &staged[i].paint, staged[i].aa, NULL);

            for (y = 0; y < CH; y++)
                for (x = 0; x < CW; x++)
                {
                    unsigned char *g = gpu[CH - 1 - y][x];
                    int d = channel_diff(c.px[y][x], argb(255, g[0], g[1], g[2]));

                    if (d > worst)
                        worst = d;
                }
            printf("%-4s  %-36s max |GPU - CPU| = %d/255\n", worst <= 2 ? "ok" : "FAIL", staged[i].name, worst);
            failures += worst > 2;
        }
    }

    printf("\n%s\n", failures ? "FAILED" : "GPU and CPU agree");
    return failures != 0;
}
