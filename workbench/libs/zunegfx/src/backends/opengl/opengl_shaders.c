/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Shader Functions

    This file contains all shader-related code extracted from opengl_backend.c:
    - GLSL shader source strings
    - Shader function pointer loading
    - VBO function pointer loading
    - Shader compilation and linking
    - Shader initialization and cleanup
*/

#include "opengl_intern.h"

/*****************************************************************************/
/* Rounded Rectangle Shader Source                                           */
/*****************************************************************************/

/*
 * Vertex Shader for Rounded Rectangle
 * Simply passes through position and texture coordinates
 */
const GLchar *g_rounded_rect_vs_source =
    "varying vec2 v_texcoord;\n"
    "void main() {\n"
    "    v_texcoord = gl_MultiTexCoord0.xy;\n"
    "    gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n"
    "}\n";

/*
 * Fragment Shader for Rounded Rectangle using SDF (Signed Distance Field)
 *
 * The signed distance to the edge gives the fill's coverage and the border
 * ring's, the same model as the CPU rasteriser. Fill and border are paints:
 * a solid colour is a gradient of one stop, so one shader draws them all.
 * A fill the uniforms cannot describe (texture, pattern, more than
 * ZUNE_SDF_STOPS stops) is sampled into u_fill_texture instead.
 */
const GLchar *g_rounded_rect_fs_source =
    "varying vec2 v_texcoord;\n"
    "uniform vec2 u_size;\n"           /* Rectangle size in pixels */
    "uniform float u_radius;\n"        /* Corner radius in pixels */
    "uniform float u_ellipse;\n"       /* 1.0: the ellipse filling the rectangle */
    "uniform float u_border_width;\n"  /* Border width in pixels */
    "uniform float u_has_fill;\n"      /* 1.0 if filled, 0.0 otherwise */
    "uniform float u_has_border;\n"    /* 1.0 if has border, 0.0 otherwise */
    "uniform float u_fill_textured;\n" /* 1.0: the fill is u_fill_texture */
    "uniform sampler2D u_fill_texture;\n"
    "/* Paint 0 is the fill, 1 the border. From (x, y), relative to the\n"
    " * shape, t runs along (dx, dy), or is the distance times dx when\n"
    " * radial; the colour is the stops' at t. Stops of paint p from p * 8 */\n"
    "uniform vec4 u_geom[2];\n"        /* x, y, dx, dy */
    "uniform float u_radial[2];\n"
    "uniform float u_count[2];\n"
    "uniform float u_pos[16];\n"
    "uniform vec4 u_col[16];\n"        /* straight alpha */
    "\n"
    "/* SDF for a rounded rectangle */\n"
    "float sdRoundedRect(vec2 p, vec2 b, float r) {\n"
    "    vec2 q = abs(p) - b + vec2(r);\n"
    "    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;\n"
    "}\n"
    "\n"
    "/* As ZunePaint_Row: clamped to the end stops, otherwise mixed between\n"
    " * the stop before t and the first one after it */\n"
    "vec4 paint(int p, vec2 l) {\n"
    "    vec4 g = u_geom[p];\n"
    "    vec2 d = l - g.xy;\n"
    "    float t = u_radial[p] > 0.5 ? length(d) * g.z : dot(d, g.zw);\n"
    "    int o = p * 8, n = int(u_count[p]), i = 1;\n"
    "    bool on = true;\n"
    "    if (t <= u_pos[o])\n"
    "        return u_col[o];\n"
    "    if (t >= u_pos[o + n - 1])\n"
    "        return u_col[o + n - 1];\n"
    "    for (int k = 1; k < 7; k++) {\n"
    "        if (on && k < n - 1 && t >= u_pos[o + k])\n"
    "            i = k + 1;\n"
    "        else\n"
    "            on = false;\n"
    "    }\n"
    "    float f = u_pos[o + i] - u_pos[o + i - 1];\n"
    "    if (f <= 0.0)\n"
    "        return u_col[o + i];\n"
    "    return mix(u_col[o + i - 1], u_col[o + i], (t - u_pos[o + i - 1]) / f);\n"
    "}\n"
    "\n"
    "void main() {\n"
    "    /* Pixel position from the top left, and centered at origin */\n"
    "    vec2 l = v_texcoord * u_size;\n"
    "    vec2 pixelPos = l - 0.5 * u_size;\n"
    "    \n"
    "    /* Half-size of rectangle */\n"
    "    vec2 halfSize = u_size * 0.5;\n"
    "    \n"
    "    /* Calculate signed distance to rounded rect edge */\n"
    "    float dist = sdRoundedRect(pixelPos, halfSize, u_radius);\n"
    "    \n"
    "    const float aa = " ZUNE_STR(ZUNE_AA_HALF_BAND) ";\n"
    "    /* Linear coverage, widened by the pixel footprint along the edge\n"
    "     * normal: 1 on straight sides, up to sqrt(2) on a diagonal */\n"
    "    vec2 q = abs(pixelPos) - halfSize + vec2(u_radius);\n"
    "    float w = 2.0 * aa;\n"
    "    if (u_ellipse > 0.5) {\n"
    "        /* k0 (k0 - 1) / k1, as the CPU rasteriser: exact on a circle,\n"
    "         * close to the true distance near the edge otherwise */\n"
    "        vec2 v = pixelPos / (halfSize * halfSize);\n"
    "        float k0 = length(pixelPos / halfSize), k1 = length(v);\n"
    "        dist = k1 > 0.0 ? k0 * (k0 - 1.0) / k1 : -min(halfSize.x, halfSize.y);\n"
    "        if (k1 > 0.0)\n"
    "            w *= (abs(v.x) + abs(v.y)) / k1;\n"
    "    } else if (q.x > 0.0 && q.y > 0.0)\n"
    "        w *= (q.x + q.y) / length(q);\n"
    "    float cov = clamp(0.5 - dist / w, 0.0, 1.0);\n"
    "    float ring = 0.0;\n"
    "    if (u_has_border > 0.5 && u_border_width > 0.0)\n"
    "        ring = cov - clamp(0.5 - (dist + u_border_width) / w, 0.0, 1.0);\n"
    "\n"
    "    /* Premultiplied: the fill runs under the border and coverage is\n"
    "     * applied once, the same composite as the CPU rasteriser */\n"
    "    vec4 fillC = vec4(0.0), borderC = vec4(0.0);\n"
    "    if (u_has_fill > 0.5) {\n"
    "        vec4 c = u_fill_textured > 0.5 ? texture2D(u_fill_texture, v_texcoord) : paint(0, l);\n"
    "        fillC = vec4(c.rgb * c.a, c.a);\n"
    "    }\n"
    "    if (ring > 0.0) {\n"
    "        vec4 c = paint(1, l);\n"
    "        borderC = vec4(c.rgb * c.a, c.a);\n"
    "    }\n"
    "    gl_FragColor = fillC * (cov - ring * borderC.a) + borderC * ring;\n"
    "}\n";

