/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: I2C master transport for the ESP32-P4, free of any AROS object model.
*/

/*
 * The transfer engine is independent of OOP. Like the driver under
 * arch/riscv64-sbi/hidd/dwi2c, it executes whole transactions rather than
 * exposing separate byte-level operations.
 */

#include <inttypes.h>
#include <exec/types.h>

#include "../kernel/hardware.h"
#include "p4i2c_hw.h"

#define I2C_MAX_WRITE   P4_I2C_MAX_WRITE
#define I2C_FIFO_CHUNK  30      /* bounded room for one RX command segment */
#define I2C_MAX_READ    P4_I2C_MAX_READ

/* ESP32-P4 GPIO matrix and pad control fields used by I2C. */
#define I2C_GPIO_PAD_CTRL(gpio) (0x74 + (gpio) * 4)
#define I2C_GPIO_OPEN_DRAIN    (1UL << 2)
#define I2C_GPIO_SIG_IN_SEL    (1UL << 7)
#define I2C_GPIO_IN_INV        (1UL << 6)
#define I2C_GPIO_OUT_INV       (1UL << 9)
#define I2C_GPIO_OEN_INV       (1UL << 11)
#define I2C_FILTER_SCL_EN      (1UL << 8)
#define I2C_FILTER_SDA_EN      (1UL << 9)
#define I2C_FILTER_SDA_SHIFT   4
#define I2C_FILTER_CYCLES      7UL

#define i2c_wr(off, v)  p4_w32(p->base + (off), (v))
#define i2c_rd(off)     p4_r32(p->base + (off))

/* Every configuration write needs this before the hardware sees it. */
static void i2c_commit(struct P4I2CPort *p)
{
    i2c_wr(P4_I2C_CTR, i2c_rd(P4_I2C_CTR) | P4_I2C_CONF_UPGATE);
}

/*
 * Route one pin to the matrix as a bidirectional peripheral line.
 *
 * Both directions are set for both pins, SCL included.  A master drives SCL
 * and would seem to need only the output path, but the controller reads SCL
 * back to detect a slave stretching the clock, and without the input path it
 * would see its own idea of the line rather than the line.
 *
 * Keep the pull-up enabled and configure the pad for open drain so a
 * peripheral releasing the line does not contend with a device pulling low.
 */
static void i2c_route_pin(unsigned int gpio, unsigned int signal)
{
    unsigned long iomux = P4_IOMUX_BASE + P4_IOMUX_PIN(gpio);
    unsigned long v;

    /* GPIO function on the pad, input enabled, pull-up on, weakest drive
       that works: the bus has external pull-ups and this only ever pulls
       down. */
    v = p4_r32(iomux);
    v &= ~(P4_IOMUX_MCU_SEL_M | P4_IOMUX_FUN_DRV_M | P4_IOMUX_FUN_PD);
    v |= (unsigned long)P4_IOMUX_FUNC_GPIO << P4_IOMUX_MCU_SEL_S;
    v |= P4_IOMUX_FUN_IE | P4_IOMUX_FUN_PU;
    v |= 2UL << P4_IOMUX_FUN_DRV_S;
    p4_w32(iomux, v);

    v = p4_r32(P4_GPIO_BASE + I2C_GPIO_PAD_CTRL(gpio));
    p4_w32(P4_GPIO_BASE + I2C_GPIO_PAD_CTRL(gpio), v | I2C_GPIO_OPEN_DRAIN);

    /* The signal drives the pin, and the peripheral owns the output enable
       rather than the GPIO register: that is what P4_GPIO_OEN_SEL clear
       means, and it is how the line becomes open-drain. */
    v = p4_r32(P4_GPIO_BASE + P4_GPIO_FUNC_OUT_SEL(gpio));
    v &= ~(P4_GPIO_OUT_SEL_MASK | P4_GPIO_OEN_SEL | I2C_GPIO_OUT_INV |
           I2C_GPIO_OEN_INV);
    v |= (unsigned long)signal & P4_GPIO_OUT_SEL_MASK;
    p4_w32(P4_GPIO_BASE + P4_GPIO_FUNC_OUT_SEL(gpio), v);

    /* And the signal is read back from that same pin. */
    v = p4_r32(P4_GPIO_BASE + P4_GPIO_FUNC_IN_SEL(signal));
    v &= ~(P4_GPIO_IN_SEL_MASK | I2C_GPIO_IN_INV);
    v |= I2C_GPIO_SIG_IN_SEL | ((unsigned long)gpio & P4_GPIO_IN_SEL_MASK);
    p4_w32(P4_GPIO_BASE + P4_GPIO_FUNC_IN_SEL(signal), v);
}

