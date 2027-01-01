#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
#
# SPDX-License-Identifier: MIT

"""Convert an EmulationStation / Batocera / RetroPie theme into a Retro_Metro
theme on the SD card.

    theme_convert.py <theme folder> <card root> [--name Carbon]
                     [--region us|eu|jp|none] [--subset colorset=red ...]

Examples:

    git clone --depth 1 https://github.com/fabricecaruso/es-theme-carbon.git   # Batocera
    git clone --depth 1 https://github.com/RetroPie/es-theme-pixel.git        # RetroPie
    extras/tools/theme_convert.py es-theme-carbon /Volumes/RETMET1

writes /Volumes/<card>/themes/<Name>/:

    theme.xml            name, credit, colors (Retro_Metro's small format)
    LICENSE.txt          the source theme's readme: credits and license
    <system>/logo.png    system logo, fit in 380x130 (SVG rendered here)
    <system>/console.png console photo or system artwork, fit in 420x260
    <system>/background.jpg  1280x720 baseline JPEG
    background.jpg       a backdrop the theme shares between systems, if any

How the art is found: es_theme.py reads the theme's theme.xml the way
EmulationStation does (includes, variables, subsets, region/lang/if
conditions, per-system folders) and classifies the images each system's
views use: the logo, a full-screen background, console art. What that
misses comes from folder patterns (PROFILES; Carbon's art/ layout).
Layout, fonts and animation are not converted: the launcher has its own.
ES-DE themes (a different, newer format) are not supported.

The board never sees SVG or 1080p art: everything is rendered and shrunk
on the computer. Needs rsvg-convert (brew install librsvg) and ImageMagick.

Themes keep their own license. Carbon, Pixel and Art Book Next are
CC BY-NC-SA: fine for your own non-commercial use, which is why this
script converts a theme you downloaded instead of the library shipping one.
"""

import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import es_theme  # noqa: E402

# Retro_Metro system id -> names themes use for it (first match wins).
SYSTEMS = {
    "nes": ["nes"],
    "snes": ["snes"],
    "gb": ["gb"],
    "gbc": ["gbc"],
    "gba": ["gba"],
    "megadrive": ["megadrive", "genesis"],
    "mastersystem": ["mastersystem"],
    "gamegear": ["gamegear"],
    "pcengine": ["pcengine", "tg16"],  # --region us tries genesis/tg16 first
    "atari2600": ["atari2600"],
    "atarist": ["atarist"],
    "amiga": ["amiga", "amiga500"],
    "atarilynx": ["atarilynx"],
    "coleco": ["colecovision", "coleco"],
    "doom": ["doom", "prboom"],
}

# Fallback folder patterns, for art the theme.xml reading doesn't surface
# (e.g. Carbon's console photos, used only by non-default view styles).
PROFILES = {
    "carbon": {
        "logo": ["art/logos/{region}/{n}-w", "art/logos/{region}/{n}",
                 "art/logos/{n}-w", "art/logos/{n}"],
        "console": ["art/consoles/{n}"],
        "background": ["art/background/{n}"],
    },
}

LOGO_BOX = "380x130"
CONSOLE_BOX = "420x260"
SCREEN = "1280x720"


def find(theme, patterns, names, region):
    for n in names:
        for p in patterns:
            if "{region}" in p and region == "none":
                continue
            base = os.path.join(theme, p.format(n=n, region=region))
            for ext in (".svg", ".png", ".jpg", ".jpeg"):
                if os.path.isfile(base + ext):
                    return base + ext
    return None


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(" ".join(cmd) + "\n" + r.stderr.strip())


def size_of(path):
    w, h = es_theme._dims(path)
    return w, h


def pixel_filter(path, target_w):
    """Small pixel art scales up with nearest-neighbour to stay crisp."""
    w, _ = size_of(path)
    return ["-filter", "point"] if 0 < w and w * 2 <= target_w and not path.lower().endswith(".jpg") else []