/*****************************************************************************/
/* Shader and VBO Function Loading                                           */
/*****************************************************************************/

BOOL OpenGL_LoadShaderFunctions(void)
{
    glCreateShader_ptr = (PFNGLCREATESHADERPROC)glAGetProcAddress("glCreateShader");
    glShaderSource_ptr = (PFNGLSHADERSOURCEPROC)glAGetProcAddress("glShaderSource");
    glCompileShader_ptr = (PFNGLCOMPILESHADERPROC)glAGetProcAddress("glCompileShader");
    glGetShaderInfoLog_ptr = (PFNGLGETSHADERINFOLOGPROC)glAGetProcAddress("glGetShaderInfoLog");
    glGetShaderiv_ptr = (PFNGLGETSHADERIVPROC)glAGetProcAddress("glGetShaderiv");
    glCreateProgram_ptr = (PFNGLCREATEPROGRAMPROC)glAGetProcAddress("glCreateProgram");
    glAttachShader_ptr = (PFNGLATTACHSHADERPROC)glAGetProcAddress("glAttachShader");
    glLinkProgram_ptr = (PFNGLLINKPROGRAMPROC)glAGetProcAddress("glLinkProgram");
    glGetProgramInfoLog_ptr = (PFNGLGETPROGRAMINFOLOGPROC)glAGetProcAddress("glGetProgramInfoLog");
    glGetProgramiv_ptr = (PFNGLGETPROGRAMIVPROC)glAGetProcAddress("glGetProgramiv");
    glUseProgram_ptr = (PFNGLUSEPROGRAMPROC)glAGetProcAddress("glUseProgram");
    glDetachShader_ptr = (PFNGLDETACHSHADERPROC)glAGetProcAddress("glDetachShader");
    glDeleteShader_ptr = (PFNGLDELETESHADERPROC)glAGetProcAddress("glDeleteShader");
    glDeleteProgram_ptr = (PFNGLDELETEPROGRAMPROC)glAGetProcAddress("glDeleteProgram");
    glGetUniformLocation_ptr = (PFNGLGETUNIFORMLOCATIONPROC)glAGetProcAddress("glGetUniformLocation");
    glUniform1f_ptr = (PFNGLUNIFORM1FPROC)glAGetProcAddress("glUniform1f");
    glUniform1i_ptr = (PFNGLUNIFORM1IPROC)glAGetProcAddress("glUniform1i");
    glUniform2f_ptr = (PFNGLUNIFORM2FPROC)glAGetProcAddress("glUniform2f");
    glUniform4f_ptr = (PFNGLUNIFORM4FPROC)glAGetProcAddress("glUniform4f");
    glUniform1fv_ptr = (PFNGLUNIFORM1FVPROC)glAGetProcAddress("glUniform1fv");
    glUniform4fv_ptr = (PFNGLUNIFORM4FVPROC)glAGetProcAddress("glUniform4fv");

    /* Check if all required functions were loaded */
    if (!glCreateShader_ptr || !glShaderSource_ptr || !glCompileShader_ptr ||
        !glCreateProgram_ptr || !glAttachShader_ptr || !glLinkProgram_ptr ||
        !glUseProgram_ptr || !glGetUniformLocation_ptr ||
        !glUniform1f_ptr || !glUniform2f_ptr || !glUniform4f_ptr ||
        !glUniform1i_ptr || !glUniform1fv_ptr || !glUniform4fv_ptr) {
        return FALSE;
    }

    return TRUE;
}

