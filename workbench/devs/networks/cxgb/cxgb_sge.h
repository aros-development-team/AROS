#ifndef CXGB_AROS_SGE_H
#define CXGB_AROS_SGE_H
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver: the queue engine.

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
#include <cxgb_include.h>

#define CXGB_RSPQ_SIZE      1024
#define CXGB_RING_MAX       1024    /* entries of a free list or the send queue; halved while memory is short */
#define CXGB_RING_MIN       256
#define CXGB_FL_BUF         2048    /* small receive buffers */
#define CXGB_JFL_BUF_MAX    9216    /* large receive buffers: one whole jumbo frame each */
#define CXGB_CTRLQ_SIZE     256
#define CXGB_MAX_FRAME      9600

/* What a queue set is given, from its port's MTU and the memory there is */
struct cxgb_qset_sizes {
    unsigned fl_size;           /* small receive buffers */
    unsigned jfl_size;          /* large receive buffers; 0: no such list */
    unsigned jfl_buf;           /* bytes in each */
    unsigned txq_size;          /* send descriptors */
    unsigned tx_buf;            /* bytes of the send buffer of each */
};

struct cxgb_tx_desc {
    uint64_t flit[TX_DESC_FLITS];
};

struct cxgb_rx_desc {
    uint32_t addr_lo;
    uint32_t len_gen;
    uint32_t gen2;
    uint32_t addr_hi;
} __attribute__((packed));

struct cxgb_rsp_desc {
    struct rss_header rss_hdr;
    uint32_t flags;
    uint32_t len_cq;
    uint8_t  imm_data[47];
    uint8_t  intr_gen;
} __attribute__((packed));

struct cxgb_fl {
    struct cxgb_rx_desc *desc;
    uint64_t desc_bus;
    uint8_t *pool;              /* size * buf_size bytes; slot n always holds buffer n */
    uint64_t pool_bus;
    unsigned size, buf_size, pidx, cidx, gen, credits, db_pending, cntxt_id;
};

struct cxgb_txq {
    struct cxgb_tx_desc *desc;
    uint64_t desc_bus;
    uint8_t *pool;              /* one send buffer per descriptor (Ethernet queue only) */
    uint64_t pool_bus;
    unsigned size, pidx, gen, in_use, unacked, cntxt_id, token;
    unsigned long sent, full;
};

struct cxgb_qset {
    struct adapter *adap;
    struct port_info *port;
    unsigned id;
    struct cxgb_rsp_desc *rsp;
    uint64_t rsp_bus;
    unsigned rsp_size, rsp_cidx, rsp_gen, rsp_credits, holdoff;
    struct cxgb_fl fl[2];
    struct cxgb_txq eth, ctrl;
    unsigned tx_buf;            /* bytes of each send buffer of eth */
    uint8_t *frame;             /* a frame that spans several buffers is put together here */
    unsigned frame_len;
    unsigned long responses, rx_frames, rx_dropped, rx_other;
};

/* Given by the OS side */
void *cxgb_os_dma_alloc(struct adapter *adap, unsigned long size, uint64_t *bus);
void cxgb_os_dma_free(struct adapter *adap, void *mem, unsigned long size);
void *cxgb_os_alloc(unsigned long size);
void cxgb_os_free(void *mem, unsigned long size);

typedef void (*cxgb_rx_fn)(void *ctx, int port, const uint8_t *frame, unsigned len);

int cxgb_sge_alloc_qset(struct adapter *adap, struct cxgb_qset *qs, unsigned id, struct port_info *port, int irq_vec_idx,
                        const struct cxgb_qset_sizes *sizes);
void cxgb_sge_free_qset(struct cxgb_qset *qs);
void cxgb_sge_start(struct adapter *adap);
void cxgb_sge_stop(struct adapter *adap);
int cxgb_sge_tx(struct cxgb_qset *qs, const uint8_t *frame, unsigned len);
uint8_t *cxgb_sge_tx_buffer(struct cxgb_qset *qs);
int cxgb_sge_tx_space(struct cxgb_qset *qs);
int cxgb_sge_ctrl_tx(struct cxgb_qset *qs, const void *wr, unsigned len);
int cxgb_sge_poll(struct cxgb_qset *qs, int budget, const uint8_t rxpkt_map[8], cxgb_rx_fn fn, void *ctx);

#endif
