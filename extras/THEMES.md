<!--
SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
SPDX-License-Identifier: MIT
-->

# Making a Retro_Metro theme

A theme is a folder on the SD card, `/themes/<name>/`, with a `theme.xml` and pictures. Pick it under START > User interface settings > Theme. This guide covers everything a theme can contain, and how to make each part look right **and run well on the board**: the Metro ESP32-P4 draws the launcher in software into PSRAM, so a picture that's free on a computer can cost real time there. The numbers below were measured on the board ([DEVNOTES](https://github.com/adafruit/Adafruit_Retro_Metro/blob/main/extras/DEVNOTES.md) #54-#56, in the original repository).

Two ways to make one:

- **Convert an EmulationStation or Batocera theme** with `extras/tools/theme_convert.py` (see `extras/SD_CARD_LAYOUT.md`, Themes). That gives logos, console art, backgrounds and colors.
- **Make your own**, by hand or with a script. The Desk of Ladyada theme uses every feature below: the finished theme is in `extras/themes/Desk of Ladyada/`, and `extras/tools/make_dola_theme.py`, which built it from Adafruit's art packages (not in the repo), is a worked example of making one with a script.

## Folder layout

```
/themes/<name>/
  theme.xml                       required: <retroMetroTheme>
  brand.png                       optional: replaces "RETRO METRO" in the header (up to ~340x76)
  logo.png  console.png  background.jpg   optional theme-wide fallbacks
  <system>/logo.png               system logo, fit in 380x130
  <system>/console.png            console photo or artwork, fit in 420x260
  <system>/background.jpg         1280x720, baseline JPEG
  panorama/layer0.png ...         optional: a panning city behind the systems (below)
  mascot/<anim>_<n>.png           optional: an animated character (below)
  splash/...                      optional: the startup splash (below)
  LICENSE.txt                     the art's credits and license
```

`<system>` is the system's folder name from `extras/SD_CARD_LAYOUT.md` (`nes`, `snes`, `gb`, `megadrive`, `arcade`, ...). Everything except `theme.xml` is optional; missing art falls back to the theme-wide picture, then to the built-in look.

## theme.xml

```xml
<?xml version="1.0" encoding="UTF-8"?>
<retroMetroTheme version="1">
  <name>Desk of Ladyada</name>
  <credit>From the Desk of Ladyada artwork, Adafruit Industries</credit>
  <color name="base">F02CF0</color>         <!-- selection and accents -->
  <color name="background">1C0838</color>   <!-- behind the art; also the panorama's backdrop -->
  <color name="text">6EF3F7</color>         <!-- info text -->
  <splash fps="10" scale="1" min_ms="2500" patch_x="323" patch_y="357"/>
  <panorama scale="3" loop="true" step="300"/>
  <mascot x="640" bottom="690" scale="3" fps="12"/>
  <sounds set="retro"/>
</retroMetroTheme>
```

