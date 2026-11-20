/*
    Draws antialiased shapes through the real GLSL rounded-rect shader, set up
    as opengl_drawing.c sets it up, and compares the result with the CPU
    rasteriser pixel for pixel. macOS only: it needs a legacy OpenGL context
    for #version 110 and the fixed-function built-ins. Run with "make gl".
*/

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdlib.h>

#include "raster_test.h"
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

static void gpu_draw(GLuint p, const struct ZuneRasterShape *s, ULONG fill, int has_fill, ULONG border, int has_border)
{
    int x = s->x, y = s->y, w = s->width, h = s->height;

#define C(v, sh) ((((v) >> (sh)) & 0xFF) / 255.0f)
    glClearColor(C(BG, 16), C(BG, 8), C(BG, 0), 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);    /* the shader writes premultiplied colour */
    glUseProgram(p);
    glUniform2f(glGetUniformLocation(p, "u_size"), w, h);
    glUniform1f(glGetUniformLocation(p, "u_radius"), fminf(s->radius, fminf(w, h) * 0.5f));
    glUniform4f(glGetUniformLocation(p, "u_fill_color"), C(fill, 16), C(fill, 8), C(fill, 0), C(fill, 24));
    glUniform4f(glGetUniformLocation(p, "u_border_color"), C(border, 16), C(border, 8), C(border, 0), C(border, 24));
    glUniform1f(glGetUniformLocation(p, "u_border_width"), s->border);
    glUniform1f(glGetUniformLocation(p, "u_has_fill"), has_fill);
    glUniform1f(glGetUniformLocation(p, "u_has_border"), has_border);
#undef C
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2i(x, y);
    glTexCoord2f(1, 0); glVertex2i(x + w, y);
    glTexCoord2f(1, 1); glVertex2i(x + w, y + h);
    glTexCoord2f(0, 1); glVertex2i(x, y + h);
    glEnd();
    glFinish();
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
    struct
    {
        const char *name;
        struct ZuneRasterShape shape;
        int has_fill;
        ULONG fill;
        int has_border;
        ULONG border;
    } cases[] =
    {
        { "rect, fill, square",               { 10, 10, 80, 50,  0, 0 }, 1, yellow, 0, 0      },
        { "rect, fill + 3 px border, r=12",   { 10, 10, 80, 50, 12, 3 }, 1, yellow, 1, red    },
        { "rect, fill + 60% border, r=12",    { 10, 10, 80, 50, 12, 2 }, 1, yellow, 1, blue60 },
        { "rect, 1 px outline, r=10",         { 10, 10, 80, 50, 10, 1 }, 0, 0,      1, white  },
        { "rect, 50% fill + border, r=8",     { 10, 10, 80, 50,  8, 2 }, 1, half,   1, red    },
        { "circle, fill + 3 px border, r=30", { 30, 15, 60, 60, 30, 3 }, 1, yellow, 1, red    },
        { "circle, 1 px outline, r=15",       { 45, 30, 30, 30, 15, 1 }, 0, 0,      1, white  },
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
    compile(GL_FRAGMENT_SHADER, "rounded_rect_textured.frag");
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
        struct ZuneRasterPaint paint = { cases[i].fill, NULL, NULL };
        int x, y, worst = 0;

        gpu_draw(p, &cases[i].shape, cases[i].fill, cases[i].has_fill, cases[i].border, cases[i].has_border);
        glReadPixels(0, 0, CW, CH, GL_RGBA, GL_UNSIGNED_BYTE, gpu);

        canvas_clear(&c, BG);
        canvas_draw(&c, &cases[i].shape, cases[i].has_fill ? &paint : NULL,
                    cases[i].has_border ? &cases[i].border : NULL, TRUE, NULL);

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
