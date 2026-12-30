#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""Put files and folders on the Atari ST's hard disk, drive C. That is the file
"Hard disk.img" in /retro_metro/saves/atarist on the card.

    st_hard.py IMAGE                                       what is on it
    st_hard.py IMAGE [--to FOLDER] [--replace] FILE_OR_FOLDER ...
    st_hard.py --new IMAGE [FILE_OR_FOLDER ...]            an empty one first

Examples:

    # the folder NEBULUS and everything in it
    extras/tools/st_hard.py "Hard disk.img" NEBULUS
    # a program into the folder GAMES, which is made if it isn't there
    extras/tools/st_hard.py "Hard disk.img" --to GAMES GAME.PRG
    # everything that is in a folder, without the folder itself
    extras/tools/st_hard.py "Hard disk.img" tools/

A folder that is on the disk already gets the new files in addition. A file that
is there already stays, and nothing is added, unless you say --replace.

Don't change the image while the Atari runs: leave the game first. The tool
writes a new image next to the old one and then puts it in its place, so there
have to be 60 MB free. If anything goes wrong, the old one stays as it was.

The Atari has names of 8 letters and 3 after the dot. Longer ones are
shortened, and the tool says which: a program that looks for such a file by
its name won't find it. Hidden files, such as .DS_Store, are left out.

