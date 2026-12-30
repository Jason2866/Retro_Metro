<!--
SPDX-FileCopyrightText: 2026 Retro_Metro contributors
SPDX-License-Identifier: MIT
-->

# Vendored 68000: Musashi

From [Musashi](https://github.com/kstenerud/Musashi) by Karl Stenerud, commit `313ebf1` (2026-03-08). MIT license, in the head of `m68k.h`. The Genesis core (`src/machines/md/core`) has an older copy, which is for non-commercial use only. The two share nothing.

`../st_cpu.c` includes all of it as one file, so that memory accesses are compiled into the instructions. That is why the sources are called `.inc`: the build compiles every `.c`.

| File | |
|---|---|
| `m68k.h` | unchanged |
| `m68kcpu.h` | without the FPU's registers and softfloat; `int32` is `sint32`; every interrupt takes 44 cycles, also a device's; a loop to itself isn't skipped while tracing |
| `m68kcpu.inc` | `m68kcpu.c` without the FPU, the MMU and three declarations |
| `m68kops.inc` | the output of `m68kmake`, with only the instructions that a 68000 has, and a smaller table; `DIVU` and `DIVS` clear C when they overflow; `STOP` only uses up the time if the CPU stays stopped |
| `m68kconf.h`, `st_prefix.h` | Retro_Metro's own: the options, and `st_` in front of every global name |

`st_cpu.c` has its own loop, a smaller opcode table for the board's cache, and its own bus and address errors (Musashi has the 68010's). `m68k_execute()` can't be used: its table is never set.

## Checked

With [SingleStepTests/m68000](https://github.com/SingleStepTests/m68000), 262,000 tests of single instructions, address errors left out. Different are:

- flags that the 68000 leaves undefined (`CHK`, `DIVS`, `DIVU`), and `ABCD`, `SBCD` and `NBCD` with digits that aren't decimal
- `LINK A7`, and `STOP` that leaves supervisor mode
- the cycles of `CHK`, `DIVS`, `DIVU`, `TAS` and some others

`st_cpu.c` rounds every instruction up to a multiple of 4 cycles, as the ST's memory does. Two instructions that follow each other share the wait where the 68000 lets them (`idle_of()`).

Of the prefetch queue, only this is emulated: an instruction that overwrites the next one doesn't change what runs next.
