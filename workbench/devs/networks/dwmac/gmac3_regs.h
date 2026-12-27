#ifndef DWMAC_GMAC3_REGS_H
#define DWMAC_GMAC3_REGS_H

/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

/* DesignWare GMAC 3.x register and descriptor layout. */
#define GMAC3_MAC_BASE                  0x0000
#define GMAC3_DMA_BASE                  0x1000

/* MAC block */
#define GMAC3_MAC_CONFIG                (GMAC3_MAC_BASE + 0x0000)
#define GMAC3_MAC_PKT_FILTER            (GMAC3_MAC_BASE + 0x0004)
#define GMAC3_MAC_MDIO_ADDR             (GMAC3_MAC_BASE + 0x0010)
#define GMAC3_MAC_MDIO_DATA             (GMAC3_MAC_BASE + 0x0014)
#define GMAC3_MAC_VERSION               (GMAC3_MAC_BASE + 0x0020)
#define GMAC3_MAC_INT_STATUS            (GMAC3_MAC_BASE + 0x0038)
#define GMAC3_MAC_INT_MASK              (GMAC3_MAC_BASE + 0x003c)
#define GMAC3_MAC_ADDR_HI(n)            (GMAC3_MAC_BASE + 0x0040 + ((n) * 8))
#define GMAC3_MAC_ADDR_LO(n)            (GMAC3_MAC_BASE + 0x0044 + ((n) * 8))

/*
 * The version register reports the core in the low byte and whatever
 * the integrator put there in the next one up. 0x37 is a 3.70a part.
 */
#define GMAC3_VERSION_CORE(x)           ((x) & 0xff)
#define GMAC3_VERSION_USER(x)           (((x) >> 8) & 0xff)

/* MAC_CONFIG */
#define GMAC3_CONFIG_RE                 (1 << 2)    /* receiver enable  */
#define GMAC3_CONFIG_TE                 (1 << 3)    /* transmitter on   */
#define GMAC3_CONFIG_ACS                (1 << 7)    /* strip pad/fcs    */
#define GMAC3_CONFIG_DM                 (1 << 11)   /* full duplex      */
#define GMAC3_CONFIG_FES                (1 << 14)   /* 100Mbit          */
#define GMAC3_CONFIG_PS                 (1 << 15)   /* port select: MII */
#define GMAC3_CONFIG_JE                 (1 << 20)   /* jumbo enable     */
#define GMAC3_CONFIG_JD                 (1 << 22)   /* jabber disable   */
#define GMAC3_CONFIG_WD                 (1 << 23)   /* watchdog disable */
#define GMAC3_CONFIG_CST                (1 << 25)   /* strip fcs (type) */

/* MAC_PKT_FILTER */
#define GMAC3_FILTER_PR                 (1 << 0)    /* promiscuous       */
#define GMAC3_FILTER_PM                 (1 << 4)    /* all multicast     */

/* MAC_INT_MASK: the PMT and timestamp sources this driver never uses */
#define GMAC3_MAC_INT_MASK_ALL          0x0000060f

/* MDIO_ADDR */
#define GMAC3_MDIO_BUSY                 (1 << 0)
#define GMAC3_MDIO_WRITE                (1 << 1)
#define GMAC3_MDIO_CR_SHIFT             2           /* csr clock range   */
#define GMAC3_MDIO_REG_SHIFT            6
#define GMAC3_MDIO_ADDR_SHIFT           11

#define GMAC3_MDIO_DATA_MASK            0xffff

/* How long to wait on the MDIO bus before calling it dead, in microseconds */
#define GMAC3_MDIO_TIMEOUT              100000

/* MMC counter blocks - only ever masked off here */
#define GMAC3_MMC_RX_INT_MASK           (GMAC3_MAC_BASE + 0x010c)
#define GMAC3_MMC_TX_INT_MASK           (GMAC3_MAC_BASE + 0x0110)
#define GMAC3_MMC_RX_IPC_INT_MASK       (GMAC3_MAC_BASE + 0x0200)

/* DMA block */
#define GMAC3_DMA_BUS_MODE              (GMAC3_DMA_BASE + 0x0000)
#define GMAC3_DMA_TX_POLL               (GMAC3_DMA_BASE + 0x0004)
#define GMAC3_DMA_RX_POLL               (GMAC3_DMA_BASE + 0x0008)
#define GMAC3_DMA_RXDESC_LIST           (GMAC3_DMA_BASE + 0x000c)
#define GMAC3_DMA_TXDESC_LIST           (GMAC3_DMA_BASE + 0x0010)
#define GMAC3_DMA_STATUS                (GMAC3_DMA_BASE + 0x0014)
#define GMAC3_DMA_OPMODE                (GMAC3_DMA_BASE + 0x0018)
#define GMAC3_DMA_INT_ENABLE            (GMAC3_DMA_BASE + 0x001c)

#define GMAC3_DMA_BUS_SWR               (1 << 0)    /* software reset */
#define GMAC3_DMA_BUS_ATDS              (1 << 7)    /* 32-byte descriptors */
#define GMAC3_DMA_BUS_PBL_SHIFT         8
#define GMAC3_DMA_BUS_FB                (1 << 16)   /* fixed bursts   */
#define GMAC3_DMA_BUS_AAL               (1 << 25)   /* aligned bursts */

