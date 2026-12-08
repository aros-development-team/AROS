#ifndef _CXGB_OSDEP_H_
#define _CXGB_OSDEP_H_
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver: what the hardware layer (common/) expects from the system.

    Parts follow FreeBSD's sys/dev/cxgb (cxgb_osdep.h, cxgb_adapter.h, cxgb_sge.c):

    SPDX-License-Identifier: BSD-2-Clause
    Copyright (c) 2007-2009, Chelsio Inc.
    All rights reserved.

    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions are met:

     1. Redistributions of source code must retain the above copyright notice,
        this list of conditions and the following disclaimer.

     2. Neither the name of the Chelsio Corporation nor the names of its
        contributors may be used to endorse or promote products derived from
        this software without specific prior written permission.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
    AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
    IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
    ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
    LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
    CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
    SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
    INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
    CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
    ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
    POSSIBILITY OF SUCH DAMAGE.
*/
#include <exec/types.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <errno.h>

typedef struct adapter adapter_t;
typedef struct port_info pinfo_t;
struct sge_rspq;
struct mbuf;

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint8_t  __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef uint8_t  __be8;
typedef uint16_t __be16;
typedef uint32_t __be32;
typedef uint64_t __be64;
typedef uint32_t __le32;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef uint32_t uint;
typedef unsigned char u_char;
typedef unsigned int  u_int;
typedef unsigned long u_long;
typedef unsigned short u_short;
typedef char *caddr_t;

enum {
    TP_TMR_RES = 200,       /* TP timer resolution in usec */
    MAX_NPORTS = 4,         /* max # of ports */
    TP_SRAM_OFFSET = 4096,  /* TP SRAM content offset in eeprom */
    TP_SRAM_LEN = 2112,     /* TP SRAM content offset in eeprom */
};

struct t3_mbuf_hdr {
    struct mbuf *mh_head;
    struct mbuf *mh_tail;
};

#define ETHER_ADDR_LEN  6
#define CACHE_LINE_SIZE 64
#define __aligned(x)    __attribute__((aligned(x)))
#ifndef __unused
#define __unused        __attribute__((unused))
#endif
#define __predict_false(x) __builtin_expect(!!(x), 0)
#define __predict_true(x)  __builtin_expect(!!(x), 1)
#define __devinit
#define prefetch(x)     __builtin_prefetch(x)
#define PRIV_SUPPORTED

void cxgb_os_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void cxgb_os_udelay(unsigned long usec);

#define CH_ERR(adap, fmt, ...)   cxgb_os_log(fmt, ##__VA_ARGS__)
#define CH_WARN(adap, fmt, ...)  cxgb_os_log(fmt, ##__VA_ARGS__)
#define CH_ALERT(adap, fmt, ...) cxgb_os_log(fmt, ##__VA_ARGS__)
#define DBG(...)
#define PANIC_IF(exp)   do { if (exp) cxgb_os_log("BUG: %s\n", #exp); } while (0)
#define WARN_ON(c)      do { if (c) cxgb_os_log("warning at %s:%d\n", __FILE__, __LINE__); } while (0)
#undef KASSERT
#define KASSERT(c, m)   do { } while (0)
#define panic(...)      cxgb_os_log(__VA_ARGS__)

#define udelay(x)       cxgb_os_udelay(x)
#define DELAY(x)        cxgb_os_udelay(x)
#define msleep(x)       cxgb_os_udelay((unsigned long)(x) * 1000)
#define t3_os_sleep(x)  cxgb_os_udelay((unsigned long)(x) * 1000)
#define mdelay(x)       cxgb_os_udelay((unsigned long)(x) * 1000)

#define ARRAY_SIZE(x)   (sizeof(x) / sizeof((x)[0]))
#ifndef min
#define min(a, b)       ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b)       ((a) > (b) ? (a) : (b))
#endif
#define max_t(type, a, b) ((type)(a) > (type)(b) ? (type)(a) : (type)(b))
#define min_t(type, a, b) ((type)(a) < (type)(b) ? (type)(a) : (type)(b))
#define fls(x)          ((x) ? 32 - __builtin_clz((unsigned int)(x)) : 0)
#define simple_strtoul(...) strtoul(__VA_ARGS__)

/* x86: little endian */
#define bswap32(x)      __builtin_bswap32(x)
#define bswap16(x)      __builtin_bswap16(x)
#define swab32(x)       __builtin_bswap32(x)
#define htobe32(x)      __builtin_bswap32(x)
#define be32toh(x)      __builtin_bswap32(x)
#define htobe16(x)      __builtin_bswap16(x)
#define be16toh(x)      __builtin_bswap16(x)
#define htole32(x)      (x)
#define le32toh(x)      (x)
#define le16toh(x)      (x)
#define cpu_to_be32(x)  htobe32(x)
#define be32_to_cpu(x)  be32toh(x)
#define cpu_to_be16(x)  htobe16(x)
#define be16_to_cpu(x)  be16toh(x)
#define le32_to_cpu(x)  (x)
#define le16_to_cpu(x)  (x)
#define cpu_to_le32(x)  (x)
#ifndef htonl
#define htonl(x)        htobe32(x)
#define ntohl(x)        be32toh(x)
#define htons(x)        htobe16(x)
#define ntohs(x)        be16toh(x)
#endif

#define test_and_clear_bit(bit, p) ({ int __o = (*(p) >> (bit)) & 1; *(p) &= ~(1 << (bit)); __o; })
#define smp_mb()        __sync_synchronize()

