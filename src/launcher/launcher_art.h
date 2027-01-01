// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// The box art cache, inside the launcher (launcher.cpp uses it; the platform
// drives it through launcher.h's launcher_art_* functions).
//
// Scraped art is usually 500-1000 px PNG or JPEG. Decoding that from the SD
// card and scaling it every time a cover appears is slow on the board, so
// each picture is converted once, at the exact size it's shown, into LVGL's
// own image format (a .bin of raw RGB565, plus an alpha plane when the
// picture has transparency): drawing it is then a file read and a copy.
//
//   <card>/retro_metro/cache/art/<variant>/<key>.bin
// <key> hashes the source's path within the card, size and modification
// time in a form a computer and the board agree on (see source_key()), so
// `launcher_host <card> --prepare` on a computer converts everything once.
//
// Replacing a cover makes a new name, and it's rebuilt at the next start; no
// clock needed (the board has none). Old files stay until the cache folder
// is deleted.

#ifndef RM_LAUNCHER_ART_H
#define RM_LAUNCHER_ART_H

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

// What a picture is shown as, and so the size it's cached at.
// NONE: not cached (theme pictures). BEZEL: the whole screen, flattened over
// black (src/video/rm_bezel; launcher_bezel_load()). BACKGROUND: a theme's
// system background, scaled to cover the screen and cropped to it, opaque
// (the board can't decode a converted theme's JPEGs: launcher_set_jpeg()).
enum class ArtVariant { NONE, COVER, THUMB, MARQUEE, BEZEL, BACKGROUND };

// Where the cache lives: "<card>/retro_metro/cache/art". "" turns it off.
void art_cache_set_root(const std::string& dir);

// The file to show for `src` as `v`: the cached .bin if it's there and
// fresh, else `src` itself (still shown, just slower).
std::string art_cache_path(const std::string& src, ArtVariant v);

// For the start's box-art pass, and for showing pictures after it: reads the
// pictures' folders, `dirs` (no trailing "/"), and the cache's cover, thumb
// and marquee folders, once each, so art_cache_path() and art_cache_build_fit() answer
// from memory, not with a search of the card per picture. Folders that the catalog's
// scan has just read come from there (rm_catalog_pictures()). Until
// art_cache_index_end() or the next begin; a picture changed in the meantime
// isn't seen.
void art_cache_index_begin(const std::vector<std::string>& dirs);
void art_cache_index_end(void);

// Converts `src` for `v` now, through LVGL's image decoders (`lv_prefix` is
// the LVGL drive letter for the card, "A:"). Nothing to do if it's fresh.
// False if it couldn't be decoded or written.
bool art_cache_build(const std::string& src, ArtVariant v, const char* lv_prefix);
// The same for several fitted variants (COVER, THUMB, MARQUEE) of one
// picture, from a single decode. Returns how many of them are ready.
int art_cache_build_fit(const std::string& src, const ArtVariant* vs, int n, const char* lv_prefix);

// A theme's parallax panorama flattened into one opaque picture, for boards
// where scaling and blending its layers every frame is too slow: `layers`
// (far to near, all the same size) composited over `background` (RGB888),
// scaled `scale` times nearest-neighbour, cached as RGB565 in
// <cache>/pano/. Returns the cached .bin's path, building it if needed (a
// few seconds, once), or "" if a layer couldn't be decoded.
std::string art_flat_panorama(const std::vector<std::string>& layers, int scale, uint32_t background,
                              const char* lv_prefix);

// The cached file `src` has, or would have, as `v` (whether or not it exists):
// for checking that a computer and the board name it alike.
std::string art_cache_file(const std::string& src, ArtVariant v);

// The box each variant is fitted into (the picture keeps its shape).
void art_variant_box(ArtVariant v, int* w, int* h);

#endif  // RM_LAUNCHER_ART_H
