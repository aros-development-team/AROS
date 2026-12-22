# Copyright (C) 2026, The AROS Development Team. All rights reserved.

AHI_DEVICE_DIR ?= ../../../../workbench/devs/AHI/Device

.PHONY: check check-sanitize
check-sanitize: SAN_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=undefined
check check-sanitize:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/ahi-addroutines-host.XXXXXX"); \
	trap 'rm -f "$$out/addroutines.inc" "$$out/test_addroutines"; rmdir "$$out"' 0; \
	dir="$(AHI_DEVICE_DIR)"; \
	awk -f extract.awk "$$dir/ahi_def.h" "$$dir/addroutines.h" \
	    "$$dir/addroutines_32bit.c" "$$dir/addroutines_71.c" > "$$out/addroutines.inc"; \
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Werror -Iinclude -I"$$out" \
	    $(LDFLAGS) $(SAN_FLAGS) -o "$$out/test_addroutines" test_addroutines.c; \
	"$$out/test_addroutines"