/*
 * Bus timing, computed rather than tabulated.
 *
 * Source is the 40 MHz crystal, deliberately: it is the one clock on this
 * chip that does not move when the CPU, memory or peripheral dividers do, and
 * B1 has just demonstrated how easily those turn out to be somewhere
 * unexpected.  An I2C bus whose speed depends on a divider nobody configured
 * is a bus that works until something else changes.
 *
 * The arithmetic is ESP-IDF's, and the three ordering constraints it asserts
 * are checked here rather than assumed: wait_high < sda_sample < scl_high.
 * Those are what make the controller sample the data line inside the high
 * half of the clock rather than at its edges.
 */
static int i2c_set_timing(struct P4I2CPort *p, unsigned long source_hz,
                          unsigned long bus_hz)
{
    unsigned long clkm_div = source_hz / (bus_hz * 1024) + 1;
    unsigned long sclk = source_hz / clkm_div;
    unsigned long half = sclk / bus_hz / 2;
    unsigned long wait_high, high, sda_sample, v;

    wait_high = (bus_hz >= 80000UL) ? (half / 2 - 2) : (half / 4);
    high = half - wait_high;
    sda_sample = half / 2;

    if (!(wait_high < sda_sample && sda_sample < high))
        return 0;
    if (half < 2 || high > 0x1FF || wait_high > 0x7F)
        return 0;

    v = p4_r32(p->div_reg);
    v &= ~(P4_I2C_CLK_DIV_NUM_M << p->div_shift);
    v |= (clkm_div - 1) << p->div_shift;
    p4_w32(p->div_reg, v);

    i2c_wr(P4_I2C_SCL_LOW_PERIOD, half - 1);
    i2c_wr(P4_I2C_SCL_HIGH_PERIOD,
           high | (wait_high << P4_I2C_SCL_WAIT_HIGH_S));
    i2c_wr(P4_I2C_SDA_HOLD, half / 4 - 1);
    i2c_wr(P4_I2C_SDA_SAMPLE, sda_sample - 1);
    i2c_wr(P4_I2C_SCL_RSTART_SETUP, half - 1);
    i2c_wr(P4_I2C_SCL_STOP_SETUP, half - 1);
    i2c_wr(P4_I2C_SCL_START_HOLD, half - 1);
    i2c_wr(P4_I2C_SCL_STOP_HOLD, half - 1);

    /* The software deadline bounds the transfer, including stretching. Use
       the longest hardware timeout so it cannot cut that allowance short. */
    i2c_wr(P4_I2C_TO, P4_I2C_TIME_OUT_MAX | P4_I2C_TIME_OUT_EN);

    return 1;
}

static void i2c_release_pin(unsigned int gpio)
{
    p4_w32(P4_GPIO_BASE + (gpio < 32 ? P4_GPIO_ENABLE_W1TC : P4_GPIO_ENABLE1_W1TC),
           1UL << (gpio % 32));
    p4_w32(P4_GPIO_BASE + P4_GPIO_FUNC_OUT_SEL(gpio),
           P4_GPIO_OEN_SEL | P4_GPIO_OUT_SEL_GPIO);
}

/*
 * Bring one controller up as a master at the requested rate.
 *
 * Returns non-zero on success. Release previously assigned pins before
 * resetting the peripheral, then route them back to the idle controller.
 */
