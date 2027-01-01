<!--
SPDX-FileCopyrightText: 2026 Retro_Metro contributors
SPDX-License-Identifier: MIT
-->

# Amiga

How to play Commodore Amiga games on Retro_Metro, and what to try when one doesn't work. The Amiga is still a prototype. It is a European (PAL) Amiga 500 with 1 MB of memory and one floppy drive.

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
| The game stops while loading | It may need a newer Amiga, or the image isn't complete. Look for another version of it |

## Files on the card

```
/roms/amiga/     the games: .adf or .adz, or one or more of them in a .zip
/bios/           the Kickstart
```

- **Several disks:** put all disks of a game in one `.zip` (up to twelve). They are used in the order of their names, so end the names in 1, 2, 3.
- An `.adf` has exactly 880 KB (901,120 bytes). An `.adz` is an `.adf` packed with gzip, and has the same size once it is unpacked.
- **Not supported:** `.ipf`, `.dms`, `.hdf` and WHDLoad. An original disk with copy protection doesn't fit into an `.adf`.

## Kickstart

The Kickstart is the Amiga's built-in software. It isn't part of Retro_Metro: copy **Kickstart 1.3** for the Amiga 500 (revision 34.5) to `/bios`. The file has 256 KB, and its name doesn't matter.

Without that version, another Kickstart of 256 KB is used if there is one. Only 1.3 has been tried. Those of 512 KB, from version 2 on, don't work.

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

**A USB keyboard** is the Amiga's keyboard. The Windows or Command keys are the Amiga keys, and Insert is Help. **F11** does the same as R1, **Print Screen** does the same as L1, and **F12** or **Home** opens the in-game menu. If the function keys do nothing, hold **Fn** as well.

**For a German keyboard,** set **USB keyboard layout** to German in the in-game menu. For an Apple keyboard, or one that is switched to a Mac, choose **German (Apple)**: otherwise the keys `^` and `<` are the wrong way round. Keys then type what is printed on them, umlauts and ß included. As on a Mac, Option then types `@` with L, `[ ]` with 5 and 6, `|` with 7, `\` with Shift and 7, `{ }` with 8 and 9, and `~` with N. With other keys, Option is the Amiga's Alt. It is the same setting as Controller settings > USB keyboard. A few programs made for a German Amiga translate the keys themselves: if Z and Y are swapped there, choose American.

**A USB mouse** is the Amiga's mouse, also while the controller is the joystick. If the pointer is too fast or too slow, change **USB mouse speed** in the in-game menu.

## Changing disks

1. Wait until the game asks for the disk. **Changing it earlier can crash a game**, since it may still need the one that is in.
2. Press **L1** once (with [pinball keys](#controls), hold **Select** and press L1). **DISK 2** appears at the top of the picture. After the last disk, the first one comes again.
3. Wait for two seconds: the drive is empty for a moment, as when you change a disk by hand.
4. Press fire, if the game doesn't go on by itself.

Some games don't say clearly what they want. If a game stands still and your buttons have no effect, **DISK 1/2 L1: NEXT** appears: disk 1 of 2 is in, and L1 puts in the next one. Retro_Metro can only guess this from the picture, so look at what the game says first.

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
- a second disk drive, a hard disk, and more than one save disk
- stereo: the channels are mixed
- a second joystick, so no games for two players at once
- interlace, which a few programs use for twice the lines: only half of them are seen at a time

If a scene is too much for the board, the game keeps its speed, but fewer pictures are shown.