/*
 * OpenGL_LoadVBOFunctions - Load VBO function pointers via glAGetProcAddress
 *
 * This must be called after a GL context is current.
 * Returns TRUE if VBO functions are available.
 */
BOOL OpenGL_LoadVBOFunctions(void)
{
    if (g_vbo_available) {
        return TRUE;
    }

    glGenBuffers_ptr = (PFNGLGENBUFFERSPROC)glAGetProcAddress("glGenBuffers");
    glDeleteBuffers_ptr = (PFNGLDELETEBUFFERSPROC)glAGetProcAddress("glDeleteBuffers");
    glBindBuffer_ptr = (PFNGLBINDBUFFERPROC)glAGetProcAddress("glBindBuffer");
    glBufferData_ptr = (PFNGLBUFFERDATAPROC)glAGetProcAddress("glBufferData");
    glEnableVertexAttribArray_ptr = (PFNGLENABLEVERTEXATTRIBARRAYPROC)glAGetProcAddress("glEnableVertexAttribArray");
    glDisableVertexAttribArray_ptr = (PFNGLDISABLEVERTEXATTRIBARRAYPROC)glAGetProcAddress("glDisableVertexAttribArray");
    glVertexAttribPointer_ptr = (PFNGLVERTEXATTRIBPOINTERPROC)glAGetProcAddress("glVertexAttribPointer");
    glGetAttribLocation_ptr = (PFNGLGETATTRIBLOCATIONPROC)glAGetProcAddress("glGetAttribLocation");

    /* Try ARB versions if core not available */
    if (!glGenBuffers_ptr) {
        glGenBuffers_ptr = (PFNGLGENBUFFERSPROC)glAGetProcAddress("glGenBuffersARB");
        glDeleteBuffers_ptr = (PFNGLDELETEBUFFERSPROC)glAGetProcAddress("glDeleteBuffersARB");
        glBindBuffer_ptr = (PFNGLBINDBUFFERPROC)glAGetProcAddress("glBindBufferARB");
        glBufferData_ptr = (PFNGLBUFFERDATAPROC)glAGetProcAddress("glBufferDataARB");
    }

    if (!glGenBuffers_ptr || !glBindBuffer_ptr || !glBufferData_ptr) {
        return FALSE;
    }

    g_vbo_available = TRUE;
    return TRUE;
}

/*****************************************************************************/
/* VBO Management                                                            */
/*****************************************************************************/

/*
 * OpenGL_CreateQuadVBO - Create a shared VBO for unit quad rendering
 *
 * Returns TRUE on success.
 */