int p4i2c_init(struct P4I2CPort *p, unsigned int port, unsigned int sda_gpio,
               unsigned int scl_gpio, unsigned long bus_hz)
{
    unsigned long v, apb_gate, gate, src, rst;
    unsigned int sig_sda, sig_scl;

    if (!p || port > 1 || sda_gpio > P4_I2C_MAX_GPIO ||
        scl_gpio > P4_I2C_MAX_GPIO || sda_gpio == scl_gpio ||
        bus_hz < P4_I2C_MIN_HZ || bus_hz > P4_I2C_MAX_HZ)
        return 0;

    p->ready = 0;
    if (p->bus_hz)
    {
        i2c_release_pin(p->sda_gpio);
        i2c_release_pin(p->scl_gpio);
    }

    if (port == 0)
    {
        p->base      = P4_I2C0_BASE;
        p->div_reg   = P4_CLKRST_PERI_CLK_CTRL10;
        p->div_shift = P4_I2C0_CLK_DIV_NUM_S;
        apb_gate = P4_I2C0_APB_CLK_EN;
        gate     = P4_I2C0_CLK_EN;
        src      = P4_I2C0_CLK_SRC_SEL;
        rst      = P4_RST_EN_I2C0;
        sig_sda  = P4_SIG_I2C0_SDA;
        sig_scl  = P4_SIG_I2C0_SCL;
    }
    else
    {
        p->base      = P4_I2C1_BASE;
        p->div_reg   = P4_CLKRST_PERI_CLK_CTRL11;
        p->div_shift = P4_I2C1_CLK_DIV_NUM_S;
        apb_gate = P4_I2C1_APB_CLK_EN;
        gate     = P4_I2C1_CLK_EN;
        src      = P4_I2C1_CLK_SRC_SEL;
        rst      = P4_RST_EN_I2C1;
        sig_sda  = P4_SIG_I2C1_SDA;
        sig_scl  = P4_SIG_I2C1_SCL;
    }

    /* Gates on, then out of reset.  The registers do not answer without the
       APB clock, so a reset released first would be released into nothing. */
    p4_w32(P4_CLKRST_SOC_CLK_CTRL2,
           p4_r32(P4_CLKRST_SOC_CLK_CTRL2) | apb_gate);

    v = p4_r32(P4_CLKRST_PERI_CLK_CTRL10);
    v |= gate;
    v &= ~src;                          /* the crystal, see i2c_set_timing */
    p4_w32(P4_CLKRST_PERI_CLK_CTRL10, v);

    p4_w32(P4_CLKRST_HP_RST_EN1, p4_r32(P4_CLKRST_HP_RST_EN1) | rst);
    p4_w32(P4_CLKRST_HP_RST_EN1, p4_r32(P4_CLKRST_HP_RST_EN1) & ~rst);

    /*
     * Pins after the peripheral, not before.
     *
     * Routing a pin to a peripheral that is still in reset connects the pad
     * to an output whose level is undefined, and on a shared bus that is a
     * pulse other devices see.  With the controller already configured as a
     * master the line it presents is idle-high through the pull-up.
     */
    /*
     * Open drain, which is what leaving SDA_FORCE_OUT and SCL_FORCE_OUT clear
     * means.  Setting them is direct output, and this driver did until the bus
     * scan found exactly one device where four were expected: with the master
     * driving SDA high through the acknowledge slot, a slave pulling it low is
     * fighting a push-pull driver, and only the device that happens to win
     * that contest is ever seen.  ESP-IDF never touches these two bits and so
     * runs on the reset default, which is open drain.
     */
    i2c_wr(P4_I2C_CTR, P4_I2C_MS_MODE | P4_I2C_CLK_EN | P4_I2C_ARBITRATION_EN);
    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_TX_FIFO_RST | P4_I2C_RX_FIFO_RST
                           | P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_FILTER_CFG, I2C_FILTER_SCL_EN | I2C_FILTER_SDA_EN |
           (I2C_FILTER_CYCLES << I2C_FILTER_SDA_SHIFT) | I2C_FILTER_CYCLES);
    i2c_wr(P4_I2C_INT_ENA, 0);
    i2c_wr(P4_I2C_INT_CLR, 0xFFFFFFFFUL);

    if (!i2c_set_timing(p, P4_XTAL_HZ, bus_hz))
        return 0;

    i2c_commit(p);

    i2c_route_pin(sda_gpio, sig_sda);
    i2c_route_pin(scl_gpio, sig_scl);

    p->sda_gpio = sda_gpio;
    p->scl_gpio = scl_gpio;
    p->bus_hz = bus_hz;
    p->ready = 1;
    return 1;
}

