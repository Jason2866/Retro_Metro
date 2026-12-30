#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""Put files and folders on an Atari ST floppy disk image (.st), which
Retro_Metro loads from /roms/atarist on the card, and other emulators too.

    st_disk.py [-o DISK.st] [--size 720|800|880] [--label NAME] [--force]
               FILE_OR_FOLDER ...

Examples:

    # GAME.PRG and the folder DATA: GAME.st
    extras/tools/st_disk.py GAME.PRG DATA
    # everything that is in a folder, without the folder itself
    extras/tools/st_disk.py -o Tools.st tools/

As with cp on a Mac, a folder with a / at the end stands for what is in it.
A folder named AUTO on the disk has programs that TOS starts by itself; they
must be .PRG programs that don't use windows or menus.

The disk has 720 KB, or 800 or 880 KB if the files need it. Real drives and
other emulators may not read more than 720 KB, so --size 720 insists on that.

The Atari has names of 8 letters and 3 after the dot. Longer ones are
shortened, and the tool says which: a program that looks for such a file by
its name won't find it. Hidden files, such as .DS_Store, are left out.

Needs Python 3.8 or newer, and nothing else. st_disk_gui.py is the same with
a window to drop the files on; that one needs Qt.
"""

import argparse
import os
import struct
import sys
import time
import unicodedata
import zlib

SECTOR = 512
CLUSTER = 2 * SECTOR
FATS, FAT_SECTORS, ROOT_ENTRIES = 2, 3, 112  # as src/machines/st/rm_st.cpp formats them
DATA = (1 + FATS * FAT_SECTORS) * SECTOR + ROOT_ENTRIES * 32
TRACK_SECTORS = {720: 9, 800: 10, 880: 11}  # 80 tracks, 2 sides
FOLDER, LABEL = 0x10, 0x08
ALLOWED = set(b"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-!#$%&'()@^{}~")


class DiskError(Exception):
    pass


def clean(text):
    text = "".join(c for c in unicodedata.normalize("NFKD", text) if not unicodedata.combining(c))  # an umlaut: its letter
    return bytes(c if c in ALLOWED else 0x5F for c in text.upper().encode("ascii", "replace"))


def short_name(name, taken):
    """The name as 11 bytes, and different from the ones in `taken`"""
    stem, dot, extension = name.rpartition(".")
    if not dot:
        stem, extension = name, ""
    stem, extension = clean(stem) or b"_", clean(extension)[:3]
    short = stem[:8]
    number = 1
    while short.ljust(8) + extension.ljust(3) in taken:
        end = b"~%d" % number
        short = stem[: 8 - len(end)] + end
        number += 1
    taken.add(short.ljust(8) + extension.ljust(3))
    return short.ljust(8) + extension.ljust(3)


def readable(name):
    stem, extension = name[:8].decode().rstrip(), name[8:].decode().rstrip()
    return stem + ("." + extension if extension else "")


def entry(name, attribute, cluster, size, when):
    t = time.localtime(when)
    year = min(max(t.tm_year, 1980), 2107)
    return name + struct.pack(
        "<B10xHHHI",
        attribute,
        t.tm_hour << 11 | t.tm_min << 5 | min(t.tm_sec, 59) // 2,
        (year - 1980) << 9 | t.tm_mon << 5 | t.tm_mday,
        cluster,
        size,
    )


class Item:
    """A file or a folder (with items) on its way to the disk"""

    def __init__(self, path):
        self.path = path
        self.when = os.path.getmtime(path)
        self.name = b""  # on the disk: name_items
        self.items = None
        self.data, self.size = None, os.path.getsize(path)  # load reads the data

    def clusters(self):
        if self.items is None:
            return -(-self.size // CLUSTER)
        return -(-(len(self.items) + 2) * 32 // CLUSTER) + sum(i.clusters() for i in self.items)


def is_hidden(name):
    return name.startswith(".") or name in ("__MACOSX", "Thumbs.db", "desktop.ini")


def scan(path, above=()):
    """The item for a path, with everything in it but the files' data"""
    if not os.path.exists(path):
        raise DiskError(f"{path} doesn't exist")
    item = Item(path)
    if os.path.isdir(path):
        real = os.path.realpath(path)
        if real in above:
            raise DiskError(f"{path} is a link to a folder that it is in")
        item.items = [scan(p, above + (real,)) for p in inside(path)]
    elif not os.path.isfile(path):
        raise DiskError(f"{path} is neither a file nor a folder")
    return item


def name_items(items):
    """Gives the items of one folder, and what is in them, their names; the renamed ones"""
    renamed, taken = [], set()
    for i in items:
        name = os.path.basename(os.path.normpath(i.path))
        i.name = short_name(name, taken)
        if readable(i.name) != name.upper():
            renamed.append(i)
        renamed += name_items(i.items or [])
    return renamed


def load(items):
    for i in items:
        if i.items is None:
            with open(i.path, "rb") as f:
                i.data = f.read()
            i.size = len(i.data)
        else:
            load(i.items)


def inside(folder):
    return [os.path.join(folder, n) for n in sorted(os.listdir(folder), key=str.upper) if not is_hidden(n)]


def total_sectors(size):
    return TRACK_SECTORS[size] * 160


def room(size):
    return (total_sectors(size) * SECTOR - DATA) // CLUSTER