| Element | Attribute | Default | Meaning |
|---|---|---|---|
| `splash` | `fps` | 10 | animation frames per second |
| | `scale` | 1 | drawn this many times larger, nearest-neighbour |
| | `min_ms` | 2500 | shown at least this long |
| | `patch_x`, `patch_y` | 0 | where the patches go on the base (patched splash only) |
| `panorama` | `scale` | 1 | layers drawn this many times larger, nearest-neighbour |
| | `loop` | false | the layers tile seamlessly and wrap forever |
| | `step` | 300 | pixels the near layer pans per move between systems |
| `mascot` | `x`, `bottom` | 640, 660 | screen position of the frame's bottom center |
| | `scale` | 1 | drawn this many times larger, nearest-neighbour |
| | `fps` | 12 | animation frames per second (the jump plays at twice this) |
| `sounds` | `set` | none | interface sounds: `retro` (square-wave blips, the built-in theme's) or `chip` (thin pulses, fast arpeggios); without it the theme is silent. START > Sound settings > Menu sounds turns them off |

Files decide what exists; the attributes only tune it.

## The splash

Shown while the board starts: the card scan and, the first time, the box art conversion. Centered on the 1280x720 screen at `scale`. Three forms:

1. **A still:** `splash.png` at the top of the theme folder.
2. **Full frames:** `splash/frame_0.png`, `frame_1.png`, ... all the same size.
3. **A base and patches (use this for animation):** `splash/base.png` plus `splash/patch_0.png`, `patch_1.png`, ..., each patch the same size, drawn over the base at (`patch_x`, `patch_y`) in the base's own pixels.

**Why patches:** the board decodes a PNG to 4 bytes a pixel, so an 800x600 frame is 1.9 MB. Its image cache holds only a couple, so full frames are decoded again and again, and the splash flashes. Most splash animations move only a small part of the picture (the Desk of Ladyada's: Ladyada's hands and screen, 138x96 of 800x600). With a base and patches, the base is decoded once and each frame is a tiny patch: steady at 10 fps.

**Making patches:** draw or export full frames as `frame_<n>.png`, then run

```sh
extras/tools/theme_splash_patches.py "/Volumes/<card>/themes/<name>"
```

It finds the one rectangle in which any frame differs from the first, writes `base.png` and the patches, removes the full frames, and sets `patch_x`/`patch_y` in `theme.xml`. If the frames differ over more than half the picture it says so and leaves them as frames (patches wouldn't help; make the animation smaller or the splash a still). Needs ImageMagick (`brew install imagemagick`).

**Tips:** keep the moving part small; frame 0 should be the scene at rest; animated GIFs store only each frame's changes, so coalesce them into full frames first (`magick in.gif -coalesce frame_%d.png`) and let the tool find the box.

## The panorama

A wide picture in layers that pans as you move through the systems, behind the systems view and the game lists:

```
panorama/layer0.png    farthest (sky)
panorama/layer1.png
panorama/layer2.png    nearest (the walkway)
```

All layers the same size, drawn from the top-left at `scale`. Layer *i* of *N* pans (*i*+1)/*N* as fast as the nearest one: parallax. Transparent pixels show the layers behind, and the theme's `background` color behind them all.

- **`loop="true"`:** the layers must tile seamlessly left to right; every move pans `step` pixels and the city wraps forever, so it feels the same with 2 systems or 30.
- **Without loop:** the panorama spans first to last system, at most `step` pixels per move.
- **Height:** draw it `720 / scale` rows tall to fill the screen (the Desk of Ladyada's: 240 rows at scale 3, with 20 rows of sky added above and 20 of ground below the 200-row art).

**On the board the layers are flattened.** Scaling and blending three full-screen layers in software every frame ran the launcher at 2-6 fps. So the board composites the layers once, scales the result, and keeps it as one opaque picture (in `retro_metro/cache/art/pano/`, rebuilt when a layer changes); it pans as one piece, without the parallax depth, at full speed. The Mac preview keeps the parallax. To see what the board shows:

```sh
RM_FLAT_PANORAMA=1 extras/tools/launcher_host/launcher_host /Volumes/<card>
```

**Size limit on the board:** the flattened picture is `width x scale` by `height x scale` pixels at 2 bytes each and stays in PSRAM while the launcher runs. Keep it under about 5 MB: the Desk of Ladyada's 1004x240 at scale 3 is 3012x720 = 4.3 MB. A wider panorama needs a smaller scale, or fewer rows.

**Planned:** the flattened city may move into the theme itself, as one long picture or a background per system, so the board needn't build it.

## The mascot

An animated pixel-art character on the systems view:

```
mascot/idle_0.png, idle_1.png, ...      standing; loops
mascot/run_0.png, ...                   while the systems pan right
mascot/run_left_0.png, ...              while they pan left (optional: the run frames are used)
mascot/jump_0.png, ...                  plays once, at twice the fps, when you open a system
```

Frames are drawn at `scale`, nearest-neighbour, with their bottom center at (`x`, `bottom`). Each animation can have any number of frames; `idle` is the one that matters (shown whenever nothing else plays). Running lasts about half a second after the last move.

**On the board:** every new frame redraws the frame's whole box at its drawn size, with the panorama under it. With the Desk of Ladyada's 100x100 sprites at scale 3 that's the main cost while idle (31 ms of drawing per frame, 12 fps). So:

- **Trim the frames:** make the canvas no bigger than the character (transparent margins cost as much as pixels), and the same size in every frame so it doesn't jump.
- **Keep `scale` and `fps` moderate:** a 3x sprite redraws 9 times the area of a 1x one; 12 fps is plenty for pixel art.

## Logos, console art, backgrounds

- **logo.png:** the system's name or logo, fit in 380x130, transparent background. The Desk of Ladyada's are generated text (`dola_logo()` in `make_dola_theme.py`).
- **console.png:** console photo or artwork, fit in 420x260, transparent background.
- **background.jpg:** 1280x720, **baseline** (not progressive) JPEG. **Known issue:** the board's software JPEG decoder can't show these yet (a hardware JPEG decoder is planned); themes with a panorama don't use them.
- **brand.png:** replaces "RETRO METRO" in the header, up to about 340x76.

Draw pictures at the size they're shown: the board doesn't scale photos well, and box art and the like are converted once at their shown size anyway.

## Testing

- **Prepare the card** after changing a theme: `launcher_host /Volumes/<card> --prepare` flattens the panorama on the computer, so the board needn't (`SD_CARD_LAYOUT.md`).
- **On a computer:** `extras/tools/launcher_host/launcher_host /Volumes/<card>` shows the launcher as the board will (with `RM_FLAT_PANORAMA=1` for the board's panorama). `--script "splash:shot.png"` saves a picture of the splash; see the top of `launcher_host/main.cpp`.
- **On the board:** the serial log prints a line every 10 s with the launcher's frame rate, how long a frame took to draw, and how much of the screen it redrew. Idle around 12 fps with a mascot is good; much less means something is being redrawn or decoded every frame.

## Licenses

Themes keep their own licenses: put the art's credits and license in `LICENSE.txt` and the credit line in `theme.xml`. Converted EmulationStation themes are often CC BY-NC-SA: fine on your own card, not bundled with anything sold.