#define I2C_MAX_STALLED_POLLS 1000000u
#define I2C_BUS_IDLE_LEVELS 3u
#define I2C_BUS_CLEAR_PULSES 9u

static unsigned int i2c_pin_high(unsigned int gpio)
{
    unsigned long input = p4_r32(P4_GPIO_BASE + (gpio < 32 ? P4_GPIO_IN : P4_GPIO_IN1));

    return (input >> (gpio % 32)) & 1;
}

static unsigned int i2c_pin_levels(struct P4I2CPort *p)
{
    return i2c_pin_high(p->sda_gpio) | (i2c_pin_high(p->scl_gpio) << 1);
}

static void i2c_reset_transfer(struct P4I2CPort *p)
{
    i2c_wr(P4_I2C_CTR, (i2c_rd(P4_I2C_CTR) & ~P4_I2C_TRANS_START) | P4_I2C_FSM_RST);
    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_TX_FIFO_RST | P4_I2C_RX_FIFO_RST
                           | P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_INT_CLR, 0xFFFFFFFFUL);
    i2c_commit(p);
}

/*
 * Let the controller send the bus-clear clocks after aborting its own
 * command list. Never attempt this after arbitration loss or a clean NACK.
 */
static void i2c_recover(struct P4I2CPort *p)
{
    unsigned long budget = 1 + p4i2c_clock_hz() / 20;
    uint64_t start;
    unsigned int polls = 0;

    i2c_reset_transfer(p);
    if (i2c_pin_levels(p) == I2C_BUS_IDLE_LEVELS &&
        !(i2c_rd(P4_I2C_SR) & P4_I2C_BUS_BUSY))
        return;

    i2c_wr(P4_I2C_SCL_SP_CONF,
           (I2C_BUS_CLEAR_PULSES << P4_I2C_SCL_RST_SLV_NUM_S) |
           P4_I2C_SCL_RST_SLV_EN);
    i2c_commit(p);
    start = p4i2c_now();
    while (i2c_rd(P4_I2C_SCL_SP_CONF) & P4_I2C_SCL_RST_SLV_EN)
    {
        if (p4i2c_now() - start >= budget || ++polls == I2C_MAX_STALLED_POLLS)
        {
            i2c_wr(P4_I2C_SCL_SP_CONF, 0);
            i2c_commit(p);
            i2c_reset_transfer(p);
            p->ready = 0;
            return;
        }
    }
    i2c_commit(p);
    p->ready = i2c_pin_levels(p) == I2C_BUS_IDLE_LEVELS &&
               !(i2c_rd(P4_I2C_SR) & P4_I2C_BUS_BUSY);
}

/*
 * An interrupted transaction can leave SDA low without BUS_BUSY being set.
 * Give a busy bus time to become idle. If we see another master's activity,
 * leave the bus alone. A failed operation is reported even if clearing a
 * stationary bus makes the next operation possible.
 */
static int i2c_require_idle(struct P4I2CPort *p)
{
    unsigned int initial = i2c_pin_levels(p);
    unsigned int activity = 0, polls = 0;
    unsigned long budget;
    uint64_t start;

    if (initial == I2C_BUS_IDLE_LEVELS && !(i2c_rd(P4_I2C_SR) & P4_I2C_BUS_BUSY))
        return P4_I2C_OK;

    budget = 1 + p4i2c_clock_hz() / 20;
    start = p4i2c_now();
    do
    {
        unsigned int levels = i2c_pin_levels(p);
        if (levels == I2C_BUS_IDLE_LEVELS && !(i2c_rd(P4_I2C_SR) & P4_I2C_BUS_BUSY))
            return P4_I2C_OK;
        activity |= levels ^ initial;
    } while (p4i2c_now() - start < budget && ++polls < I2C_MAX_STALLED_POLLS);

    if (!activity)
        i2c_recover(p);
    return P4_I2C_BUSY;
}

