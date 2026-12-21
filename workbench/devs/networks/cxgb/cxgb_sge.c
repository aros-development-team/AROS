/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver: the queue engine (SGE).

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
#include <cxgb_sge.h>

#define WR_LEN_BYTES    (WR_FLITS * 8)
#define PIO_LEN         (WR_LEN_BYTES - sizeof(struct cpl_tx_pkt_lso))
#define wmb()           __sync_synchronize()
#define rmb()           __sync_synchronize()

static inline void set_wr_hdr(struct cxgb_tx_desc *d, uint32_t wr_hi, uint32_t wr_lo)
{
    /* both halves already big endian; the hardware reads them hi first */
    d->flit[0] = (uint64_t)wr_hi | ((uint64_t)wr_lo << 32);
}

static inline void wr_gen2(struct cxgb_tx_desc *d, unsigned gen)
{
#if SGE_NUM_GENBITS == 2
    d->flit[TX_DESC_FLITS - 1] = __builtin_bswap64((uint64_t)gen);
#endif
}

static void refill_fl(struct adapter *adap, struct cxgb_fl *q, unsigned n, int ring)
{
    while (n--)
    {
        struct cxgb_rx_desc *d = &q->desc[q->pidx];
        uint64_t bus = q->pool_bus + (uint64_t)q->pidx * q->buf_size;

        d->addr_lo = htobe32((uint32_t)bus);
        d->addr_hi = htobe32((uint32_t)(bus >> 32));
        d->len_gen = htobe32(V_FLD_GEN1(q->gen));
        d->gen2 = htobe32(V_FLD_GEN2(q->gen));
        if (++q->pidx == q->size)
        {
            q->pidx = 0;
            q->gen ^= 1;
        }
        q->credits++;
        q->db_pending++;
    }
    if (q->db_pending >= 32 || (ring && q->db_pending))
    {
        q->db_pending = 0;
        wmb();
        t3_write_reg(adap, A_SG_KDOORBELL, V_EGRCNTX(q->cntxt_id));
    }
}

static int alloc_fl(struct adapter *adap, struct cxgb_fl *q, unsigned size, unsigned buf_size, unsigned cntxt_id)
{
    q->size = size;
    q->buf_size = buf_size;
    q->cntxt_id = cntxt_id;
    q->gen = 1;
    q->desc = cxgb_os_dma_alloc(adap, size * sizeof(struct cxgb_rx_desc), &q->desc_bus);
    q->pool = cxgb_os_dma_alloc(adap, (unsigned long)size * buf_size, &q->pool_bus);
    return (q->desc && q->pool) ? 0 : -ENOMEM;
}

static int alloc_txq(struct adapter *adap, struct cxgb_txq *q, unsigned size, unsigned buf_size, unsigned cntxt_id,
                     unsigned token)
{
    q->size = size;
    q->cntxt_id = cntxt_id;
    q->token = token;
    q->gen = 1;
    q->desc = cxgb_os_dma_alloc(adap, size * sizeof(struct cxgb_tx_desc), &q->desc_bus);
    if (!q->desc)
        return -ENOMEM;
    if (buf_size)
    {
        q->pool = cxgb_os_dma_alloc(adap, (unsigned long)size * buf_size, &q->pool_bus);
        if (!q->pool)
            return -ENOMEM;
    }
    return 0;
}

