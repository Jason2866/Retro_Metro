<!--
SPDX-FileCopyrightText: 2026 Retro_Metro contributors
SPDX-License-Identifier: MIT
-->

# Vendored ZX Spectrum core: parts of ESPectrum

From [ESPectrum](https://github.com/EremusOne/ESPectrum) by Víctor Iborra (Eremus) and David Crespo, commit `5b11980` (2026-12-27): a complete firmware for ESP32 boards with VGA. Only its emulation is used here, cut down to the 48K and 128K. Its Z80 is jsanchezv's z80cpp.

| File | From | |
|---|---|---|
| `zx_z80.{h,cpp}`, `zx_z80operations.h` | `Z80_JLS/` | nearly unchanged |
| `zx_aysound.cpp` | `AySound.cpp` | nearly unchanged |
| `zx_cpu.cpp` | `CPU.cpp`, `MemESP.cpp` | cut down |
| `zx_ports.cpp`, `zx_video.cpp` | `Ports.cpp`, `Video.cpp` | cut down, video output rewritten |
| `zx_tape.cpp` | `Tape.cpp`, `Tape_TZX.cpp` | largely rewritten around the same pulse logic |
| `zx_snapshot.cpp` | `Snapshot.cpp` | rewritten after it |
| `zx_audio.cpp`, `zx_state.cpp` | | Retro_Metro's own |

## License

`LICENSE.espectrum` is the GNU GPL version 3, and the file headers say "or later": **GPL-3.0-or-later**. The glue (`../rm_zx.{h,cpp}`) is too.

ESPectrum's sources include system ROMs. They are not copied here; `rm_zx.cpp` reads them from the card.

## Changes from upstream

- Everything is in `namespace zx`, in files whose names are unique in `src/`, and runs from flash (`IRAM_ATTR` is empty: internal RAM for code is short).
- **Left out:** the +2A/+3, Pentagon and TK models, disks, the ULA "snow" effect, ULAplus, saving to tape, the menus, VGA, PS/2 and sound output.
- **Video:** draws RGB565 into a 320x240 buffer as the beam goes, border included.
- **Sound:** 16-bit samples at the output rate, the beeper averaged over each one. The AY carries the fraction of a tick from sample to sample; upstream's rounding would be 13 % flat at 32 kHz. Its noise generator keeps to 17 bits (upstream overflows an `int`).
- **Tape:** played from memory, with every length checked. It starts when the ROM or a loader listens and stops when nothing does. Standard blocks are copied in place of the ROM's `LD-BYTES`. A direct recording that ends in a pause gets its last edge.
- **Ports:** the border is redrawn only when its color changes (upstream compares with the wrong precedence), and the floating bus read on the 48K checks for a column before the line's first.
- **HALT:** no jump ahead when the frame has already passed the point it would jump to.

## Tests

raxoft's [z80test](https://github.com/raxoft/z80test) 1.2a (`z80doc`, `z80full`, `z80flags`, `z80memptr`, `z80ccf`) passes in full on the 48K.