int p4i2c_set_speed(struct P4I2CPort *p, unsigned long bus_hz)
{
    int result;

    if (!p->ready)
        return P4_I2C_NOTREADY;
    if (bus_hz < P4_I2C_MIN_HZ || bus_hz > P4_I2C_MAX_HZ)
        return P4_I2C_INVALID;
    result = i2c_require_idle(p);
    if (result != P4_I2C_OK)
        return result;
    if (!i2c_set_timing(p, P4_XTAL_HZ, bus_hz))
        return P4_I2C_INVALID;

    i2c_commit(p);
    p->bus_hz = bus_hz;
    return P4_I2C_OK;
}

/*
 * Wait for the command list to finish.
 *
 * Bounded by the system timer rather than a loop count.  The first version
 * counted iterations, and on a bus with nothing on it - where neither a NACK
 * nor the controller's own timeout ever arrives - the full count took long
 * enough that scanning 112 addresses looked like a hang.  A loop count is also
 * a bound that changes meaning whenever the CPU clock does, which B1 has just
 * shown can happen without anyone noticing.
 *
 * Budget for the longest command segment, including the write prefix,
 * both addresses and the first RX FIFO chunk. Allow additional time for
 * clock stretching and give each continuation a fresh bound.
 *
 * Returns the transport result, distinguishing a slave that said no from a bus
 * that stopped answering, because the two need different responses from a
 * caller: a NACK at an address means nothing is there, and a timeout means
 * something is holding the line.
 */
#define I2C_MAX_SEGMENT_CLOCKS (9u * (I2C_MAX_WRITE + I2C_FIFO_CHUNK + 2u) + 8u)

static int i2c_wait_for(struct P4I2CPort *p, unsigned long complete_mask)
{
    unsigned long clock_hz = p4i2c_clock_hz();
    uint64_t budget = 1u + clock_hz / 20u +
        (uint64_t)I2C_MAX_SEGMENT_CLOCKS * clock_hz / p->bus_hz;
    uint64_t start = p4i2c_now();
    uint64_t last = start;
    unsigned int stalled = 0;

    for (;;)
    {
        unsigned long raw = i2c_rd(P4_I2C_INT_RAW);
        p->last_raw = raw;
        p->last_sr = i2c_rd(P4_I2C_SR);

        if (raw & P4_I2C_NACK_INT)
        {
            i2c_reset_transfer(p);
            return P4_I2C_NACK;
        }
        if (raw & P4_I2C_ARB_LOST_INT)
        {
            i2c_reset_transfer(p);
            return P4_I2C_ARBLOST;
        }
        if (raw & P4_I2C_TIME_OUT_INT)
        {
            i2c_recover(p);
            return P4_I2C_TIMEOUT;
        }
        if (raw & complete_mask)
            return P4_I2C_OK;

        uint64_t now = p4i2c_now();
        if (now != last)
            stalled = 0;
        last = now;
        /* Also stop if the shared snapshot counter fails to advance. */
        if (now - start >= budget || ++stalled == I2C_MAX_STALLED_POLLS)
        {
            i2c_recover(p);
            return P4_I2C_STUCK;
        }
    }
}

/*
 * One transfer: write wlen bytes, then optionally read rlen bytes after a
 * repeated start, then stop.
 *
 * This is the whole transport, and it is deliberately the only entry point
 * that moves data.  Everything a device driver needs is a special case of it,
 * and the shape matches the WriteRead method of AROS's i2c HIDD class so the
 * eventual wrapper is a translation and not a reimplementation.
 */