void cxgb_sge_free_qset(struct cxgb_qset *qs)
{
    struct adapter *adap = qs->adap;
    int i;

    if (!adap)
        return;
    if (qs->rsp)
        cxgb_os_dma_free(adap, qs->rsp, qs->rsp_size * sizeof(struct cxgb_rsp_desc));
    for (i = 0; i < 2; i++)
    {
        struct cxgb_fl *q = &qs->fl[i];

        if (q->desc)
            cxgb_os_dma_free(adap, q->desc, q->size * sizeof(struct cxgb_rx_desc));
        if (q->pool)
            cxgb_os_dma_free(adap, q->pool, (unsigned long)q->size * q->buf_size);
    }
    if (qs->eth.desc)
        cxgb_os_dma_free(adap, qs->eth.desc, qs->eth.size * sizeof(struct cxgb_tx_desc));
    if (qs->eth.pool)
        cxgb_os_dma_free(adap, qs->eth.pool, (unsigned long)qs->eth.size * qs->tx_buf);
    if (qs->ctrl.desc)
        cxgb_os_dma_free(adap, qs->ctrl.desc, qs->ctrl.size * sizeof(struct cxgb_tx_desc));
    if (qs->frame)
        cxgb_os_free(qs->frame, CXGB_MAX_FRAME);
    memset(qs, 0, sizeof(*qs));
}

/*
    Sets up queue set 'id' for 'port'. irq_vec_idx as in the reference: -1 = one interrupt for all queues
    (the pin on rev > 0), 0 = the queue raises its own (MSI, or the pin on rev 0), n + 1 = MSI-X vector of
    queue set n. Without a list of large buffers (sizes->jfl_size 0) the port's MTU must fit CXGB_FL_BUF.
*/
int cxgb_sge_alloc_qset(struct adapter *adap, struct cxgb_qset *qs, unsigned id, struct port_info *port, int irq_vec_idx,
                        const struct cxgb_qset_sizes *sizes)
{
    int ret;

    memset(qs, 0, sizeof(*qs));
    qs->adap = adap;
    qs->port = port;
    qs->id = id;
    qs->rsp_size = CXGB_RSPQ_SIZE;
    qs->tx_buf = sizes->tx_buf;
    qs->rsp_gen = 1;
    qs->holdoff = 50;           /* 5 us, in the chip's 0.1 us units */

    ret = -ENOMEM;
    qs->rsp = cxgb_os_dma_alloc(adap, qs->rsp_size * sizeof(struct cxgb_rsp_desc), &qs->rsp_bus);
    qs->frame = cxgb_os_alloc(CXGB_MAX_FRAME);
    if (!qs->rsp || !qs->frame ||
        alloc_fl(adap, &qs->fl[0], sizes->fl_size, CXGB_FL_BUF, 2 * id) ||
        (sizes->jfl_size && alloc_fl(adap, &qs->fl[1], sizes->jfl_size, sizes->jfl_buf, 2 * id + 1)) ||
        alloc_txq(adap, &qs->eth, sizes->txq_size, sizes->tx_buf, FW_TUNNEL_SGEEC_START + id, FW_TUNNEL_TID_START + id) ||
        alloc_txq(adap, &qs->ctrl, CXGB_CTRLQ_SIZE, 0, FW_CTRL_SGEEC_START + id, FW_CTRL_TID_START + id))
        goto fail;

    ret = t3_sge_init_rspcntxt(adap, id, irq_vec_idx, qs->rsp_bus, qs->rsp_size, qs->fl[0].buf_size, 1, 0);
    if (!ret)
        ret = t3_sge_init_flcntxt(adap, qs->fl[0].cntxt_id, 0, qs->fl[0].desc_bus, qs->fl[0].size,
                                  qs->fl[0].buf_size, 0, 1, 0);
    if (!ret && qs->fl[1].size)
        ret = t3_sge_init_flcntxt(adap, qs->fl[1].cntxt_id, 0, qs->fl[1].desc_bus, qs->fl[1].size,
                                  qs->fl[1].buf_size, 0, 1, 0);
    if (!ret)
        ret = t3_sge_init_ecntxt(adap, qs->eth.cntxt_id, 0, SGE_CNTXT_ETH, id, qs->eth.desc_bus, qs->eth.size,
                                 qs->eth.token, 1, 0);
    if (!ret)
        ret = t3_sge_init_ecntxt(adap, qs->ctrl.cntxt_id, 0, SGE_CNTXT_CTRL, id, qs->ctrl.desc_bus, qs->ctrl.size,
                                 qs->ctrl.token, 1, 0);
    if (ret)
        goto fail;

    refill_fl(adap, &qs->fl[0], qs->fl[0].size, 1);
    if (qs->fl[1].size)
        refill_fl(adap, &qs->fl[1], qs->fl[1].size, 1);
    t3_write_reg(adap, A_SG_RSPQ_CREDIT_RETURN, V_RSPQ(id) | V_CREDITS(qs->rsp_size - 1));
    t3_write_reg(adap, A_SG_GTS, V_RSPQ(id) | V_NEWTIMER(qs->holdoff));
    return 0;

fail:
    cxgb_sge_free_qset(qs);
    return ret;
}

