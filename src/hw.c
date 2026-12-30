/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 Adam Polkosnik */
/*
 * macmini.audio hardware layer: KeyLargo/Intrepid feature control, the I2S
 * cell's clock/format registers and an output DBDMA ring.
 * Register values follow Linux's snd-aoa i2sbus (i2sbus-pcm.c,
 * i2sbus-control.c, interface.h) and the toonie codec's clock factors.
 */
#include <exec/exec.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <interfaces/exec.h>

#include "hw.h"

/* --- MacIO feature control registers (little endian) --- */
#define KEYLARGO_FCR1           0x3c
#define KEYLARGO_FCR3           0x44
#define KL1_I2S0_CELL_ENABLE    0x00000400
#define KL1_I2S0_CLK_ENABLE_BIT 0x00001000
#define KL1_I2S0_ENABLE         0x00002000
#define KL3_CLK_49_ENABLE       0x00000200
#define KL3_CLK_45_ENABLE       0x00000400
#define KL3_I2S0_CLK18_ENABLE   0x00004000

/* --- I2S cell registers --- */
#define I2S_INTR_CTL            0x00
#define I2S_SERIAL_FORMAT       0x10
#define I2S_FRAME_COUNT         0x40
#define I2S_DATA_WORD_SIZES     0x60
#define I2S_PENDING_CLOCKS_STOPPED (1u << 24)

#define I2S_SF_CLOCK_SOURCE_18MHz (0u << 30)
#define I2S_SF_CLOCK_SOURCE_45MHz (1u << 30)
#define I2S_SF_CLOCK_SOURCE_49MHz (2u << 30)
#define I2S_SF_MCLKDIV_SHIFT    24
#define I2S_SF_SCLKDIV_SHIFT    20
#define I2S_SF_SCLK_MASTER      (1u << 19)
#define I2S_SF_SERIAL_FORMAT_I2S_64X (1u << 16)

#define I2S_DWS_NUM_CHANNELS_IN_SHIFT  24
#define I2S_DWS_DATA_IN_16BIT          (0u << 16)
#define I2S_DWS_NUM_CHANNELS_OUT_SHIFT 8
#define I2S_DWS_DATA_OUT_16BIT         (0u << 0)

/* --- DBDMA channel registers and commands --- */
#define DBDMA_CONTROL           0x00
#define DBDMA_STATUS            0x04
#define DBDMA_CMDPTR_HI         0x08
#define DBDMA_CMDPTR            0x0c
#define DBDMA_INTR_SEL          0x10
#define DBDMA_BR_SEL            0x14
#define DBDMA_WAIT_SEL          0x18
#define RUN                     0x8000
#define PAUSE                   0x4000
#define FLUSH                   0x2000
#define WAKE                    0x1000
#define DEAD                    0x0800
#define ACTIVE                  0x0400

#define OUTPUT_MORE             0x0000
#define INPUT_MORE              0x2000
#define DBDMA_NOP               0x6000
#define INTR_ALWAYS             0x0030
#define BR_ALWAYS               0x000c

/* toonie: master clock = 256 fs, bit clock = 64 fs */
#define SYSCLOCK_FACTOR         256
#define BUS_FACTOR              64

static const uint32 rates[] = { 32000, 44100, 48000 };

/* audio GPIOs (OF gpio@50 children, AAPL,address; all active-low):
   gpio6 "amp-mute" (internal speaker), gpio5 "headphone-mute",
   extint-gpio15 "headphone-detect" (input level in bit 1) */
#ifndef GPIO_AMP_MUTE
#define GPIO_AMP_MUTE           (MACIO_BASE + 0x70)
#endif
#ifndef GPIO_HP_MUTE
#define GPIO_HP_MUTE            (MACIO_BASE + 0x6f)
#endif
#ifndef GPIO_HP_DETECT
#define GPIO_HP_DETECT          (MACIO_BASE + 0x67)
#endif
#define GPIO_OUT_ENABLE         0x04
#define GPIO_OUT_DATA           0x01
#define GPIO_IN_DATA            0x02

static int last_hp = -1;

static inline uint32 rd32le(uint32 a)
{
    uint32 v;
    __asm__ volatile ("lwbrx %0,0,%1; eieio" : "=r" (v) : "r" (a) : "memory");
    return v;
}

static inline void wr32le(uint32 a, uint32 v)
{
    __asm__ volatile ("stwbrx %0,0,%1; eieio" : : "r" (v), "r" (a) : "memory");
}

static inline void st16le(volatile uint16 *p, uint16 v)
{
    __asm__ volatile ("sthbrx %0,0,%1" : : "r" (v), "r" (p) : "memory");
}

static inline void st32le(volatile uint32 *p, uint32 v)
{
    __asm__ volatile ("stwbrx %0,0,%1" : : "r" (v), "r" (p) : "memory");
}

static inline uint16 ld16le(volatile uint16 *p)
{
    uint16 v;
    __asm__ volatile ("lhbrx %0,0,%1" : "=r" (v) : "r" (p) : "memory");
    return v;
}

static void udelay(uint32 us)
{
    /* timebase: 1/4 of the bus clock; the Mac mini G4's bus is 133 or
       167 MHz, so >= 33 ticks per microsecond: wait at least us */
    uint32 start, now;
    __asm__ volatile ("mftb %0" : "=r" (start));
    do
        __asm__ volatile ("mftb %0" : "=r" (now));
    while (now - start < us * 42);
}