BOOL OpenGL_CreateQuadVBO(void)
{
    if (!g_vbo_available || !glGenBuffers_ptr || !glBindBuffer_ptr || !glBufferData_ptr) {
        return FALSE;
    }

    if (g_quad_vbo != 0) {
        return TRUE;  /* Already created */
    }

    glGenBuffers_ptr(1, &g_quad_vbo);
    if (g_quad_vbo == 0) {
        return FALSE;
    }

    glBindBuffer_ptr(GL_ARRAY_BUFFER, g_quad_vbo);
    glBufferData_ptr(GL_ARRAY_BUFFER, G_QUAD_VERTICES_SIZE, g_quad_vertices, GL_STATIC_DRAW);
    glBindBuffer_ptr(GL_ARRAY_BUFFER, 0);

    return TRUE;
}

/*
 * OpenGL_DestroyQuadVBO - Destroy the shared quad VBO
 */
void OpenGL_DestroyQuadVBO(void)
{
    if (g_quad_vbo != 0 && glDeleteBuffers_ptr) {
        glDeleteBuffers_ptr(1, &g_quad_vbo);
        g_quad_vbo = 0;
    }
}

/*****************************************************************************/
/* Shader Compilation                                                        */
/*****************************************************************************/

/*
 * OpenGL_CompileShader - Compile a shader from source
 *
 * Returns shader ID on success, 0 on failure.
 */
GLuint OpenGL_CompileShader(GLenum type, const GLchar *source)
{
    GLuint shader;
    GLint compiled;
    TEXT log[512];

    D(bug("[ZuneGfx:OpenGL] CompileShader: type=%s\n",
          type == GL_VERTEX_SHADER ? "VERTEX" : "FRAGMENT"));

    if (!glCreateShader_ptr || !glShaderSource_ptr || !glCompileShader_ptr) {
        D(bug("[ZuneGfx:OpenGL] CompileShader: missing function pointers\n"));
        return 0;
    }

    shader = glCreateShader_ptr(type);
    if (shader == 0) {
        D(bug("[ZuneGfx:OpenGL] CompileShader: glCreateShader returned 0\n"));
        return 0;
    }
    D(bug("[ZuneGfx:OpenGL] CompileShader: shader id=%u\n", shader));

    glShaderSource_ptr(shader, 1, &source, NULL);
    glCompileShader_ptr(shader);

    /* Check compilation status */
    compiled = GL_FALSE;
    if (glGetShaderiv_ptr) {
        glGetShaderiv_ptr(shader, GL_COMPILE_STATUS, &compiled);
        D(bug("[ZuneGfx:OpenGL] CompileShader: compile status=%d\n", compiled));
        if (!compiled) {
            if (glGetShaderInfoLog_ptr) {
                log[0] = 0;
                glGetShaderInfoLog_ptr(shader, sizeof(log), NULL, (char *)log);
                D(bug("[ZuneGfx:OpenGL] CompileShader: compile error: %s\n", log));
            }
            if (glDeleteShader_ptr) {
                glDeleteShader_ptr(shader);
            }
            return 0;
        }
    } else {
        D(bug("[ZuneGfx:OpenGL] CompileShader: WARNING - cannot check compile status\n"));
    }

    D(bug("[ZuneGfx:OpenGL] CompileShader: success\n"));
    return shader;
}

/*****************************************************************************/
/* Shader Program Management                                                 */
/*****************************************************************************/

/*
 * OpenGL_CreateRoundedRectShader - Create the rounded rectangle shader program
 *
 * Returns TRUE on success.
 */
