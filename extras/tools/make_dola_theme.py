#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
#
# SPDX-License-Identifier: MIT

"""Build the "Desk of Ladyada" launcher theme from the DoLA art package.

    make_dola_theme.py <DoLA art folder> <card root> [--sprites <DoLA2 assets folder>]

The art folder holds Adafruit's "From the Desk of Ladyada" 2025 artwork:
the logo (.ai), the city-run video (desk_of_ladyada_2025_final.mp4) and the
desk sprite (ladyada_computer_desk_large_AE.gif). The art itself is not in
this repository; this script turns it into a Retro_Metro theme on the card
(format: extras/SD_CARD_LAYOUT.md, Themes):

    /themes/Desk of Ladyada/theme.xml
    /themes/Desk of Ladyada/brand.png        RETRO METRO in DoLA lettering, for the header
    /themes/Desk of Ladyada/console.png      Ladyada at her desk (missing box art)
    /themes/Desk of Ladyada/background.jpg   default scene
    /themes/Desk of Ladyada/<system>/background.jpg  a different city scene each
    /themes/Desk of Ladyada/<system>/logo.png        system name in DoLA lettering
    /themes/Desk of Ladyada/splash/frame_<n>.png     startup splash: the end scene,
                                                     "RETRO METRO" above Ladyada typing

With --sprites (the DoLA2 asset package: the layered city panorama PSD and
Ladyada's idle/run/jump sprite GIFs), the theme also gets

    panorama/layer0..2.png   far / middle / near parallax layers, native
                             pixels (1004x240), drawn x3 by the launcher
    mascot/<anim>_<n>.png    Ladyada idle, run, run_left, jump (100x100)

and the game lists show the city live (drawn by the launcher at each
system's place) instead of a frame of the video.

Needs ffmpeg and ImageMagick (brew install ffmpeg imagemagick). The .ai
logo isn't used: the header and splash say RETRO METRO in DoLA lettering.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

NAME = "Desk of Ladyada"

# Colors sampled from the logo.
MAGENTA = "#F02CF0"
MAGENTA_DARK = "#B81AD0"
CYAN = "#6EF3F7"
PURPLE = "#6A24B8"   # extrusion: lighter than the background so it reads
PURPLE_DARK = "#1C0838"
INK = "#12001E"

# Seconds into the city-run video for each system's scene (1 s apart there
# is a new block of the city: sunset, Adafruit sign, robots, arches, LEDs,
# skyscrapers, the Nyan bot).
SCENES = {
    None: 0,  # theme default: the Adafruit sunset
    "nes": 4, "snes": 8, "gb": 10, "gbc": 12, "gba": 14, "megadrive": 16,
    "mastersystem": 18, "gamegear": 20, "pcengine": 22, "atari2600": 24,
    "arcade": 26, "atarilynx": 27, "coleco": 29, "doom": 30,
    "zxspectrum": 25, "atarist": 28, "amiga": 21,
    "favorites": 6,  # the Favorites category (not a console)
}

# What the system logos say.
LABELS = {
    "nes": "NES", "snes": "SUPER NES", "gb": "GAME BOY", "gbc": "GAME BOY COLOR",
    "gba": "GAME BOY ADVANCE", "megadrive": "GENESIS", "mastersystem": "MASTER SYSTEM",
    "gamegear": "GAME GEAR", "pcengine": "PC ENGINE", "atari2600": "ATARI 2600", "arcade": "ARCADE",
    "atarilynx": "LYNX", "coleco": "COLECOVISION", "doom": "DOOM",
    "zxspectrum": "ZX SPECTRUM", "atarist": "ATARI ST", "amiga": "AMIGA",
    "favorites": "FAVORITES",
}

FONT = "/System/Library/Fonts/Supplemental/Impact.ttf"
LOGO_BOX = "380x130"

# The layered city panorama (DoLA2 PSD, 1004x200): layer indices by depth.
PANO_PSD = "desk_of_ladyada_pixel_art_background_layered_assets.psd"
PANO_W, PANO_H, PANO_PAD = 1004, 200, 20   # +20 rows of sky above, 20 of ground below
PANO_SCALE = 3                             # 1004x240 x3 = 3012x720
PANO_LAYERS = [
    [1, 2],              # far: sky, water
    list(range(3, 14)),  # middle: Blinka building, Adafruit sign, train, bridge, Adabot, MHO, ...
    [14, 15, 16],        # near: foreground and the run path
]
GROUND = "#2C283D"       # the walkway floor's color (rows 165-200)
WALK_ROW = 188           # panorama row Ladyada's feet stand on
SPRITES = {"idle": "ladyada_idle_no_shadow.gif", "run": "ladyada_run_no_shadow.gif",
           "jump": "ladyada_jump_no_shadow.gif"}
SPRITE_FEET_ROW = 78     # last opaque row of the idle frame (of 100)


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(" ".join(map(str, cmd)) + "\n" + r.stderr.strip())
    return r.stdout


def layer(mask, color, out):
    """A solid color with `mask` (white = opaque) as its alpha."""
    run(["magick", mask, "-background", color, "-alpha", "shape", out])


def dola_logo(text, out, tmp, box=LOGO_BOX):
    """Slanted heavy letters: magenta face, ink outline, purple extrusion
    below, cyan rim around it all -- the DoLA logo's treatment."""
    m = os.path.join(tmp, "m.png")
    run(["magick", "-background", "black", "-fill", "white", "-font", FONT, "-pointsize", "160",
         "-kerning", "10", "label:" + text, "-trim", "+repage", "-bordercolor", "black", "-border", "60",
         "-virtual-pixel", "black", "+distort", "AffineProjection", "1,0,-0.24,1,0,0", "+repage", m])
    ink = os.path.join(tmp, "ink.png")
    run(["magick", m, "-morphology", "Dilate", "Disk:6", ink])
    # Extrusion: the outlined shape smeared 22 px down.
    ext = os.path.join(tmp, "ext.png")
    cmd = ["magick", ink]
    for dy in range(2, 24, 2):
        cmd += ["(", ink, "-roll", f"+0+{dy}", ")", "-compose", "lighten", "-composite"]
    run(cmd + [ext])
    rim = os.path.join(tmp, "rim.png")
    run(["magick", ext, "-morphology", "Dilate", "Disk:5", rim])
    # Face: magenta, a touch darker at the bottom.
    face = os.path.join(tmp, "face.png")
    w, h = run(["magick", "identify", "-format", "%w %h", m]).split()
    run(["magick", "-size", f"{w}x{h}", f"gradient:{MAGENTA}-{MAGENTA_DARK}", m,
         "-alpha", "off", "-compose", "copy_opacity", "-composite", face])
    parts = []
    for mask, color in ((rim, CYAN), (ext, PURPLE), (ink, INK)):
        p = os.path.join(tmp, os.path.basename(mask) + ".c.png")
        layer(mask, color, p)
        parts.append(p)
    run(["magick", parts[0], parts[1], "-compose", "over", "-composite", parts[2], "-composite", face,
         "-composite", "-trim", "+repage", "-resize", box, out])


