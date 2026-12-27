# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

FILESAVE_DIR ?= ../../../../workbench/devs/AHI/Drivers/Filesave

.PHONY: check
check:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/ahi-filesave-host.XXXXXX"); \
	trap 'rm -f "$$out/test_layout"; rmdir "$$out"' 0; \
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Werror \
	    -Iinclude -I"$(FILESAVE_DIR)" $(LDFLAGS) -o "$$out/test_layout" test_layout.c; \
	"$$out/test_layout"