BOOL OpenGL_CreateRoundedRectShader(void)
{
    GLint linked;
    TEXT log[512];

    D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: starting\n"));

    if (!glCreateProgram_ptr || !glAttachShader_ptr || !glLinkProgram_ptr) {
        D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: missing function pointers\n"));
        return FALSE;
    }

    /* Compile vertex shader */
    D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: compiling vertex shader\n"));
    g_rounded_rect_vs = OpenGL_CompileShader(GL_VERTEX_SHADER, g_rounded_rect_vs_source);
    if (g_rounded_rect_vs == 0) {
        D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: vertex shader compilation FAILED\n"));
        return FALSE;
    }
    D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: vertex shader id=%u\n", g_rounded_rect_vs));

    /* Compile fragment shader */
    D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: compiling fragment shader\n"));
    g_rounded_rect_fs = OpenGL_CompileShader(GL_FRAGMENT_SHADER, g_rounded_rect_fs_source);
    if (g_rounded_rect_fs == 0) {
        D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: fragment shader compilation FAILED\n"));
        if (glDeleteShader_ptr) glDeleteShader_ptr(g_rounded_rect_vs);
        g_rounded_rect_vs = 0;
        return FALSE;
    }
    D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: fragment shader id=%u\n", g_rounded_rect_fs));

    /* Create and link program */
    g_rounded_rect_program = glCreateProgram_ptr();
    D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: program id=%u\n", g_rounded_rect_program));
    if (g_rounded_rect_program == 0) {
        D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: glCreateProgram FAILED\n"));
        if (glDeleteShader_ptr) {
            glDeleteShader_ptr(g_rounded_rect_vs);
            glDeleteShader_ptr(g_rounded_rect_fs);
        }
        g_rounded_rect_vs = 0;
        g_rounded_rect_fs = 0;
        return FALSE;
    }

    glAttachShader_ptr(g_rounded_rect_program, g_rounded_rect_vs);
    glAttachShader_ptr(g_rounded_rect_program, g_rounded_rect_fs);
    D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: linking program\n"));
    glLinkProgram_ptr(g_rounded_rect_program);

    /* Check link status */
    linked = GL_FALSE;
    if (glGetProgramiv_ptr) {
        glGetProgramiv_ptr(g_rounded_rect_program, GL_LINK_STATUS, &linked);
        D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: link status=%d\n", linked));
        if (!linked) {
            if (glGetProgramInfoLog_ptr) {
                log[0] = 0;
                glGetProgramInfoLog_ptr(g_rounded_rect_program, sizeof(log), NULL, (char *)log);
                D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: link error: %s\n", log));
            }
            OpenGL_DestroyShaders();
            return FALSE;
        }
    } else {
        D(bug("[ZuneGfx:OpenGL] CreateRoundedRectShader: WARNING - cannot check link status\n"));
    }

    /* Get uniform locations */
    g_uniform_rect_size = glGetUniformLocation_ptr(g_rounded_rect_program, "u_size");
    g_uniform_rect_radius = glGetUniformLocation_ptr(g_rounded_rect_program, "u_radius");
    g_uniform_ellipse = glGetUniformLocation_ptr(g_rounded_rect_program, "u_ellipse");
    g_uniform_border_width = glGetUniformLocation_ptr(g_rounded_rect_program, "u_border_width");
    g_uniform_has_fill = glGetUniformLocation_ptr(g_rounded_rect_program, "u_has_fill");
    g_uniform_has_border = glGetUniformLocation_ptr(g_rounded_rect_program, "u_has_border");
    g_uniform_fill_textured = glGetUniformLocation_ptr(g_rounded_rect_program, "u_fill_textured");
    g_uniform_fill_texture = glGetUniformLocation_ptr(g_rounded_rect_program, "u_fill_texture");
    g_uniform_paint_geom = glGetUniformLocation_ptr(g_rounded_rect_program, "u_geom");
    g_uniform_paint_radial = glGetUniformLocation_ptr(g_rounded_rect_program, "u_radial");
    g_uniform_paint_count = glGetUniformLocation_ptr(g_rounded_rect_program, "u_count");
    g_uniform_paint_pos = glGetUniformLocation_ptr(g_rounded_rect_program, "u_pos");
    g_uniform_paint_col = glGetUniformLocation_ptr(g_rounded_rect_program, "u_col");

    return TRUE;
}

/*
 * OpenGL_DestroyShaders - Clean up shader resources
 */
void OpenGL_DestroyShaders(void)
{

    if (g_rounded_rect_program && glUseProgram_ptr) {
        glUseProgram_ptr(0);
    }

    if (g_rounded_rect_program && glDetachShader_ptr) {
        if (g_rounded_rect_vs) glDetachShader_ptr(g_rounded_rect_program, g_rounded_rect_vs);
        if (g_rounded_rect_fs) glDetachShader_ptr(g_rounded_rect_program, g_rounded_rect_fs);
    }

    if (g_rounded_rect_vs && glDeleteShader_ptr) {
        glDeleteShader_ptr(g_rounded_rect_vs);
        g_rounded_rect_vs = 0;
    }

    if (g_rounded_rect_fs && glDeleteShader_ptr) {
        glDeleteShader_ptr(g_rounded_rect_fs);
        g_rounded_rect_fs = 0;
    }

    if (g_rounded_rect_program && glDeleteProgram_ptr) {
        glDeleteProgram_ptr(g_rounded_rect_program);
        g_rounded_rect_program = 0;
    }

    g_shaders_available = FALSE;

    g_uniform_rect_size = -1;
    g_uniform_rect_radius = -1;
    g_uniform_ellipse = -1;
    g_uniform_border_width = -1;
    g_uniform_has_fill = -1;
    g_uniform_has_border = -1;
    g_uniform_fill_textured = -1;
    g_uniform_fill_texture = -1;
    g_uniform_paint_geom = -1;
    g_uniform_paint_radial = -1;
    g_uniform_paint_count = -1;
    g_uniform_paint_pos = -1;
    g_uniform_paint_col = -1;
}

