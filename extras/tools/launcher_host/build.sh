#!/bin/sh
# SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
#
# SPDX-License-Identifier: MIT

# Build the launcher preview (src/launcher on LVGL + SDL2). See main.cpp.
#   brew install sdl2 jpeg-turbo   (once)
#   ./build.sh && ./launcher_host /Volumes/<card>
#
# LVGL is fetched (pinned tag) into build/ the first time and compiled into
# a static library; it is rebuilt only when lv_conf.h changes.
set -e

LVGL_TAG=v9.6.1
HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$HERE/../../../src"
MINIZ="$HERE/../host_common/miniz"
BUILD="$HERE/build"
LVGL="$BUILD/lvgl"
LIB="$BUILD/liblvgl.a"
OUT="$HERE/launcher_host"
JOBS=$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)

SDL_CFLAGS=$(sdl2-config --cflags | sed 's|/include/SDL2|/include|')
SDL_LIBS="-L$(sdl2-config --prefix)/lib -lSDL2"
SYS_LIBS=""
if [ "$(uname -s)" = Darwin ]; then
  SYS_LIBS="-framework CoreFoundation"
fi
# libjpeg-turbo for theme backgrounds (brew install jpeg-turbo; ImageMagick pulls it in).
JPEG=$(brew --prefix jpeg-turbo 2>/dev/null || echo /opt/homebrew/opt/jpeg-turbo)
SDL_CFLAGS="$SDL_CFLAGS -I$JPEG/include"
SDL_LIBS="$SDL_LIBS -L$JPEG/lib -ljpeg"

mkdir -p "$BUILD"
if [ ! -d "$LVGL" ]; then
  git clone --quiet --depth 1 --branch "$LVGL_TAG" https://github.com/lvgl/lvgl.git "$LVGL"
fi

