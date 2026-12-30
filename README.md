# macmini.audio: built-in audio for AmigaOS 4 on the Mac Mini G4

This is an AHI driver for the built-in audio of the Mac Mini G4
(PowerMac10,1): the I2S interface in the Intrepid MacIO chip, which feeds a
"Toonie" DAC. The DAC drives both the internal speaker and the headphone
jack.

It also works on the 17" PowerBook G4 (PowerBook5,7), whose I2S output
feeds an "Onyx" codec (TI PCM3052) instead. The driver looks for the Onyx
on MacIO's I2C bus (address 0x8c) and, if it answers, resets it and sets
it up (unmuted, -3.5 dB); the speaker, jack and headphone-detect GPIOs are
at the same addresses as on the Mac mini. Tested by ear with AHI playback
from AmigaOS 4.1.

Since 6.5 it also works on the 15" PowerBook G4 of early 2005
(PowerBook5,6), whose codec is a TAS3004 at I2C address 0x6a. Its firmware
leaves the codec held in reset; the driver releases it, resets it and sets
it up as Linux's `tas.c` does, with the PCM mixer at 0 dB and the volume
under AHI's control (-70 to 0 dB). Tested by ear with AHI playback. The
TAS3004 has no ADC, so there is no recording on this machine.

**Status:** experimental. Playback has been tested on one real
Mac Mini G4 running AmigaOS 4.1 with a kernel patched to deliver the Mac
Mini's interrupts, which is not public (see
[Requirements](#requirements)). There, the boot-time tone test completes
95 DMA periods in 2 seconds (about 93 expected) with one interrupt per
period, and AHI playback at 44.1 kHz runs without underruns.

## Installing

1. Copy `macmini.audio` to `DEVS:AHI/`.
2. Copy `MACMINI` to `DEVS:AudioModes/`.
3. In `Prefs/AHI`, choose the mode `Mac G4:16 bit stereo++` for the
   music unit (and for the others if you like), then save.

There are two modes:

| Mode | What it is |
|---|---|
| `Mac G4:16 bit stereo++` | 16-bit stereo with panning. |
| `Mac G4:16 bit mono` | 16-bit mono, sent to both channels. |

The DAC runs at 32 000, 44 100 or 48 000 Hz. Any other mixing frequency is
rounded to the nearest of these.

**Headphones:** plugging headphones in mutes the internal speaker;
unplugging them turns it back on. The headphone output always stays on.

**Volume:** the Toonie DAC has no control port, so there is no hardware
volume. AHI's own (software) volume still works.

## Requirements

- A Mac Mini G4, a PowerBook5,6 or a PowerBook5,7. The driver addresses the MacIO chip at
  its fixed physical address `0x80000000` and does not check the machine
  type, so do not install it on anything else.
- A kernel that delivers OpenPIC interrupts with AmigaOS interrupt number
  16 + *n* for OpenPIC source *n*, as the AmigaOS 4.0 Mac Mini kernel
  numbers them. The output DMA is source 1, so the driver uses interrupt
  17. The stock AmigaOS 4.1 kernels have no OpenPIC support; the 4.1
  kernel used for testing was patched for it and is not public.
- MacIO's registers must be reachable from the driver at their physical
  address (mapped 1:1).
- The driver has not been tried with the official AmigaOS 4.0 Mac Mini
  kernel. It numbers interrupts the same way, but whether it maps MacIO
  as the driver expects is untested.

## mmaudiotest.kmod

A hardware test that runs at boot, before AHI exists. Listed as a
`MODULE` in a Kicklayout entry, it plays a 2-second 375 Hz tone at 48 kHz
through the same hardware code as the driver, then reports through
`DebugPrintF`:

    [mmaudiotest] 2 s: 95 periods done (expect ~93), 96 DMA interrupts

It also prints the I2S and DMA registers before, during and after playing.
If the tone is heard but no interrupts are counted, the interrupt routing
is the problem; if no periods complete, the DMA or the clocks are.

## Debug output

The driver writes its progress through `DebugPrintF`, each line starting
with `[macmini.audio]`: the register state at set-up, the sample rate and
clock divisors it chose, headphone changes, and at each stop the number of
periods played and underruns.

## Building

The code uses no C library (`-nostdlib`), so it does not depend on the
newlib version of the machine it runs on. With an adtools
`ppc-amigaos-gcc` cross-compiler and the AmigaOS 4 SDK (which includes the
AHI headers):

    make CC=ppc-amigaos-gcc

This builds `build/macmini.audio`, `build/mmaudiotest.kmod` and
`build/MACMINI` (the last with Python 3). Built with gcc 11.3.0 and
binutils 2.23.2 (adtools), against SDK 54.25, with no warnings. On
AmigaOS 4 with the SDK installed, `make CC=gcc` should work.

| File | What it is |
|---|---|
| `src/driver.c` | The AHI driver: library, `AHIsub` interface, mixing and timing. |
| `src/hw.c`, `src/hw.h` | Hardware layer: clocks, I2S format, DMA ring, mute and headphone GPIOs. |
| `src/test.c` | `mmaudiotest.kmod`. |
| `mkmodes.py` | Writes the `MACMINI` audio mode file. |
| `kmod.ld` | Linker script for the Kickstart module layout. |

## How it works

- **Clocks and format.** The driver enables the I2S0 cell and its clocks
  in the MacIO feature control registers (FCR1, FCR3). It then picks
  whichever of the 18.4, 45.2 and 49.2 MHz clocks divides evenly into
  256 × the sample rate. The serial format is I2S with 64 bit clocks per
  frame, 16-bit stereo. The format can only change while the clocks are
  stopped, so the driver stops them, waits for the "clocks stopped"
  interrupt bit, programs the format and starts them again.
- **DMA.** One contiguous, locked block holds a DBDMA command list and
  four periods of 1024 frames. Each period is an `OUTPUT_MORE` command
  with an interrupt, and a final `NOP` branches back to the start, so the
  DMA loops without the CPU.
- **Mixing.** The DMA interrupt marks finished periods and causes a
  software interrupt. That refills each finished period by calling AHI's
  player and mixer hooks as often as needed. Mixed frames left over carry
  over to the next period. The driver tells AHI it does mixing and timing
  itself (`AHISF_MIXING | AHISF_TIMING`).
- **Outputs.** The amplifier mute, headphone mute and headphone detect
  lines are MacIO GPIOs (`0x70`, `0x6f` and the `0x67` interrupt GPIO, as
  Open Firmware's `gpio` node lists them), all active low.

The register values and clock divisor encodings follow the Linux
`snd-aoa` driver (`i2sbus`) and its `toonie` codec.

## Known gaps

- Mac mini and PowerBook5,6: no recording (no audio input or ADC). PowerBook5,7: since
  6.4, recording from line in or the microphone, with input gain from -4
  to +20 dB in 1 dB steps, at the playback rate. Not yet tested on the
  machine.
- Mac mini: no hardware volume or mute control from AHI (the Toonie DAC
  has none). PowerBook5,6 (TAS3004): -70 to 0 dB since 6.5. The
  PowerBook5,7's Onyx codec has it (since 6.3): AHI Prefs shows an
  output volume from -63 to 0 dB in 0.5 dB steps. The codec's volume
  itself is tested on the machine (through the master volume below);
  the slider in AHI Prefs is not.
- Master volume (since 6.6, where there is a hardware volume): AHI sets
  its output volume back to the preferences value every time a program
  allocates audio, so volume keys can't use it. The driver has a second
  factor for them that AHI never touches: open `macmini.audio` as a
  library, get its `main` interface and call
  `AHIsub_HardwareControl(attr, value, NULL)` with `0x8d4d4101` to set
  it (0x10000 = unchanged, 0 = mute), `0x8d4d4102` to read it, and
  `0x8d4d4103` for the smallest value above mute (0x10000 if the
  hardware has no volume). It is 100 % after every boot. The `MediaKeys`
  commodity of https://github.com/apolkosnik/amigaos4-pbkbd uses it for
  the PowerBook's volume keys; tested on the PowerBook5,7.
- The AHI audio ID uses hardware ID `0x00F4`, which is not an officially
  allocated AHI ID.
- No power management or sleep.

## License

GNU General Public License, version 2 or (at your option) any later
version (GPL-2.0-or-later). The full text of version 2 is in
[LICENSE](LICENSE). The hardware programming follows the Linux `snd-aoa`
driver, which is GPL-2.0.

Copyright (C) 2026 Adam Polkosnik

## Power Mac G5 (PowerMac11,2)

`make g5` builds `g5.audio` and the mode file `G5` from the same sources
(copy them to `DEVS:AHI/` and `DEVS:AudioModes/`). Playback only.

- The codec is the PowerBook's Onyx. The mute, reset and clock switches (GPIOs)
  are in other places, and they differ between G5 models. On this one, the
  clock switch of another model stops the processor's time base. So
  `src/g5.h` holds the list for this model only, and the driver refuses to
  write any other GPIO. **Don't use it on another G5.**
- No interrupt arrives from the sound unit there, so a timer looks at the
  buffers every 5 ms.

Tested on one machine on 2026-12-30: the internal speaker and the headphones
play cleanly, and the sound moves between them by itself when the plug goes in
or out (within about a third of a second). Line out is switched but not tested.