void cxgb_sge_start(struct adapter *adap)
{
    t3_set_reg_field(adap, A_SG_CONTROL, F_GLOBALENABLE, F_GLOBALENABLE);
}

void cxgb_sge_stop(struct adapter *adap)
{
    t3_set_reg_field(adap, A_SG_CONTROL, F_GLOBALENABLE, 0);
}

/* Sends one Ethernet frame (no FCS). Returns 0, or -ENOSPC when the queue is full, -EINVAL for a bad length. */
int cxgb_sge_tx(struct cxgb_qset *qs, const uint8_t *frame, unsigned len)
{
    struct cxgb_txq *q = &qs->eth;
    struct cxgb_tx_desc *d;
    struct cpl_tx_pkt *cpl;
    unsigned mlen = len < 60 ? 60 : len, gen, compl, flits;
    uint32_t cntrl;

    if (len < 14 || mlen > qs->tx_buf)
        return -EINVAL;
    if (__atomic_load_n(&q->in_use, __ATOMIC_SEQ_CST) >= q->size - 1)
    {
        q->full++;
        return -ENOSPC;
    }
    d = &q->desc[q->pidx];
    gen = q->gen;
    __atomic_add_fetch(&q->in_use, 1, __ATOMIC_SEQ_CST);
    q->unacked++;
    compl = (q->unacked & 32) << (S_WR_COMPL - 5);
    q->unacked &= 31;

    cpl = (struct cpl_tx_pkt *)d;
    cntrl = V_TXPKT_INTF(qs->port->txpkt_intf) | V_TXPKT_OPCODE(CPL_TX_PKT) | F_TXPKT_IPCSUM_DIS | F_TXPKT_L4CSUM_DIS;
    cpl->cntrl = htonl(cntrl);
    cpl->len = htonl(mlen | 0x80000000);

    if (mlen <= PIO_LEN)
    {
        uint8_t *dst = (uint8_t *)&d->flit[2];

        memcpy(dst, frame, len);
        if (len < mlen)
            memset(dst + len, 0, mlen - len);
        flits = (mlen + 7) / 8 + 2;
        set_wr_hdr(d, htonl(V_WR_BCNTLFLT(mlen & 7) | V_WR_OP(FW_WROPCODE_TUNNEL_TX_PKT) | F_WR_SOP | F_WR_EOP | compl),
                   htonl(V_WR_LEN(flits) | V_WR_GEN(gen) | V_WR_TID(q->token)));
    }
    else
    {
        uint8_t *buf = q->pool + (unsigned long)q->pidx * qs->tx_buf;
        uint64_t bus = q->pool_bus + (uint64_t)q->pidx * qs->tx_buf;
        struct sg_ent *sg = (struct sg_ent *)&d->flit[2];

        if (frame != buf)
            memcpy(buf, frame, len);
        sg->len[0] = htobe32(mlen);
        sg->len[1] = 0;
        sg->addr[0] = __builtin_bswap64(bus);
        /* one segment: 2 flits of header, 2 flits of list */
        set_wr_hdr(d, htonl(F_WR_SOP | F_WR_EOP | V_WR_DATATYPE(1) | V_WR_SGLSFLT(2) |
                            V_WR_OP(FW_WROPCODE_TUNNEL_TX_PKT) | compl),
                   htonl(V_WR_LEN(4) | V_WR_GEN(gen) | V_WR_TID(q->token)));
    }
    wmb();
    wr_gen2(d, gen);
    if (++q->pidx == q->size)
    {
        q->pidx = 0;
        q->gen ^= 1;
    }
    wmb();
    t3_write_reg(qs->adap, A_SG_KDOORBELL, F_SELEGRCNTX | V_EGRCNTX(q->cntxt_id));
    q->sent++;
    return 0;
}

