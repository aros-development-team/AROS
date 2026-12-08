# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

AHI_DEVICE_DIR ?= ../../../../workbench/devs/AHI/Device

# Extract the old PLAYERFREQ definition too when checking the original sources.
.PHONY: check check-sanitize
check-sanitize: SAN_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=undefined
check check-sanitize:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/ahi-abortio-host.XXXXXX"); \
	trap 'rm -f "$$out/devcommands.inc" "$$out/test_abortio"; rmdir "$$out"' 0; \
	awk '/^#define[[:blank:]]+PLAYERFREQ[[:blank:]]/ { print }' "$(AHI_DEVICE_DIR)/device.h" > "$$out/devcommands.inc"; \
	awk -f extract.awk "$(AHI_DEVICE_DIR)/devcommands.c" >> "$$out/devcommands.inc"; \
	status=0; \
	for mode in UP SMP; do \
	    smp_flag=; \
	    if [ "$$mode" = SMP ]; then smp_flag=-D__AROSEXEC_SMP__; fi; \
	    echo "AHI AbortIO and silent playback ($$mode)"; \
	    if $(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Werror \
	        -UNDEBUG -fno-strict-aliasing -U__AROSEXEC_SMP__ $$smp_flag \
	        -Iinclude -I"$$out" $(LDFLAGS) $(SAN_FLAGS) -o "$$out/test_abortio" test_abortio.c; then \
	        "$$out/test_abortio" || status=1; \
	    else \
	        status=1; \
	    fi; \
	done; \
	exit $$status