Needs Python 3.8 or newer, and nothing else. st_hard_gui.py is the same with
a window to drop the files on; that one needs Qt.
"""

import argparse
import os
import struct
import sys
import tempfile
import time

from st_disk import FOLDER, LABEL, DiskError, entry, inside, readable, scan, short_name

# As src/machines/st/st_hard.c makes it: the Atari is told this layout, so there is no other
SECTOR, SECTORS, FAT_SECTORS, ROOT_ENTRIES = 2048, 30720, 16, 512
CLUSTER = 2 * SECTOR
SIZE = SECTORS * SECTOR
FAT, ROOT = SECTOR, (1 + 2 * FAT_SECTORS) * SECTOR
DATA = ROOT + ROOT_ENTRIES * 32
CLUSTERS = (SIZE - DATA) // CLUSTER
LAYOUT = struct.pack(
    "<HBHBHHBHHHI", SECTOR, CLUSTER // SECTOR, 1, 2, ROOT_ENTRIES, SECTORS, 0xF8, FAT_SECTORS, 32, 16, 0
)
LAST = 0xFFFF
LONG_NAME = 0x0F  # entries that PCs and Macs add


def shown(name):
    return readable(name.decode("cp437").encode("ascii", "replace"))


def clusters(size):
    return -(-size // CLUSTER)


class Entry:
    """A file or a folder (with items) on the disk"""

    def __init__(self, name, folder, cluster, size, at):
        self.name, self.cluster, self.size, self.at = name, cluster, size, at
        self.items = [] if folder else None
        self.source = None  # the st_disk.Item that it was added from

    def total(self):
        return self.size if self.items is None else sum(i.total() for i in self.items)


class HardDisk:
    def __init__(self, data):
        if len(data) != SIZE or data[11 : 11 + len(LAYOUT)] != LAYOUT:
            raise DiskError("this isn't a hard disk that Retro_Metro or this tool has made")
        self.data = bytearray(data)
        self.fat = list(struct.unpack_from(f"<{CLUSTERS + 2}H", self.data, FAT))
        self.seen = set()
        self.root = Entry(b"", True, 0, 0, None)
        self.read_folder(self.root)
        self.free = [c for c in range(2, CLUSTERS + 2) if not self.fat[c]]

    @staticmethod
    def new():
        data = bytearray(SIZE)
        data[:11] = b"\xeb\x3c\x90Retro\0\0\0"
        data[11 : 11 + len(LAYOUT)] = LAYOUT
        data[0x24] = 0x80
        data[0x26:0x3E] = b"\x29" + struct.pack("<I", int(time.time()) & 0xFFFFFFFF) + b"HARD DISK  FAT16   "
        data[510:512] = b"\x55\xaa"
        for copy in range(2):
            struct.pack_into("<HH", data, FAT + copy * FAT_SECTORS * SECTOR, 0xFFF8, LAST)
        return HardDisk(data)

    # ---- Reading

    def chain(self, first):
        found = []
        while first < 0xFFF8:
            if not 2 <= first < CLUSTERS + 2 or len(found) > CLUSTERS:
                raise DiskError("the hard disk is damaged; repair it first, or use a copy")
            found.append(first)
            first = self.fat[first]
        return found

    @staticmethod
    def place(cluster):
        return DATA + (cluster - 2) * CLUSTER

    def slots(self, folder):
        """Where the folder's entries are, the unused ones too"""
        if folder is self.root:
            return list(range(ROOT, DATA, 32))
        return [at for c in self.chain(folder.cluster) for at in range(self.place(c), self.place(c + 1), 32)]

    def own(self, first):
        """Every cluster belongs to one file only, or writing to one would destroy another"""
        for c in self.chain(first):
            if c in self.seen:
                raise DiskError("the hard disk is damaged: two files share a place on it. Repair it first, or use a copy")
            self.seen.add(c)

    def read_folder(self, folder):
        for at in self.slots(folder):
            if not self.data[at]:
                break
            name, attribute = bytes(self.data[at : at + 11]), self.data[at + 11]
            if name[0] == 0xE5 or attribute & 0x3F == LONG_NAME or attribute & LABEL or name[:1] == b".":
                continue
            cluster, size = struct.unpack_from("<HI", self.data, at + 26)
            e = Entry(name, attribute & FOLDER, cluster, size, at)
            if cluster or e.items is not None:
                self.own(cluster)
            if clusters(size) > (len(self.chain(cluster)) if cluster else 0):
                raise DiskError(f"the hard disk is damaged: {shown(name)} is incomplete")
            if e.items is not None:
                self.read_folder(e)
            folder.items.append(e)

    # ---- Adding

    def store(self, data):
        """Puts data into free clusters; the first one, 0 if there is no data"""
        count = clusters(len(data))
        if count > len(self.free):
            raise DiskError(f"the hard disk is full: only {len(self.free) * CLUSTER // 1024} KB are free")
        own, self.free = self.free[:count], self.free[count:]
        for n, c in enumerate(own):
            self.fat[c] = own[n + 1] if n + 1 < count else LAST
            self.data[self.place(c) : self.place(c + 1)] = data[n * CLUSTER : (n + 1) * CLUSTER].ljust(CLUSTER, b"\0")
        return own[0] if own else 0

    def release(self, first):
        for c in self.chain(first) if first else []:
            self.fat[c] = 0
            self.free.append(c)
        self.free.sort()

    def slot(self, folder):
        """A place for one more entry"""
        slots = self.slots(folder)
        for n, at in enumerate(slots):
            if self.data[at] == 0xE5:
                return at
            if not self.data[at]:  # nothing is read after this one, so what is there may be anything
                if n + 1 < len(slots):
                    self.data[slots[n + 1]] = 0
                return at
        if folder is self.root:
            raise DiskError(f"outside of folders, the hard disk has room for {ROOT_ENTRIES} files and folders")
        more = self.store(bytes(CLUSTER))
        self.fat[self.chain(folder.cluster)[-1]] = more
        return self.place(more)

    def put(self, folder, e, when):
        e.at = self.slot(folder)
        self.data[e.at : e.at + 32] = entry(e.name, 0x20 if e.items is None else FOLDER, e.cluster, e.size, when)
        folder.items.append(e)

    def make_folder(self, folder, name, when):
        e = Entry(name, True, self.store(bytes(CLUSTER)), 0, None)
        dots = entry(b".".ljust(11), FOLDER, e.cluster, 0, when) + entry(b"..".ljust(11), FOLDER, folder.cluster, 0, when)
        self.data[self.place(e.cluster) : self.place(e.cluster) + 64] = dots
        self.put(folder, e, when)
        return e

    def find(self, path):
        """The folder with this path, a list of names; it is made if it isn't there"""
        folder = self.root
        for name in path:
            there = next((e for e in folder.items if e.name == name), None)
            if there and there.items is None:
                raise DiskError(f"{shown(name)} on the hard disk is a file, not a folder")
            folder = there or self.make_folder(folder, name, time.time())
        return folder

    def add(self, items, folder, replace=False):
        """Adds st_disk.Items to a folder; the ones that had to be renamed, with their new names"""
        renamed, used, there = [], set(), {e.name: e for e in folder.items}
        # Names that fit come first: a shortened one must not take theirs, or replace a file
        fits = {id(i): readable(short_name(os.path.basename(i.path), set())) == os.path.basename(i.path).upper() for i in items}
        for i in sorted(items, key=lambda i: not fits[id(i)]):
            name = os.path.basename(i.path)
            i.name = short_name(name, set())
            if i.name in used or not fits[id(i)]:
                i.name = short_name(name, used | set(there))
            used.add(i.name)
            if readable(i.name) != name.upper():
                renamed.append((i.path, readable(i.name)))
            old = there.get(i.name)
            if old and (old.items is None) != (i.items is None):
                raise DiskError(f"{shown(i.name)} on the hard disk is a {'file' if old.items is None else 'folder'}, {i.path} isn't")
            if i.items is not None:
                e = old or self.make_folder(folder, i.name, i.when)
                e.source = e.source or (None if old else i)
                renamed += self.add(i.items, e, replace)
                continue
            if old and not replace:
                raise Exists(shown(i.name))
            if i.data is None:
                if clusters(i.size) > len(self.free) + (clusters(old.size) if old else 0):
                    self.store(bytes(i.size))  # says that it is full
                with open(i.path, "rb") as f:
                    i.data = f.read()
                i.size = len(i.data)
            if old:
                self.release(old.cluster)
                old.cluster, old.size, old.source = self.store(i.data), len(i.data), i
                fields = entry(old.name, 0, old.cluster, old.size, i.when)
                self.data[old.at + 22 : old.at + 32] = fields[22:]
                continue
            e = Entry(i.name, False, self.store(i.data), len(i.data), None)
            e.source = i
            self.put(folder, e, i.when)
        return renamed

    def image(self):
        for copy in range(2):
            struct.pack_into(f"<{CLUSTERS + 2}H", self.data, FAT + copy * FAT_SECTORS * SECTOR, *self.fat)
        HardDisk(self.data)  # is all of it still in order?
        return self.data

    def free_kb(self):
        return len(self.free) * CLUSTER // 1024