/* Sends one management work request (at most one descriptor); 'wr' starts with a work_request_hdr whose wr_hi is set */
int cxgb_sge_ctrl_tx(struct cxgb_qset *qs, const void *wr, unsigned len)
{
    struct cxgb_txq *q = &qs->ctrl;
    const struct work_request_hdr *from = wr;
    struct cxgb_tx_desc *d;

    if (len < sizeof(*from) || len > WR_LEN_BYTES)
        return -EINVAL;
    if (__atomic_load_n(&q->in_use, __ATOMIC_SEQ_CST) >= q->size - 1)
        return -ENOSPC;
    d = &q->desc[q->pidx];
    memcpy(&d->flit[1], from + 1, len - sizeof(*from));
    set_wr_hdr(d, from->wrh_hi | htonl(F_WR_SOP | F_WR_EOP | V_WR_BCNTLFLT(len & 7)),
               htonl(V_WR_TID(q->token) | V_WR_GEN(q->gen) | V_WR_LEN((len + 7) / 8)));
    wmb();
    wr_gen2(d, q->gen);
    __atomic_add_fetch(&q->in_use, 1, __ATOMIC_SEQ_CST);
    if (++q->pidx == q->size)
    {
        q->pidx = 0;
        q->gen ^= 1;
    }
    wmb();
    t3_write_reg(qs->adap, A_SG_KDOORBELL, F_SELEGRCNTX | V_EGRCNTX(q->cntxt_id));
    return 0;
}