def raster(src, tmpdir):
    """SVG -> big PNG (rsvg renders SVG properly; ImageMagick's own renderer
    drops parts of many logos). Other formats pass through."""
    if not src.lower().endswith(".svg"):
        return src
    out = os.path.join(tmpdir, os.path.basename(src) + ".png")
    run(["rsvg-convert", "-w", "1200", "-o", out, src])
    return out


def luminance(hex6):
    r, g, b = (int(hex6[i:i + 2], 16) / 255 for i in (0, 2, 4))
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def write_background(src, out):
    run(["magick", src, *pixel_filter(src, 1280), "-resize", SCREEN + "^", "-gravity", "center",
         "-extent", SCREEN, "-strip", "-interlace", "none", "-sampling-factor", "4:2:0", "-quality", "85", out])


def credit_of(theme):
    try:
        head = open(os.path.join(theme, "theme.xml"), encoding="utf-8-sig", errors="replace").read(2000)
    except OSError:
        return ""
    m = re.search(r"<!--(.*?)-->", head, re.S)
    if not m:
        return ""
    lines = [l.strip() for l in m.group(1).splitlines() if re.match(r"\s*(author|license|originally)", l, re.I)]
    return "; ".join(lines)


def hex6(value, fallback):
    v = (value or "").strip().lstrip("#")
    return v[:6].upper() if re.fullmatch(r"[0-9A-Fa-f]{6}([0-9A-Fa-f]{2})?", v) else fallback


