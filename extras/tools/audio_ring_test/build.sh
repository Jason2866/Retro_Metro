#!/bin/sh
# SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
#
# SPDX-License-Identifier: MIT

# Build the audio ring test twice: with AddressSanitizer + UBSan, and with
# ThreadSanitizer (the threaded test). See main.cpp.
#   ./build.sh && ./audio_ring_test && ./audio_ring_test_tsan
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$HERE/../../../src"
c++ -O1 -g -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I"$SRC" \
    "$SRC/audio/rm_audio_ring.cpp" "$SRC/audio/rm_audio_ui.cpp" "$HERE/main.cpp" -o "$HERE/audio_ring_test"
c++ -O1 -g -std=c++17 -Wall -Wextra -fsanitize=thread -I"$SRC" \
    "$SRC/audio/rm_audio_ring.cpp" "$SRC/audio/rm_audio_ui.cpp" "$HERE/main.cpp" -o "$HERE/audio_ring_test_tsan"
echo "built: $HERE/audio_ring_test, $HERE/audio_ring_test_tsan"
