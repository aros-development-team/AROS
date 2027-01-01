# Board profile of the rp2350-riscv build (board.h): RP2350_BOARD on the
# make command line, the Olimex RP2350pc by default.

RP2350_BOARD ?= olimex-rp2350pc

ifeq ($(RP2350_BOARD),olimex-rp2350pc)
RP2350_BOARD_CPPFLAGS := -DRP2350_BOARD_OLIMEX_RP2350PC=1
else
$(error Unsupported RP2350 board '$(RP2350_BOARD)'; supported: olimex-rp2350pc)
endif