def xml_escape(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("theme", help="EmulationStation/Batocera theme folder")
    ap.add_argument("card", help="SD card root (e.g. /Volumes/RETMET1)")
    ap.add_argument("--name", help="theme name on the card (default: from the folder, e.g. Carbon)")
    ap.add_argument("--region", default="us", choices=["us", "eu", "jp", "none"],
                    help="regional logos: us = Genesis, TurboGrafx-16 (default us)")
    ap.add_argument("--subset", action="append", default=[], metavar="NAME=OPTION",
                    help="pick a theme subset option, e.g. colorset=red (repeatable); default: each subset's first")
    ap.add_argument("--colorset", default=None, help="shorthand for --subset colorset=NAME (Carbon)")
    args = ap.parse_args()

    for tool in ("rsvg-convert", "magick"):
        if not shutil.which(tool):
            sys.exit(f"needs {tool}: brew install " + ("librsvg" if tool == "rsvg-convert" else "imagemagick"))
    theme = os.path.abspath(args.theme)
    if not os.path.isfile(os.path.join(theme, "theme.xml")) and not glob.glob(os.path.join(theme, "*/theme.xml")):
        sys.exit(f"{theme}: no theme.xml, not an EmulationStation theme")
    subsets = dict(x.split("=", 1) for x in args.subset if "=" in x)
    if args.colorset:
        subsets["colorset"] = args.colorset
    es = es_theme.Theme(theme, region=args.region if args.region != "none" else "", subsets=subsets)
    if es.is_esde:
        sys.exit(f"{theme}: an ES-DE theme (capabilities.xml). ES-DE's theme format isn't supported yet.")
    name = args.name or re.sub(r"^es-theme-", "", os.path.basename(theme.rstrip("/"))).title()
    out = os.path.join(args.card, "themes", name)
    os.makedirs(out, exist_ok=True)

    done, missing, colors, shared_bg = 0, [], None, None
    with tempfile.TemporaryDirectory() as tmp:
        for sid, names in SYSTEMS.items():
            if args.region == "us":  # US names first: Genesis, TurboGrafx-16
                names = sorted(names, key=lambda x: x not in ("genesis", "tg16"))
            n = next((c for c in names if es.has_system(c)), names[0])
            views, var = es.system(n)
            logo, bg, bg_shared, console = es_theme.pick_assets(views, n)
            if colors is None and (logo or bg):
                colors = es_theme.pick_colors(views, var)
            # Folder patterns fill the gaps.
            src = {"logo": logo, "console": console, "background": None if bg_shared else bg}
            for kind in src:
                if not src[kind]:
                    src[kind] = find(theme, PROFILES["carbon"][kind], names, args.region or "none")
            if bg_shared and not shared_bg:
                shared_bg = bg
            d = os.path.join(out, sid)
            got = []
            for kind, path in src.items():
                if not path:
                    continue
                os.makedirs(d, exist_ok=True)
                how = "theme.xml" if path in (logo, bg, console) else "pattern"
                r = raster(path, tmp)
                if kind == "logo":
                    run(["magick", r, "-background", "none", "-trim", "+repage", *pixel_filter(r, 380),
                         "-resize", LOGO_BOX, "-strip", os.path.join(d, "logo.png")])
                elif kind == "console":
                    run(["magick", r, "-background", "none", "-trim", "+repage", *pixel_filter(r, 420),
                         "-resize", CONSOLE_BOX, "-strip", os.path.join(d, "console.png")])
                else:
                    write_background(r, os.path.join(d, "background.jpg"))
                got.append(f"{kind} ({how}: {os.path.relpath(path, theme)})")
            if got:
                done += 1
                print(f"  {sid:13} [{n}] " + "; ".join(got))
            else:
                missing.append(sid)
        if shared_bg:
            write_background(raster(shared_bg, tmp), os.path.join(out, "background.jpg"))
            print(f"  shared backdrop: {os.path.relpath(shared_bg, theme)}")

    base, bgc, text = colors or (None, None, None)
    colors = {"base": base or "58A6FF", "background": bgc or "0D1117", "text": text or "E8ECF1"}
    # The launcher is a dark UI with white text: keep the selection color
    # visible under white text and the background dark.
    rgb = [int(colors["base"][i:i + 2], 16) / 255 for i in (0, 2, 4)]
    if max(rgb) < 0.35 or min(rgb) > 0.8:  # near black, gray-dark, or near white
        print(f"  selection color #{colors['base']} won't show white text; using #58A6FF")
        colors["base"] = "58A6FF"
    if luminance(colors["background"]) > 0.2:
        dark = "".join(f"{int(colors['background'][i:i + 2], 16) // 6:02X}" for i in (0, 2, 4))
        print(f"  background #{colors['background']} is light; darkened to #{dark} for the dark launcher")
        colors["background"] = dark
    if luminance(colors["text"]) < 0.4:
        colors["text"] = "E8ECF1"

    credit = credit_of(theme) or f"Converted from {os.path.basename(theme)}"
    with open(os.path.join(out, "theme.xml"), "w", encoding="utf-8") as f:
        f.write('<?xml version="1.0" encoding="UTF-8"?>\n')
        f.write(f"<!-- Written by Retro_Metro theme_convert.py from {xml_escape(os.path.basename(theme))}. "
                "Credits and license: LICENSE.txt -->\n")
        f.write('<retroMetroTheme version="1">\n')
        f.write(f"  <name>{xml_escape(name)}</name>\n")
        f.write(f"  <credit>{xml_escape(credit)}</credit>\n")
        for k, v in colors.items():
            f.write(f'  <color name="{k}">{v}</color>\n')
        f.write("</retroMetroTheme>\n")
    for lic in ("readme.txt", "README.md", "LICENSE", "LICENSE.md", "license.txt"):
        p = os.path.join(theme, lic)
        if os.path.isfile(p):
            shutil.copyfile(p, os.path.join(out, "LICENSE.txt"))
            break

    size = sum(os.path.getsize(os.path.join(r, f)) for r, _, fs in os.walk(out) for f in fs)
    print(f"{name}: {done} systems, {size / 1e6:.1f} MB -> {out}")
    print(f"  colors: base #{colors['base']}, background #{colors['background']}, text #{colors['text']}")
    if missing:
        print("  no art for: " + ", ".join(missing))


if __name__ == "__main__":
    main()
