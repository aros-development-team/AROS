#ifndef ESP32P4_BOARD_JC1060P470C_H
#define ESP32P4_BOARD_JC1060P470C_H

/*
 * Guition JC1060P470C (_I_W_Y; sold as JC1060WP470C): JC-ESP32P4-M3 module
 * with an ESP32-P4NRW32 (32 MB PSRAM in package), 16 MB flash and an
 * ESP32-C6 on SDIO; 7" 1024 x 600 JD9165BA MIPI-DSI panel, GT911 touch.
 *
 * Sources, all in the vendor package (JC1060WP470C/): schematic
 * 5-Schematic/JC1060P470C_I_W_Y-V1.0.pdf, the ESP-IDF 5.5.4 demos'
 * esp32_p4_function_ev_board.c and sdkconfig, and the panel dtsi. Every
 * value below describes the core boot hardware.
 *
 * USB-C "USB2" is the P4's USB-Serial-JTAG (GPIO24/25), the console. RESET
 * (SW2) drives CHIP_PU and BOOT (SW1) GPIO35, so the board can always be
 * hard reset and forced into the ROM loader by hand.
 */
/*
 * Two panel batches, one board ID each (board.mk): v1 is the vendor's
 * "Old_Panel", v2 its "New_Panel". Only the init table and the old batch's
 * horizontal back porch differ.
 */
#if defined(P4_JC1060_PANEL_V1)
#define P4_BOARD_NAME                   "jc1060p470c-v1"
#elif defined(P4_JC1060_PANEL_V2)
#define P4_BOARD_NAME                   "jc1060p470c-v2"
#else
#error "JC1060P470C needs P4_JC1060_PANEL_V1 or _V2 (board.mk)"
#endif
#define P4_BOARD_CONSOLE_USB            1

/* In-package PSRAM on VO2, as the vendor sdkconfig selects (1800 mV). */
#define P4_BOARD_PSRAM_LDO_CHANNEL       2
#define P4_BOARD_PSRAM_LDO_MV            1800

#endif
