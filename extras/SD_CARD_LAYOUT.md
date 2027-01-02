<!--
SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
SPDX-License-Identifier: MIT
-->

# Retro_Metro SD card layout

RetroPie/EmulationStation style, so existing RetroPie ROM folders and Skyscraper-scraped metadata can be copied straight across. Format the card FAT32 or exFAT.

```
/roms/
  nes/                       one folder per system, RetroPie short names (table below)
    Super Mario Bros. (USA).nes
    gamelist.xml             optional: EmulationStation metadata (names, descriptions, art paths)
    media/                   optional: scraped art that gamelist.xml points to
      covers/  screenshots/  marquees/
  snes/  gb/  gbc/  megadrive/  mastersystem/  pcengine/  ...
  ports/doom/                RetroPie keeps engine games under ports/
/bios/                       BIOS files for systems that need them, RetroPie names,
                             and the disks of an Amiga Workbench
/themes/<theme name>/        launcher themes, converted for the board (see Themes below)
/retro_metro/                Retro_Metro's own files
  settings.json              the settings (defaults come back if it's deleted),
                             button remaps included: "map.snes.b": "Y". Those of
                             the board are in its flash instead: volume, brightness,
                             time zone, Wi-Fi and web page on or off, touch,
                             Bluetooth, keyboard and mouse
  wifi.txt                   optional, to give the board a network by hand:
                             "ssid=..." and "password=..." on a line each. When
                             Wi-Fi starts, the board moves it into its flash and
                             removes the file
  favorites.txt              favorites marked on the board (SELECT > Favorite):
                             "+nes/Foo.nes" or "-nes/Foo.nes" a line, over
                             gamelist.xml's <favorite>
  saves/<system>/            battery saves (.sav), save states (.state1-4) and the
                             state saved on exit (.auto): keep these
                             (Atari ST and Amiga: the .sav has what was written to
                             a game's disks. Atari ST: "My disk 1.st" to "My disk 9.st" are your own,
                             "Hard disk.img" is drive C. Amiga: a .cfg keeps what
                             was chosen for a game, "Hard disk.hdf" is DH0:)
  cache/art/<variant>/       box art converted once for the screen (cover, thumb,
                             marquee; LVGL .bin files named by a hash of the
                             source path); safe to delete, it is rebuilt
```

## System folders

Folder names are matched case-insensitively. The aliases are other frontends' names (ES-DE and others) for the same system.

| Folder | System | Aliases also accepted | File types |
|---|---|---|---|
| `nes` | Nintendo Entertainment System | `famicom` | .nes |
| `snes` | Super Nintendo | `sfc` | .sfc .smc |
| `gb` | Game Boy | | .gb |
| `gbc` | Game Boy Color | | .gbc .gb |
| `gba` | Game Boy Advance | | .gba |
| `megadrive` | Sega Genesis / Mega Drive | `genesis` | .md .gen .bin .smd |
| `mastersystem` | Sega Master System | `sms` | .sms |
| `gamegear` | Sega Game Gear | `gg` | .gg |
| `pcengine` | PC Engine / TurboGrafx-16 | `tg16` | .pce |
| `atari2600` | Atari 2600 | | .a26 .bin |
| `zxspectrum` | Sinclair ZX Spectrum (see below) | `spectrum` `zx` | .tap .tzx .z80 .sna |
| `atarist` | Atari ST, a prototype: needs a TOS in `/bios`, see [ATARI_ST.md](ATARI_ST.md) | `st` | .st .msa .stx |
| `amiga` | Commodore Amiga 500, a prototype: needs Kickstart 1.3 in `/bios`, see [AMIGA.md](AMIGA.md) | `amiga500` | .adf .adz |
| `arcade` | Arcade (MAME ROM sets; see below) | `mame` `mame-libretro` `fbneo` | .zip |
| `atarilynx` | Atari Lynx | | .lnx |
| `coleco` | ColecoVision | `colecovision` | .col .rom |
| `ports/doom` | Doom (shareware or your own WADs) | `doom` | .wad |

