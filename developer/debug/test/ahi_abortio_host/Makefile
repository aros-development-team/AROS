# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

AHI_DEVICE_DIR ?= ../../../../workbench/devs/AHI/Device

.PHONY: check
check:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/ahi-abortio-host.XXXXXX"); \
	trap 'rm -f "$$out/devcommands.inc" "$$out/test_abortio"; rmdir "$$out"' 0; \
	awk -f extract.awk "$(AHI_DEVICE_DIR)/devcommands.c" > "$$out/devcommands.inc"; \
	status=0; \
	for mode in UP SMP; do \
	    smp_flag=; \
	    if [ "$$mode" = SMP ]; then smp_flag=-D__AROSEXEC_SMP__; fi; \
	    echo "AHI AbortIO ($$mode)"; \
	    if $(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Werror \
	        -UNDEBUG -fno-strict-aliasing -U__AROSEXEC_SMP__ $$smp_flag \
	        -Iinclude -I"$$out" $(LDFLAGS) -o "$$out/test_abortio" test_abortio.c; then \
	        "$$out/test_abortio" || status=1; \
	    else \
	        status=1; \
	    fi; \
	done; \
	exit $$status
