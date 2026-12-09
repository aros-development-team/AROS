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

# Physical flash capacity for esptool and the A/B partition resolver.
P4_FLASH_LAYOUT ?= factory
P4_AB_FLASH_MIB ?= 16
ifneq ($(words $(P4_AB_FLASH_MIB)),1)
$(error P4_AB_FLASH_MIB must be one of 8, 16, or 32)
endif
ifeq ($(filter 8 16 32,$(P4_AB_FLASH_MIB)),)
$(error Unsupported P4_AB_FLASH_MIB '$(P4_AB_FLASH_MIB)'; supported: 8, 16, 32)
endif
ifeq ($(P4_FLASH_LAYOUT),factory)
ifneq ($(P4_AB_FLASH_MIB),16)
$(error P4_AB_FLASH_MIB values other than 16 are supported only with P4_FLASH_LAYOUT=ab)
endif
endif
P4_BOARD_FLASH_SIZE := $(P4_AB_FLASH_MIB)MB
P4_BOARD_CPPFLAGS += -DP4_AB_FLASH_MIB=$(P4_AB_FLASH_MIB)
P4_BOARD_REV_MIN := 100
P4_BOARD_REV_MAX := 199
# The factory layout retains its separate BSP image.
P4_BOARD_BSP_LIMIT := 0x400000

ifeq ($(P4_FLASH_LAYOUT),ab)
P4_BOARD_CPPFLAGS += -DP4_FLASH_LAYOUT_AB=1
# Bound the combined application by the smaller of the two OTA slots.
P4_AB_IMAGE_LIMIT ?= 0x480000
P4_BOARD_CORE_LIMIT ?= $(P4_AB_IMAGE_LIMIT)
else ifneq ($(P4_FLASH_LAYOUT),factory)
$(error Unsupported ESP32-P4 flash layout '$(P4_FLASH_LAYOUT)')
else
P4_BOARD_CORE_LIMIT ?= 0x100000
endif

# mmake does not invalidate objects when the board CPP flags change. Bind
# real build trees to one board once; profile-inspection Make snippets have
# no TOP. Other targets also visit these public headers through
# includes-copy. Their build trees must not acquire an ESP32-P4 identity.
ifeq ($(AROS_TARGET_ARCH)-$(AROS_TARGET_CPU),esp32p4-riscv)
ifneq ($(strip $(TOP)),)
P4_BUILD_PROFILE_CHECK := $(shell $(PYTHON) "$(SRCDIR)/arch/riscv-esp32p4/tools/check-build-profile.py" "$(TOP)" "$(P4_BOARD)" "$(P4_FLASH_LAYOUT)" --flash-mib "$(P4_AB_FLASH_MIB)" 2>&1)
ifneq ($(strip $(P4_BUILD_PROFILE_CHECK)),OK)
$(error $(P4_BUILD_PROFILE_CHECK))
endif
endif
endif