Every system except Doom and Arcade also takes a `.zip` holding one ROM. `.7z` is not supported (too slow to unpack on the board), so unpack 7z sets on a computer first. Files with other extensions are skipped, and the scanner reports how many were skipped per system. The list lives in `src/catalog/rm_systems.cpp`.

## ZX Spectrum

The Spectrum's system ROMs are not included. Put them on the card:

```
/bios/spectrum48.rom     16 KB, the 48K Spectrum
/bios/spectrum128.rom    32 KB, the Spectrum 128, only for 128K games
```

- **Tapes** (`.tap`, `.tzx`) load by themselves: no `LOAD ""` to type and no Play or Stop. Blocks in the ROM's own format load at once, a game's own loader as fast as the board can (about 4.5 times the real speed), without sound and with a stuttering picture.
- **48K or 128K:** a tape runs on the 48K, or on the 128K if its file name (or the zip's) has `128` in it or the tape itself is made for both; `48K` in the name keeps it on the 48K, whatever else is in it. Without the 128's ROM, a tape made for both runs on the 48K, but one with `128` in its name doesn't start. A snapshot (`.z80`, `.sna`) says which it is of. Snapshots of a +2A, +3 or Pentagon don't work.
- **Two sides:** a zip with `... Side A.tzx` and `... Side B.tzx` plays as one tape.
- **Controller:** a Kempston joystick, plus the keys that games ask for most. See [the buttons](#zx-spectrum-controller) and [how to start a game](#zx-spectrum-starting-a-game) below.
- **Keyboard:** a USB keyboard is the Spectrum's. Shift is Caps Shift, Ctrl is Symbol Shift, Esc is Break, the arrows and Alt are the joystick and its button, and F1 or Home opens the in-game menu. For a German keyboard, set Settings > Controller > USB keyboard to German.
- **Without a game:** see [the Spectrum as a computer](#zx-spectrum-as-a-computer).
- Saving to tape is not emulated. Use save states.

### ZX Spectrum: controller

Buttons as on a PlayStation controller, with the console's own names in brackets. **Create** is the small button to the left of the touchpad (Share on a PS4 controller), **Options** the one to the right.

| Button | Alone | With Create (Select) held | With L1 and R1 held |
|---|---|---|---|
| D-pad up | Joystick up | 1 | Q |
| D-pad right | Joystick right | 2 | P |
| D-pad down | Joystick down | 3 | A |
| D-pad left | Joystick left | 4 | O |
| Circle (A) | Fire | 5 | Y |
| Cross (B) | Space | 6 | N |
| Triangle (X) | 3 | 7 | J |
| Square (Y) | 0 | 8 | K |
| L1 (L) | 1 | 9 | |
| R1 (R) | 2 | 0 | |
| Options (Start) | Enter | *opens the in-game menu* | S |

This is with the Button layout setting on Nintendo, the default. On Xbox, Circle and Cross change places, and so do Triangle and Square.

### ZX Spectrum: starting a game

Most games first ask how you want to play. Choose **Kempston**, or the D-pad does nothing in the game.

> **Watch closely: the screen may hardly change when you choose.** Some games don't highlight your choice or say that they took it. In Commando the list of joysticks stays exactly as it was after you press 1. The only sign is the green text that starts to scroll along the bottom again: "PRESS S TO START GAME". So press a key once, briefly, wait a second or two, and look for small changes anywhere on the screen before you try again.
>
> If a game seems to hang at a text, it may be waiting for a key, and fire is not a key. Press Cross (Space) or Options (Enter).

| Game | Buttons, in order |
|---|---|
| Atic Atac | R1 (Kempston), then Square (start) |
| Chase H.Q. (48K) | Cross at "Press any key", Triangle (Kempston), then hold L1 and R1 and press Circle (Y, yes). Circle starts the game. |
| Chase H.Q. (128K) | Options (the options), Triangle (Kempston), then Circle (start) |
| Commando | See below |
| Donkey Kong (Ocean) | Create + left (Kempston), then Square (start) |
| Jetpac | Create + left (Kempston), then Create + Circle (start) |
| Manic Miner (Bug-Byte) | Options (start). Circle jumps. |
| R-Type | Cross at "Rewind side 2" and again at "Stop tape", then Circle (start). There is nothing to rewind or stop: the tape is wound for you. |
| RoboCop (128K) | Triangle (Kempston), then Cross when all four prime directives are on the screen. The game waits there without saying so, and Circle does nothing. |

**Commando, step by step:**

1. Hold L1 and R1 and press Triangle (J). The list of joysticks appears. Let go of all buttons.
2. Press L1 alone (1, Kempston). The list does not change.
3. Wait for the green text at the bottom: "PRESS S TO START GAME". It means that Kempston is chosen. If it doesn't come, press L1 again.
4. Hold L1 and R1 and press Options (S). The game starts.

After a long load, save a state from the in-game menu (Create and Options together). Next time, load it instead of waiting for the tape.

### ZX Spectrum: as a computer

The list of games also has **48K BASIC** and **128K BASIC**, each if its system ROM is on the card. They start the computer without a tape, to write your own programs. You need a USB keyboard.

- **48K BASIC:** at the start of a line, one key types a whole command: P is `PRINT`, G is `GO TO`, R is `RUN`, J is `LOAD`.
- **128K BASIC:** choose "128 BASIC" in the menu, then type commands letter by letter.
- **Keys:** they type what is printed on them, symbols included, in the layout chosen under Settings > Controller > USB keyboard. The arrows move the cursor, Esc is Break, and F1 or Home opens the in-game menu.

**To keep a program,** choose **Save as program** in the in-game menu, type a name and press Enter. The whole computer is saved as it is at that moment, as `/roms/zxspectrum/My programs/<name>.z80`. After you quit, it is in the list under **My programs**, and starts exactly where you left it. Save it again to replace it (you are asked first) or to keep another version under a new name. The files are ordinary `.z80` snapshots.

`SAVE` in BASIC writes to a tape that isn't there, so nothing is kept. `LOAD` waits for one; Esc stops it.

## Arcade

Each game is a MAME ROM set: one zip named for the set, holding that set's ROM files at the top of the zip (not in a folder). Only the sets Retro_Metro runs are listed; other zips in the folder are ignored.

| Zip | Game | Sound samples |
|---|---|---|
| `pacman.zip` | Pac-Man (Midway) | |
| `mspacman.zip` | Ms. Pac-Man | |
| `galaga.zip` | Galaga | |
| `dkong.zip` | Donkey Kong | |
| `btime.zip` | BurgerTime | |
| `invaders.zip` | Space Invaders | `samples/invaders/0.wav` ... `9.wav` |

```
/roms/arcade/
  pacman.zip  mspacman.zip  galaga.zip  dkong.zip  btime.zip  invaders.zip
  samples/
    invaders/  0.wav 1.wav ... 9.wav
```

- **File names inside the zip** are the ones in Adafruit_Arcade_Machines' card layouts (its `/rom` folder for each game). A card made for Arcade Machines converts directly: `cd rom && zip ../pacman.zip *`. Names are matched without regard to case.
- **Ms. Pac-Man** needs all of its files in `mspacman.zip`, including `pacman.6e`-`6j` and `u5`-`u7`.
- **MAME split sets** keep shared files in the parent's zip. A file missing from `pacman.zip` is also looked for in `puckman.zip`.
- **A missing file** is named when the game won't start ("pacman.zip is missing pacman.6e").
- `samples/` is not a game folder; the scanner skips it. Box art works as for any system (`gamelist.xml` and `media/` in `/roms/arcade`).

## Bezels

Artwork around the game, in Batocera's "decorations" layout: copy a set from Batocera (or any set in that layout) into `/bezels`, then pick it under Game settings > Bezel (one choice for every system).

```
/bezels/<set>/
  default.png + default.info                      the set's fallback
  systems/<system>.png + <system>.info            one system's
  games/<system>/<rom file name>.png + .info      one game's
```

- **Each picture** is a full-screen PNG (1920x1080) with a transparent window for the game; the `.info` gives the window (`{"width":1920,"height":1080,"top":14,"left":250,"bottom":16,"right":265}`). No `.info`: a centered 4:3 window.
- **System names are Batocera's:** the same as the folder names above, except `mame` for arcade, `lynx` and `colecovision`. Vertical arcade games standing upright use `mame-90` (0 degrees) or `mame-270` (180 degrees) when the set has them.
- **The most specific one wins:** the game's, else the system's, else the set's `default.png`; else no bezel.
- **Batocera's sets share pictures with symbolic links.** macOS writes each onto a FAT card as a small "XSym" file; Retro_Metro follows those (and real links) on the computer and the board alike. A link to a picture that isn't on the card counts as missing, and the set's `default.png` is used.
- **Prepare the card on a computer** (below): the board hasn't the memory to convert a 1920x1080 bezel, and says so in its log ("isn't prepared").
- **The art is yours to supply:** most sets are fan art with trademarked logos, and Retro_Metro doesn't ship any.

### Converting The Bezel Project (RetroPie overlays)

[The Bezel Project](https://github.com/thebezelproject)'s packs are RetroArch overlays, a different layout with no window size recorded. `extras/tools/bezel_convert.py` turns them into a set:

```sh
brew install imagemagick                  # once
git clone --depth 1 https://github.com/thebezelproject/bezelproject-NES.git     # a pack per system
git clone --depth 1 https://github.com/thebezelproject/bezelproject-MAME.git    # arcade
extras/tools/bezel_convert.py bezelproject-NES bezelproject-MAME /Volumes/<card>
extras/tools/launcher_host/launcher_host /Volumes/<card> --prepare
```

then pick "Bezel Project" under Game settings > Bezel.

- **Only the card's games:** a pack has a bezel for thousands of games (a few GB), so it copies just the ones for games in `/roms`, matched by name: exactly, else the same title with punctuation and case ignored and the most region tags in common. Arcade bezels go by the MAME set name (`pacman.zip` -> `pacman.png`). Run it again after adding games. `--all` copies every game's bezel.
- **The window** each `.info` needs is measured from the picture's transparent area.
- **System bezels** (the pack's `Nintendo-Entertainment-System.png` and so on) become `systems/<system>.png`, the bezel for games without their own; the MAME pack's vertical one becomes `mame-90`, for arcade games standing upright.
- **Other folders work too:** any folder holding RetroArch's `overlay/GameBezels/<pack>/`, `overlay/ArcadeBezels/` or `overlay/<System>.png`, such as a RetroPie card's `/opt/retropie/configs/all/retroarch/overlay`. `--set <name>` names the set on the card.
- Packs are named by system: `bezelproject-NES`, `-SNES`, `-GB`, `-GBC`, `-MegaDrive`, `-MasterSystem`, `-GameGear`, `-PCEngine`, `-Atari2600`, `-MAME`.

## Preparing the card on a computer

Run this after adding games, box art, themes or bezels:

```sh
extras/tools/launcher_host/launcher_host /Volumes/<card> --prepare
```

It converts, on the computer and in seconds, everything the board would otherwise convert (slowly, or not at all for want of memory): box art at its shown sizes, each theme's panorama flattened, and every bezel the card's sets supply for its systems, games and arcade rotations. The results go in `retro_metro/cache/art/`, named so the board finds them (by each file's path on the card, size and time, the same on both); the board then just loads them. Deleting that folder is always safe: it's rebuilt.

## Rules the scanner follows

The scanner is `src/catalog/rm_catalog.cpp`. Try it on a card from a computer before putting the card in the board:

```sh
extras/tools/catalog_host/build.sh
extras/tools/catalog_host/catalog_host /Volumes/<card>            # one line per system
extras/tools/catalog_host/catalog_host /Volumes/<card> nes        # ...and the nes game list
```

- **Folder names are case-insensitive** (`GBC` works).
- **Subfolders inside a system folder are allowed** (up to 4 levels) and show as folders in the game list, sorted ahead of the games, as RetroPie does. A folder with no games in it is hidden.
- **Skipped:** dotfiles, macOS `._*` AppleDouble files, and folders named `media`, `downloaded_images` or `downloaded_media`. Running `dot_clean /Volumes/<card>` on a Mac removes the `._*` files anyway.
- **Names without a gamelist:** the file name with its extension and trailing No-Intro/GoodTools tags removed: `Tetris (JUE) (V1.1) [!].zip` shows as **Tetris**. If that would make two games in the same folder look identical (`Tetris (USA)`, `Tetris (Japan)`), both keep their full file names.
- **`gamelist.xml` is optional.** When present, the scanner uses its `name`, `desc`, `image`, `thumbnail`, `marquee`, `video`, `rating`, `releasedate`, `developer`, `publisher`, `genre`, `players`, `favorite` and `hidden`. `<folder>` entries name and describe subfolders.
  - Paths may be relative to the system folder (`./media/covers/Foo.png`) or absolute (`/home/pi/RetroPie/roms/nes/Foo.nes`, or a Mac's `/Volumes/<card>/roms/nes/Foo.nes`). Anything after `/roms/` is mapped onto the card.
  - Art paths outside `/roms` (for example `~/.emulationstation/downloaded_images/`) can't be found on the card and are ignored. Copy that art into `media/` and re-scrape, or use the naming rule below.
  - Entries for files not on the card are ignored. Entries with `<hidden>true</hidden>` hide the game; a hidden folder hides everything in it.
- **Art without a gamelist:** the scanner also looks in `media/covers/`, `media/screenshots/`, `media/marquees/` and `media/videos/` for a file named like the ROM (`Tetris (JUE) (V1.1) [!].png` next to `Tetris (JUE) (V1.1) [!].zip`). That's the ES-DE / Skyscraper media layout. The gamelist wins when both name a picture.
- **Save location (a deliberate difference from RetroPie):** saves go under `/retro_metro/saves/`, not next to the ROMs. That keeps `/roms` copyable in both directions.

## Scraping with Skyscraper

[Skyscraper](https://gemba.github.io/skyscraper/) (the maintained Gemba fork) runs on a computer with the card mounted. It scrapes in two steps: gather into its cache, then write `gamelist.xml` and the art. Use Retro_Metro's `extras/skyscraper/artwork.xml`, which writes separate cover, screenshot and logo files pre-shrunk for the 1280x720 launcher instead of Skyscraper's default composite:

```sh
R=/Volumes/<card>/roms/nes
Skyscraper -p nes -s screenscraper -i "$R"              # 1. gather (network)
Skyscraper -p nes -f emulationstation -i "$R" -g "$R" -o "$R/media" \
  -a extras/skyscraper/artwork.xml --flags relative,nobrackets,unattend   # 2. write
```

- **`relative`** makes the gamelist paths `./...`. Without it, Skyscraper writes the computer's absolute paths (`/Volumes/<card>/roms/...`). Retro_Metro copes with those, but other frontends won't.
- **`nobrackets`** drops "(USA)" and similar tags from the names.
- Step 2 reads only Skyscraper's cache, so tweaking the artwork and re-running it costs no network requests.
- On a Mac there's no Homebrew formula. Build it from source: `brew install qtbase`, clone the repo, run `PREFIX=$HOME/skyscraper qmake6 && make -j8 && make install`.

## Themes

The launcher has a built-in look, plus any themes in `/themes/`. Pick one in START > User interface settings > Theme.

**Included:** the Desk of Ladyada theme, in `extras/themes/Desk of Ladyada/`. Copy that folder into `/themes/` on the card, prepare the card (below), and pick it.

### Converting an EmulationStation or Batocera theme

The board can't render SVG or decode big art quickly, so EmulationStation themes from RetroPie or Batocera are converted on a computer first with `extras/tools/theme_convert.py`:

```sh
brew install librsvg imagemagick          # once
git clone --depth 1 https://github.com/fabricecaruso/es-theme-carbon.git      # or any RetroPie/Batocera theme
extras/tools/theme_convert.py es-theme-carbon /Volumes/<card>        # --region us|eu|jp, --subset colorset=red
```

The converter reads the theme's `theme.xml` the way EmulationStation does (`extras/tools/es_theme.py`): includes, variables, subsets (each subset's first option unless you pass `--subset`), `region`/`lang`/`if` conditions, and per-system folders. From each system's views it picks the logo, a full-screen background and console art. Anything that misses, it looks for by Carbon's `art/` folder layout. The theme's layout, fonts and animations are not converted; the launcher keeps its own layout and takes only the theme's art and colors. Colors that wouldn't read on the dark launcher are replaced, with a note.

Tested with Batocera's Carbon, RetroPie's Carbon (logos only, which is all it has), RetroPie's Pixel and Art Book Next. ES-DE themes use a different, newer format and are refused with a message.

That writes, for each Retro_Metro system:

```
/themes/Carbon/theme.xml              name, credit, colors (<retroMetroTheme>)
/themes/Carbon/LICENSE.txt            the theme's own readme: credits and license
/themes/Carbon/<system>/logo.png      fit in 380x130
/themes/Carbon/<system>/console.png   console photo or system artwork, fit in 420x260
/themes/Carbon/<system>/background.jpg  1280x720, baseline JPEG
```

Any of `logo`, `console` and `background` can also sit at the top of the theme folder (`/themes/<name>/console.png`), and then it applies to every system that lacks its own. An optional `/themes/<name>/brand.png` (up to about 320x84) replaces the "RETRO METRO" text in the systems view header.

**Making a theme, or animating one:** see `extras/THEMES.md`, the theme author's guide (every file and `theme.xml` attribute, and how to keep the splash, panorama and mascot fast on the board). In short, themes made for Retro_Metro can also animate the systems view:

```
/themes/<name>/panorama/layer0.png ... layerN.png   parallax layers, farthest first, all one size
/themes/<name>/mascot/<anim>_<n>.png                sprite frames: idle, run, run_left, jump
/themes/<name>/splash/base.png + patch_<n>.png      startup splash animation (or frame_<n>.png, or one splash.png)
```

with `<splash fps="10" scale="1" min_ms="2500"/>`, `<panorama scale="3" loop="true" step="300"/>` and `<mascot x="640" bottom="690" scale="3" fps="12"/>` in `theme.xml`. Layers and sprites stay at native pixel size, and the launcher scales them up nearest-neighbour when drawing. The panorama pans as you move through the systems (nearer layers faster). With `loop="true"` (layers that tile seamlessly) every move pans `step` pixels and the city wraps forever, so it feels the same with 2 systems or 30; without it the panorama spans first to last system, at most `step` pixels per move. With a panorama, the game lists show the same city live, at that system's place; the mascot runs the way it scrolls, idles when it stops, and jumps when you open a system. The included Desk of Ladyada theme uses both (it was built by `extras/tools/make_dola_theme.py` from Adafruit's art packages, which aren't in the repo).

Carbon converts to 2.5 MB for 13 systems. A raw EmulationStation theme copied into `/themes` is ignored, with a log line asking you to convert it. Themes keep their own licenses. Carbon is CC BY-NC-SA, so it's fine on your own card, but don't bundle it with anything sold.

