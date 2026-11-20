#!/usr/bin/env python3
"""Pull the rounded-rect shaders out of opengl_shaders.c for gl_check.

The C sources splice ZUNE_AA_HALF_BAND into the GLSL with ZUNE_STR; the value
is read from zune_raster.h so the extracted shaders match the build.
"""
import re
import sys

shaders_c, raster_h = sys.argv[1], sys.argv[2]
src = open(shaders_c, encoding="latin-1").read()
band = re.search(r"#define ZUNE_AA_HALF_BAND\s+(\S+)", open(raster_h).read()).group(1)

for var, out in (("g_rounded_rect_vs_source", "rounded_rect.vert"),
                 ("g_rounded_rect_fs_source", "rounded_rect.frag"),
                 ("g_rounded_rect_textured_fs_source", "rounded_rect_textured.frag")):
    start = src.index(var + " =")
    body = src[start:src.index(";\n", src.index('"}\\n"', start))]
    body = body.replace('" ZUNE_STR(ZUNE_AA_HALF_BAND) "', band)
    glsl = "".join(s.replace("\\n", "\n") for s in re.findall(r'"((?:[^"\\]|\\.)*)"', body))
    with open(out, "w") as f:
        f.write("#version 110\n" + glsl)
