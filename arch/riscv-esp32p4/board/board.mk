# Board profile of the ESP32-P4 build: the Guition JC1060P470C.
#
# Keep the board identifiers used by the Guition development images.

P4_BOARD ?= jc1060p470c-v2

ifneq ($(filter jc1060p470c jc1060wp470c,$(P4_BOARD)),)
$(error P4_BOARD=$(P4_BOARD) is ambiguous: use jc1060p470c-v1 (old panel) or jc1060p470c-v2 (new panel))
endif

ifeq ($(P4_BOARD),jc1060p470c-v1)
P4_BOARD_CPPFLAGS := -DP4_BOARD_JC1060P470C=1 -DP4_JC1060_PANEL_V1=1
else ifeq ($(P4_BOARD),jc1060p470c-v2)
P4_BOARD_CPPFLAGS := -DP4_BOARD_JC1060P470C=1 -DP4_JC1060_PANEL_V2=1
else
$(error Unsupported ESP32-P4 board '$(P4_BOARD)'; supported: jc1060p470c-v1, jc1060p470c-v2)
endif

# Physical flash capacity, for esptool and the flash layout checks.
P4_BOARD_FLASH_MIB ?= 16
ifneq ($(words $(P4_BOARD_FLASH_MIB)),1)
$(error P4_BOARD_FLASH_MIB must be one of 8, 16, or 32)
endif
P4_BOARD_FLASH_SIZE := $(P4_BOARD_FLASH_MIB)MB
P4_BOARD_CPPFLAGS += -DP4_BOARD_FLASH_MIB=$(P4_BOARD_FLASH_MIB)
P4_BOARD_REV_MIN := 100
P4_BOARD_REV_MAX := 199
# The factory layout retains its separate BSP image.
P4_BOARD_BSP_LIMIT := 0x400000

P4_FLASH_LAYOUT ?= factory
ifeq ($(P4_FLASH_LAYOUT),ab)
ifeq ($(filter 8 16 32,$(P4_BOARD_FLASH_MIB)),)
$(error Unsupported P4_BOARD_FLASH_MIB '$(P4_BOARD_FLASH_MIB)' for the A/B layout; supported: 8, 16, 32)
endif
P4_BOARD_CPPFLAGS += -DP4_FLASH_LAYOUT_AB=1
# Bound the combined application by the smaller of the two OTA slots.
P4_AB_IMAGE_LIMIT ?= 0x500000
P4_BOARD_CORE_LIMIT ?= $(P4_AB_IMAGE_LIMIT)
else ifneq ($(P4_FLASH_LAYOUT),factory)
$(error Unsupported ESP32-P4 flash layout '$(P4_FLASH_LAYOUT)')
else
ifneq ($(P4_BOARD_FLASH_MIB),16)
$(error The factory layout supports only P4_BOARD_FLASH_MIB=16; use P4_FLASH_LAYOUT=ab for 8 or 32 MiB)
endif
P4_BOARD_CORE_LIMIT ?= 0x100000
endif

# mmake does not invalidate objects when the board CPP flags change. Bind
# real build trees to one board once; profile-inspection Make snippets have
# no TOP. Other targets also visit these public headers through
# includes-copy. Their build trees must not acquire an ESP32-P4 identity.
ifeq ($(AROS_TARGET_ARCH)-$(AROS_TARGET_CPU),esp32p4-riscv)
ifneq ($(strip $(TOP)),)
P4_BUILD_PROFILE_CHECK := $(shell $(PYTHON) "$(SRCDIR)/arch/riscv-esp32p4/tools/check-build-profile.py" "$(TOP)" "$(P4_BOARD)" "$(P4_FLASH_LAYOUT)" --flash-mib "$(P4_BOARD_FLASH_MIB)" 2>&1)
ifneq ($(strip $(P4_BUILD_PROFILE_CHECK)),OK)
$(error $(P4_BUILD_PROFILE_CHECK))
endif
endif
endif
