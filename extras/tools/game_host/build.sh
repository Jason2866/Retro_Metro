#!/bin/sh
# SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
#
# SPDX-License-Identifier: MIT

# Build the game host harness (every core in src/machines, on the computer). See main.cpp.
#   ./build.sh && ./game_host "/Volumes/<card>/roms/gbc/Game (USA).gbc" --shot 300:out.png
#   SAN=1 ./build.sh   adds AddressSanitizer + UBSan
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$HERE/../../../src"
MINIZ="$HERE/../host_common/miniz"
OBJ="$HERE/build"
NC="$SRC/machines/nes/core"
GC="$SRC/machines/gb/core"
SC="$SRC/machines/sms/core"
PC="$SRC/machines/pce/core"
FLAGS="-O2 -g"
[ -n "$SAN" ] && FLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
mkdir -p "$OBJ/nes" "$OBJ/gb" "$OBJ/sms" "$OBJ/pce"

# The vendored cores are C, built as on the board, warnings off (they're upstream code).
(cd "$OBJ/nes" && cc $FLAGS -std=gnu11 -w -I"$SRC" -c "$NC"/nofrendo.c "$NC"/nes/*.c "$NC"/mappers/*.c)
(cd "$OBJ/gb" && cc $FLAGS -std=gnu11 -w -c "$GC"/*.c)
(cd "$OBJ/sms" && cc $FLAGS -std=gnu11 -w -c "$SC"/*.c)
cc $FLAGS -std=gnu11 -Wall -Wextra -I"$SRC" -c "$SRC/machines/sms/rm_sms.c" -o "$OBJ/rm_sms.o"
(cd "$OBJ/pce" && cc $FLAGS -std=gnu11 -w -c "$PC"/*.c)
cc $FLAGS -std=gnu11 -Wall -Wextra -I"$SRC" -c "$SRC/machines/pce/rm_pce.c" -o "$OBJ/rm_pce.o"
cc $FLAGS -std=gnu11 -Wall -I"$SRC" -c "$SRC/machines/nes/nes_core.c" -o "$OBJ/nes_core.o"
cc $FLAGS -w -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -I"$MINIZ" -c "$MINIZ/miniz.c" -o "$OBJ/miniz.o"

# Genesis: GwENESIS (src/machines/md/core), flattened into one folder.
MDC="$SRC/machines/md/core"
mkdir -p "$OBJ/md"
(cd "$OBJ/md" && cc $FLAGS -std=gnu11 -w -I"$SRC" -c "$MDC"/*.c)
cc $FLAGS -std=gnu11 -Wall -I"$SRC" -c "$SRC/machines/md/rm_md.c" -o "$OBJ/md/rm_md_glue.o"
cc $FLAGS -std=gnu11 -Wall -Wextra -I"$SRC" -c "$SRC/machines/md/rm_md_render.c" -o "$OBJ/md/rm_md_render.o"

# Super Nintendo: pico-snesPlus's snes9x (src/machines/snes/core).
mkdir -p "$OBJ/snes"
(cd "$OBJ/snes" && cc $FLAGS -std=gnu11 -fno-strict-aliasing -w -c "$SRC/machines/snes/core"/*.c)
cc $FLAGS -std=gnu11 -Wall -fno-strict-aliasing -I"$SRC" -c "$SRC/machines/snes/rm_snes.c" -o "$OBJ/snes/rm_snes_glue.o"

# Atari 2600: Stella's core from libretro's stella2014 (src/machines/a2600/core).
mkdir -p "$OBJ/a2600"
(cd "$OBJ/a2600" && for f in "$SRC/machines/a2600/core"/*.cpp; do c++ $FLAGS -std=c++11 -w -c "$f"; done && cc $FLAGS -w -c "$SRC/machines/a2600/core/Thumbulator.c")
c++ $FLAGS -std=c++17 -Wall -I"$SRC" -c "$SRC/machines/a2600/rm_a2600.cpp" -o "$OBJ/a2600/rm_a2600_glue.o"

# ZX Spectrum: ESPectrum's core (src/machines/zx/core).
mkdir -p "$OBJ/zx"
rm -f "$OBJ"/zx/*.o
(cd "$OBJ/zx" && for f in "$SRC/machines/zx/core"/*.cpp "$SRC/machines/zx/rm_zx.cpp"; do c++ $FLAGS -std=c++17 -Wall -I"$SRC" -I"$MINIZ" -c "$f"; done)

# Atari ST: Musashi (src/machines/st/core), which st_cpu.c includes, and the machine around it.
mkdir -p "$OBJ/st"
(cd "$OBJ/st" && for f in "$SRC/machines/st"/st_*.c; do cc $FLAGS -std=gnu11 -Wall -I"$SRC" -c "$f"; done)
c++ $FLAGS -std=c++17 -Wall -Wextra -I"$SRC" -c "$SRC/machines/st/rm_st.cpp" -o "$OBJ/st/rm_st_glue.o"

# Amiga: the same Musashi, which am_cpu.c includes, and the machine around it.
mkdir -p "$OBJ/amiga"
(cd "$OBJ/amiga" && for f in "$SRC/machines/amiga"/am_*.c; do cc $FLAGS -std=gnu11 -Wall -I"$SRC" -c "$f"; done)
c++ $FLAGS -std=c++17 -Wall -Wextra -I"$SRC" -c "$SRC/machines/amiga/rm_amiga.cpp" -o "$OBJ/amiga/rm_amiga_glue.o"

# Game Boy Advance: mGBA (src/machines/gba/core), as in the launcher preview: its
# gba_interpreter.c takes the place of the JIT, which makes RISC-V code, and of
# the block cache. The core has files of the same name in several folders, so
# the objects are named by path.
GBA_CORE="$SRC/machines/gba/core"
PREVIEW="$HERE/../launcher_host"
GBA_INC="-DHAVE_LOCALE=1 -DHAVE_USELOCALE=1 -I$PREVIEW/host_compat -I$GBA_CORE -I$GBA_CORE/include -I$GBA_CORE/include/mgba -I$GBA_CORE/src -include $GBA_CORE/include/mgba/core/flags.h"
GBA_CFLAGS="$FLAGS -std=gnu11 -w $GBA_INC"
JOBS=$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)
mkdir -p "$OBJ/gba"
rm -f "$OBJ"/gba/*.o  # all of them are linked, also those of sources that are gone
export GBA_CORE GBA_CFLAGS OBJ
find "$GBA_CORE" -name '*.c' ! -name arm_jit.c ! -name arm_blockcache.c | sed "s|^$GBA_CORE/||" | \
  xargs -P "$JOBS" -n 1 sh -c 'cc $GBA_CFLAGS -c "$GBA_CORE/$1" -o "$OBJ/gba/$(echo "$1" | tr / _).o"' _
cc $GBA_CFLAGS -c "$PREVIEW/gba_interpreter.c" -o "$OBJ/gba/gba_interpreter.o"
c++ $FLAGS -std=c++17 -Wall -I"$SRC" $GBA_INC -c "$SRC/machines/gba/rm_gba.cpp" -o "$OBJ/gba/rm_gba_glue.o"

"$HERE/../host_common/build_arcade.sh" "$OBJ"
SYS_LIBS=""
[ "$(uname -s)" = Darwin ] && SYS_LIBS="-framework CoreFoundation"  # for mGBA
c++ $FLAGS -std=c++17 -Wall -Wextra -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -I"$SRC" -I"$MINIZ" \
    "$SRC/machines/rm_machine.cpp" "$SRC/machines/nes/rm_nes.cpp" "$SRC/machines/gb/rm_gb.cpp" \
    "$SRC/rom/rm_rom_loader.cpp" "$SRC/settings/rm_settings.cpp" "$SRC/settings/rm_time.cpp" "$SRC/input/rm_controls.cpp" "$SRC/input/rm_keyboard.cpp" "$SRC/catalog/rm_systems.cpp" "$SRC/video/rm_video_scale.cpp" "$HERE/main.cpp" \
    "$OBJ"/nes/*.o "$OBJ"/gb/*.o "$OBJ"/sms/*.o "$OBJ/rm_sms.o" "$OBJ"/pce/*.o "$OBJ/rm_pce.o" "$OBJ"/md/*.o "$OBJ"/snes/*.o "$OBJ"/a2600/*.o "$OBJ"/zx/*.o "$OBJ"/st/*.o "$OBJ"/amiga/*.o "$OBJ"/gba/*.o "$OBJ/nes_core.o" "$OBJ/miniz.o" "$OBJ/libarcade.a" $SYS_LIBS -o "$HERE/game_host"

echo "built: $HERE/game_host"