int p4i2c_transfer(struct P4I2CPort *p, unsigned int address,
                   const unsigned char *wbuf, unsigned int wlen,
                   unsigned char *rbuf, unsigned int rlen)
{
    unsigned int cmd = 0, i, remaining = rlen, copied = 0;
    unsigned int chunk = remaining > I2C_FIFO_CHUNK
                       ? I2C_FIFO_CHUNK : remaining;
    unsigned long complete_mask = remaining > chunk
                                ? P4_I2C_END_DETECT_INT
                                : P4_I2C_TRANS_COMPLETE_INT;
    int result;

    if (!p->ready)
        return P4_I2C_NOTREADY;
    if (address > 0x7f || (wlen && !wbuf) || (rlen && !rbuf))
        return P4_I2C_INVALID;
    if (wlen > I2C_MAX_WRITE || rlen > I2C_MAX_READ)
        return P4_I2C_TOOLONG;
    if (wlen == 0 && rlen == 0)
        return P4_I2C_OK;

    result = i2c_require_idle(p);
    if (result != P4_I2C_OK)
        return result;

    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_TX_FIFO_RST | P4_I2C_RX_FIFO_RST
                           | P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_INT_CLR, 0xFFFFFFFFUL);

    /*
     * The write half.  The address byte is part of the payload, not a
     * separate register: the controller sends whatever the FIFO holds and
     * only the ack-check flag on the command tells it to care about the
     * response.
     */
    i2c_wr(P4_I2C_COMD(cmd++),
           ((unsigned long)P4_I2C_CMD_RSTART << P4_I2C_CMD_OP_S));

    if (wlen)
    {
        i2c_wr(P4_I2C_DATA, address << 1);
        for (i = 0; i < wlen; ++i)
            i2c_wr(P4_I2C_DATA, wbuf[i]);

        i2c_wr(P4_I2C_COMD(cmd++),
               ((unsigned long)P4_I2C_CMD_WRITE << P4_I2C_CMD_OP_S)
               | P4_I2C_CMD_ACK_CHECK_EN | (wlen + 1));
    }

    if (remaining)
    {
        if (wlen)
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_RSTART << P4_I2C_CMD_OP_S));
        i2c_wr(P4_I2C_DATA, (address << 1) | 1);
        i2c_wr(P4_I2C_COMD(cmd++),
               ((unsigned long)P4_I2C_CMD_WRITE << P4_I2C_CMD_OP_S)
               | P4_I2C_CMD_ACK_CHECK_EN | 1);

        /*
         * Every byte but the last is acknowledged and the last is not, which
         * is how the slave is told to release the bus.  Acknowledging the
         * last byte too leaves the device expecting to send another and the
         * following start condition then arrives mid-transfer.
         */
        if (remaining > chunk)
        {
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_READ << P4_I2C_CMD_OP_S)
                   | chunk);
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_END << P4_I2C_CMD_OP_S));
        }
        else
        {
            if (chunk > 1)
                i2c_wr(P4_I2C_COMD(cmd++),
                       ((unsigned long)P4_I2C_CMD_READ << P4_I2C_CMD_OP_S)
                       | (chunk - 1));
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_READ << P4_I2C_CMD_OP_S)
                   | P4_I2C_CMD_ACK_VALUE | 1);
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_STOP << P4_I2C_CMD_OP_S));
        }
    }
    else
        i2c_wr(P4_I2C_COMD(cmd++),
               ((unsigned long)P4_I2C_CMD_STOP << P4_I2C_CMD_OP_S));

    i2c_commit(p);
    i2c_wr(P4_I2C_CTR, i2c_rd(P4_I2C_CTR) | P4_I2C_TRANS_START);

    result = i2c_wait_for(p, complete_mask);
    if (result != P4_I2C_OK)
        return result;

    for (i = 0; i < chunk; ++i)
        rbuf[copied + i] = (unsigned char)(i2c_rd(P4_I2C_DATA) & 0xFF);
    copied += chunk;
    remaining -= chunk;

    /*
     * END pauses the command engine without putting a STOP on the wire.  This
     * is the P4 controller's native way to drain a full RX FIFO while keeping
     * one slave read transaction coherent.  Continue with READ commands only:
     * the repeated-start and read address were already sent by the first
     * segment.  The final byte is NACKed before STOP, exactly as in a short
     * read.  No FIFO reset is permitted between segments because that would
     * discard unread data and reset the transaction state being preserved.
     */
    while (remaining)
    {
        cmd = 0;
        chunk = remaining > I2C_FIFO_CHUNK
              ? I2C_FIFO_CHUNK : remaining;
        complete_mask = remaining > chunk
                      ? P4_I2C_END_DETECT_INT
                      : P4_I2C_TRANS_COMPLETE_INT;
        i2c_wr(P4_I2C_INT_CLR, 0xFFFFFFFFUL);

        if (remaining > chunk)
        {
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_READ << P4_I2C_CMD_OP_S)
                   | chunk);
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_END << P4_I2C_CMD_OP_S));
        }
        else
        {
            if (chunk > 1)
                i2c_wr(P4_I2C_COMD(cmd++),
                       ((unsigned long)P4_I2C_CMD_READ << P4_I2C_CMD_OP_S)
                       | (chunk - 1));
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_READ << P4_I2C_CMD_OP_S)
                   | P4_I2C_CMD_ACK_VALUE | 1);
            i2c_wr(P4_I2C_COMD(cmd++),
                   ((unsigned long)P4_I2C_CMD_STOP << P4_I2C_CMD_OP_S));
        }

        i2c_commit(p);
        i2c_wr(P4_I2C_CTR, i2c_rd(P4_I2C_CTR) | P4_I2C_TRANS_START);
        result = i2c_wait_for(p, complete_mask);
        if (result != P4_I2C_OK)
            return result;
        for (i = 0; i < chunk; ++i)
            rbuf[copied + i] =
                (unsigned char)(i2c_rd(P4_I2C_DATA) & 0xFF);
        copied += chunk;
        remaining -= chunk;
    }

    i2c_wr(P4_I2C_INT_CLR, 0xFFFFFFFFUL);
    return P4_I2C_OK;
}

