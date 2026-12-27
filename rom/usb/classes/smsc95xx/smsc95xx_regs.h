#ifndef SMSC95XX_REGS_H
#define SMSC95XX_REGS_H

/*
 * SMSC LAN95xx register definitions, from FreeBSD/OpenBSD if_smscreg.h.
 *
 * Copyright (c) 2012
 *	Ben Gray <bgray@freebsd.org>.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#define SMSC_USB_VENDOR_ID 0x0424
#define SMSC_PRODUCT_ID_9512_14 0xec00 /* on-board on Pi 1 B/B+, 2 B, 3 B */

/* USB vendor requests */
#define SMSC_UR_WRITE_REG 0xA0
#define SMSC_UR_READ_REG 0xA1

/* Ethernet frame sizing */
#define ETHER_ADDR_SIZE 6
#define ETHER_HDR_LEN 14
#define ETHER_MIN_LEN 60
#define ETHER_CRC_LEN 4
#define ETHER_MAX_LEN 1518
#define ETHERPKT_SIZE 1500
#define RAWPKT_SIZE 1514
#define ETHERTYPE_VLAN 0x8100

/*
 * TX frames carry an 8-byte header: TX_CTRL_0 (segment flags, buffer
 * size) and TX_CTRL_1 (packet length).
 */
#define SMSC_TX_HDR_LEN 8
#define SMSC_TX_CTRL_0_FIRST_SEG (0x1UL << 13)
#define SMSC_TX_CTRL_0_LAST_SEG (0x1UL << 12)
#define SMSC_TX_CTRL_0_BUF_SIZE(x) ((x)&0x000007FFUL)
#define SMSC_TX_CTRL_1_PKT_LENGTH(x) ((x)&0x000007FFUL)

/* RX frames carry a 4-byte status header; the length includes the FCS. */
#define SMSC_RX_HDR_LEN 4
#define SMSC_RX_STAT_FRM_LENGTH(x) (((x) >> 16) & 0x3FFFUL)
#define SMSC_RX_STAT_ERROR (0x1UL << 15)

/* Registers */
#define SMSC_ID_REV 0x000
#define SMSC_INTR_STATUS 0x008
#define SMSC_TX_CFG 0x010
#define SMSC_HW_CFG 0x014
#define SMSC_PM_CTRL 0x020
#define SMSC_LED_GPIO_CFG 0x024
#define SMSC_AFC_CFG 0x02C
#define SMSC_BURST_CAP 0x038
#define SMSC_BULK_IN_DLY 0x06C
#define SMSC_MAC_CSR 0x100
#define SMSC_MAC_ADDRH 0x104
#define SMSC_MAC_ADDRL 0x108
#define SMSC_HASHH 0x10C
#define SMSC_HASHL 0x110
#define SMSC_MII_ADDR 0x114
#define SMSC_MII_DATA 0x118
#define SMSC_FLOW 0x11C
#define SMSC_VLAN1 0x120
#define SMSC_COE_CTRL 0x130

#define SMSC_TX_CFG_ON (0x1UL << 2)

#define SMSC_HW_CFG_BIR (0x1UL << 12)
#define SMSC_HW_CFG_RXDOFF (0x3UL << 9)
#define SMSC_HW_CFG_RXDOFF_SHIFT 9
#define SMSC_HW_CFG_MEF (0x1UL << 5)
#define SMSC_HW_CFG_LRST (0x1UL << 3)
#define SMSC_HW_CFG_BCE (0x1UL << 1)

#define SMSC_PM_CTRL_PHY_RST (0x1UL << 4)

#define SMSC_LED_GPIO_CFG_SPD_LED (0x1UL << 24)
#define SMSC_LED_GPIO_CFG_LNK_LED (0x1UL << 20)
#define SMSC_LED_GPIO_CFG_FDX_LED (0x1UL << 16)

/* 15.5 KB high / 3 KB low watermark, ~350 us backpressure, FC on any frame */
#define SMSC_AFC_CFG_DEFAULT 0x00F830A1UL

#define SMSC_MAC_CSR_RCVOWN (0x1UL << 23)
#define SMSC_MAC_CSR_FDPX (0x1UL << 20)
#define SMSC_MAC_CSR_MCPAS (0x1UL << 19)
#define SMSC_MAC_CSR_PRMS (0x1UL << 18)
#define SMSC_MAC_CSR_HPFILT (0x1UL << 13)
#define SMSC_MAC_CSR_TXEN (0x1UL << 3)
#define SMSC_MAC_CSR_RXEN (0x1UL << 2)

#define SMSC_MII_WRITE (0x1UL << 1)
#define SMSC_MII_BUSY (0x1UL << 0)
#define SMSC_MII_PHY_SHIFT 11
#define SMSC_MII_REG_SHIFT 6

#define SMSC_COE_CTRL_TX_EN (0x1UL << 16)
#define SMSC_COE_CTRL_RX_EN (0x1UL << 0)

#define SMSC_PHY_INTERNAL 1

/* IEEE 802.3 clause 22 PHY registers */
#define MII_BMCR 0x00
#define MII_BMSR 0x01
#define MII_ANAR 0x04
#define MII_ANLPAR 0x05
#define BMCR_RESET 0x8000
#define BMCR_AUTOEN 0x1000
#define BMCR_STARTNEG 0x0200
#define BMSR_LINK 0x0004
#define ANAR_CSMA 0x0001
#define ANAR_10 0x0020
#define ANAR_10_FD 0x0040
#define ANAR_TX 0x0080
#define ANAR_TX_FD 0x0100
#define ANAR_FC 0x0400
#define ANAR_PAUSE_ASYM 0x0800

/* Multi-frame RX: BURST_CAP is in USB packets (512 B high speed, 64 B full) */
#define SMSC_BURST_CAP_HS 37
#define SMSC_BURST_CAP_FS 128
#define SMSC_BULK_IN_DLY_DEFAULT 0x00002000UL
#define SMSC_RX_DATA_OFFSET 2 /* RXDOFF pad after the RX header */

#define SMSC_RX_BUFFER_SIZE 18944 /* 16 KB + 5 * 512 */
#define SMSC_TX_BUFFER_SIZE 2048

#endif /* SMSC95XX_REGS_H */
