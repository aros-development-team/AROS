# Copyright (C) 2026, The AROS Development Team. All rights reserved.

NVGFX ?= ../../../../workbench/hidds/nvgfx

# The mode list and the mode switch are taken from the driver's sources.
.PHONY: check check-sanitize
check-sanitize: SAN_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=undefined
check check-sanitize:
	@set -eu; \
	out=$$(mktemp -d "$${TMPDIR:-/tmp}/nvgfx-mode-host.XXXXXX"); \
	trap 'rm -f "$$out/modes.inc" "$$out/switch.inc" "$$out/test_mode"; rmdir "$$out"' 0; \
	awk '/^static LONG HIDDNVGfxModeRank/ { on = 1 } on { print } /^static struct TagItem \* HIDDNVGfxCreateSyncTags/ { last = 1 } last && /^}/ { exit }' \
	    "$(NVGFX)/nvgfx_hiddclass.c" > "$$out/modes.inc"; \
	awk '/^BOOL HIDDNVGfxSwitchToVideoMode/ { on = 1 } on { print } on && /^}/ { exit }' \
	    "$(NVGFX)/nvgfx_displayclass.c" > "$$out/switch.inc"; \
	grep -q 'HIDDNVGfxCreateSyncTagsFromConnector' "$$out/modes.inc"; \
	grep -q '^BOOL HIDDNVGfxSwitchToVideoMode' "$$out/switch.inc"; \
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=gnu11 -Wall -Wno-deprecated-declarations -Wno-unused-variable \
	    -I"$$out" $(LDFLAGS) $(SAN_FLAGS) -o "$$out/test_mode" test_mode.c; \
	"$$out/test_mode"