LV_CFLAGS="-O2 -g -DLV_CONF_INCLUDE_SIMPLE -I$HERE -I$LVGL $SDL_CFLAGS"
if [ ! -f "$LIB" ] || [ "$HERE/lv_conf.h" -nt "$LIB" ]; then
  echo "compiling LVGL $LVGL_TAG ($JOBS jobs)..."
  rm -rf "$BUILD/lvgl_obj" && mkdir -p "$BUILD/lvgl_obj"
  # One object per source; names flattened so they can't collide.
  export LV_CFLAGS LVGL BUILD
  (cd "$LVGL/src" && find . -name '*.c') | sed 's|^\./||' | \
    xargs -P "$JOBS" -n 1 sh -c 'cc $LV_CFLAGS -w -c "$LVGL/src/$1" -o "$BUILD/lvgl_obj/$(echo "$1" | tr / _).o"' _
  ar rcs "$LIB" "$BUILD"/lvgl_obj/*.o
fi

cc -O2 -g -w -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -I"$MINIZ" -c "$MINIZ/miniz.c" -o "$BUILD/miniz.o"

# NES core (C, upstream code: warnings off) and its wrapper.
NC="$SRC/machines/nes/core"
GC="$SRC/machines/gb/core"
SC="$SRC/machines/sms/core"
PC="$SRC/machines/pce/core"
mkdir -p "$BUILD/nes" "$BUILD/gb" "$BUILD/sms" "$BUILD/pce"
(cd "$BUILD/nes" && cc -O2 -g -std=gnu11 -w -I"$SRC" -c "$NC"/nofrendo.c "$NC"/nes/*.c "$NC"/mappers/*.c "$SRC/machines/nes/nes_core.c")
(cd "$BUILD/gb" && cc -O2 -g -std=gnu11 -w -c "$GC"/*.c)
(cd "$BUILD/sms" && cc -O2 -g -std=gnu11 -w -c "$SC"/*.c && cc -O2 -g -std=gnu11 -Wall -I"$SRC" -c "$SRC/machines/sms/rm_sms.c")
(cd "$BUILD/pce" && cc -O2 -g -std=gnu11 -w -c "$PC"/*.c && cc -O2 -g -std=gnu11 -Wall -I"$SRC" -c "$SRC/machines/pce/rm_pce.c")

# Genesis: GwENESIS (src/machines/md/core), flattened into one folder.
MDC="$SRC/machines/md/core"
mkdir -p "$BUILD/md"
(cd "$BUILD/md" && cc -O2 -g -std=gnu11 -w -I"$SRC" -c "$MDC"/*.c && cc -O2 -g -std=gnu11 -Wall -I"$SRC" -c "$SRC/machines/md/rm_md.c" -o rm_md_glue.o && cc -O2 -g -std=gnu11 -Wall -Wextra -I"$SRC" -c "$SRC/machines/md/rm_md_render.c" -o rm_md_render.o)
# Super Nintendo: pico-snesPlus's snes9x (src/machines/snes/core).
mkdir -p "$BUILD/snes"
(cd "$BUILD/snes" && cc -O2 -g -std=gnu11 -fno-strict-aliasing -w -c "$SRC/machines/snes/core"/*.c && cc -O2 -g -std=gnu11 -fno-strict-aliasing -Wall -I"$SRC" -c "$SRC/machines/snes/rm_snes.c" -o rm_snes_glue.o)
# Atari 2600: Stella's core from libretro's stella2014 (src/machines/a2600/core).
mkdir -p "$BUILD/a2600"
(cd "$BUILD/a2600" && for f in "$SRC/machines/a2600/core"/*.cpp; do c++ -O2 -g -std=c++11 -w -c "$f"; done && cc -O2 -g -w -c "$SRC/machines/a2600/core/Thumbulator.c" && c++ -O2 -g -std=c++17 -Wall -I"$SRC" -c "$SRC/machines/a2600/rm_a2600.cpp" -o rm_a2600_glue.o)
# ZX Spectrum: ESPectrum's core (src/machines/zx/core).
mkdir -p "$BUILD/zx"
rm -f "$BUILD"/zx/*.o
(cd "$BUILD/zx" && for f in "$SRC/machines/zx/core"/*.cpp "$SRC/machines/zx/rm_zx.cpp"; do c++ -O2 -g -std=c++17 -Wall -I"$SRC" -I"$MINIZ" -c "$f"; done)

# Atari ST: Musashi (src/machines/st/core), which st_cpu.c includes, and the machine around it.
mkdir -p "$BUILD/st"
(cd "$BUILD/st" && for f in "$SRC/machines/st"/st_*.c; do cc -O2 -g -std=gnu11 -Wall -I"$SRC" -c "$f" || exit 1; done && c++ -O2 -g -std=c++17 -Wall -I"$SRC" -c "$SRC/machines/st/rm_st.cpp")

# Amiga: the same Musashi, which am_cpu.c includes, and the machine around it.
mkdir -p "$BUILD/amiga"
(cd "$BUILD/amiga" && for f in "$SRC/machines/amiga"/am_*.c; do cc -O2 -g -std=gnu11 -Wall -I"$SRC" -c "$f" || exit 1; done && c++ -O2 -g -std=c++17 -Wall -I"$SRC" -c "$SRC/machines/amiga/rm_amiga.cpp")

# Game Boy Advance: mGBA core plus Retro_Metro's SD-backed ROM cache. The JIT makes
# RISC-V code, so gba_interpreter.c takes the place of it and of the block cache.
GBA_CORE="$SRC/machines/gba/core"
GBA_CFLAGS="-O2 -g -std=gnu11 -w -DHAVE_LOCALE=1 -DHAVE_USELOCALE=1 -I$HERE/host_compat -I$GBA_CORE -I$GBA_CORE/include -I$GBA_CORE/include/mgba -I$GBA_CORE/src -include $GBA_CORE/include/mgba/core/flags.h"
mkdir -p "$BUILD/gba"
rm -f "$BUILD"/gba/*.o  # all of them are linked, also those of sources that are gone
export GBA_CORE GBA_CFLAGS BUILD
(cd "$BUILD/gba" && find "$GBA_CORE" -name '*.c' ! -name arm_jit.c ! -name arm_blockcache.c | sed "s|^$GBA_CORE/||" | \
  xargs -P "$JOBS" -n 1 sh -c 'cc $GBA_CFLAGS -c "$GBA_CORE/$1" -o "$BUILD/gba/$(echo "$1" | tr / _).o"' _)
cc $GBA_CFLAGS -c "$HERE/gba_interpreter.c" -o "$BUILD/gba/gba_interpreter.o"

# The launcher's font (a TTF as a C array: C, so the arrays keep external linkage).
cc -O2 -c "$SRC/launcher/fonts/rm_montserrat_medium_ttf.c" -o "$BUILD/rm_montserrat_medium_ttf.o"
cc -O2 -c "$SRC/launcher/fonts/rm_hearts_ttf.c" -o "$BUILD/rm_hearts_ttf.o"

"$HERE/../host_common/build_arcade.sh" "$BUILD"
c++ -O1 -g -std=c++17 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
    -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -DLV_CONF_INCLUDE_SIMPLE \
    -I"$SRC" -I"$HERE" -I"$LVGL" -I"$MINIZ" $SDL_CFLAGS \
    -I"$HERE/host_compat" -I"$GBA_CORE" -I"$GBA_CORE/include" -I"$GBA_CORE/include/mgba" -I"$GBA_CORE/src" \
    -DHAVE_LOCALE=1 -DHAVE_USELOCALE=1 -include "$GBA_CORE/include/mgba/core/flags.h" \
    "$SRC/launcher/launcher.cpp" \
    "$SRC/launcher/launcher_art.cpp" \
    "$SRC/launcher/rm_fonts.cpp" \
    "$BUILD/rm_montserrat_medium_ttf.o" "$BUILD/rm_hearts_ttf.o" \
    "$SRC/catalog"/*.cpp \
    "$SRC/rom/rm_rom_loader.cpp" \
    "$SRC/settings/rm_settings.cpp" \
    "$SRC/settings/rm_time.cpp" \
    "$SRC/net/rm_web.cpp" \
    "$SRC/net/rm_http.cpp" \
    "$SRC/net/rm_scrape.cpp" \
    "$SRC/input/rm_controls.cpp" "$SRC/input/rm_keyboard.cpp" "$SRC/input/usb_gamepad_decode.cpp" \
    "$SRC/theme/rm_theme.cpp" \
    "$SRC/video/rm_video_scale.cpp" "$SRC/video/rm_bezel.cpp" "$SRC/video/rm_fps_overlay.cpp" \
    "$SRC/audio/rm_audio_ring.cpp" "$SRC/audio/rm_audio_tone.cpp" "$SRC/audio/rm_audio_ui.cpp" "$SRC/net/rm_net.cpp" "$HERE/fake_net.cpp" \
    "$SRC/game/rm_game.cpp" \
    "$SRC/game/rm_game_runner.cpp" \
    "$SRC/machines/rm_machine.cpp" \
    "$SRC/machines/nes/rm_nes.cpp" \
    "$SRC/machines/gb/rm_gb.cpp" \
    "$SRC/machines/gba/rm_gba.cpp" \
    "$HERE/main.cpp" \
    "$BUILD/miniz.o" "$BUILD"/nes/*.o "$BUILD"/gb/*.o "$BUILD"/sms/*.o "$BUILD"/pce/*.o "$BUILD"/md/*.o "$BUILD"/snes/*.o "$BUILD"/a2600/*.o "$BUILD"/zx/*.o "$BUILD"/st/*.o "$BUILD"/amiga/*.o "$BUILD"/gba/*.o "$LIB" $SDL_LIBS \
    "$BUILD/libarcade.a" $SYS_LIBS -o "$OUT"

echo "built: $OUT"