# In the 800x600 end-scene frames the logo spans rows 66-270 and Ladyada's
# headphones start at row 314: blank rows 0-290, title centered at row 178.
SPLASH_TITLE = "RETRO METRO"
SPLASH_LOGO_ROWS = 291
SPLASH_TITLE_CENTER = 178
SPLASH_PIXEL = 3   # chunky pixels to match the scene's pixel art


def splash_title(out, tmp):
    """SPLASH_TITLE in DoLA lettering, pixelated to the scene's scale."""
    smooth = os.path.join(tmp, "title_smooth.png")
    dola_logo(SPLASH_TITLE, smooth, tmp, box="660x230")
    w, h = run(["magick", "identify", "-format", "%w %h", smooth]).split()
    small = f"{int(w) // SPLASH_PIXEL}x{int(h) // SPLASH_PIXEL}!"
    run(["magick", smooth, "-filter", "box", "-resize", small, "-channel", "A", "-threshold", "50%",
         "+channel", "-filter", "point", "-resize", f"{SPLASH_PIXEL * 100}%", out])


def frame(video, t, out):
    """One 1440x1080 frame, cropped to 16:9 and scaled to 1280x720, baseline JPEG."""
    run(["ffmpeg", "-v", "error", "-y", "-ss", str(t), "-i", video, "-frames:v", "1",
         "-vf", "crop=1440:810:0:135,scale=1280:720:flags=lanczos", "-q:v", "3", out + ".tmp.jpg"])
    run(["magick", out + ".tmp.jpg", "-strip", "-interlace", "none", "-sampling-factor", "4:2:0",
         "-quality", "88", out])
    os.remove(out + ".tmp.jpg")


