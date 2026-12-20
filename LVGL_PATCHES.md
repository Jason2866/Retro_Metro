# LVGL Local Patches

The vendored LVGL (`components/lvgl`, v9.6.1, upstream commit `a57f5f6`) carries local modifications.

**Updating:** only files already present in the vendored tree are taken from
upstream (new upstream files are not added). Local patches are carried over
with a 3-way merge (old upstream base → local, new upstream). Afterwards all
`.c`/`.h` files are run through the repo's `.clang-format`.
Upstream does **not** contain these fixes — `lv_rb.c`, `lv_cache.c` and
`lv_cache_entry.c` are byte-identical to upstream master, and upstream issue
[#8526](https://github.com/lvgl/lvgl/issues/8526) documents the same UAF class
in this cache implementation.

---

## 1. Cache bug fixes — `src/misc/cache/class/lv_cache_lru_rb.c`

Two patches in the LRU-RB cache backend. Both fix the same symptom class:
`node->data` turning into a wild pointer inside `lv_rb_find()` /
`compare_cb` (seen as crashes in `tiny_ttf_draw_data_cache_compare_cb` and
related paths on ESP32-P4).

### 1a. `drop_all_cb()` — UAF on still-referenced entries (~line 414)

**Problem:** `lv_rb_destroy()` frees *every* `node->data` unconditionally.
Entries that are still referenced (`ref_cnt > 0`, e.g. images currently on
screen) were freed anyway, leaving live `lv_cache_entry_t` objects pointing
into reused PSRAM → use-after-free.

**Fix:** for still-referenced entries, detach the RB node with
`lv_rb_remove_node(&lru->rb, *node)` instead of letting `lv_rb_destroy()`
free its data. `lv_rb_remove_node()` frees only the node struct and keeps
`node->data` alive. The data block intentionally leaks (bounded by the
number of held images) rather than corrupting memory.

### 1b. `add_cb()` — duplicate-key desync (~line 310)

**Problem:** `lv_rb_insert()` silently returns the *existing* node when the
key is already present. `alloc_new_node()` would then link a **second** LL
node and re-run `lv_cache_entry_init()` on a live entry (`ref_cnt` reset),
desynchronizing the intrusive linked list from the red-black tree →
dangling `node->data`.

**Fix:** `lv_rb_find()` is checked before inserting. On a duplicate key the
existing entry is returned (moved to LRU head) instead of creating a second
node.

**Note:** the diagnostic `LV_LOG_WARN("cache add: duplicate key...`
line was removed after the fix proved stable — the guard itself remains.

### 1c. TinyTTF cache backend — linked list (`src/font/tiny_ttf/lv_tiny_ttf.c`)

**Problem:** the launcher also saw an ESP32-P4 load fault while blending a
TinyTTF A8 glyph mask. The crash occurred after glyph lookup, with the mask
pointer already invalid. The dump alone cannot prove the RB cache caused that
pointer corruption, but TinyTTF routes its glyph metrics, rendered glyphs, and
kerning through the same RB cache backend implicated in the earlier faults.

**Mitigation:** use LVGL's existing count-limited LRU linked-list backend for
all three TinyTTF caches. The cache contents and limits are unchanged; lookup
is linear rather than logarithmic, but the per-font cache is small enough for
this UI. This removes RB-tree operations from TinyTTF without disabling its
glyph bitmap cache or accented-font support.

---

## 2. Dead-source cleanup — `src/`

Unused source directories/files were deleted (~768 files, `src/` shrank from
~24 MB to ~7.4 MB). Disabled features compiled to empty objects anyway, so
this is a tree-size/maintainability cleanup, not a firmware-size change.

### Removed

| Area | Removed | Kept |
|---|---|---|
| `drivers/` | everything (2.3 MB) | — (no display/indev driver enabled) |
| `libs/` | 20 libs: thorvg, gltf, vg_lite_driver, freetype, ffmpeg, gif, gstreamer, qrcode, barcode, nanovg, lz4, libpng, libjpeg_turbo, libwebp, bmp, frogfs, fsdrv, FT800-FT813, rlottie, bin_decoder | **lodepng, tjpgd, tiny_ttf, rle** |
| `widgets/` | 3dtexture, barcode, ffmpeg, gif, gstreamer, ime, lottie, objx_templ, property, qrcode | all `LV_USE_*=y` widgets |
| `font/` | unused Montserrat sizes, CJK/DejaVu/Unscii fonts, font_manager, imgfont, binfont_loader | Montserrat 14/16/20/24/28/40/48, **fmt_txt**, tiny_ttf |
| `draw/` | dma2d, eve, nanovg, nema_gfx, nxp, opengles, renesas, sdl, sifli, snapshot, vg_lite + ARM ASM variants (arm2d/helium/neon/sve2/riscv_v) | **sw, espressif/ppa, convert** |
| `debugging/` | monkey, profiler, sysmon, test, vg_lite_tvg | Kconfig only |
| `image/` | bmp, libpng, libjpeg_turbo, libwebp decoders, svg/ | lodepng, tjpgd, bin_decoder |
| `fs/` | all drivers except stdio | **lv_fs_stdio.c** |
| `others/` | file_explorer, fragment, translation | Kconfig only |
| `indev/` | lv_gridnav.c/.h | core indev files |

### Kept on purpose (non-obvious dependencies)

- **`font/fmt_txt/`** — required: LVGL 9.6 built-in fonts are *always* in
  fmt_txt format, regardless of `LV_USE_FONT_COMPRESSED`. Deleting it
  causes link errors (`lv_font_get_glyph_dsc_fmt_txt` undefined).
- **`libs/rle/`** — `image/lv_bin_decoder.c` includes
  `../libs/rle/lv_rle_private.h` unconditionally.

### Include adjustments (dead `#include`s removed)

- `src/lvgl_private.h` — 110 includes into deleted dirs
- `src/lv_init.c` — dead draw-backend/driver/debugging includes
- `src/core/lv_global.h` — sysmon/test private includes
- `src/draw/lv_draw_utils.c` — draw-unit include list reduced to sw + ppa

All remaining references to deleted paths are inside `#if LV_USE_*` guards
for disabled features and are harmless.

### Build note

`env_support/cmake/esp.cmake` uses `file(GLOB_RECURSE)` for `src/*.c` —
CMake caches the file list. After adding/removing LVGL sources, delete
`.pio/build/<env>/CMakeCache.txt` (or the build dir) to force re-globbing.

---

## 3. What is NOT patched

- `include/lvgl/` (public headers) — untouched; feature guards still work.
- No Kconfig defaults were changed for LVGL.

---

## 4. Deletions

- All not espressif drivers and libraries
