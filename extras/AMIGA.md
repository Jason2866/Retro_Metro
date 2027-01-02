<!--
SPDX-FileCopyrightText: 2026 Retro_Metro contributors
SPDX-License-Identifier: MIT
-->

# Amiga

How to play Commodore Amiga games on Retro_Metro, and what to try when one doesn't work. The Amiga is still a prototype. It is a European (PAL) Amiga 500 with 1 MB of memory. A [second floppy drive](#the-second-drive) and a [hard disk](#hard-disk) can be switched on, and [4 MB more memory](#more-memory).

**L1** and **R1** are the shoulder buttons of a PlayStation controller, L and R on others. A is Circle and B is Cross there, unless you change the button layout.

## If a game doesn't work

| What you see | What to try |
|---|---|
| "Needs the Amiga's Kickstart 1.3" | Copy the [Kickstart](#kickstart) to `/bios` |
| The picture of a hand with a disk | The Amiga can't start from this disk. Is it the first one? The disks are used [in the order of their names](#files-on-the-card) |
| A title that doesn't react to the fire button | Press **B**, which is the mouse's left button as well. Some menus need the mouse: press **R1** |
| The D-pad does nothing, or only moves a pointer | Press **R1** to change between [joystick and mouse](#controls) |
| The game waits for another disk, or **DISK 1/2 L1: NEXT** appears | [Change the disk](#changing-disks) |
| "Software Failure" after a disk change | The disk was changed too early. Start the game again, and change only when it asks |
| The game asks for a word or a code | That is in the game's printed manual. Numbers can be typed [with the controller](#controls), words need a USB keyboard |
| The game asks for a save disk | [Switch it on](#saving) in the in-game menu |
| A game stops or crashes that worked before | Is **Kickstart** 1.3, and are **Second drive**, **Hard disk** and **Fast RAM** off in the in-game menu? Some games need the memory that the drives take, can't handle more memory, or know only 1.3 |
| The game stops while loading | It may need a newer Amiga, or the image isn't complete. Look for another version of it |

## Files on the card

```
/roms/amiga/     the games: .adf or .adz, or one or more of them in a .zip
/bios/           the Kickstart, and the disks of your Workbench if you have one
```

- **Several disks:** put all disks of a game in one `.zip` (up to twelve). They are used in the order of their names, so end the names in 1, 2, 3.
- An `.adf` has exactly 880 KB (901,120 bytes). An `.adz` is an `.adf` packed with gzip, and has the same size once it is unpacked.
- **Not supported:** `.ipf` and `.dms`. An `.hdf` in `/roms/amiga` doesn't start: there is [one hard disk](#hard-disk) for all games. An original disk with copy protection doesn't fit into an `.adf`.

## Kickstart

The Kickstart is the Amiga's built-in software. It isn't part of Retro_Metro: copy **Kickstart 1.3** for the Amiga 500 (revision 34.5) to `/bios`. The file has 256 KB, and its name doesn't matter.

**Other versions** can be in `/bios` as well: 1.2, 2.04, 2.05, and the 3.1 for the Amiga 500 (revision 40.63). Files of 256 and 512 KB are recognized by what is in them. Those for an Amiga 1200, 4000 or CD32 need a faster processor and aren't offered. The 2.04 for an Amiga 3000 needs one too, but has the same version number as the other 2.04: don't copy it.

1.3 is used if it is there, since most games were made for it. To change it, open **Kickstart** in the in-game menu. The Amiga restarts, and the choice is kept for this game only. Only 1.3 and 2.04 (37.175) have been tried.

## Controls

The controller starts as the joystick. **R1** makes it the mouse, and back. **JOY** or **MOUSE** appears at the top of the picture for two seconds.

| Button | As the joystick | As the mouse |
|---|---|---|
| D-pad | directions | moves the pointer, faster when held |
| A | fire | left mouse button |
| B | fire and left mouse button | right mouse button |
| X / Y | Space / Return | Space / Return |
| Start | F1 | F1 |
| Select | Escape | Escape |
| L1 | next disk | next disk |
| R1 | change to the mouse | change to the joystick |

- **Many games wait for a mouse click** before they start, since joystick and mouse are in ports of their own. That is why B does both.
- Most games have a single fire button, and **up** is often jump.
- With **Select** held, the buttons are the digits: up 1, right 2, down 3, left 4, A 5, B 6, X 7, Y 8, L1 9, R1 0. Y alone is Return. That is enough for games that ask for a number from their manual, such as Monkey Island 2.
- With **Start** held, the same buttons are F1 to F10: up F1, right F2, down F3, left F4, A F5, B F6, X F7, Y F8, L1 F9, R1 F10. F5 (Start and A) opens Monkey Island 2's own menu.
- Start and Select press their key when you let them go, and not if you pressed another button with them. Both together open the in-game menu.
- The buttons can be changed in the in-game menu (**Select + Start**, or the controller's Home button) under **Buttons**.

**Pinball games** such as Pinball Dreams listen only to the keyboard. Set **Controller** to **Pinball keys** in the in-game menu, and the controller presses these keys instead of being the joystick. The choice is kept for this game only.

| Button | Key | In Pinball Dreams |
|---|---|---|
| L1 / R1 | left / right Shift | the flippers |
| D-pad | cursor keys | down: the plunger |
| A | Space | nudge the table |
| Select held + up, right, down, left | F1, F2, F3, F4 | choose the table, or the number of players |
| Select held + A, B, X, Y | F5, F6, F7, F8 | |
| Select held + L1 | none: next disk | |
| Select held + R1 | none: change to the mouse, and back | for menus before the game |

B, X, Y and Start stay as they are as the joystick.

**If the flippers don't move**, no game is running: the table scrolls by itself and the display shows the high scores. Press **Start** (F1) for a game with one player.

**A USB keyboard** is the Amiga's keyboard. The Windows or Command keys are the Amiga keys, and Insert is Help. **F11** does the same as R1, **Print Screen** or **Page Down** does the same as L1, and **F12** or **Home** opens the in-game menu. If the function keys do nothing, hold **Fn** as well.

**For a German keyboard,** set **USB keyboard layout** to German in the in-game menu. For an Apple keyboard, or one that is switched to a Mac, choose **German (Apple)**: otherwise the keys `^` and `<` are the wrong way round. Keys then type what is printed on them, umlauts and ß included. As on a Mac, Option then types `@` with L, `[ ]` with 5 and 6, `|` with 7, `\` with Shift and 7, `{ }` with 8 and 9, and `~` with N. With other keys, Option is the Amiga's Alt. It is the same setting as Controller settings > USB keyboard. A few programs made for a German Amiga translate the keys themselves: if Z and Y are swapped there, choose American.

**A USB mouse** is the Amiga's mouse, also while the controller is the joystick. If the pointer is too fast or too slow, change **USB mouse speed** in the in-game menu.

## Changing disks

1. Wait until the game asks for the disk. **Changing it earlier can crash a game**, since it may still need the one that is in.
2. Press **L1** once (with [pinball keys](#controls), hold **Select** and press L1). **DISK 2** appears at the top of the picture. After the last disk, the first one comes again.
3. Wait for two seconds: the drive is empty for a moment, as when you change a disk by hand.
4. Press fire, if the game doesn't go on by itself.

Some games don't say clearly what they want. If a game stands still and your buttons have no effect, **DISK 1/2 L1: NEXT** appears: disk 1 of 2 is in, and L1 puts in the next one. Retro_Metro can only guess this from the picture, so look at what the game says first.

## The second drive

Set **Second drive** to on in the in-game menu. The Amiga restarts with two drives: the first disk is in DF0 and the next one in DF1. Games that know a second drive then ask for fewer changes. The choice is kept for this game only.

- **L1** puts the next disk into DF0. If that is the one in DF1, the two change places.
- With a [save disk](#saving) switched on, a program with a single disk has the save disk in DF1.
- It is off at first because it takes some memory, and a few games don't start with it.

## Hard disk

Set **Hard disk** in the in-game menu. The Amiga restarts. The choice is kept for this game only, but all games share the same disk.

- **On:** the hard disk is there as **DH0:**, and the Amiga starts from the floppy disk as before.
- **Start from it:** DF0 is empty at first, so that the Amiga starts from the hard disk. Press **L1** to put the first disk in.

It is the file `/retro_metro/saves/amiga/Hard disk.hdf`, with 50 MB. Retro_Metro makes it the first time, empty and formatted, with the name "Harddisk". It has no programs on it: to start from it, [put your Workbench there](#workbench). Games have to support a hard disk to be installed on it.

- **Wait about five seconds** after a program has written to the disk before you quit or switch the board off. AmigaDOS finishes its work only then. If you were too early, Kickstart 1.3 says that the disk "is not validated". Start once with Kickstart 2.04, which repairs it, or with a Workbench 1.3 disk.
- **Your own image:** replace the file with an `.hdf` of up to 2 GB that has a single file system and no partition table ("RDB"). Kickstart 1.3 reads only the "old" file system (OFS), 2.04 also the faster one (FFS). If the file can't be used, **NO HARD DISK** appears.
- **Save states don't contain the hard disk.** If it has changed since the state was saved, **HARD DISK IS READ ONLY** appears when you load the state. The Amiga remembers parts of the old disk then, and writing would damage it. After a restart everything is normal again.
- To put files on it from your computer, see [below](#files-from-your-computer).

## Workbench

If there is a Kickstart in `/bios`, the list of games also has **Amiga Workbench**. It starts the Amiga as a computer, without a game. You need a Workbench of your own: it isn't part of Retro_Metro.

- **From the hard disk:** if the [hard disk](#hard-disk) has a Workbench on it, the Amiga starts from it. [amiga_hard.py](#files-from-your-computer) puts it there from your disks.
- **From floppy disks:** copy them to `/bios` as `.adf` or `.adz`, or as a `.zip` with "Workbench" in its name. The disks with "Workbench" in their names come first, the others follow by name, up to seven. **L1** puts in the next one. The last one is always an empty disk, and what you write to it is kept.
- **Without either,** Kickstart 2.04 only shows its start picture, or a window for typing commands if there is an empty hard disk.

This entry has settings of its own: the newest Kickstart on the card, 4 MB of fast RAM, and the hard disk if its file is there. All of it can be changed in the in-game menu, and is remembered. The controller is the mouse at first. A USB mouse and keyboard are much better here.

The Workbench has to fit the Kickstart: **Workbench 2.04 for Kickstart 2.04**, 3.1 for 3.1. Workbench 1.3 is for Kickstart 1.3, which you choose in the in-game menu.

If Workbench 2.04 is started from floppy disks, it asks for the keyboard each time. Answer `0` and Return.

## Files from your computer

`extras/tools/amiga_hard.py` puts files on the hard disk while it is on your computer. It needs Python 3.8 or newer. `amiga_hard_gui.py` is the same with a window to drop files on, and needs Qt (see the beginning of that file).

1. Quit the Amiga, and copy `/retro_metro/saves/amiga/Hard disk.hdf` from the card to your computer. If there is none yet, make one with `--new`, or with **New** in the window.
2. Add what you want:

   ```sh
   extras/tools/amiga_hard.py "Hard disk.hdf" --workbench Workbench.adf Extras.adf Fonts.adf
   extras/tools/amiga_hard.py "Hard disk.hdf" --to Tools FILE_OR_FOLDER
   ```

3. Copy the file back to the card.

Archives (`.lha`) are unpacked, and new folders get an icon, since the Workbench doesn't show them otherwise. If a folder has icons in it already, those without one stay hidden. The keyboard is set to American: for a German one, set [USB keyboard layout](#controls) in the in-game menu. A new disk has 100 MB (`--size` changes that) and the faster file system, which Kickstart 1.3 can't read: add `--ofs` if you need it there.

## WHDLoad

[WHDLoad](https://whdload.de) starts games from the hard disk that were made for floppy disks. It needs Kickstart 2.04 or newer and fast RAM, as **Amiga Workbench** has them. It isn't part of Retro_Metro either. Get these files:

- `WHDLoad_usr.lha` from [whdload.de](https://whdload.de)
- `skick346.lha` from [Aminet](https://aminet.net/package/util/boot/skick346)
- your Kickstart 1.3 for the Amiga 500 (34.5, 256 KB), which many games need in addition

```sh
extras/tools/amiga_hard.py "Hard disk.hdf" --whdload WHDLoad_usr.lha skick346.lha kickstart13.rom
extras/tools/amiga_hard.py "Hard disk.hdf" --to Games Game.lha
```

- **A game** has to be installed for WHDLoad, from your own disks with the installers on whdload.de, or as a folder or archive that is installed already. Open its folder on the Workbench and click its icon twice.
- **Without a Workbench,** WHDLoad runs from the command window too. With a USB keyboard, type `CD Games/Game` and then `WHDLoad Game.slave PRELOAD`. This works only if the hard disk has no `S/Startup-Sequence`.
- **To quit a game,** save in the game first, then press the key that WHDLoad names when it starts. **PrtSc** is `*` on the number pad, as on the Amiga. Print Screen on a USB keyboard changes the disk instead, and Shift and `+` is another key. Other games use F10, for example. On the Amiga 500's processor that doesn't work in every game: choose **Reset game** in the in-game menu then.
- Games for AGA, or ones that need a faster processor or more than 512 KB of chip memory, don't run.
- Save games with **Save state**, or in the game itself: that is kept on the hard disk.

## More memory

Set **Fast RAM** to 4 MB in the in-game menu. The Amiga restarts with 5 MB in all. The choice is kept for this game only.

- **Games on floppy disks don't need it.** They were made for 512 KB or 1 MB, and a few old ones don't run with more. That is why it is off at first.
- It is meant for programs on the [hard disk](#hard-disk), which need memory for AmigaDOS as well.
- A save state has this memory in it as far as it is used, so it can get up to 4 MB larger and take longer to save.
- If **NO FAST RAM** appears, the board has no memory left for it, for example with a game on many disks.

## Loading times

Games load as slowly as on an Amiga, since many of them rely on the drive's timing. To skip the wait, use **Save state** in the in-game menu once the game has loaded, and **Load state** the next time.

## Saving

- **What a game writes to its disks is kept,** such as high scores and saved games. The disk images on the card are never changed: the changes are in `/retro_metro/saves/amiga/<name of the game>.sav`.
- **To have the original disks back,** quit the game and delete that file. If **Load state on start** is on, switch it off or delete the `.auto` file with the same name as well: that state has the changed disks in it.
- Changes are written to the card a few seconds after the Amiga has stopped using its drive, when you open the in-game menu and when you quit. Don't switch the board off right after a game has saved.
- If you replace a game's image on the card by another version, the changes to the old one no longer count.
- **Some games save only to a disk of your own**, and ask for a "save disk" or "save game disk". Set **Save disk** to on in the in-game menu: an empty, formatted disk then follows the game's last one. Press **L1** until **SAVE DISK** appears, and save. To go on playing, press L1 until the disk is in that the game asks for. The setting and what is on the disk are kept for this game only. If you switch it off, L1 skips the disk, but what is on it stays.
- **Save state** keeps the whole computer with its disks. Loading a state takes the disks back to how they were then.
- Only the Amiga's normal disk format is kept. What a game writes in a format of its own is lost when the drive moves on.

## What is missing

- newer Amigas and their graphics (Amiga 1200, AGA), and faster processors
- more than two disk drives, and more than one save disk
- more than 512 KB of chip memory, which pictures and sound need
- stereo: the channels are mixed
- a second joystick, so no games for two players at once
- interlace, which a few programs use for twice the lines: only half of them are seen at a time

If a scene is too much for the board, the game keeps its speed, but fewer pictures are shown.