def build_panorama(sprites, out, tmp):
    """Split the PSD into far/middle/near layers at native size, padded with
    sky above and ground below to 1004x240 (x3 = 720 tall)."""
    psd = os.path.join(sprites, PANO_PSD)
    d = os.path.join(out, "panorama")
    os.makedirs(d, exist_ok=True)
    paths = []
    for i, idxs in enumerate(PANO_LAYERS):
        flat = os.path.join(tmp, f"layer{i}.png")
        run(["magick", "-size", f"{PANO_W}x{PANO_H}", "xc:none", *[f"{psd}[{k}]" for k in idxs],
             "-background", "none", "-layers", "flatten", flat])
        # Pad the far layer with its own top-row (sky) and the near layer's
        # bottom-row (ground) colors so the extension is seamless.
        top_fill = run(["magick", flat, "-format", "%[pixel:p{0,0}]", "info:"]).strip() if i == 0 else "none"
        bottom_fill = GROUND if i == 0 else "none"
        dst = os.path.join(d, f"layer{i}.png")
        run(["magick", "-size", f"{PANO_W}x{PANO_PAD}", f"xc:{top_fill}", flat,
             "-size", f"{PANO_W}x{PANO_PAD}", f"xc:{bottom_fill}", "-append", "-strip", dst])
        paths.append(dst)
    return paths


def system_background(layers, frac, out, tmp):
    """The 1280x720 view of the scaled panorama the launcher shows for a
    carousel position `frac` (0..1), as a baseline JPEG."""
    view_w = 1280
    canvas = os.path.join(tmp, "view.png")
    run(["magick", "-size", "1280x720", f"xc:{GROUND}", canvas])
    n = len(layers)
    for i, lp in enumerate(layers):
        overflow = PANO_W * PANO_SCALE - view_w
        x = int(frac * overflow * (i + 1) / n)
        run(["magick", canvas, "(", lp, "-filter", "point", "-resize", f"{PANO_SCALE * 100}%",
             "-crop", f"1280x720+{x}+0", "+repage", ")", "-composite", canvas])
    run(["magick", canvas, "-strip", "-interlace", "none", "-sampling-factor", "4:2:0", "-quality", "90", out])


def build_mascot(sprites, out):
    d = os.path.join(out, "mascot")
    os.makedirs(d, exist_ok=True)
    for anim, gif in SPRITES.items():
        src = os.path.join(sprites, gif)
        run(["magick", src, "-coalesce", "+repage", os.path.join(d, f"{anim}_%d.png")])
        if anim == "run":
            run(["magick", src, "-coalesce", "+repage", "-flop", os.path.join(d, "run_left_%d.png")])
    return {a: len([f for f in os.listdir(d) if f.startswith(a + "_") and f[len(a) + 1:-4].isdigit()])
            for a in ("idle", "run", "run_left", "jump")}