/* The sender adds to in_use from another context, possibly another CPU */
static void return_credits(struct cxgb_txq *q, unsigned credits)
{
    unsigned old = __atomic_load_n(&q->in_use, __ATOMIC_SEQ_CST), new;

    do
    {
        new = credits > old ? 0 : old - credits;
    } while (!__atomic_compare_exchange_n(&q->in_use, &old, new, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}

/* Where the next frame to send can be built; hand the same pointer to cxgb_sge_tx() to save a copy */
uint8_t *cxgb_sge_tx_buffer(struct cxgb_qset *qs)
{
    return qs->eth.pool + (unsigned long)qs->eth.pidx * qs->tx_buf;
}

int cxgb_sge_tx_space(struct cxgb_qset *qs)
{
    return __atomic_load_n(&qs->eth.in_use, __ATOMIC_SEQ_CST) < qs->eth.size - 1;
}

static void rx_deliver(struct cxgb_qset *qs, const uint8_t *data, unsigned len, unsigned pad,
                       const uint8_t rxpkt_map[8], cxgb_rx_fn fn, void *ctx)
{
    const struct cpl_rx_pkt *cpl = (const struct cpl_rx_pkt *)(data + pad);
    unsigned hdr = pad + sizeof(*cpl);

    if (len <= hdr + 14)
    {
        qs->rx_dropped++;
        return;
    }
    qs->rx_frames++;
    if (fn)
        fn(ctx, rxpkt_map[cpl->iff & 7], data + hdr, len - hdr);
}

/*
    Handles up to 'budget' responses, then tells the chip how far we got. Returns the number handled.
    Received Ethernet frames go to fn(ctx, port, frame, len); the frame memory is only valid during the call.
*/
int cxgb_sge_poll(struct cxgb_qset *qs, int budget, const uint8_t rxpkt_map[8], cxgb_rx_fn fn, void *ctx)
{
    struct adapter *adap = qs->adap;
    int done = 0;

    while (done < budget)
    {
        struct cxgb_rsp_desc *r = &qs->rsp[qs->rsp_cidx];
        uint32_t flags, len_cq, credits;
        int eth;

        if ((r->intr_gen & F_RSPD_GEN2) != qs->rsp_gen)
            break;
        rmb();
        flags = ntohl(r->flags);
        len_cq = ntohl(r->len_cq);
        eth = (r->rss_hdr.opcode == CPL_RX_PKT);

        if (flags & F_RSPD_ASYNC_NOTIF)
            qs->rx_other++;
        else if (flags & F_RSPD_IMM_DATA_VALID)
        {
            if (eth)
            {
                const struct cpl_rx_pkt *cpl = (const struct cpl_rx_pkt *)r->imm_data;
                unsigned len = sizeof(*cpl) + ntohs(cpl->len);

                if (len <= sizeof(r->imm_data))
                    rx_deliver(qs, r->imm_data, len, 0, rxpkt_map, fn, ctx);
                else
                    qs->rx_dropped++;
            }
            else
                qs->rx_other++;
        }
        else if (len_cq && (len_cq & F_RSPD_FLQ) && !qs->fl[1].size)
            qs->rx_dropped++;
        else if (len_cq)
        {
            struct cxgb_fl *fl = (len_cq & F_RSPD_FLQ) ? &qs->fl[1] : &qs->fl[0];
            const uint8_t *buf = fl->pool + (unsigned long)fl->cidx * fl->buf_size;
            unsigned len = G_RSPD_LEN(len_cq);
            unsigned sopeop = G_RSPD_SOP_EOP(flags);
            int sop = sopeop & (F_RSPD_SOP >> S_RSPD_EOP), eop = sopeop & (F_RSPD_EOP >> S_RSPD_EOP);

            if (len > fl->buf_size)
                len = fl->buf_size;
            if (sop && eop)
            {
                if (eth)
                    rx_deliver(qs, buf, len, 2, rxpkt_map, fn, ctx);
                else
                    qs->rx_other++;
                qs->frame_len = 0;
            }
            else
            {
                if (sop)
                    qs->frame_len = 0;
                if (qs->frame_len + len <= CXGB_MAX_FRAME)
                {
                    memcpy(qs->frame + qs->frame_len, buf, len);
                    qs->frame_len += len;
                }
                else
                    qs->frame_len = CXGB_MAX_FRAME + 1;
                if (eop)
                {
                    if (eth && qs->frame_len <= CXGB_MAX_FRAME)
                        rx_deliver(qs, qs->frame, qs->frame_len, 2, rxpkt_map, fn, ctx);
                    else
                        qs->rx_dropped++;
                    qs->frame_len = 0;
                }
            }
            fl->credits--;
            if (++fl->cidx == fl->size)
                fl->cidx = 0;
            refill_fl(adap, fl, 1, 0);
        }

        credits = G_RSPD_TXQ0_CR(flags);
        if (credits)
            return_credits(&qs->eth, credits);
        credits = G_RSPD_TXQ2_CR(flags);
        if (credits)
            return_credits(&qs->ctrl, credits);

        if (++qs->rsp_cidx == qs->rsp_size)
        {
            qs->rsp_cidx = 0;
            qs->rsp_gen ^= 1;
        }
        if (++qs->rsp_credits >= 64)
        {
            t3_write_reg(adap, A_SG_RSPQ_CREDIT_RETURN, V_RSPQ(qs->id) | V_CREDITS(qs->rsp_credits));
            qs->rsp_credits = 0;
        }
        qs->responses++;
        done++;
    }
    if (done)
    {
        refill_fl(adap, &qs->fl[0], 0, 1);
        if (qs->fl[1].size)
            refill_fl(adap, &qs->fl[1], 0, 1);
    }
    /* Always, as the reference does: this is also what lets the queue interrupt again */
    t3_write_reg(adap, A_SG_GTS, V_RSPQ(qs->id) | V_NEWTIMER(qs->holdoff) | V_NEWINDEX(qs->rsp_cidx));
    return done;
}