/*****************************************************************************/
/* Shader Initialization                                                     */
/*****************************************************************************/

/*
 * OpenGL_InitShadersInternal - Actually compile and link shaders
 *
 * This does the actual shader compilation work. Called either from
 * OpenGL_InitShaders() if stack is large enough, or from
 * OpenGL_PreInitializeShaders() during library init.
 *
 * REQUIRES: GL context must be current, stack must be >= ZUNEGFX_SHADER_SAFESTACK
 */
BOOL OpenGL_InitShadersInternal(void)
{
    const GLubyte *version_str;
    LONG major = 0, minor = 0;

    if (g_shaders_available) {
        return TRUE;
    }

    /*
     * Check GL version before attempting to use shaders.
     * GLSL shaders require OpenGL 2.0 or higher.
     */
    version_str = glGetString(GL_VERSION);
    if (version_str) {
        D(bug("[ZuneGfx:OpenGL] InitShadersInternal: GL_VERSION=%s\n", version_str));
        /* Parse version string - format is "major.minor" or "major.minor.release" */
        sscanf((const char *)version_str, "%d.%d", &major, &minor);
    } else {
        D(bug("[ZuneGfx:OpenGL] InitShadersInternal: glGetString(GL_VERSION) failed\n"));
        return FALSE;
    }

    /* Require at least OpenGL 2.0 for GLSL shaders */
    if (major < 2) {
        D(bug("[ZuneGfx:OpenGL] InitShadersInternal: GL %d.%d < 2.0, no shaders\n", major, minor));
        return FALSE;
    }

    /* Load shader function pointers */
    if (!OpenGL_LoadShaderFunctions()) {
        D(bug("[ZuneGfx:OpenGL] InitShadersInternal: LoadShaderFunctions failed\n"));
        return FALSE;
    }

    /* Create the rounded rectangle shader program */
    if (!OpenGL_CreateRoundedRectShader()) {
        D(bug("[ZuneGfx:OpenGL] InitShadersInternal: CreateRoundedRectShader failed\n"));
        return FALSE;
    }

    g_shaders_available = TRUE;
    D(bug("[ZuneGfx:OpenGL] InitShadersInternal: Shaders OK!\n"));
    return TRUE;
}

/*
 * OpenGL_InitShaders - Initialize shaders after context creation
 *
 * Call this after the first GL context is created and made current.
 * Checks stack size and only proceeds if large enough.
 *
 * NOTE: We cannot use NewStackSwap/StackSwap to work around small stacks
 * because Mesa's shader compilation uses posixc.library functions (like fprintf
 * in error paths) which have thread-local state tied to the original stack.
 * Swapping stacks corrupts this state and causes crashes.
 */
BOOL OpenGL_InitShaders(void)
{
    struct Task *this_task;
    IPTR stack_size;

    if (g_shaders_available) {
        return TRUE;
    }

    /*
     * Check stack size before attempting shader compilation.
     * Mesa shader compilation (especially with LLVM) requires significant stack.
     * If we don't have enough stack, shader compilation will crash.
     *
     * If stack is too small, shaders should have been pre-initialized during
     * library init via OpenGL_PreInitializeShaders(). If not, we can't compile
     * shaders safely and must fall back to non-shader rendering.
     */
    this_task = FindTask(NULL);
    if (this_task) {
        stack_size = (IPTR)this_task->tc_SPUpper - (IPTR)this_task->tc_SPLower;
        D(bug("[ZuneGfx:OpenGL] InitShaders: stack=%ld, required=%ld\n",
              (LONG)stack_size, (LONG)ZUNEGFX_SHADER_SAFESTACK));
        if (stack_size < ZUNEGFX_SHADER_SAFESTACK) {
            D(bug("[ZuneGfx:OpenGL] InitShaders: Stack too small, shaders unavailable\n"));
            return FALSE;
        }
    }

    /* Stack is large enough, compile shaders */
    return OpenGL_InitShadersInternal();
}
