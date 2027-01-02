<!--
SPDX-FileCopyrightText: 2026 Retro_Metro contributors
SPDX-License-Identifier: MIT
-->

# Atari ST

What is special about Atari ST games on Retro_Metro, and what to try when one doesn't work. The Atari ST is still a prototype. It is an ST or [STE](#st-or-ste) with 2 MB of memory, two floppy drives and a color or monochrome monitor, not a TT or Falcon.

## If a game doesn't work

| What you see | What to try |
|---|---|
| The game stops while loading, crashes, or asks for the original disk | It is probably [copy protected](#copy-protection). Use an `.stx` image of the original disk |
| The game asks for a word or a code | That is in the game's printed manual. You also need a USB keyboard |
| The game starts, but pictures, levels or texts are wrong, or it stops early | Choose the [TOS in the game's language](#tos-and-the-games-language) |
| Only the desktop appears | Many disks don't start by themselves: [start the program](#starting-a-program-from-the-desktop) |
| The D-pad does nothing, or moves a mouse pointer | Press **R** to change between [mouse and joystick](#controls) |
| The game asks for another disk | Press **L** once, or **Print Screen** or **Page Down** on a USB keyboard. Wait for a second, then go on in the game |
| The picture stands still after a choice | The game may be loading. Dungeon Master takes about 85 seconds to enter the dungeon |
| The picture is garbled, or the game says that it needs a color monitor (or a monochrome one) | Choose the other [monitor](#the-monitor) |
| A white screen from the start | The chosen TOS is for another Atari, such as TOS 1.62 with **Computer** set to ST. Choose another one |
| The game says that it needs an STE | Set **Computer** to [STE](#st-or-ste) |
| A crash after loading a save state | The state was saved with another TOS. Choose that TOS, then load the state again |

## Files on the card

```
/roms/atarist/     the games: .st .msa .stx, or one of these in a .zip
/bios/             TOS, the Atari's operating system
```

- **Several disks:** put all disks of a game in one `.zip` (up to six). They are used in the order of their names, so end the names in 1, 2, 3.
- **Two drives:** the first disk is in drive A and the second one in drive B when the game starts. Games that know about a second drive then ask for fewer changes. **L**, **Print Screen** or **Page Down** puts the next disk into drive A, and its number appears at the top of the picture; if that one is in drive B, the two change places. With a single disk, drive B is empty.
- **Not supported:** `.ipf`, `.scp`, `.hfe`, `.dim` and hard disk images from elsewhere.

## Copy protection

Many original games are copy protected. There are two kinds:

**On the disk.** The original disk has something that a normal copy lacks, such as damaged sectors or an unusual timing, and the game looks for it. Some games say so, others just stop, crash, or go wrong later on.

- `.stx` images (Pasti) keep the protection. Use them for original disks.
- `.st` and `.msa` images only have the plain data. A protected game can't work from them, however good the image is.
- Retro_Metro reproduces the timing of protected tracks, so these games load as slowly as on an Atari. A disk with fuzzy sectors is read at an Atari's speed as a whole, because Speedball 2 crashes when it loads faster. Not every protection has been tried.

**In the manual.** The game asks for a word, a number or a symbol from its manual or code wheel, often only after the title. This is no fault of the emulator: you need the manual that came with the game. Carrier Command and Monkey Island do this. The answer is typed on a USB keyboard.

## TOS and the game's language

TOS isn't part of Retro_Metro: copy it to `/bios`. The file's name doesn't matter, since version and country are read from the file. **TOS 1.04 UK** is used by default. If it isn't there, another version is chosen.

**TOS exists for each country, and some games depend on it.** If a game in a certain language causes trouble, use the TOS of that language: a German TOS for a German game, a French one for a French game.

Oxyd is an example. With a TOS from the UK, the US, France, Spain or Italy it starts, but on purpose fills its levels with the wrong stones, and the ball bursts by itself. With TOS 1.04 German it is right.

To choose the TOS for a game:

1. Copy the TOS to `/bios` and start the game.
2. Open the in-game menu (**Select + Start**, or the controller's Home button) and choose **TOS version**. It lists every TOS on the card with its version and country.
3. Choose one. The Atari starts again at once, so **anything you haven't saved is lost**.

The choice is kept for this game only. Other games keep theirs.

| TOS | |
|---|---|
| 1.04 | recommended |
| 1.02 | works. For games that don't like 1.04 |
| 2.06 | works on the ST and the STE, but tests the memory for over a minute at the start. A key on a USB keyboard skips the test |
| EmuTOS | free. Use the 192 KB images, such as `etos192uk.img` or `etos192de.img` |
| 1.62 | "STE only" in the menu. Recommended for the [STE](#st-or-ste) |
| 1.06 | "STE only" in the menu. The German one starts to the desktop. The file has to have 256 KB: with one of 192 KB, which lacks the end, the STE doesn't get there |

## ST or STE

The STE of 1989 is an ST with 4096 colors instead of 512, sampled sound, smooth scrolling, and the blitter, a chip that copies pictures. Few games need it. They usually have "STE" in their name or say so when they start.

1. Copy an STE's TOS to `/bios`, best **TOS 1.62**. The usual TOS 1.04 doesn't work on an STE.
2. Start the game, open the in-game menu and set **Computer** to **STE**. The Atari starts again, so **anything you haven't saved is lost**.

If you haven't chosen a TOS for this game yourself, a fitting one is taken: TOS 1.62 for the STE and TOS 1.04 for the ST. The choice is kept for this game only, and a save state brings its computer with it.

Leave everything else on ST, the default: some older games don't run on an STE.

## The monitor

An ST has either a color or a monochrome monitor. Most games need color, which is the default. Some programs and a few games need the monochrome one, with 640x400 pixels and 71 pictures a second.

To change it, open the in-game menu, set **Monitor** to Color or Monochrome, and go back to the game. The Atari starts again, so **anything you haven't saved is lost**. The choice is kept for this game only.

A game for the other monitor says so, shows a garbled picture, or stops. Change back then. A save state brings its monitor with it.

## The size of the picture

**Aspect ratio** in the in-game menu sets how the picture fills the screen. On the ESP32-P4-Function-EV-Board (1024x600):

| Aspect ratio | Color | Monochrome |
|---|---|---|
| Original (default) | 640x500, the 4:3 shape of an old monitor, with a wide border | 960x600, the full height. Best for monochrome |
| Pixel perfect | 960x600, each pixel exactly three times as large. Best for color | 640x400, the sharpest, but with a wide border |
| Stretch | the whole screen, slightly too wide | the whole screen, slightly too wide |

The setting is for all Atari ST games, in color and in monochrome. If you use both monitors, keep Original.

## Controls

**L** and **R** are the shoulder buttons: L1 and R1 on a PlayStation controller, where A is Circle and B is Cross unless you change the button layout.

The controller starts as the mouse. When a game switches the mouse off or asks for the joystick, it becomes the joystick by itself. **JOYSTICK** or **MOUSE** appears at the top of the picture for two seconds.

Some games don't let Retro_Metro know. Press **R** then. As on an Atari, the fire button is the right mouse button (B) while a game has the mouse on: Speedball 2's title waits for that. After that your choice stays until the game is started again.

| Button | As the mouse | As the joystick |
|---|---|---|
| D-pad | moves the pointer, faster when held | directions |
| A | left mouse button | fire |
| B | right mouse button | |
| X / Y | Space / Return | Space / Return |
| Start | F1 | F1 |
| Select, tapped | Escape | Escape |
| L | next disk into drive A | next disk into drive A |
| R | change to the joystick | change to the mouse |

With **Select** held, the buttons are the digits: up 1, right 2, down 3, left 4, A 5, B 6, X 7, Y 8, L 9, R 0.

The buttons can be changed in the in-game menu under **Buttons**.

**Pinball games** often listen only to the keyboard. Set **Controller** to **Pinball keys** in the in-game menu, and the controller presses these keys instead of being the mouse or the joystick. The choice is kept for this game only.

| Button | Key | In Obsession |
|---|---|---|
| L / R | left / right Shift | the flippers |
| D-pad | arrow keys | down: the plunger |
| A | Space | start |
| Select held + up, right, down, left | F1, F2, F3, F4 | choose the table |

With Select held, the other buttons are F5 to F10, in the order of the digits above. X, Y, Start and Select alone stay as they are. L no longer changes disks: use Print Screen or Page Down on a USB keyboard for that, or switch back.

**A USB keyboard** is the Atari's keyboard. **F11** does the same as R, **Print Screen** (Druck on a German keyboard) or **Page Down** (Bild ab) does the same as L, and **F12** or **Home** opens the in-game menu. Page Up is Help, and End is Undo.

**If the function keys do nothing,** hold **Fn** as well. On many keyboards, such as Logitech's and Apple's, F1 to F12 change the brightness or the volume unless Fn is held, and Retro_Metro doesn't use those keys. Many Logitech keyboards switch to plain function keys for good with **Fn + Esc**.

**For a German keyboard,** set **USB keyboard layout** to German in the in-game menu. For an Apple keyboard, or one that is switched to a Mac, choose **German (Apple)**: otherwise the keys `^` and `<` are the wrong way round. As on a Mac, Option then types `@` with L, `[ ]` with 5 and 6, `|` with 7, `\` with Shift and 7, `{ }` with 8 and 9, and `~` with N. With other keys, Option is the Atari's Alternate, and Command always is. It is the same setting as Controller settings > USB keyboard. Keys then type what is printed on them, whatever the country of the TOS. A TOS only knows the characters of its country, though: for umlauts and ß, choose a German one, such as TOS 1.04 German, under **TOS version**.

**A USB mouse** is the Atari's mouse, also while the controller is the joystick. It can share a wireless receiver with a keyboard. If the pointer is too fast or too slow, change **USB mouse speed** in the in-game menu. The mouse does nothing in the menus and in other systems' games.

## Starting a program from the desktop

Disks such as Oxyd and GFA BASIC don't start by themselves:

1. Move the pointer to the upper disk drive and press **A** twice, quickly.
2. Do the same with the program. Its name ends in `.PRG`, `.TOS` or `.APP`.

## The ST as a computer

If there is a TOS in `/bios`, the list of games also has **Atari ST Color** and **Atari ST Monochrome**. They start the ST with that monitor and no program, up to the desktop. With a TOS for the STE, best 1.62, there is **Atari STE** as well.

- Drive A has an empty disk. What you write to it is kept, separately for each of them.
- If you already have the [hard disk](#a-hard-disk), it is switched on from the start. Otherwise switch it on in the in-game menu.
- TOS version, drive B and the hard disk are remembered for each of them. The monitor is always the one in the name. The STE starts with the color monitor, and there your choice of the monitor is remembered.

## Writing your own programs

With a USB keyboard, the ST is a computer to work on. With GFA BASIC, for example:

1. Choose **My disk 1** as **Drive B** in the in-game menu.
2. Start `GFABASIC.PRG` and write a program.
3. Click **Save**, choose drive **B** and type a name.

### Your computer's files on a disk

`st_disk.py` puts files and folders from your computer on a disk image. It needs only Python:

```sh
extras/tools/st_disk.py GAME.PRG DATA          # a program and its folder: GAME.st
extras/tools/st_disk.py -o Tools.st tools/     # everything in the folder "tools"
```

`st_disk_gui.py` does the same with a window. Drop files and folders on it, or choose them with the buttons, and click **Save disk**. It needs Qt, which is installed once:

```sh
python3 -m venv ~/st_disk_env
~/st_disk_env/bin/pip install PySide6-Essentials
~/st_disk_env/bin/python extras/tools/st_disk_gui.py
```

Copy the `.st` file to `/roms/atarist`, and the disk is in the list of games.

- A disk has 720 KB. If the files need more, the tool makes one with 800 or 880 KB, which other emulators and real drives may not read. What is still bigger belongs on the [hard disk](#a-hard-disk).
- The Atari has names of 8 letters and 3 after the dot. Longer ones are shortened, and both tools show which.
- TOS starts `.PRG` programs in a folder named `AUTO` by itself, before the desktop. That works only for programs without windows and menus.
- What the ST writes to the disk is kept as [a game's changes](#saving) are. If you make the disk again with other files, those changes no longer count.

### A hard disk

For more than a few disks' worth of files there is a hard disk with 60 MB, drive C:

1. Set **Hard disk C** to **On** in the in-game menu. The ST restarts, and the desktop shows the new drive. The first time, this takes a moment and needs 60 MB on the card.
2. Copy programs to it on the desktop: open a disk and drag its files to drive C. They start much faster from there.

**Use TOS 1.04 or newer with the hard disk.** That is TOS 1.04, TOS 2.06 or EmuTOS; choose it under **TOS version** in the in-game menu. TOS 1.02 can use the hard disk as well, but it gets very slow as the disk fills up.

It is off by default, and you choose it for each game or program. All of them see the same hard disk. The ST still starts from the disk in drive A, so most games don't need it, and it takes about 10 KB of the ST's memory.

The hard disk is one file, `Hard disk.img`, next to your own disks. It is a FAT16 disk image, which many computers can open. Make a copy of it now and then: it is a single file with everything in it.

**From your computer,** `st_hard.py` puts files and folders on the hard disk. It needs only Python:

```sh
extras/tools/st_hard.py "Hard disk.img" NEBULUS               # a folder with everything in it
extras/tools/st_hard.py "Hard disk.img" --to GAMES GAME.PRG   # a program into the folder GAMES
extras/tools/st_hard.py "Hard disk.img"                       # what is on it
```

`st_hard_gui.py` does the same with a window: open the image, drop files and folders on it or on one of its folders, and click **Save**. It needs Qt, as `st_disk_gui.py` [does](#your-computers-files-on-a-disk).

The image is `/retro_metro/saves/atarist/Hard disk.img` on the card. Leave the game before you change or replace it. Files that are on the hard disk already stay as they are, unless you say that they may be replaced.

## Saving

- **What a game writes to its disks is kept,** such as high scores and saved games. The disk images on the card are never changed: the changes are in `/retro_metro/saves/atarist/<name of the game>.sav`. To have the original disks back, quit the game and delete that file. If **Load state on start** is on, switch it off or delete the `.auto` file with the same name as well: that state has the changed disks in it.
- **Your own disks** are for programs and files of your own. Choose **Drive B** in the in-game menu, then **My disk 1** to **My disk 9**. A new one is empty and formatted, with 720 KB. Every game and program can use the same disks, and you can change them at any time. For the second disk of a game, choose **Game's disk** again.
- Your disks are in `/retro_metro/saves/atarist` as `My disk 1.st` and so on. They are plain disk images, which other emulators and many computers can read.
- **Save state** in the in-game menu keeps the computer as it is, with the game's disks. Loading one takes these back to how they were then. Your own disks and the hard disk stay as they are. Don't save a state while a program is writing a file to one of them, or has it open: after loading that state, the program would go on with a file that has changed.
- Changes are written to the card a few seconds after the ST has stopped using its drive, when you open the in-game menu and when you quit.
- A save state belongs to the TOS it was made with. Retro_Metro doesn't check this.

## What is missing

- on the STE: bass and treble, stereo (both channels are mixed), and the extra joystick ports
- pictures in the border: games that draw above, below or beside the normal picture lose that part
- formatting disks, and hard disk images with partitions
- a second joystick
