/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 Adam Polkosnik */
/*
 * macmini.audio - Mac mini G4 (PowerMac10,1) built-in audio for AHI.
 *
 * Hardware: MacIO (Intrepid) at 0x80000000, I2S cell i2s-a at +0x10000,
 * its output DBDMA channel at +0x8000, a "Toonie" DAC with no control
 * port (fixed 16-bit stereo, big endian, 64 bit clocks per frame, master
 * clock 256 x the sample rate). Interrupts: output DMA = OpenPIC source
 * 0x01 (edge) = intNum 17 on the patched 4.1 kernel.
 */
#ifndef MMA_HW_H
#define MMA_HW_H

#include <exec/types.h>

#define MACIO_BASE      0x80000000u
#define I2S0_BASE       (MACIO_BASE + 0x10000)
#define I2S0_TXDMA      (MACIO_BASE + 0x8000)
#define I2S0_TX_INTNUM  (16 + 0x01)

/* period ring */
#define MMA_NPER        4
#define MMA_PER_FRAMES  1024
#define MMA_FRAME_BYTES 4
#define MMA_PER_BYTES   (MMA_PER_FRAMES * MMA_FRAME_BYTES)

struct mma_dbdma_cmd {          /* little-endian fields */
    uint16 req_count;
    uint16 command;
    uint32 phy_addr;
    uint32 cmd_dep;
    uint16 res_count;
    uint16 xfer_status;
};

struct mma_ring {
    uint8  *block;              /* AllocVecTags block */
    struct mma_dbdma_cmd *cmd;  /* MMA_NPER + 1 commands */
    uint8  *buf[MMA_NPER];
    uint32  phys;               /* physical address of block */
};

extern struct ExecIFace *IExec;

int  hw_rates(void);
uint32 hw_rate(int i);
int  hw_rate_index(uint32 freq);
void hw_init(void);
int  hw_set_format(uint32 rate);
int  hw_ring_alloc(struct mma_ring *r);
void hw_ring_free(struct mma_ring *r);
void hw_dma_start(struct mma_ring *r);
void hw_dma_stop(void);
uint32 hw_dma_status(void);
int  hw_period_done(struct mma_ring *r, int i);
void hw_dump(const char *why);
int  hw_headphones(void);
void hw_outputs_update(void);
void hw_outputs_mute(void);

#endif
