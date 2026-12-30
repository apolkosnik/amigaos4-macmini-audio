/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 Adam Polkosnik */
/*
 * g5.audio: the same driver for the Power Mac G5 PowerMac11,2 ("Q63" in its
 * firmware): an Onyx codec at the PowerBook's place, other GPIOs, and no
 * interrupt from mac-io, so a timer looks after the DMA rings.
 *
 * The GPIOs are from the list this very model's Open Firmware has for
 * itself. They differ from G5 to G5, and other GPIOs do other things: 0x76,
 * the clock mux of some models, stops the processor's time base here. So
 * wr8() refuses every GPIO that is not in this list.
 */
#ifndef MMA_G5_H
#define MMA_G5_H
#define GPIO_HW_RESET   (MACIO_BASE + 0x5a)     /* all active low */
#define GPIO_LINE_MUTE  (MACIO_BASE + 0x7e)
#define GPIO_HP_MUTE    (MACIO_BASE + 0x7f)
#define GPIO_AMP_MUTE   (MACIO_BASE + 0x80)     /* the internal speaker */
#define GPIO_CLOCK_MUX  (MACIO_BASE + 0x81)     /* 0: the codec's clock from i2s-a */
#define GPIO_HP_DETECT  (MACIO_BASE + 0x7c)
#define GPIO_WRITE_OK(a) ((a) == GPIO_HW_RESET || ((a) >= GPIO_LINE_MUTE && (a) <= GPIO_CLOCK_MUX))
#endif
