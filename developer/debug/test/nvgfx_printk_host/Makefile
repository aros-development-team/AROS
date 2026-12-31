# Copyright (C) 2026, The AROS Development Team. All rights reserved.

PRINTK ?= ../../../../workbench/hidds/nvgfx/drm-compat/linux_printk.c

# The formatter is taken from the driver's source, up to the end of vsnprintk().
.PHONY: check check-sanitize
check-sanitize: SAN_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=undefined
check check-sanitize:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/nvgfx-printk-host.XXXXXX"); \
	trap 'rm -f "$$out/printk.inc" "$$out/test_printk"; rmdir "$$out"' 0; \
	awk '/^struct outbuf/ { on = 1 } on { print } /^int vsnprintk/ { last = 1 } last && /^}/ { exit }' \
	    "$(PRINTK)" > "$$out/printk.inc"; \
	grep -q '^int vsnprintk' "$$out/printk.inc"; \
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=gnu11 -Wall -Wno-format -Wno-deprecated-declarations -Wno-unused-but-set-variable \
	    -I"$$out" $(LDFLAGS) $(SAN_FLAGS) -o "$$out/test_printk" test_printk.c; \
	"$$out/test_printk"