def splash_patches(sd, max_fraction=1.0):
    """Turns splash/frame_<n>.png (full frames) into splash/base.png (frame
    0) and splash/patch_<n>.png: the one rectangle in which any frame differs
    from the base, cut from every frame. Returns that rectangle's (x, y), or
    None if the frames don't differ. On the board a full frame decodes to
    1.9 MB and only a couple fit in the image cache, so the splash flashed;
    the end scene's frames differ only in a 138x96 box (Ladyada's hands and
    the screen), so this is the base once and a small patch a frame."""
    frames = sorted((f for f in os.listdir(sd) if re.match(r"frame_\d+\.png$", f)),
                    key=lambda f: int(re.findall(r"\d+", f)[0]))
    if len(frames) < 2:
        return None
    base = os.path.join(sd, frames[0])
    x0 = y0 = 1 << 30
    x1 = y1 = -1
    for f in frames[1:]:
        box = subprocess.run(["magick", base, os.path.join(sd, f), "-compose", "difference", "-composite",
                              "-threshold", "0", "-format", "%@", "info:"],
                             capture_output=True, text=True, check=True).stdout.strip()
        w, h, x, y = map(int, re.match(r"(\d+)x(\d+)\+(\d+)\+(\d+)", box).groups())
        if w == 0 or h == 0:
            continue
        x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x + w), max(y1, y + h)
    if x1 < 0:
        return None
    size = subprocess.run(["magick", "identify", "-format", "%w %h", base], capture_output=True, text=True,
                          check=True).stdout.split()
    if (x1 - x0) * (y1 - y0) > max_fraction * int(size[0]) * int(size[1]):
        print(f"  splash: the frames differ over {x1 - x0}x{y1 - y0} of {size[0]}x{size[1]}; kept as full frames")
        return None
    crop = f"{x1 - x0}x{y1 - y0}+{x0}+{y0}"
    for i, f in enumerate(frames):
        run(["magick", os.path.join(sd, f), "-crop", crop, "+repage", os.path.join(sd, f"patch_{i}.png")])
    os.replace(base, os.path.join(sd, "base.png"))
    for f in frames[1:]:
        os.remove(os.path.join(sd, f))
    print(f"  splash: base + {len(frames)} patches of {x1 - x0}x{y1 - y0} at {x0},{y0}")
    return x0, y0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("art", help="folder with the DoLA art package")
    ap.add_argument("card", help="SD card root, e.g. /Volumes/RETMET1")
    ap.add_argument("--sprites", help="DoLA2 asset folder (layered panorama PSD, Ladyada sprite GIFs)")
    args = ap.parse_args()
    for tool in ("ffmpeg", "magick"):
        if not shutil.which(tool):
            sys.exit(f"needs {tool}")
    art = args.art
    video = os.path.join(art, "desk_of_ladyada_2025_final.mp4")
    desk = os.path.join(art, "ladyada_computer_desk_large_AE.gif")
    end_scene = os.path.join(art, "from_the_desk_of_ladyada_end_scene_800x600.gif")
    for p in (video, desk, end_scene):
        if not os.path.isfile(p):
            sys.exit(f"missing {p}")
    out = os.path.join(args.card, "themes", NAME)
    os.makedirs(out, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmp:
        # Header logo: RETRO METRO in the DoLA lettering (the same treatment
        # as the system logos), sized for the 92 px header.
        dola_logo(SPLASH_TITLE, os.path.join(out, "brand.png"), tmp, box="340x76")
        # Missing box art: Ladyada at her desk (first frame, pixels kept sharp).
        run(["magick", desk + "[0]", "-trim", "+repage", "-filter", "point", "-resize", "200%",
             "-resize", "239x336>", os.path.join(out, "console.png")])
        # Splash: the end scene's frames, whole (the GIF stores only the
        # changing part of each frame, so coalesce), at native 800x600: the
        # scene is on black and was already scaled up unevenly, so it is
        # shown 1:1, centered, rather than scaled again.
        sd = os.path.join(out, "splash")
        shutil.rmtree(sd, ignore_errors=True)
        os.makedirs(sd)
        run(["magick", end_scene, "-coalesce", "+repage", "-strip", os.path.join(sd, "frame_%d.png")])
        splash_n = len(os.listdir(sd))
        # Our name above the desk instead of the DoLA logo: blank the logo
        # rows, then center SPLASH_TITLE in them. (The logo's shimmer goes
        # with it; Ladyada keeps typing.)
        title = os.path.join(tmp, "title.png")
        splash_title(title, tmp)
        for i in range(splash_n):
            fr = os.path.join(sd, f"frame_{i}.png")
            run(["magick", fr, "-fill", "black", "-draw", f"rectangle 0,0 799,{SPLASH_LOGO_ROWS - 1}",
                 title, "-gravity", "center", "-geometry", f"+0{SPLASH_TITLE_CENTER - 300:+d}",
                 "-composite", fr])
        print(f"  splash: {splash_n} frames")
        patch_at = splash_patches(sd)
        # Panorama + mascot (DoLA2 package), if given.
        layers = build_panorama(args.sprites, out, tmp) if args.sprites else None
        if args.sprites:
            frames = build_mascot(args.sprites, out)
            print(f"  panorama: {len(layers)} layers; mascot frames: {frames}")
        # Backgrounds and system logos. With the panorama, each system's
        # background is its stretch of the city (spread across the 14
        # systems); without, a frame of the video.
        ids = [k for k in SCENES if k]
        for sid, t in SCENES.items():
            d = out if sid is None else os.path.join(out, sid)
            os.makedirs(d, exist_ok=True)
            bg = os.path.join(d, "background.jpg")
            if layers:
                # The launcher draws the city live behind each game list, at
                # that system's place, so only a theme-wide fallback is baked.
                if sid is None:
                    system_background(layers, 0.0, bg, tmp)
                elif os.path.exists(bg):
                    os.remove(bg)  # left over from an older build
                where = "city (live)"
            else:
                frame(video, t, bg)
                where = f"scene {t:2d}s"
            if sid:
                dola_logo(LABELS[sid], os.path.join(d, "logo.png"), tmp)
                print(f"  {sid:13} {where}, logo \"{LABELS[sid]}\"")

    with open(os.path.join(out, "theme.xml"), "w", encoding="utf-8") as f:
        f.write('<?xml version="1.0" encoding="UTF-8"?>\n')
        f.write("<!-- Written by Retro_Metro make_dola_theme.py -->\n")
        f.write('<retroMetroTheme version="1">\n')
        f.write(f"  <name>{NAME}</name>\n")
        f.write("  <credit>From the Desk of Ladyada artwork, Adafruit Industries</credit>\n")
        f.write(f'  <color name="base">{MAGENTA[1:]}</color>\n')
        f.write(f'  <color name="background">{PURPLE_DARK[1:]}</color>\n')
        f.write(f'  <color name="text">{CYAN[1:]}</color>\n')
        if patch_at:
            f.write(f'  <splash fps="10" scale="1" min_ms="2500" patch_x="{patch_at[0]}" patch_y="{patch_at[1]}"/>\n')
        else:
            f.write('  <splash fps="10" scale="1" min_ms="2500"/>\n')
        if args.sprites:
            # Feet on the walkway: panorama row WALK_ROW, below the sky padding.
            feet_y = (PANO_PAD + WALK_ROW) * PANO_SCALE
            bottom = feet_y + (100 - SPRITE_FEET_ROW) * PANO_SCALE
            # The layers tile seamlessly (edge difference 0.2-2.4%), so the city
            # loops: a fixed 300 px per move, however many systems are found.
            f.write(f'  <panorama scale="{PANO_SCALE}" loop="true" step="300"/>\n')
            f.write(f'  <mascot x="640" bottom="{bottom}" scale="{PANO_SCALE}" fps="12"/>\n')
        f.write('  <sounds set="retro"/>\n')
        f.write("</retroMetroTheme>\n")
    size = sum(os.path.getsize(os.path.join(r, n)) for r, _, fs in os.walk(out) for n in fs)
    print(f"{NAME}: {len(SCENES) - 1} systems, {size / 1e6:.1f} MB -> {out}")


if __name__ == "__main__":
    main()
