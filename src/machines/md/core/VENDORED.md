<!--
SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
SPDX-License-Identifier: MIT
-->

# Vendored Genesis / Mega Drive core: GwENESIS, from retro-go

Everything else in this directory is **GwENESIS**, bzhxx's Genesis / Mega Drive emulator, written for microcontrollers (`README.gwenesis.md`). It's copied from [retro-go](https://github.com/ducalex/retro-go) (`gwenesis/components/gwenesis`, itself a snapshot of github.com/bzhxx/gwenesis @ 168e466) at commit `4ced120669750ca7228fd0414211430c1d923166`, the same retro-go commit as the other cores.

The glue (`../rm_md.{h,c}`) runs the frame loop retro-go's frontend runs, and mixes the YM2612 and the SN76489. retro-go doesn't mix the SN76489.

## Licensing

Cleared by John Park (2026-11-17) for Retro_Metro: a non-commercial, free educational Learn Guide (DEVNOTES #40). The parts, as `REUSE.toml` records them:

| Files | Author | Terms |
|---|---|---|
| `gwenesis_*`, `z80inst.*`, `gwenesis.h` | bzhxx | GPL-3.0-or-later in the file headers; the component's license file (`LICENSE.gwenesis`) is the AGPL-3.0 |
| `m68k*`, `macros.h` | Karl Stenerud (Musashi) | "free for any non-commercial purpose" (`readme.musashi.txt`; `LICENSES/LicenseRef-Musashi-NonCommercial.txt`). Upstream Musashi is MIT today. |
| `Z80.*`, `Codes*.h`, `Tables.h`, `Debug.c`, `ConDebug.c` | Marat Fayzullin | "You are not allowed to distribute this software commercially. Please, notify me, if you make any changes to this file." (`LICENSES/LicenseRef-Fayzullin-Z80.txt`) |
| `ym2612.*` | Jarek Burczynski and Tatsuyuki Satoh (MAME), Eke-Eke (Genesis Plus GX) | MAME marks its version GPL-2.0+; recorded as such |
| `gwenesis_sn76489.*` | Maxim, Charles MacDonald | unstated upstream, as in the Master System core |

The Z80 license asks to be notified of changes. The only change to those files is the compiler pragma below.

## Changes from upstream

Each change is marked `Retro_Metro` in the source.

- **One flat directory.** Arduino doesn't add subdirectories to the include path, and the core includes across its folders by bare name. `gwenesis.h`'s `src/...` includes are now plain names.
- **`gwenesis_vdp_gfx.c`, window drawing.** Each window tile is drawn at its own column. Upstream drew the window from where plane A ends, which is right only for a window on the right. A window on the left went off screen and past the end of the line buffer (*Raiden Trad*, *Truxton*, found by AddressSanitizer).
- **`gwenesis_bus.c`:** includes `<stdlib.h>`, missing outside retro-go.
- **ROM reads stay inside the ROM buffer** (`rom_at()` in `m68k.h`, `load_cartridge()` in `gwenesis_bus.c`). Upstream read any address below 0x800000 straight from the buffer. Every address past the ROM's end now reads 0xFF: data, instruction fetches and DMA alike. The rest of the last 64 KB is filled with 0xFF too.
- **Instruction fetches use 24 address bits** (`rom_at()`), as the 68000 does. *Zou! Zou! Zou! Rescue Daisakusen* keeps data in the top byte of its code addresses (PC 0x1000149E) and crashed the board.
- **PC-relative reads work for code in RAM** (`m68k.h`). Upstream read them from the ROM buffer at the RAM address.
- **32-bit RAM accesses are two words** (`FETCH32RAM`, `WRITE32RAM` in `m68k.h`), as on the 68000's bus. One at the last two bytes of the 64 KB wraps to the start; upstream read and wrote two bytes past the RAM. `M68K_RAM` has 2 spare bytes for a word read at an odd address.
- **`m68ki_cycles.h`:** the table has all 0x10000 entries. Upstream's ends at 0xEFC0 and was read past its end for the illegal opcodes above. The timing is unchanged, because the core subtracts and adds the same entry there.
- **Drawing on the other CPU core** (`../rm_md_render.c`). `gwenesis_vdp_gfx.c` reads copies of VRAM, the registers, VSRAM and the sprite cache (`vdp_draw_*` in `gwenesis_vdp.h`) instead of the live ones. `gwenesis_vdp_mem.c` marks which 256-byte pieces of VRAM and whether the sprite cache were written (`vdp_vram_dirty`, `vdp_sat_dirty`). The status register's sprite overflow bit is updated at the end of a drawn frame, not at the line.
- **`gwenesis_vdp_gfx.c`, name table and scroll reads** wrap at 64 KB. Upstream read past VRAM for large planes at high addresses and for high scroll table addresses.
- **SMD images:** the 512-byte header no longer counts as part of the ROM.
- **Every `.c` file:** a first line, `#pragma GCC diagnostic ignored "-Wincompatible-pointer-types"`. The board's GCC 14 makes the core's pointer-type mismatches errors; retro-go builds it with `-Wno-incompatible-pointer-types`.
- **Large arrays in PSRAM:** `M68K_RAM` (64 KB) and `ZRAM` (8 KB) in `gwenesis_bus.c`, `tl_tab`, `sin_tab` and `lfo_pm_table` (46 KB) in `ym2612.c`, declared with `RM_PSRAM_ARRAY` (`src/arch/rm_psram.h`): pointers to zeroed PSRAM allocated at startup, used as the arrays were. `m68k.h` declares `M68K_RAM` as a pointer, as upstream already does for its Game & Watch builds. `m68k.h` and `ym2612.c` keep their CRLF line endings.
- **Renamed:** `LICENSE` is now `LICENSE.gwenesis`, `README.md` is `README.gwenesis.md`, and `src/cpus/M68K/readme.txt` is `readme.musashi.txt`.
- **Left out:** retro-go's `CMakeLists.txt`.

## Board notes

- **Internal RAM:** the core's statics took about 170 KB of internal RAM. With every core, the arcade machines and LVGL linked into the console sketch that ran out, so its 118 KB of largest arrays are in PSRAM now (DEVNOTES #49). Re-measure `md_selftest`'s frame time on the board: the 68000's work RAM is the hottest of them.
- **No cartridge SRAM,** so no battery saves; save states work.
