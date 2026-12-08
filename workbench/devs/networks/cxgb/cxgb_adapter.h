#ifndef _CXGB_ADAPTER_H_
#define _CXGB_ADAPTER_H_
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver: adapter and port structures of the hardware layer.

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
enum { TXQ_ETH = 0, TXQ_OFLD = 1, TXQ_CTRL = 2 };

enum {
    LF_NO = 0,
    LF_MAYBE,
    LF_YES
};

struct port_info {
    struct adapter  *adapter;
    struct port_info *ifp;         /* the port itself: what the hardware layer hands to the OS */
    int             if_flags;
    int             flags;
    const struct port_type_info *port_type;
    struct cphy     phy;
    struct cmac     mac;
    struct link_config link_config;
    uint32_t        port_id;
    uint32_t        tx_chan;
    uint32_t        txpkt_intf;
    uint32_t        first_qset;
    uint32_t        nqsets;
    int             link_fault;
    uint8_t         hw_addr[ETHER_ADDR_LEN];
};

enum {
    /* adapter flags */
    FULL_INIT_DONE  = (1 << 0),
    USING_MSI       = (1 << 1),
    USING_MSIX      = (1 << 2),
    QUEUES_BOUND    = (1 << 3),
    FW_UPTODATE     = (1 << 4),
    TPS_UPTODATE    = (1 << 5),
    CXGB_SHUTDOWN   = (1 << 6),
    TP_PARITY_INIT  = (1 << 8),
};

struct adapter {
    APTR            os;             /* the AROS side's own data */
    volatile uint8_t *regs;         /* BAR0, mapped */
    int             flags;
    uint32_t        link_width;

    /* Bookkeeping for the hardware layer */
    struct adapter_params params;
    unsigned int    slow_intr_mask;
    unsigned long   irq_stats[IRQ_NUM_STATS];

    struct mc7      pmrx;
    struct mc7      pmtx;
    struct mc7      cm;
    struct mc5      mc5;

    struct port_info port[MAX_NPORTS];
    char            fw_version[64];
    uint32_t        open_device_map;
    int             timestamp;
};

struct t3_rx_mode {
    uint32_t         idx;
    struct port_info *port;
};

int t3_os_find_pci_capability(adapter_t *adapter, int cap);
int t3_os_pci_save_state(struct adapter *adapter);
int t3_os_pci_restore_state(struct adapter *adapter);
void t3_os_link_intr(struct port_info *);
void t3_os_link_changed(adapter_t *adapter, int port_id, int link_status,
                        int speed, int duplex, int fc, int mac_was_reset);
void t3_os_phymod_changed(struct adapter *adap, int port_id);
void t3_sge_err_intr_handler(adapter_t *adapter);
void t3_os_set_hw_addr(adapter_t *adapter, int port_idx, u8 hw_addr[]);
u8 *t3_get_next_mcaddr(struct t3_rx_mode *rm);
int cxgb_os_promisc(struct port_info *port);
int cxgb_os_allmulti(struct port_info *port);
#define promisc_rx_mode(rm)  cxgb_os_promisc((rm)->port)
#define allmulti_rx_mode(rm) cxgb_os_allmulti((rm)->port)

void cxgb_os_mdio_lock(struct adapter *adapter);
void cxgb_os_mdio_unlock(struct adapter *adapter);
void cxgb_os_elmer_lock(struct adapter *adapter);
void cxgb_os_elmer_unlock(struct adapter *adapter);
uint32_t cxgb_os_pci_read(struct adapter *adapter, int reg, int width);
void cxgb_os_pci_write(struct adapter *adapter, int reg, uint32_t val, int width);

#define MDIO_LOCK(adapter)      cxgb_os_mdio_lock(adapter)
#define MDIO_UNLOCK(adapter)    cxgb_os_mdio_unlock(adapter)
#define ELMR_LOCK(adapter)      cxgb_os_elmer_lock(adapter)
#define ELMR_UNLOCK(adapter)    cxgb_os_elmer_unlock(adapter)

static inline uint32_t t3_read_reg(adapter_t *adapter, uint32_t reg_addr)
{
    return *(volatile uint32_t *)(adapter->regs + reg_addr);
}

static inline void t3_write_reg(adapter_t *adapter, uint32_t reg_addr, uint32_t val)
{
    *(volatile uint32_t *)(adapter->regs + reg_addr) = val;
}

static inline void t3_os_pci_read_config_4(adapter_t *adapter, int reg, uint32_t *val)
{
    *val = cxgb_os_pci_read(adapter, reg, 4);
}

static inline void t3_os_pci_write_config_4(adapter_t *adapter, int reg, uint32_t val)
{
    cxgb_os_pci_write(adapter, reg, val, 4);
}

static inline void t3_os_pci_read_config_2(adapter_t *adapter, int reg, uint16_t *val)
{
    *val = cxgb_os_pci_read(adapter, reg, 2);
}

static inline void t3_os_pci_write_config_2(adapter_t *adapter, int reg, uint16_t val)
{
    cxgb_os_pci_write(adapter, reg, val, 2);
}

static inline void t3_init_rx_mode(struct t3_rx_mode *rm, struct port_info *port)
{
    rm->idx = 0;
    rm->port = port;
}

static inline struct port_info *adap2pinfo(struct adapter *adap, int idx)
{
    return &adap->port[idx];
}

#endif
