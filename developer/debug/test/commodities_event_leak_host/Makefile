# Copyright (C) 2026, The AROS Development Team. All rights reserved.

COMMODITIES_DIR ?= ../../../../workbench/libs/commodities

.PHONY: check check-sanitize
check-sanitize: SAN_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=undefined
check check-sanitize:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/commodities-leak-host.XXXXXX"); \
	trap 'rm -f "$$out/extracted.inc" "$$out/test_event_leak"; rmdir "$$out"' 0; \
	awk -f extract.awk "$(COMMODITIES_DIR)/eventfuncs.c" "$(COMMODITIES_DIR)/commodities_inputhandler.c" > "$$out/extracted.inc"; \
	echo "Commodities tablet payload lifecycle"; \
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Werror \
	    -UNDEBUG -fno-strict-aliasing -Iinclude -I"$(COMMODITIES_DIR)" -I"$$out" \
	    $(LDFLAGS) $(SAN_FLAGS) -o "$$out/test_event_leak" test_event_leak.c; \
	"$$out/test_event_leak"
