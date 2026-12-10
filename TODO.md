# TODO

## PowerBook5,7 (Onyx, TI PCM3052)

1. **Hardware volume: test on the PowerBook.** Done in 6.3, untested.
   AHIDB_MinOutputVolume = 46 (-63 dB), Max = 0x10000; AHIC_OutputVolume
   writes Onyx registers 65/66 (0.5 dB steps) and mutes with register 68
   at 0. Check: the slider appears in AHI Prefs, changes the level, and
   the debug log shows "volume ...: attenuation ..". On the Mac mini the
   slider must stay absent (Min = Max = 0x10000).
2. **Headphone switching.** Same GPIOs as the Mac mini (amp-mute 0x70,
   lineout-mute 0x6f, detect 0x67), but not yet tested on the PowerBook.
   The jack is only polled while playing (driver.c interrupt path).
3. **Names.** Done in 6.3, untested: the AHI description follows the
   codec, and the modes are now "Mac G4:16 bit stereo++" / "... mono"
   (mode IDs unchanged, so saved AHI prefs still match).
4. **Recording: test on the PowerBook.** Written in 6.4, untested. Input
   ring on the rx DBDMA (MacIO + 0x8100, intNum 18), INPUT_MORE commands,
   periods handed to ahiac_SamplerFunc as AHIST_S16S; AHIC_Input (0 line
   in, 1 microphone) and AHIC_InputGain write Onyx register 72. Check:
   AHI Prefs shows the inputs and gain; a recorder (e.g. AHI's record
   test) gets sound from line in and from the microphone; the log shows
   "record start" / "record stop: N periods, 0 overruns"; playback while
   recording (full duplex) still works. Notes it was built from:
   - Inputs: Linux layout 64 (PowerBook5,7) wires the Onyx ADC to line-in
     (codec bit 2) and microphone (bit 3), with a FIXME that this may not
     be right for every machine. Offer both as AHI inputs.
   - Onyx register 72 (ADC control): bit 5 = microphone (0 = line-in),
     bits 0-4 = 8 + gain in dB, -4..+20 dB (Linux allows raw 3..28).
     onyx_init writes 0x07 (line-in, -1 dB). AHI Min/MaxInputGain =
     0x10000 * 10^(-4/20) .. 10^(20/20).
   - Input DMA: i2s-a reg = 10000 1000 / 8000 100 (tx) / 8100 100 (rx):
     rx DBDMA at MacIO + 0x8100, OpenPIC source 2 (edge) = intNum 18.
     The kernel patch already routes source 2 (pic.c, "i2s-a tx / rx").
   - Line-in detect: GPIO linein-detect@c (extint-gpio04), MacIO+0x50+0xc.
5. **S/PDIF out.** Layout 64 has LAYOUT_FLAG_COMBO_LINEOUT_SPDIF: optical
   out shares the line-out/headphone jack. Onyx register 77 bit 0 is
   DIGOUT_DISABLE; onyx_init writes 0x04 (bit 0 clear), as Linux, so the
   digital output may already be live: test with an optical cable before
   adding anything. combo-out-sense@16 (extint-gpio14) tells whether an
   optical plug is in. A second AHI output ("Digital") could toggle it.
6. **S/PDIF in.** i2s-b (layout 65) has a CS8416 receiver ("topaz", I2C
   0x22), Linux connection topaz_input; combo-in-sense@b (extint-gpio03)
   detects an optical plug in the line-in jack. Unused.

## PowerBook5,6 (TAS3004, layout-id 70)

Playback works since 6.5 (tested by ear, AHI and a direct DMA tone).
- **Volume slider:** check AHI Prefs shows -70..0 dB and changes the level.
- **Headphone switching:** GPIOs as on the Mac mini (amp-mute 0x70,
  headphone-mute 0x6f, headphone-detect 0x67); not tested.
- **Bass / treble / DRC:** the TAS3004 has them (registers 5, 6, 2); set
  to 0 dB / off. Not exposed in AHI.
- **No recording:** the TAS3004 has no ADC; line in and microphone only
  reach its analog mixer (mixer slot 2, "Monitor" in Linux).
- **Keyboard keys:** volume/mute (F3-F5), brightness (F1/F2) and eject
  probably arrive as plain F-keys from the internal USB keyboard (as Linux
  hid-apple implies); not checked yet. They would need a commodity
  (volume, eject) and a PMU backlight command (brightness).

## All machines

- Needs a kernel that delivers the Mac interrupts; that patch is Hyperion
  code and not public.
- AHI hardware ID 0x00F4 is not officially allocated.
- Only 32 / 44.1 / 48 kHz, 16-bit stereo; recording only on the PowerBook.
- No power management or sleep.
- Mac mini Toonie DAC has no hardware volume: software volume only.