int hw_rates(void)
{
    return sizeof rates / sizeof rates[0];
}

uint32 hw_rate(int i)
{
    if (i < 0)
        i = 0;
    if (i >= hw_rates())
        i = hw_rates() - 1;
    return rates[i];
}

int hw_rate_index(uint32 freq)
{
    int i, best = 0;
    uint32 d, bd = 0xffffffffu;

    for (i = 0; i < hw_rates(); i++) {
        d = rates[i] > freq ? rates[i] - freq : freq - rates[i];
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

void hw_dump(const char *why)
{
    IExec->DebugPrintF("[macmini.audio] %s: FCR1 %08lx FCR3 %08lx SF %08lx DWS %08lx INT %08lx FC %08lx DMA st %08lx cmd %08lx\n",
        why, rd32le(MACIO_BASE + KEYLARGO_FCR1), rd32le(MACIO_BASE + KEYLARGO_FCR3),
        rd32le(I2S0_BASE + I2S_SERIAL_FORMAT), rd32le(I2S0_BASE + I2S_DATA_WORD_SIZES),
        rd32le(I2S0_BASE + I2S_INTR_CTL), rd32le(I2S0_BASE + I2S_FRAME_COUNT),
        rd32le(I2S0_TXDMA + DBDMA_STATUS), rd32le(I2S0_TXDMA + DBDMA_CMDPTR));
}

static void fcr_set(uint32 reg, uint32 bits)
{
    wr32le(MACIO_BASE + reg, rd32le(MACIO_BASE + reg) | bits);
}

static void fcr_clear(uint32 reg, uint32 bits)
{
    wr32le(MACIO_BASE + reg, rd32le(MACIO_BASE + reg) & ~bits);
}

static inline uint8 rd8(uint32 a)
{
    uint8 v;
    __asm__ volatile ("lbz %0,0(%1); eieio" : "=r" (v) : "b" (a) : "memory");
    return v;
}

static inline void wr8(uint32 a, uint8 v)
{
#ifdef GPIO_WRITE_OK
    if (a >= MACIO_BASE + 0x50 && a < MACIO_BASE + 0x100 && !GPIO_WRITE_OK(a))
        return;                         /* other switches of this Mac: hands off */
#endif
    __asm__ volatile ("stb %0,0(%1); eieio" : : "r" (v), "b" (a) : "memory");
}

/* mute (active state 0: data 0 = muted) */
static void gpio_mute(uint32 a, int mute)
{
    wr8(a, (rd8(a) & ~GPIO_OUT_DATA) | GPIO_OUT_ENABLE | (mute ? 0 : GPIO_OUT_DATA));
}

int hw_headphones(void)
{
    return (rd8(GPIO_HP_DETECT) & GPIO_IN_DATA) == 0;
}

/* headphones in: speaker off; out: speaker on. The jack stays live. */
void hw_outputs_update(void)
{
    int hp = hw_headphones();

    if (hp == last_hp)
        return;
    last_hp = hp;
    gpio_mute(GPIO_AMP_MUTE, hp);
#ifdef GPIO_LINE_MUTE
    gpio_mute(GPIO_LINE_MUTE, 0);
#endif
    gpio_mute(GPIO_HP_MUTE, 0);
    IExec->DebugPrintF("[macmini.audio] %s: amp %02lx hp %02lx detect %02lx\n",
                       hp ? "headphones" : "speaker", (uint32)rd8(GPIO_AMP_MUTE),
                       (uint32)rd8(GPIO_HP_MUTE), (uint32)rd8(GPIO_HP_DETECT));
}

void hw_outputs_mute(void)
{
    gpio_mute(GPIO_AMP_MUTE, 1);
    gpio_mute(GPIO_HP_MUTE, 1);
    last_hp = -1;
}

/* --- PowerBook5,7 (layout-id 64): Onyx codec (TI PCM3052) ---
 * The Mac mini's Toonie DAC needs no set-up. The PowerBook's Onyx sits at
 * I2C address 0x8c (8-bit form) on MacIO's KeyWest I2C controller
 * (i2c@18000, bus 0, registers 0x10 apart) and comes out of Open
 * Firmware muted. Its GPIOs are where the Mac mini's are (amp-mute 0x70,
 * lineout-mute 0x6f = the jack, lineout-detect 0x67), plus hw-reset at
 * 0x75 (data 0 = in reset). Register values follow Linux's onyx.c. */
#define KW_BASE         (MACIO_BASE + 0x18000)
#define KW_STEP         0x10
#define KW_MODE         0
#define KW_CONTROL      1
#define KW_STATUS       2
#define KW_ISR          3
#define KW_ADDR         5
#define KW_SUBADDR      6
#define KW_DATA         7
#define KW_MODE_STDSUB  0x08            /* standard + subaddress, 100 kHz, bus 0 */
#define KW_CTL_XADDR    0x02
#define KW_CTL_STOP     0x04
#define KW_STAT_AAK     0x02
#define KW_IRQ_DATA     0x01
#define KW_IRQ_ADDR     0x02
#define KW_IRQ_STOP     0x04
#define KW_IRQ_MASK     0x0f

#define ONYX_I2C        0x8c
#ifndef GPIO_HW_RESET
#define GPIO_HW_RESET   (MACIO_BASE + 0x75)
#endif

static int onyx_present;

static inline uint8 kw_rd(int r) { return rd8(KW_BASE + r * KW_STEP); }
static inline void kw_wr(int r, uint8 v) { wr8(KW_BASE + r * KW_STEP, v); }

/* wait for one of the interrupt bits; 0 on timeout (about 10 ms) */
static uint8 kw_wait(void)
{
    uint8 isr;
    int i;

    for (i = 0; i < 1000; i++) {
        isr = kw_rd(KW_ISR) & KW_IRQ_MASK;
        if (isr)
            return isr;
        udelay(10);
    }
    return 0;
}

/* polled single-byte write to register sub; 0 = acked, -1 = no answer,
 * -2 = timeout. Volume and input changes come from any task that calls
 * AHI, so the transaction runs in Forbid (a few hundred microseconds). */
static int kw_write_block_locked(uint8 addr, uint8 sub, const uint8 *buf, int len);

/* bring the controller back to idle after a transfer that did not end:
 * a pending STOP is acknowledged; a transfer still open (XADDR set, or an
 * address or data interrupt waiting) is ended with a STOP */
static void kw_recover(void)
{
    uint8 ctl, isr;
    int i;

    for (i = 0; i < 4; i++) {
        ctl = kw_rd(KW_CONTROL);
        isr = kw_rd(KW_ISR) & KW_IRQ_MASK;
        if (!(ctl & KW_CTL_XADDR) && !isr)
            break;
        if (isr & KW_IRQ_STOP) {
            kw_wr(KW_ISR, KW_IRQ_MASK);
            continue;
        }
        kw_wr(KW_CONTROL, KW_CTL_STOP);
        kw_wr(KW_ISR, isr & (KW_IRQ_ADDR | KW_IRQ_DATA));
        if (kw_wait() & KW_IRQ_STOP) {
            kw_wr(KW_ISR, KW_IRQ_STOP);
            udelay(100);
        }
    }
}

/* The PowerBook5,6's TAS3004 keeps the bus for about 10.3 ms after a
 * volume write (measured: the controller raises STOP once right away and
 * again when the bus is really free). A transfer started in that time
 * never sends its address; it used to return -2 and leave XADDR latched,
 * and every later write failed. So: wait out the rest of that time before
 * the next transfer (outside Forbid), and if a transfer times out anyway,
 * put the controller back to idle and try again. */
#define KW_TB_PER_US    42
#define TAS_VOL_HOLD_US 11000
static uint32 kw_hold_tb;
static int kw_hold;

static int kw_write_block(uint8 addr, uint8 sub, const uint8 *buf, int len)
{
    uint32 now;
    int r, i;

    while (kw_hold) {
        __asm__ volatile ("mftb %0" : "=r" (now));
        if (now - kw_hold_tb >= TAS_VOL_HOLD_US * KW_TB_PER_US)
            break;
    }
    IExec->Forbid();
    kw_hold = 0;
    r = kw_write_block_locked(addr, sub, buf, len);
    for (i = 0; r == -2 && i < 2; i++) {
        kw_recover();
        r = kw_write_block_locked(addr, sub, buf, len);
    }
    if (r == -2)
        kw_recover();
    IExec->Permit();
    return r;
}

static int kw_write(uint8 addr, uint8 sub, uint8 val)
{
    return kw_write_block(addr, sub, &val, 1);
}

/* the KeyWest state machine (Linux i2c-powermac.c), polled: after the
 * address phase each acked byte raises DATA; the next byte goes out, or
 * STOP after the last one */
static int kw_write_block_locked(uint8 addr, uint8 sub, const uint8 *buf, int len)
{
    uint8 isr;
    int ret = 0, i;

    /* a STOP requested while the bus was already idle stays latched and
       would end this transfer right after the address byte */
    if (kw_rd(KW_CONTROL) & KW_CTL_STOP) {
        for (i = 0; i < 100 && (kw_rd(KW_CONTROL) & KW_CTL_STOP); i++)
            udelay(10);
        if (kw_rd(KW_CONTROL) & KW_CTL_STOP)
            kw_wr(KW_CONTROL, 0);
    }
    kw_wr(KW_MODE, KW_MODE_STDSUB);
    kw_wr(KW_ADDR, addr & 0xfe);
    kw_wr(KW_SUBADDR, sub);
    kw_wr(KW_ISR, KW_IRQ_MASK);
    kw_wr(KW_CONTROL, KW_CTL_XADDR);

    isr = kw_wait();
    if (!(isr & KW_IRQ_ADDR))
        ret = -2;
    else if (!(kw_rd(KW_STATUS) & KW_STAT_AAK)) {
        ret = -1;
        /* no answer: the controller stops by itself (ADDR and STOP
           together); asking again would leave a STOP latched */
        if (!(isr & KW_IRQ_STOP))
            kw_wr(KW_CONTROL, KW_CTL_STOP);
    } else
        kw_wr(KW_DATA, *buf++);
    kw_wr(KW_ISR, KW_IRQ_ADDR);

    while (ret == 0 && len > 0) {
        len--;
        isr = kw_wait();
        if (!(isr & KW_IRQ_DATA))
            ret = -2;
        else if (!(kw_rd(KW_STATUS) & KW_STAT_AAK)) {
            ret = -1;
            kw_wr(KW_CONTROL, KW_CTL_STOP);
        } else if (len > 0)
            kw_wr(KW_DATA, *buf++);
        else
            kw_wr(KW_CONTROL, KW_CTL_STOP);
        kw_wr(KW_ISR, KW_IRQ_DATA);
    }
    if (ret != -2) {
        for (i = 0; i < 1000 && !(kw_rd(KW_ISR) & KW_IRQ_STOP); i++)
            udelay(10);
        kw_wr(KW_ISR, KW_IRQ_STOP);
    }
    return ret;
}

static void onyx_init(void)
{
    static const uint8 regs[][2] = {
        { 65, 0xf8 }, { 66, 0xf8 },     /* DAC attenuation: -3.5 dB (0xff = 0 dB) */
        { 67, 0xc0 },                   /* control: MRST | SRST, normal operation */
        { 68, 0x00 },                   /* DAC control: both channels unmuted */
        { 69, 0x00 },                   /* no de-emphasis */
        { 70, 0x04 },                   /* DAC filter */
        { 71, 0x01 },                   /* output phase inverted (as Linux) */
        { 72, 0x07 },                   /* ADC: line in, -1 dB */
        { 75, 0x04 },                   /* ADC high-pass filter */
        { 77, 0x04 }, { 78, 0x02 }, { 79, 0x00 }, { 80, 0x01 }  /* S/PDIF channel status */
    };
    uint32 i;
    int r;

    /* probe: mute the DAC. Only the PowerBook's Onyx answers at 0x8c */
    r = kw_write(ONYX_I2C, 68, 0x03);
    if (r != 0) {
        IExec->DebugPrintF("[macmini.audio] no Onyx codec at I2C %02lx (%ld): Toonie\n",
                           (uint32)ONYX_I2C, (int32)r);
        return;
    }
    onyx_present = 1;
    /* hardware reset, as onyx_init_codec: out, in, out of reset, 1 ms each */
    wr8(GPIO_HW_RESET, (rd8(GPIO_HW_RESET) & ~GPIO_OUT_DATA) | GPIO_OUT_ENABLE | GPIO_OUT_DATA);
    udelay(1000);
    wr8(GPIO_HW_RESET, (rd8(GPIO_HW_RESET) & ~GPIO_OUT_DATA) | GPIO_OUT_ENABLE);
    udelay(1000);
    wr8(GPIO_HW_RESET, (rd8(GPIO_HW_RESET) & ~GPIO_OUT_DATA) | GPIO_OUT_ENABLE | GPIO_OUT_DATA);
    udelay(1000);
    for (i = 0; i < sizeof regs / sizeof regs[0]; i++) {
        r = kw_write(ONYX_I2C, regs[i][0], regs[i][1]);
        if (r != 0) {
            IExec->DebugPrintF("[macmini.audio] Onyx register %ld: write failed (%ld)\n",
                               (int32)regs[i][0], (int32)r);
            return;
        }
    }
    IExec->DebugPrintF("[macmini.audio] Onyx codec (PowerBook) set up, reset GPIO %02lx\n",
                       (uint32)rd8(GPIO_HW_RESET));
}

/* --- output volume (Onyx only; the Toonie DAC has none) ---
 * The DAC attenuation registers (65/66) step 0.5 dB from 0xff = 0 dB down
 * to 0x81 = -63 dB; 0x80 is the floor Linux uses for "muted". AHI's Fixed
 * volume (0x10000 = 0 dB) is rounded to the nearest 0.5 dB step without
 * libm: t starts at the -0.25 dB boundary (10^(-0.25/20) = 63677 / 65536)
 * and moves down 0.5 dB (10^(-0.5/20) = 61871 / 65536) per step. */
#define ONYX_ATTEN_MIN_FIXED    46      /* 0x10000 * 10^(-63/20) */
#define TAS_VOL_MIN_FIXED       21      /* TAS3004: 0x10000 * 10^(-70/20) */

static uint32 out_vol = 43555;          /* -3.5 dB, as onyx_init sets */

/* A second factor on top of AHI's output volume. AHI sets the output
 * volume back to its preferences value whenever a program allocates
 * audio, so a volume key can't use it; the master volume is the driver's
 * own, stays until the next boot, and is what the keys change. */
static uint32 master_vol = 0x10000;

static uint8 onyx_atten(uint32 vol)
{
    uint64 v = (uint64)vol << 16, t = (uint64)0x10000 * 63677;
    int steps = 0;

    if (vol >= 0x10000)
        return 0xff;
    while (steps < 126 && v < t) {
        t = (t * 61871) >> 16;
        steps++;
    }
    return 0xff - steps;
}

static int tas_present;
static int tas_write_vol(uint32 vol);

/* 0 = Toonie (Mac mini), 1 = Onyx (PowerBook5,7), 2 = TAS3004 (5,6) */
int hw_codec(void)
{
    return onyx_present ? 1 : tas_present ? 2 : 0;
}

int hw_has_volume(void)
{
    return onyx_present || tas_present;
}

uint32 hw_volume_min(void)
{
    return onyx_present ? ONYX_ATTEN_MIN_FIXED : tas_present ? TAS_VOL_MIN_FIXED : 0x10000;
}

uint32 hw_volume(void)
{
    return hw_has_volume() ? out_vol : 0x10000;
}

/* 0 mutes both channels (register 68); 1 = done, 0 = no hardware volume */
static int write_volume(uint32 ahi_vol, uint32 master)
{
    uint32 vol;
    uint8 a;
    int r;

    if (ahi_vol > 0x10000)
        ahi_vol = 0x10000;
    if (master > 0x10000)
        master = 0x10000;
    vol = (uint32)(((uint64)ahi_vol * master) >> 16);
    if (tas_present) {
        /* the volume register is linear: 0 = mute, 0x010000 = 0 dB */
        r = tas_write_vol(vol);
        IExec->DebugPrintF("[macmini.audio] TAS3004 volume %08lx (%ld)\n", vol, (int32)r);
        return r == 0;
    }
    if (!onyx_present)
        return 0;
    a = vol ? onyx_atten(vol) : 0x80;
    r = kw_write(ONYX_I2C, 65, a);
    if (r == 0)
        r = kw_write(ONYX_I2C, 66, a);
    if (r == 0)
        r = kw_write(ONYX_I2C, 68, vol ? 0x00 : 0x03);
    IExec->DebugPrintF("[macmini.audio] volume %08lx: attenuation %02lx%s (%ld)\n",
                       vol, (uint32)a, vol ? "" : ", muted", (int32)r);
    return r == 0;
}

int hw_set_volume(uint32 vol)
{
    if (vol > 0x10000)
        vol = 0x10000;
    if (!write_volume(vol, master_vol))
        return 0;
    out_vol = vol;
    return 1;
}

uint32 hw_master(void)
{
    return hw_has_volume() ? master_vol : 0x10000;
}

/* 0 mutes; 1 = done, 0 = no hardware volume */
int hw_set_master(uint32 vol)
{
    if (vol > 0x10000)
        vol = 0x10000;
    if (!write_volume(out_vol, vol))
        return 0;
    master_vol = vol;
    return 1;
}

/* --- input (Onyx only) ---
 * Register 72, ADC control: bit 5 = microphone (0 = line in), bits 0-4 =
 * 8 + gain in dB, -4..+20 dB (Linux onyx.h). Linux layout 64 wires the
 * ADC to line in and microphone. AHI's Fixed gain is rounded to whole dB:
 * gain_steps[k] is the boundary between -4 + k and -3 + k dB. */
#define ONYX_ADC_MIC    0x20

static const uint32 gain_steps[24] = {
    43801, 49145, 55142, 61870, 69419, 77890, 87394, 98057, 110022, 123447,
    138510, 155410, 174373, 195650, 219523, 246309, 276363, 310084, 347920,
    390373, 438006, 491451, 551417, 618700
};
static int in_sel;                      /* 0 = line in, as onyx_init sets */
static int in_db = -1;                  /* register 72 = 0x07 */

static int adc_write(void)
{
    uint8 v = (in_sel ? ONYX_ADC_MIC : 0) | (uint8)(8 + in_db);
    int r = kw_write(ONYX_I2C, 72, v);

    IExec->DebugPrintF("[macmini.audio] input %s, gain %ld dB: ADC control %02lx (%ld)\n",
                       in_sel ? "microphone" : "line in", (int32)in_db, (uint32)v, (int32)r);
    return r == 0;
}

int hw_has_record(void)
{
#ifdef MMA_G5
    return 0;                           /* not tried yet */
#endif
    return onyx_present;
}

int hw_input(void)
{
    return in_sel;
}

int hw_set_input(int in)
{
    if (!onyx_present || in < 0 || in >= MMA_INPUTS)
        return 0;
    in_sel = in;
    return adc_write();
}

uint32 hw_gain(void)
{
    /* the middle of the step: between its two boundaries */
    int k = in_db + 4;

    if (k == 0)
        return MMA_GAIN_MIN;
    if (k == 24)
        return MMA_GAIN_MAX;
    return (gain_steps[k - 1] + gain_steps[k]) / 2;
}

int hw_set_gain(uint32 gain)
{
    int k = 0;

    if (!onyx_present)
        return 0;
    while (k < 24 && gain >= gain_steps[k])
        k++;
    in_db = k - 4;
    return adc_write();
}

/* --- PowerBook5,6 (layout-id 70): TAS3004 codec ---
 * At I2C 0x6a (8-bit form) on the same KeyWest bus, with the Mac mini's
 * mute/detect GPIOs and the 5,7's hw-reset (0x75, data 0 = in reset).
 * Set-up as Linux's tas.c tas_reset_init: reset, 64 fs bit clock, I2S
 * 24 bit, DRC off, bass and treble 0 dB, analog powered up, input A.
 * Linux leaves the volume and the mixer at 0 (silent) for user space:
 * here the PCM mixer slot is 0 dB and the volume is AHI's output volume.
 * The TAS3004 has no ADC: its inputs only reach the analog mixer, so no
 * recording. Volume (reg 4, 2 x 24 bit) is 0x010000 at 0 dB, i.e. AHI's
 * Fixed value as it is; the mixer (reg 7/8, 3 x 24 bit) is 0x100000. */
#define TAS_I2C         0x6a
#define TAS_REG_MCS     0x01
#define TAS_REG_DRC     0x02
#define TAS_REG_VOL     0x04
#define TAS_REG_TREBLE  0x05
#define TAS_REG_BASS    0x06
#define TAS_REG_LMIX    0x07
#define TAS_REG_RMIX    0x08
#define TAS_REG_ACR     0x40
#define TAS_REG_MCS2    0x43
#define TAS_MCS_I2S_64_24 0x63          /* SCLK64 | I2S | 24 bit */
#define TAS_ACR_PDOWN   0x01
#define TAS_TONE_0DB    114             /* tas3004_treble_table[36] */

static void gpio_reset(int in_reset)
{
    wr8(GPIO_HW_RESET, (rd8(GPIO_HW_RESET) & ~GPIO_OUT_DATA) | GPIO_OUT_ENABLE |
                       (in_reset ? 0 : GPIO_OUT_DATA));
}

static int tas_write_vol(uint32 vol)
{
    uint8 b[6];
    int r;

    if (vol > 0xffffff)
        vol = 0xffffff;
    b[0] = b[3] = vol >> 16;
    b[1] = b[4] = vol >> 8;
    b[2] = b[5] = vol;
    r = kw_write_block(TAS_I2C, TAS_REG_VOL, b, 6);
    __asm__ volatile ("mftb %0" : "=r" (kw_hold_tb));
    kw_hold = 1;
    return r;
}

static void tas_init(void)
{
    static const uint8 drc[6] = { 0x51, 0x02, 0x77, 0xb0, 0x60, 0xa0 };  /* off */
    static const uint8 mix[9] = { 0x10, 0x00, 0x00, 0, 0, 0, 0, 0, 0 };  /* PCM 0 dB */
    uint8 amp = rd8(GPIO_AMP_MUTE), hp = rd8(GPIO_HP_MUTE);
    int r;

    /* the PowerBook5,6's firmware leaves the TAS3004 in reset (hw-reset an
       output at data 0: GPIO 04), where it does not answer on I2C. Take it
       out first, but only where the firmware made the pin an output: on
       the Mac mini nothing drives it */
    if ((rd8(GPIO_HW_RESET) & (GPIO_OUT_ENABLE | GPIO_OUT_DATA)) == GPIO_OUT_ENABLE) {
        IExec->DebugPrintF("[macmini.audio] codec reset line held (GPIO %02lx): releasing\n",
                           (uint32)rd8(GPIO_HW_RESET));
        gpio_reset(0);
        udelay(10000);
    }
    /* probe: only the PowerBook5,6's TAS3004 answers at 0x6a */
    r = kw_write(TAS_I2C, TAS_REG_ACR, TAS_ACR_PDOWN);
    if (r != 0) {
        IExec->DebugPrintF("[macmini.audio] no TAS3004 at I2C %02lx (%ld)\n",
                           (uint32)TAS_I2C, (int32)r);
        return;
    }
    gpio_mute(GPIO_AMP_MUTE, 1);
    gpio_mute(GPIO_HP_MUTE, 1);
    udelay(5000);
    gpio_reset(0);
    udelay(5000);
    gpio_reset(1);
    udelay(20000);
    gpio_reset(0);
    udelay(10000);
    wr8(GPIO_AMP_MUTE, amp);
    wr8(GPIO_HP_MUTE, hp);

    r = kw_write(TAS_I2C, TAS_REG_MCS, TAS_MCS_I2S_64_24);
    if (!r) r = kw_write(TAS_I2C, TAS_REG_ACR, TAS_ACR_PDOWN);
    if (!r) r = kw_write(TAS_I2C, TAS_REG_MCS2, 0);
    if (!r) r = kw_write_block(TAS_I2C, TAS_REG_DRC, drc, 6);
    if (!r) r = kw_write(TAS_I2C, TAS_REG_TREBLE, TAS_TONE_0DB);
    if (!r) r = kw_write(TAS_I2C, TAS_REG_BASS, TAS_TONE_0DB);
    if (!r) r = kw_write_block(TAS_I2C, TAS_REG_LMIX, mix, 9);
    if (!r) r = kw_write_block(TAS_I2C, TAS_REG_RMIX, mix, 9);
    if (!r) r = tas_write_vol(out_vol);
    if (!r) r = kw_write(TAS_I2C, TAS_REG_ACR, 0);  /* analog on, input A */
    if (r) {
        IExec->DebugPrintF("[macmini.audio] TAS3004 set-up failed (%ld)\n", (int32)r);
        return;
    }
    tas_present = 1;
    IExec->DebugPrintF("[macmini.audio] TAS3004 codec (PowerBook5,6) set up, volume %08lx\n", out_vol);
}

void hw_init(void)
{
    hw_dump("before init");
    IExec->DebugPrintF("[macmini.audio] GPIO amp %02lx hp %02lx detect %02lx\n",
                       (uint32)rd8(GPIO_AMP_MUTE), (uint32)rd8(GPIO_HP_MUTE), (uint32)rd8(GPIO_HP_DETECT));
#ifdef MMA_G5
    /* the codec comes out of the firmware in reset; it needs its clock first */
    wr8(GPIO_CLOCK_MUX, GPIO_OUT_ENABLE);
    udelay(2000);
    if (!(rd8(GPIO_HW_RESET) & GPIO_OUT_DATA)) {
        wr8(GPIO_HW_RESET, GPIO_OUT_ENABLE | GPIO_OUT_DATA);
        udelay(2000);
    }
#endif
    IExec->Disable();
#ifndef MMA_G5                          /* K2 has these clocks on, and other things in this register */
    fcr_set(KEYLARGO_FCR3, KL3_CLK_45_ENABLE | KL3_CLK_49_ENABLE | KL3_I2S0_CLK18_ENABLE);
#endif
    fcr_set(KEYLARGO_FCR1, KL1_I2S0_ENABLE | KL1_I2S0_CELL_ENABLE);
    IExec->Enable();
    onyx_init();
#ifndef MMA_G5
    if (!onyx_present)
        tas_init();
#endif
    hw_dump("after init");
}

/* mclk / sclk divider encodings (i2sbus-pcm.c) */
static int sf_mclkdiv(uint32 div, uint32 *out)
{
    uint32 d;

    switch (div) {
    case 1:  *out |= 0x14u << I2S_SF_MCLKDIV_SHIFT; return 0;
    case 3:  *out |= 0x13u << I2S_SF_MCLKDIV_SHIFT; return 0;
    case 5:  *out |= 0x12u << I2S_SF_MCLKDIV_SHIFT; return 0;
    case 14: *out |= 0x0eu << I2S_SF_MCLKDIV_SHIFT; return 0;
    }
    if (div & 1)
        return -1;
    d = div / 2 - 1;
    if (d == 0x14 || d == 0x13 || d == 0x12 || d == 0x0e)
        return -1;
    *out |= (d & 0x1f) << I2S_SF_MCLKDIV_SHIFT;
    return 0;
}

static int sf_sclkdiv(uint32 div, uint32 *out)
{
    uint32 d;

    switch (div) {
    case 1: *out |= 0x8u << I2S_SF_SCLKDIV_SHIFT; return 0;
    case 3: *out |= 0x9u << I2S_SF_SCLKDIV_SHIFT; return 0;
    }
    if (div & 1)
        return -1;
    d = div / 2 - 1;
    if (d == 8 || d == 9)
        return -1;
    *out |= (d & 0xf) << I2S_SF_SCLKDIV_SHIFT;
    return 0;
}

int hw_set_format(uint32 rate)
{
    static const struct { uint32 hz, sel; } clocks[3] = {
        { 18432000, I2S_SF_CLOCK_SOURCE_18MHz },
        { 45158400, I2S_SF_CLOCK_SOURCE_45MHz },
        { 49152000, I2S_SF_CLOCK_SOURCE_49MHz },
    };
    uint32 mclk = rate * SYSCLOCK_FACTOR, sf = 0, dws, i;
    int n;

    for (i = 0; i < 3; i++)
        if (clocks[i].hz % mclk == 0)
            break;
    if (i == 3)
        return -1;
    sf = clocks[i].sel;
    if (sf_mclkdiv(clocks[i].hz / mclk, &sf) || sf_sclkdiv(SYSCLOCK_FACTOR / BUS_FACTOR, &sf))
        return -1;
    sf |= I2S_SF_SCLK_MASTER | I2S_SF_SERIAL_FORMAT_I2S_64X;
    dws = (2u << I2S_DWS_NUM_CHANNELS_IN_SHIFT) | I2S_DWS_DATA_IN_16BIT |
          (2u << I2S_DWS_NUM_CHANNELS_OUT_SHIFT) | I2S_DWS_DATA_OUT_16BIT;

    if (rd32le(I2S0_BASE + I2S_SERIAL_FORMAT) == sf &&
        rd32le(I2S0_BASE + I2S_DATA_WORD_SIZES) == dws &&
        (rd32le(MACIO_BASE + KEYLARGO_FCR1) & KL1_I2S0_CLK_ENABLE_BIT)) {
        IExec->DebugPrintF("[macmini.audio] format %ld Hz already set (SF %08lx)\n", rate, sf);
        return 0;
    }

    /* the format can only change with the clocks stopped */
    fcr_clear(KEYLARGO_FCR1, KL1_I2S0_CLK_ENABLE_BIT);
    for (n = 0; n < 100; n++) {
        if (rd32le(I2S0_BASE + I2S_INTR_CTL) & I2S_PENDING_CLOCKS_STOPPED)
            break;
        udelay(5000);
    }
    wr32le(I2S0_BASE + I2S_INTR_CTL, I2S_PENDING_CLOCKS_STOPPED);
    wr32le(I2S0_BASE + I2S_SERIAL_FORMAT, sf);
    wr32le(I2S0_BASE + I2S_DATA_WORD_SIZES, dws);
    fcr_set(KEYLARGO_FCR1, KL1_I2S0_ENABLE);
    fcr_set(KEYLARGO_FCR1, KL1_I2S0_CELL_ENABLE);
    fcr_set(KEYLARGO_FCR1, KL1_I2S0_CLK_ENABLE_BIT);
    udelay(1000);
    IExec->DebugPrintF("[macmini.audio] format %ld Hz: SF %08lx DWS %08lx (clock stop wait %ld)\n",
                       rate, sf, dws, n);
    hw_dump("format set");
    return 0;
}

static uint32 phys_of(void *va)
{
    struct MMUIFace *IMMU;
    APTR stack;
    uint32 pa;

    IMMU = (struct MMUIFace *)IExec->GetInterface((struct Library *)(*(struct ExecBase **)4), "mmu", 1, NULL);
    if (!IMMU)
        return (uint32)va;
    stack = IExec->SuperState();
    pa = (uint32)IMMU->GetPhysicalAddress(va);
    if (stack)
        IExec->UserState(stack);
    IExec->DropInterface((struct Interface *)IMMU);
    return pa;
}

/* one contiguous, locked block: the command list (64-byte aligned), then
   the period buffers */
static int ring_alloc(struct mma_ring *r, uint32 dma, uint16 cmd);

int hw_ring_alloc(struct mma_ring *r)
{
    return ring_alloc(r, I2S0_TXDMA, OUTPUT_MORE);
}

int hw_ring_alloc_in(struct mma_ring *r)
{
    return ring_alloc(r, I2S0_RXDMA, INPUT_MORE);
}

static int ring_alloc(struct mma_ring *r, uint32 dma, uint16 cmd)
{
    uint32 cmdbytes = 128, size = cmdbytes + MMA_NPER * MMA_PER_BYTES, i;
    struct mma_dbdma_cmd *c;

    r->block = IExec->AllocVecTags(size,
                                   AVT_Type, MEMF_SHARED,
                                   AVT_Contiguous, TRUE,
                                   AVT_Lock, TRUE,
                                   AVT_PhysicalAlignment, 4096,
                                   AVT_Alignment, 4096,
                                   AVT_ClearWithValue, 0,
                                   TAG_DONE);
    if (!r->block)
        return -1;
    r->phys = phys_of(r->block);
    r->dma = dma;
    r->cmd = (struct mma_dbdma_cmd *)r->block;
    for (i = 0; i < MMA_NPER; i++) {
        r->buf[i] = r->block + cmdbytes + i * MMA_PER_BYTES;
        c = &r->cmd[i];
        st16le(&c->req_count, MMA_PER_BYTES);
        st16le(&c->command, cmd | INTR_ALWAYS);
        st32le(&c->phy_addr, r->phys + cmdbytes + i * MMA_PER_BYTES);
        st32le(&c->cmd_dep, 0);
        st16le(&c->res_count, 0);
        st16le(&c->xfer_status, 0);
    }
    c = &r->cmd[MMA_NPER];
    st16le(&c->req_count, 0);
    st16le(&c->command, DBDMA_NOP | BR_ALWAYS);
    st32le(&c->phy_addr, 0);
    st32le(&c->cmd_dep, r->phys);
    st16le(&c->res_count, 0);
    st16le(&c->xfer_status, 0);
    IExec->CacheClearE(r->block, size, CACRF_ClearD);
    IExec->DebugPrintF("[macmini.audio] %s ring %p phys %08lx, %ld x %ld bytes\n",
                       cmd == INPUT_MORE ? "input" : "output",
                       r->block, r->phys, (uint32)MMA_NPER, (uint32)MMA_PER_BYTES);
    return 0;
}

void hw_ring_free(struct mma_ring *r)
{
    if (r->block)
        IExec->FreeVec(r->block);
    r->block = NULL;
}

static void dma_stop(uint32 ch)
{
    int n;

    wr32le(ch + DBDMA_CONTROL, (RUN | PAUSE | FLUSH | WAKE | DEAD) << 16);
    for (n = 0; n < 1000 && (rd32le(ch + DBDMA_STATUS) & ACTIVE); n++)
        udelay(10);
}

void hw_dma_stop(void)
{
    dma_stop(I2S0_TXDMA);
}

void hw_dma_stop_ring(struct mma_ring *r)
{
    dma_stop(r->dma ? r->dma : I2S0_TXDMA);
}

void hw_dma_start(struct mma_ring *r)
{
    int i;

    dma_stop(r->dma);
    for (i = 0; i < MMA_NPER; i++)
        st16le(&r->cmd[i].xfer_status, 0);
    IExec->CacheClearE(r->block, 128 + MMA_NPER * MMA_PER_BYTES, CACRF_ClearD);
    wr32le(r->dma + DBDMA_INTR_SEL, 0);             /* interrupt on INTR_ALWAYS only */
    wr32le(r->dma + DBDMA_BR_SEL, 0);
    wr32le(r->dma + DBDMA_WAIT_SEL, 0);
    wr32le(r->dma + DBDMA_CMDPTR_HI, 0);
    wr32le(r->dma + DBDMA_CMDPTR, r->phys);
    wr32le(r->dma + DBDMA_CONTROL, (RUN << 16) | RUN);
}

uint32 hw_dma_status(void)
{
    return rd32le(I2S0_TXDMA + DBDMA_STATUS);
}

/* a period's command has completed: its xfer_status was written; clear it */
int hw_period_done(struct mma_ring *r, int i)
{
    if (ld16le(&r->cmd[i].xfer_status) == 0)
        return 0;
    st16le(&r->cmd[i].xfer_status, 0);
    return 1;
}
