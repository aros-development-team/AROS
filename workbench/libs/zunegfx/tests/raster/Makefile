# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# Host tests for the zunegfx rasteriser and paint. Not part of the AROS build.
#
#   make        build and run the rasteriser, paint and stage tests
#   make gl     draw through the real GLSL shaders and compare (macOS OpenGL)

CC     ?= cc
CFLAGS  = -O2 -std=c99 -Wall -Wextra -Wno-missing-field-initializers -Istubs -I../../src/raster
RASTER  = ../../src/raster/zune_raster.c
PAINT   = ../../src/raster/zune_paint.c
STAGE   = ../../src/raster/zune_stage.c
SHADERS = ../../src/backends/opengl/opengl_shaders.c

test: test_raster test_paint test_stage
	./test_raster
	./test_paint
	./test_stage

test_raster: test_raster.c raster_test.h $(RASTER)
	$(CC) $(CFLAGS) -o $@ test_raster.c $(RASTER) -lm

test_paint: test_paint.c $(PAINT)
	$(CC) $(CFLAGS) -o $@ test_paint.c $(PAINT) -lm

test_stage: test_stage.c raster_test.h $(RASTER) $(STAGE)
	$(CC) $(CFLAGS) -o $@ test_stage.c $(RASTER) $(STAGE) -lm

gl: gl_check rounded_rect.frag
	./gl_check

rounded_rect.frag: $(SHADERS) ../../src/raster/zune_raster.h extract_glsl.py
	python3 extract_glsl.py $(SHADERS) ../../src/raster/zune_raster.h

gl_check: gl_check.c raster_test.h $(RASTER) $(STAGE) $(PAINT)
	$(CC) $(CFLAGS) -DGL_SILENCE_DEPRECATION -o $@ gl_check.c $(RASTER) $(STAGE) $(PAINT) -framework OpenGL -lm

clean:
	rm -f test_raster test_paint test_stage gl_check *.frag *.vert

.PHONY: test gl clean
