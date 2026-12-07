/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 Adam Polkosnik */
/*
 * mmaudiotest - Kickstart module for the netboot: at boot, play a 2-second
 * 375 Hz tone (48 kHz, 16-bit stereo) through the Mac mini's I2S output
 * with the same hardware code as macmini.audio, and log what happens:
 * DMA status, completed periods (polled), DMA interrupts (intNum 17).
 */
#include <exec/exec.h>
#include <exec/interrupts.h>
#include <exec/resident.h>
#include <dos/dos.h>
#include <proto/exec.h>

#include "hw.h"

struct ExecIFace *IExec;

static volatile uint32 irq_count;

static uint32 test_irq(struct ExceptionContext *ctx, struct ExecBase *sb, APTR data)
{
    irq_count++;
    return 1;
}

/* 375 Hz = 48000 / 128: a 128-frame sine table tiles every period */
static void fill_tone(int16 *p, uint32 frames)
{
    /* quarter wave of sin(2 pi k / 128) * 6000, k = 0..32 */
    static const int16 q[33] = {
        0, 294, 588, 879, 1168, 1453, 1734, 2009, 2296, 2539, 2806, 3049,
        3283, 3509, 3726, 3934, 4131, 4318, 4494, 4659, 4812, 4954, 5083,
        5199, 5303, 5395, 5473, 5538, 5590, 5629, 5654, 5666, 5670
    };
    uint32 i, k;
    int16 s;

    for (i = 0; i < frames; i++) {
        k = i & 127;
        if (k <= 32)       s = q[k];
        else if (k <= 64)  s = q[64 - k];
        else if (k <= 96)  s = -q[k - 64];
        else               s = -q[128 - k];
        p[2 * i] = s;
        p[2 * i + 1] = s;
    }
}

static void wait_us(uint32 us)
{
    uint32 start, now;
    __asm__ volatile ("mftb %0" : "=r" (start));
    do
        __asm__ volatile ("mftb %0" : "=r" (now));
    while (now - start < us * 42);
}

static APTR test_init(APTR unused, APTR seglist, struct ExecBase *sysbase)
{
    struct mma_ring ring = { 0 };
    struct Interrupt irq;
    uint32 i, done = 0, ms;

    IExec = (struct ExecIFace *)(*(struct ExecBase **)4)->MainInterface;
    IExec->DebugPrintF("[mmaudiotest] start\n");
    hw_init();
    if (hw_ring_alloc(&ring)) {
        IExec->DebugPrintF("[mmaudiotest] no DMA memory\n");
        return NULL;
    }
    for (i = 0; i < MMA_NPER; i++)
        fill_tone((int16 *)ring.buf[i], MMA_PER_FRAMES);
    if (hw_set_format(48000)) {
        IExec->DebugPrintF("[mmaudiotest] format failed\n");
        hw_ring_free(&ring);
        return NULL;
    }

    irq.is_Node.ln_Type = NT_EXTINTERRUPT;
    irq.is_Node.ln_Pri = 0;
    irq.is_Node.ln_Name = (STRPTR)"mmaudiotest DMA";
    irq.is_Data = NULL;
    irq.is_Code = (APTR)test_irq;
    IExec->AddIntServer(I2S0_TX_INTNUM, &irq);

    hw_dma_start(&ring);
    for (ms = 0; ms < 2000; ms++) {
        wait_us(1000);
        for (i = 0; i < MMA_NPER; i++)
            done += hw_period_done(&ring, i);
        if (ms == 5 || ms == 500)
            hw_dump(ms == 5 ? "playing 5 ms" : "playing 500 ms");
    }
    hw_dma_stop();
    IExec->RemIntServer(I2S0_TX_INTNUM, &irq);
    hw_dump("stopped");
    IExec->DebugPrintF("[mmaudiotest] 2 s: %ld periods done (expect ~93), %ld DMA interrupts\n",
                       done, irq_count);
    hw_ring_free(&ring);
    return NULL;
}

int32 _start(void)
{
    return RETURN_FAIL;
}

/* after timer/expansion, before the boot strap (bootmenu/strap) */
static const struct Resident test_res __attribute__((used)) = {
    RTC_MATCHWORD,
    (struct Resident *)&test_res,
    (APTR)(&test_res + 1),
    RTF_NATIVE | RTF_COLDSTART,
    1,
    NT_UNKNOWN,
    -40,
    "mmaudiotest",
    "mmaudiotest 1.0 (6.12.2026)\r\n",
    (APTR)test_init
};