def build(items, size, label):
    sectors, now = total_sectors(size), time.time()
    disk = bytearray(sectors * SECTOR)
    fat = [0xFF9, 0xFFF]

    def store(data):
        """Puts data into the next clusters; the first one, 0 if there is no data"""
        first, count = len(fat), -(-len(data) // CLUSTER)
        if not count:
            return 0
        at = DATA + (first - 2) * CLUSTER
        disk[at : at + len(data)] = data
        fat.extend(range(first + 1, first + count))
        fat.append(0xFFF)
        return first

    def write(items, folder):
        """Stores the items; the folder's entries"""
        entries = b""
        for i in items:
            if i.items is None:
                entries += entry(i.name, 0x20, store(i.data), len(i.data), i.when)
                continue
            # The folder comes before what is in it, which needs to know where that is
            own = store(bytes((len(i.items) + 2) * 32))
            content = entry(b".".ljust(11), FOLDER, own, 0, i.when) + entry(b"..".ljust(11), FOLDER, folder, 0, i.when)
            content += write(i.items, own)
            at = DATA + (own - 2) * CLUSTER
            disk[at : at + len(content)] = content
            entries += entry(i.name, FOLDER, own, 0, i.when)
        return entries

    root = entry(clean(label)[:11].ljust(11), LABEL, 0, 0, now) if label else b""
    root += write(items, 0)
    at = DATA - ROOT_ENTRIES * 32
    disk[at : at + len(root)] = root

    packed = bytearray(FAT_SECTORS * SECTOR)  # 12 bits each
    for n, value in enumerate(fat):
        at = n * 3 // 2
        pair = packed[at] | packed[at + 1] << 8 | (value << 4 if n & 1 else value)
        packed[at], packed[at + 1] = pair & 0xFF, pair >> 8
    for copy in range(FATS):
        at = (1 + copy * FAT_SECTORS) * SECTOR
        disk[at : at + len(packed)] = packed

    # TOS takes disks with the same serial number for the same disk, so it comes from what is on it
    serial = zlib.crc32(disk) & 0xFFFFFF
    disk[:30] = struct.pack(
        "<3s5s3sHBHBHHBHHHH",
        b"\xeb\x3c\x90",
        b"Retro",
        serial.to_bytes(3, "little"),
        SECTOR,
        CLUSTER // SECTOR,
        1,
        FATS,
        ROOT_ENTRIES,
        sectors,
        0xF9,
        FAT_SECTORS,
        TRACK_SECTORS[size],
        2,
        0,
    )
    if sum(struct.unpack(">256H", disk[:SECTOR])) & 0xFFFF == 0x1234:  # TOS would run the boot sector
        disk[SECTOR - 1] = 1
    return bytes(disk)


def fit(items, size=None, label=""):
    """The size in KB of the disk for these items, and the bytes left on it"""
    if len(items) + bool(label) > ROOT_ENTRIES:
        raise DiskError(f"{len(items)} files and folders: outside of folders, a disk has room for {ROOT_ENTRIES}")
    need = sum(i.clusters() for i in items)
    fits = [s for s in ([size] if size else sorted(TRACK_SECTORS)) if need <= room(s)]
    if not fits:
        most = size or max(TRACK_SECTORS)
        raise DiskError(f"the files need {need} KB, but a disk of {most} KB has room for {room(most)} KB")
    return fits[0], (room(fits[0]) - need) * CLUSTER


def make(items, size=None, label=""):
    """The image for these items, its size in KB, and the bytes left on it"""
    fit(items, size, label)
    load(items)
    size, left = fit(items, size, label)  # again: a file can have changed since the scan
    return build(items, size, label), size, left


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("files", nargs="+", metavar="FILE_OR_FOLDER")
    p.add_argument("-o", "--output", metavar="DISK.st", help="the image; without it, it is named after the first file")
    p.add_argument("--size", type=int, choices=sorted(TRACK_SECTORS), help="in KB; without it, the smallest that fits")
    p.add_argument("--label", default="", help="the disk's name, up to 11 letters")
    p.add_argument("--force", action="store_true", help="replace an image that exists")
    a = p.parse_args()
    output = a.output
    if not output:
        output = os.path.splitext(os.path.basename(os.path.abspath(a.files[0])))[0] + ".st"
    if not output.lower().endswith(".st"):
        p.error("the image's name must end in .st")
    try:
        if os.path.exists(output) and not a.force:
            raise DiskError(f"{output} exists already; --force replaces it")
        paths = []
        for path in a.files:
            paths += inside(path) if os.path.isdir(path) and path.endswith(("/", os.sep)) else [path]
        if not paths:
            raise DiskError("there are no files to put on the disk")
        items = [scan(p) for p in paths]
        renamed = name_items(items)
        image, size, left = make(items, a.size, a.label)
        with open(output, "wb") as f:
            f.write(image)
    except (DiskError, OSError) as e:
        sys.exit(f"st_disk: {e}")
    for i in renamed:
        print(f"renamed: {i.path} is {readable(i.name)} on the disk")
    print(f"{output}: {size} KB, {left // 1024} KB free")
    if size > 720:
        print("More than 720 KB: Retro_Metro reads it, but other emulators and real drives may not.")


if __name__ == "__main__":
    main()