/*
 * Is anything at this address?
 *
 * A zero-length write, which is a start, the address, and a stop.  The device
 * has to acknowledge the address byte and nothing else happens, so this
 * cannot disturb a device that is there and cannot hang on one that is not.
 */
int p4i2c_probe(struct P4I2CPort *p, unsigned int address)
{
    unsigned int cmd = 0;
    int result;

    if (!p->ready)
        return P4_I2C_NOTREADY;
    if (address > 0x7f)
        return P4_I2C_INVALID;
    result = i2c_require_idle(p);
    if (result != P4_I2C_OK)
        return result;

    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_TX_FIFO_RST | P4_I2C_RX_FIFO_RST
                           | P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_FIFO_CONF, P4_I2C_FIFO_PRT_EN);
    i2c_wr(P4_I2C_INT_CLR, 0xFFFFFFFFUL);

    i2c_wr(P4_I2C_COMD(cmd++),
           ((unsigned long)P4_I2C_CMD_RSTART << P4_I2C_CMD_OP_S));
    i2c_wr(P4_I2C_DATA, address << 1);
    i2c_wr(P4_I2C_COMD(cmd++),
           ((unsigned long)P4_I2C_CMD_WRITE << P4_I2C_CMD_OP_S)
           | P4_I2C_CMD_ACK_CHECK_EN | 1);
    i2c_wr(P4_I2C_COMD(cmd++),
           ((unsigned long)P4_I2C_CMD_STOP << P4_I2C_CMD_OP_S));

    i2c_commit(p);
    i2c_wr(P4_I2C_CTR, i2c_rd(P4_I2C_CTR) | P4_I2C_TRANS_START);

    result = i2c_wait_for(p, P4_I2C_TRANS_COMPLETE_INT);
    i2c_wr(P4_I2C_INT_CLR, 0xFFFFFFFFUL);
    return result;
}

const char *p4i2c_result_name(int result)
{
    switch (result)
    {
    case P4_I2C_OK:       return "ok";
    case P4_I2C_NACK:     return "no acknowledge";
    case P4_I2C_TIMEOUT:  return "timeout";
    case P4_I2C_ARBLOST:  return "arbitration lost";
    case P4_I2C_STUCK:    return "stuck";
    case P4_I2C_BUSY:     return "bus busy";
    case P4_I2C_TOOLONG:  return "too long";
    case P4_I2C_NOTREADY: return "not ready";
    case P4_I2C_INVALID:  return "invalid argument";
    default:              return "unknown";
    }
}