class Exists(DiskError):
    def __init__(self, name):
        super().__init__(f"{name} is on the hard disk already")


def folder_path(text):
    """GAMES/ACTION, or C:\\GAMES\\ACTION as on the Atari, as a list of names"""
    if text[:2].upper() == "C:":
        text = text[2:]
    names = []
    for part in text.replace("\\", "/").split("/"):
        if not part:
            continue
        names.append(short_name(part, set()))
        if part.startswith(".") or readable(names[-1]) != part.upper():
            raise DiskError(f"{part} can't be a folder's name: the Atari has 8 letters and 3 after a dot")
    return names


def stamp(path):
    s = os.stat(path)
    return s.st_size, s.st_mtime_ns


def read(path):
    """The disk in a file, and the file's stamp for write()"""
    before = stamp(path)
    if before[0] != SIZE:
        raise DiskError(f"{path} isn't a hard disk that Retro_Metro or this tool has made")
    with open(path, "rb") as f:
        return HardDisk(f.read()), before


def write(disk, path, before=None):
    """Puts the disk in the place of the file, all of it or nothing. With `before`,
    only if nobody has changed the file since it was read."""
    path, image = os.path.realpath(path), disk.image()
    handle, new = tempfile.mkstemp(".tmp", "st_hard_", os.path.dirname(path))
    try:
        with os.fdopen(handle, "wb") as f:
            f.write(image)
            f.flush()
            os.fsync(f.fileno())
        if before and stamp(path) != before:
            raise DiskError(f"{path} was changed meanwhile; open it again")
        umask = os.umask(0)
        os.umask(umask)
        try:
            os.chmod(new, os.stat(path).st_mode & 0o777 if os.path.exists(path) else 0o666 & ~umask)
        except OSError:
            pass  # a card has no such rights
        os.replace(new, path)
    except BaseException:
        os.remove(new)
        raise
    return stamp(path)


def show(folder, indent=""):
    for e in sorted(folder.items, key=lambda e: (e.items is None, e.name)):
        print(f"{indent}{shown(e.name)}/" if e.items is not None else f"{indent}{shown(e.name):<14}{e.size:>10}")
        if e.items is not None:
            show(e, indent + "  ")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("image", metavar="IMAGE", help='usually "Hard disk.img"')
    p.add_argument("files", nargs="*", metavar="FILE_OR_FOLDER", help="what to add; without any, the disk's contents are listed")
    p.add_argument("--to", default="", metavar="FOLDER", help="the folder on the hard disk, such as GAMES or GAMES/ACTION")
    p.add_argument("--replace", action="store_true", help="replace files that are on the hard disk already")
    p.add_argument("--new", action="store_true", help="make an empty hard disk first; IMAGE must not exist")
    # intermixed: before Python 3.12, files after an option such as --to are refused otherwise
    a = p.parse_intermixed_args()
    try:
        if a.new and os.path.exists(a.image):
            raise DiskError(f"{a.image} exists already")
        disk, before = (HardDisk.new(), None) if a.new else read(a.image)
        if not a.files and not a.to and not a.new:
            show(disk.root)
            print(f"{disk.free_kb()} KB free")
            return
        paths = []
        for path in a.files:
            paths += inside(path) if os.path.isdir(path) and path.endswith(("/", os.sep)) else [path]
        items = [scan(os.path.abspath(path)) for path in paths]
        renamed = disk.add(items, disk.find(folder_path(a.to)), a.replace)
        write(disk, a.image, before)
    except Exists as e:
        sys.exit(f"st_hard: {e}; --replace replaces files. Nothing was added.")
    except (DiskError, OSError) as e:
        sys.exit(f"st_hard: {e}")
    for path, name in renamed:
        print(f"renamed: {path} is {name} on the hard disk")
    print(f"{a.image}: {disk.free_kb()} KB free")


if __name__ == "__main__":
    main()
