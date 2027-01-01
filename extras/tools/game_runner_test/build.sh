#!/bin/sh
# SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
#
# SPDX-License-Identifier: MIT

# rm_game_runner's test: a real NES game on a worker thread, handed to and
# from the "UI" thread through the in-game menu. Built with ThreadSanitizer
# (the emulator cores come prebuilt from game_host, uninstrumented: they run
# on the game thread only).
#   ./build.sh && ./game_runner_test [rom]
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$HERE/../../../src"
MINIZ="$HERE/../host_common/miniz"
GH="$HERE/../game_host"
"$GH/build.sh" >/dev/null
OBJ="$GH/build"
"$HERE/../host_common/build_arcade.sh" "$HERE/build" -fsanitize=thread
SYS_LIBS=""
[ "$(uname -s)" = Darwin ] && SYS_LIBS="-framework CoreFoundation"  # for mGBA
c++ -O1 -g -fsanitize=thread -std=c++17 -Wall -Wextra -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -I"$SRC" -I"$MINIZ" \
    "$SRC/game/rm_game.cpp" "$SRC/game/rm_game_runner.cpp" "$SRC/audio/rm_audio_ring.cpp" "$SRC/audio/rm_audio_ui.cpp" \
    "$SRC/machines/rm_machine.cpp" "$SRC/machines/nes/rm_nes.cpp" "$SRC/machines/gb/rm_gb.cpp" \
    "$SRC/rom/rm_rom_loader.cpp" "$SRC/settings/rm_settings.cpp" "$SRC/settings/rm_time.cpp" "$SRC/input/rm_controls.cpp" "$SRC/input/rm_keyboard.cpp" "$SRC/catalog/rm_systems.cpp" \
    "$SRC/video/rm_video_scale.cpp" "$HERE/main.cpp" \
    "$OBJ"/nes/*.o "$OBJ"/gb/*.o "$OBJ"/sms/*.o "$OBJ/rm_sms.o" "$OBJ"/pce/*.o "$OBJ/rm_pce.o" \
    "$OBJ"/md/*.o "$OBJ"/snes/*.o "$OBJ"/a2600/*.o "$OBJ"/zx/*.o "$OBJ"/st/*.o "$OBJ"/amiga/*.o "$OBJ"/gba/*.o "$OBJ/nes_core.o" "$OBJ/miniz.o" "$HERE/build/libarcade.a" $SYS_LIBS -o "$HERE/game_runner_test"
echo "built: $HERE/game_runner_test"