#define GMAC3_DMA_OP_SR                 (1 << 1)    /* start receive  */
#define GMAC3_DMA_OP_OSF                (1 << 2)
#define GMAC3_DMA_OP_ST                 (1 << 13)   /* start transmit */
#define GMAC3_DMA_OP_FTF                (1 << 20)   /* flush tx fifo  */
#define GMAC3_DMA_OP_TSF                (1 << 21)   /* tx store and forward */
#define GMAC3_DMA_OP_RSF                (1 << 25)   /* rx store and forward */
/*
 * Without store and forward the engines move a frame on once this much of
 * it is in the fifo: the threshold fields at zero mean 64 bytes both ways.
 */

#define GMAC3_DMA_INT_TIE               (1 << 0)
#define GMAC3_DMA_INT_TUE               (1 << 2)
#define GMAC3_DMA_INT_RIE               (1 << 6)
#define GMAC3_DMA_INT_RUE               (1 << 7)
#define GMAC3_DMA_INT_FBEE              (1 << 13)
#define GMAC3_DMA_INT_AIE               (1 << 15)
#define GMAC3_DMA_INT_NIE               (1 << 16)

/* Nonzero process states include suspended engines; only zero is stopped. */
#define GMAC3_DMA_STAT_RS_MASK          (7UL << 17)
#define GMAC3_DMA_STAT_TS_MASK          (7UL << 20)
#define GMAC3_DMA_STAT_TI               (1 << 0)
#define GMAC3_DMA_STAT_TPS              (1 << 1)
#define GMAC3_DMA_STAT_TBU              (1 << 2)
#define GMAC3_DMA_STAT_RI               (1 << 6)
#define GMAC3_DMA_STAT_RBU              (1 << 7)
#define GMAC3_DMA_STAT_RPS              (1 << 8)
#define GMAC3_DMA_STAT_FBE              (1 << 13)
#define GMAC3_DMA_STAT_AIS              (1 << 15)
#define GMAC3_DMA_STAT_NIS              (1 << 16)
/* The causes the driver enables and acts on */
#define GMAC3_DMA_STAT_CAUSES           (GMAC3_DMA_STAT_TI | GMAC3_DMA_STAT_TBU | \
                                         GMAC3_DMA_STAT_RI | GMAC3_DMA_STAT_RBU | \
                                         GMAC3_DMA_STAT_FBE)

/*
 * One descriptor, both rings: the 32-byte form (ATDS) of the enhanced
 * layout, of which only the first four words are used here; the rest
 * carries timestamps. Status and control share des0 on transmit, and
 * the engine writes status back over it when it is done.
 */
struct gmac3_desc
{
    ULONG               des0;
    ULONG               des1;
    ULONG               des2;           /* buffer                    */
    ULONG               des3;           /* next descriptor (chained) */
    ULONG               des4;
    ULONG               des5;
    ULONG               des6;
    ULONG               des7;
};

/*
 * The engine's DMA is not coherent with the CPU caches on the boards this
 * runs on, so every descriptor gets a cache line of its own: the CPU
 * cleans a line after writing it and invalidates one before reading what
 * the engine wrote back, and with two descriptors per line those
 * operations would clobber the neighbour. The rings are chained, each
 * descriptor naming the next, so the engine needs no skip length to step
 * over the padding.
 */
#define GMAC3_DESC_STRIDE               64
#define GMAC3_TXD(unit, i)  ((volatile struct gmac3_desc *)((UBYTE *)(unit)->dwu_TXDesc + (i) * GMAC3_DESC_STRIDE))
#define GMAC3_RXD(unit, i)  ((volatile struct gmac3_desc *)((UBYTE *)(unit)->dwu_RXDesc + (i) * GMAC3_DESC_STRIDE))

/* Transmit, as prepared */
#define GMAC3_TDES0_OWN                 (1UL << 31)
#define GMAC3_TDES0_IC                  (1UL << 30)
#define GMAC3_TDES0_LS                  (1UL << 29)
#define GMAC3_TDES0_FS                  (1UL << 28)
#define GMAC3_TDES0_TCH                 (1UL << 20) /* des3 is the next */
#define GMAC3_TDES1_B1L_MASK            0x1fff
/* Transmit, as written back */
#define GMAC3_TDES0_ES                  (1UL << 15)

/* Receive, as prepared */
#define GMAC3_RDES0_OWN                 (1UL << 31)
#define GMAC3_RDES1_RCH                 (1UL << 14) /* des3 is the next */
#define GMAC3_RDES1_B1L_MASK            0x1fff
/* Receive, as written back */
#define GMAC3_RDES0_FL_SHIFT            16          /* frame length, fcs included */
#define GMAC3_RDES0_FL_MASK             0x3fff
#define GMAC3_RDES0_ES                  (1UL << 15)
#define GMAC3_RDES0_FS                  (1UL << 9)
#define GMAC3_RDES0_LS                  (1UL << 8)

/* Keep the standard MTU on 3.x, whose FIFO depth cannot be probed. */
#define GMAC3_MAX_MTU                   ETH_MTU

/*
 * Ring geometry. A buffer holds one whole frame. The rings and their
 * buffers come from memory the platform's on-chip DMA can reach
 * (MEMF_CHIP); on the ESP32-P4 that is the internal SRAM, which is why
 * the rings are smaller than dwmac's.
 */
#define GMAC3_TXDESC                    16
#define GMAC3_RXDESC                    16
#define GMAC3_DMA_MEMF                  (MEMF_CHIP | MEMF_PUBLIC | MEMF_CLEAR)

#endif /* DWMAC_GMAC3_REGS_H */