/* MII register and bit names (IEEE 802.3 clause 22) */
#define MII_BMCR        0x00
#define MII_BMSR        0x01
#define MII_PHYSID1     0x02
#define MII_PHYSID2     0x03
#define MII_ADVERTISE   0x04
#define MII_LPA         0x05
#define MII_CTRL1000    0x09
#define MII_STAT1000    0x0a
#define BMCR_RESET      0x8000
#define BMCR_LOOPBACK   0x4000
#define BMCR_SPEED100   0x2000
#define BMCR_ANENABLE   0x1000
#define BMCR_PDOWN      0x0800
#define BMCR_ISOLATE    0x0400
#define BMCR_ANRESTART  0x0200
#define BMCR_FULLDPLX   0x0100
#define BMCR_SPEED1000  0x0040
#define BMSR_LSTATUS    0x0004
#define BMSR_ANEGCOMPLETE 0x0020
#define BMSR_RFAULT     0x0010
#define ADVERTISE_CSMA          0x0001
#define ADVERTISE_10HALF        0x0020
#define ADVERTISE_1000XFULL     0x0020
#define ADVERTISE_10FULL        0x0040
#define ADVERTISE_1000XHALF     0x0040
#define ADVERTISE_100HALF       0x0080
#define ADVERTISE_1000XPAUSE    0x0080
#define ADVERTISE_100FULL       0x0100
#define ADVERTISE_1000XPSE_ASYM 0x0100
#define ADVERTISE_PAUSE_CAP     0x0400
#define ADVERTISE_PAUSE         0x0400
#define ADVERTISE_PAUSE_ASYM    0x0800
#define ADVERTISE_NPAGE         0x8000
#define ADVERTISE_1000HALF      0x0100
#define ADVERTISE_1000FULL      0x0200

/* PCI capability and register names */
#define PCI_CAP_ID_VPD          0x03
#define PCI_VPD_ADDR            2
#define PCI_VPD_ADDR_F          0x8000
#define PCI_VPD_DATA            4
#define PCI_CAP_ID_EXP          0x10
#define PCI_EXP_DEVCTL          8
#define PCI_EXP_DEVCTL_PAYLOAD  0x00e0
#define PCI_EXP_DEVCTL_READRQ   0x7000
#define PCI_EXP_LNKCTL          16
#define PCI_EXP_LNKSTA          18
#define PCI_CAP_ID_PCIX         0x07
#define PCI_X_CMD               2
#define PCIR_COMMAND            0x04

#define __LITTLE_ENDIAN_BITFIELD

/* Link capabilities, modes and settings, as in the reference's cxgb_osdep.h */
#define SUPPORTED_10baseT_Half          (1 << 0)
#define SUPPORTED_10baseT_Full          (1 << 1)
#define SUPPORTED_100baseT_Half         (1 << 2)
#define SUPPORTED_100baseT_Full         (1 << 3)
#define SUPPORTED_1000baseT_Half        (1 << 4)
#define SUPPORTED_1000baseT_Full        (1 << 5)
#define SUPPORTED_Autoneg               (1 << 6)
#define SUPPORTED_TP                    (1 << 7)
#define SUPPORTED_AUI                   (1 << 8)
#define SUPPORTED_MII                   (1 << 9)
#define SUPPORTED_FIBRE                 (1 << 10)
#define SUPPORTED_BNC                   (1 << 11)
#define SUPPORTED_10000baseT_Full       (1 << 12)
#define SUPPORTED_Pause                 (1 << 13)
#define SUPPORTED_Asym_Pause            (1 << 14)
#define ADVERTISED_10baseT_Half         (1 << 0)
#define ADVERTISED_10baseT_Full         (1 << 1)
#define ADVERTISED_100baseT_Half        (1 << 2)
#define ADVERTISED_100baseT_Full        (1 << 3)
#define ADVERTISED_1000baseT_Half       (1 << 4)
#define ADVERTISED_1000baseT_Full       (1 << 5)
#define ADVERTISED_Autoneg              (1 << 6)
#define ADVERTISED_TP                   (1 << 7)
#define ADVERTISED_AUI                  (1 << 8)
#define ADVERTISED_MII                  (1 << 9)
#define ADVERTISED_FIBRE                (1 << 10)
#define ADVERTISED_BNC                  (1 << 11)
#define ADVERTISED_10000baseT_Full      (1 << 12)
#define ADVERTISED_Pause                (1 << 13)
#define ADVERTISED_Asym_Pause           (1 << 14)
#define AUTONEG_DISABLE         0x00
#define AUTONEG_ENABLE          0x01
#define SPEED_10                10
#define SPEED_100               100
#define SPEED_1000              1000
#define SPEED_10000             10000
#define DUPLEX_HALF             0
#define DUPLEX_FULL             1

/* The one place the hardware layer walks the interface's multicast list (cxgb_xgmac.c) */
struct sockaddr_dl {
    uint8_t sdl_addr[ETHER_ADDR_LEN];
};
#define LLADDR(sdl) ((sdl)->sdl_addr)
struct port_info;
unsigned int cxgb_os_foreach_mcaddr(struct port_info *port,
                                    unsigned int (*cb)(void *, struct sockaddr_dl *, unsigned int), void *arg);
#define if_foreach_llmaddr(ifp, cb, arg) cxgb_os_foreach_mcaddr(ifp, cb, arg)

struct t3_ioq_entry {
    uint32_t ioq_cp;
    uint32_t ioq_pp;
    uint32_t ioq_alen;
    uint32_t ioq_stats;
};

#endif
