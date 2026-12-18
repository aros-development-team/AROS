# Copyright (C) 2026, The AROS Development Team. All rights reserved.

AHI_DEVICE_DIR ?= ../../../../workbench/devs/AHI/Device

.PHONY: check check-sanitize
check-sanitize: SAN_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=undefined
check check-sanitize:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/ahi-link-race-host.XXXXXX"); \
	trap 'rm -f "$$out/devcommands.inc" "$$out/test_link_race"; rmdir "$$out"' 0; \
	awk -f extract.awk "$(AHI_DEVICE_DIR)/devcommands.c" > "$$out/devcommands.inc"; \
	status=0; \
	for mode in UP SMP; do \
	    smp_flag=; \
	    if [ "$$mode" = SMP ]; then smp_flag=-D__AROSEXEC_SMP__; fi; \
	    echo "AHI linked write race ($$mode)"; \
	    if $(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Werror \
	        -UNDEBUG -fno-strict-aliasing -U__AROSEXEC_SMP__ $$smp_flag \
	        -Iinclude -I"$$out" $(LDFLAGS) $(SAN_FLAGS) -o "$$out/test_link_race" test_link_race.c; then \
	        "$$out/test_link_race" || status=1; \
	    else \
	        status=1; \
	    fi; \
	done; \
	exit $$status
