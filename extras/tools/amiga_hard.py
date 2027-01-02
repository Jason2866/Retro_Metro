#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""Put Workbench, WHDLoad, and files and folders on the Amiga's hard disk, DH0.
That is the file "Hard disk.hdf" in /retro_metro/saves/amiga on the card.

    amiga_hard.py IMAGE                                       what is on it
    amiga_hard.py --new IMAGE [--size MB] [--ofs]             an empty one first
    amiga_hard.py IMAGE --workbench DISK ...                  Workbench, from its disks
    amiga_hard.py IMAGE --whdload FILE ...                    WHDLoad, and what it needs
    amiga_hard.py IMAGE [--to FOLDER] [--replace] FILE_OR_FOLDER ...

They can be put together. Examples:

    # a new hard disk with everything that WHDLoad needs
    extras/tools/amiga_hard.py --new "Hard disk.hdf" \\
        --workbench Workbench.adf Extras.adf Fonts.adf \\
        --whdload WHDLoad_usr.lha skick346.lha kickstart13.rom
    # a game that is installed for WHDLoad: the archive is unpacked into Games
    extras/tools/amiga_hard.py "Hard disk.hdf" --to Games Game.lha

Nothing of this comes with the tool:
  - The disks of a Workbench of your own, as .adf, .adz or .zip. For WHDLoad it
    has to be 2.0 or newer. The "install" disk isn't needed, and is left out.
  - WHDLoad_usr.lha, from https://whdload.de
  - skick346.lha, from https://aminet.net/package/util/boot/skick346, and your
    Kickstart 1.3 (the one for the Amiga 500, revision 34.5). Many games need both.
    A Kickstart 1.2 or 3.1 (40.63) is for a few others.

Archives (.lha) are unpacked, unless you say --packed. A folder that is on the disk
already gets the new files in addition. A file that is there already stays, and
nothing is added, unless you say --replace. Only with --workbench, the files that
are there stay and the others are added. New folders get an icon if there is a Workbench,
which doesn't show them otherwise.

A new hard disk has 100 MB and the "fast" file system. Kickstart 1.3 can't read that:
use --ofs if you need it there.

Don't change the image while the Amiga runs: leave it first. The tool writes a new
image next to the old one and then puts it in its place, so there has to be room for
both. If anything goes wrong, the old one stays as it was.

Needs Python 3.8 or newer, and nothing else. amiga_hard_gui.py is the same with a
window to drop the files on; that one needs Qt.
"""

import argparse
import copy
import gzip
import io
import os
import struct
import sys
import tempfile
import time
import zipfile
import zlib

import amiga_lha
from st_disk import DiskError, inside
from st_hard import stamp

BLOCK, TRACK, RESERVED = 512, 32, 2
HASHES = 72
FILE, FOLDER = 0xFFFFFFFD, 2  # secondary types
MAP_BITS = 127 * 32
ROOT_MAPS = 25
MAX_SIZE = 1000  # MB
FLOPPY = 1760 * BLOCK
STAMP = b"RetroHD1"  # see am_hard.c: saved states recognize by it that the disk has changed
SYSTEMS = {0: "OFS", 1: "FFS", 2: "OFS, international", 3: "FFS, international"}
DAMAGED = "the disk is damaged; repair it on the Amiga first, or use a copy"
KICKSTARTS = {  # by CRC-32: the ones that WHDLoad accepts
    0xA6CE1636: "kick33180.A500",
    0xC4F0F55F: "kick34005.A500",
    0xFC24AE0D: "kick40063.A600",
}


def text(name):
    """A name for the screen: no character in it may control the terminal"""
    return "".join(c if c.isprintable() else "?" for c in name.decode("latin-1"))


def checksum(block):
    return -sum(struct.unpack(">128I", block)) & 0xFFFFFFFF


def amiga_date(when):
    """Days since 1978, minutes and ticks of 1/50 s, in local time as the Amiga's clock"""
    t = time.localtime(when)
    days = (time.mktime((t.tm_year, t.tm_mon, t.tm_mday, 12, 0, 0, 0, 0, -1)) - time.mktime((1978, 1, 1, 12, 0, 0, 0, 0, -1))) / 86400
    return struct.pack(">III", max(0, round(days)), t.tm_hour * 60 + t.tm_min, min(t.tm_sec, 59) * 50)


class Exists(DiskError):
    def __init__(self, name):
        super().__init__(f"{name} is on the hard disk already")


class New:
    """A file (with data) or a folder (with items) to add"""

    def __init__(self, name, data=None, items=None, path="", date=None, protection=0, comment=b""):
        self.name, self.data, self.items, self.path = name, data, items, path
        self.date, self.protection, self.comment = date or amiga_date(time.time()), protection, comment[:79]

    def copy(self):
        """HardDisk.add() may change the one that it gets"""
        new = copy.copy(self)
        if self.items is not None:
            new.items = [i.copy() for i in self.items]
        return new


class Entry:
    def __init__(self, name, folder, block, size):
        self.name, self.block, self.size = name, block, size
        self.items = [] if folder else None
        self.source = None  # the New that it was added from

    def total(self):
        return self.size if self.items is None else sum(i.total() for i in self.items)


class HardDisk:
    """Also a floppy disk: the file system is the same"""

    def __init__(self, data):
        self.data = data if isinstance(data, bytearray) else bytearray(data)
        self.blocks = len(data) // BLOCK // TRACK * TRACK
        kind = self.data[3] if len(data) >= 64 * TRACK * BLOCK or len(data) == FLOPPY else 0xFF
        if self.data[:3] != b"DOS" or kind == 0xFF or len(data) % BLOCK:
            raise DiskError("this isn't an Amiga disk with a single file system")
        if kind not in SYSTEMS:
            raise DiskError("its file system (with a directory cache, or long names) isn't supported")
        self.fast, self.international = kind & 1, kind > 1
        self.per_block = BLOCK if self.fast else BLOCK - 24
        self.root_block = self.blocks // 2
        self.seen = {0, 1}
        self.root = Entry(b"", True, self.root_block, 0)
        root = self.block(self.root_block)
        if self.long(root, 0) != 2 or self.long(root, 508) != 1:
            raise DiskError(DAMAGED)
        self.label = self.name(root)
        self.read_folder(self.root)
        self.read_map(root)

    @staticmethod
    def new(megabytes=100, fast=True):
        blocks = (megabytes << 20) // BLOCK // TRACK * TRACK
        root = blocks // 2
        data = bytearray(blocks * BLOCK)
        data[:4] = b"DOS" + bytes([fast])
        maps = -(-(blocks - RESERVED) // MAP_BITS)
        rest = max(0, maps - ROOT_MAPS)
        extensions = -(-rest // 127)
        places = list(range(root + 1, root + 1 + maps))
        ext_places = list(range(root + 1 + maps, root + 1 + maps + extensions))
        b = bytearray(BLOCK)
        struct.pack_into(">I", b, 0, 2)
        struct.pack_into(">I", b, 12, HASHES)
        struct.pack_into(">I", b, 312, 0xFFFFFFFF)
        for i, p in enumerate(places[:ROOT_MAPS]):
            struct.pack_into(">I", b, 316 + 4 * i, p)
        if ext_places:
            struct.pack_into(">I", b, 416, ext_places[0])
        b[432:441] = b"\x08Harddisk"
        for at in (420, 472, 484):
            b[at : at + 12] = amiga_date(time.time())
        struct.pack_into(">I", b, 508, 1)
        struct.pack_into(">I", b, 20, checksum(b))
        data[root * BLOCK : (root + 1) * BLOCK] = b
        for i, p in enumerate(ext_places):
            part = places[ROOT_MAPS + 127 * i : ROOT_MAPS + 127 * (i + 1)]
            following = ext_places[i + 1] if i + 1 < extensions else 0
            struct.pack_into(">127II", data, p * BLOCK, *part, *[0] * (127 - len(part)), following)
        used = {root, *places, *ext_places}
        disk = HardDisk.__new__(HardDisk)
        disk.data, disk.blocks, disk.maps = data, blocks, places
        disk.used = bytearray(blocks)
        disk.used[0] = disk.used[1] = 1
        for p in used:
            disk.used[p] = 1
        disk.write_map()
        return HardDisk(data)

    # ---- Reading

    @staticmethod
    def long(block, at):
        return struct.unpack_from(">I", block, at)[0]

    def block(self, n, own=True):
        """A block of the file system's own, with its checksum tested"""
        if not RESERVED <= n < self.blocks:
            raise DiskError(DAMAGED)
        if own:
            if n in self.seen:
                raise DiskError(DAMAGED)
            self.seen.add(n)
        b = bytes(self.data[n * BLOCK : (n + 1) * BLOCK])
        if sum(struct.unpack(">128I", b)) & 0xFFFFFFFF:
            raise DiskError(DAMAGED)
        return b

    @staticmethod
    def name(block):
        return bytes(block[433 : 433 + min(block[432], 30)])

    def read_folder(self, folder, depth=0):
        if depth > 60:
            raise DiskError(DAMAGED)
        header = self.block(folder.block, own=False)
        for h in struct.unpack_from(f">{HASHES}I", header, 24):
            while h:
                b = self.block(h)
                kind = self.long(b, 508)
                if self.long(b, 0) != 2 or self.long(b, 500) != folder.block:
                    raise DiskError(DAMAGED)
                e = Entry(self.name(b), kind == FOLDER, h, self.long(b, 324) if kind == FILE else 0)
                folder.items.append(e)
                if kind == FOLDER:
                    self.read_folder(e, depth + 1)
                elif kind == FILE:
                    self.seen.update(self.file_blocks(e, b))
                h = self.long(b, 496)

    def file_blocks(self, e, header=None):
        """Where the contents are. With the header's contents, also takes the extensions in."""
        found, b = [], header or self.block(e.block, own=False)
        while True:
            n = self.long(b, 8)
            if n > HASHES:
                raise DiskError(DAMAGED)
            found += struct.unpack_from(f">{HASHES}I", b, 24)[::-1][:n]
            following = self.long(b, 504)
            if not following:
                break
            b = self.block(following, own=bool(header))
        if len(found) != -(-e.size // self.per_block) or any(not RESERVED <= n < self.blocks for n in found):
            raise DiskError(DAMAGED)
        if header and (len(set(found)) != len(found) or not self.seen.isdisjoint(found)):
            raise DiskError(DAMAGED)
        return found

    def contents(self, e):
        skip = BLOCK - self.per_block
        return b"".join(self.data[n * BLOCK + skip : (n + 1) * BLOCK] for n in self.file_blocks(e))[: e.size]

    def extensions(self, e):
        found, n = [], self.long(self.block(e.block, own=False), 504)
        while n:
            found.append(n)
            n = self.long(self.block(n, own=False), 504)
        return found

    def read_map(self, root):
        self.maps = []
        places, more = struct.unpack_from(f">{ROOT_MAPS}I", root, 316), self.long(root, 416)
        self.maps += [p for p in places if p]
        while more:
            if not RESERVED <= more < self.blocks or more in self.seen:
                raise DiskError(DAMAGED)
            self.seen.add(more)
            part = struct.unpack_from(">128I", self.data, more * BLOCK)
            self.maps += [p for p in part[:127] if p]
            more = part[127]
        count = -(-(self.blocks - RESERVED) // MAP_BITS)
        if len(self.maps) < count:
            raise DiskError(DAMAGED)
        self.maps = self.maps[:count]
        self.valid = self.long(root, 312) == 0xFFFFFFFF
        self.used = bytearray(self.blocks)
        self.used[0] = self.used[1] = 1
        for i, p in enumerate(self.maps):
            b = self.block(p)
            words = struct.unpack_from(">127I", b, 4)
            at = RESERVED + i * MAP_BITS
            for w, bits in enumerate(words):
                first = at + 32 * w
                if bits == 0xFFFFFFFF or first >= self.blocks:
                    continue
                for k in range(min(32, self.blocks - first)):
                    self.used[first + k] = not bits >> k & 1
        self.used[self.root_block] = 1
        if self.valid and any(not self.used[n] for n in self.seen):
            raise DiskError(DAMAGED)
        self.next = self.root_block

    def free(self):
        return self.used.count(0) * BLOCK

    def find(self, folder, name):
        wanted = self.fold(name)
        return next((e for e in folder.items if self.fold(e.name) == wanted), None)

    # ---- Adding

    def fold(self, name):
        """In capitals, as the file system compares names"""
        return bytes(
            c - 32 if 97 <= c <= 122 or (self.international and 0xE0 <= c <= 0xFE and c != 0xF7) else c for c in name
        )

    def take(self, count):
        """Free blocks, one after the other as far as possible"""
        found, at, turned = [], self.next, False
        while len(found) < count:
            at = self.used.find(0, at)
            if at < 0:
                if turned:
                    raise DiskError(f"the hard disk is full: only {self.free() // 1024} KB are free")
                at, turned = 0, True
                continue
            self.used[at] = 1
            found.append(at)
        self.next = found[-1] if found else self.next
        return found

    def put_block(self, n, b):
        struct.pack_into(">I", b, 20, 0)
        struct.pack_into(">I", b, 20, checksum(b))
        self.data[n * BLOCK : (n + 1) * BLOCK] = b

    def header(self, n, new, parent, kind):
        b = bytearray(BLOCK)
        struct.pack_into(">II", b, 0, 2, n)
        struct.pack_into(">I", b, 320, new.protection)
        b[328 : 329 + len(new.comment)] = bytes([len(new.comment)]) + new.comment
        b[420:432] = new.date
        b[432 : 433 + len(new.name)] = bytes([len(new.name)]) + new.name
        struct.pack_into(">I", b, 500, parent)
        struct.pack_into(">I", b, 508, kind)
        return b

    def store(self, new, parent, own=None):
        """Writes a file's blocks; the number of its header"""
        data, per = new.data, self.per_block
        count = -(-len(data) // per)
        headers = max(1, -(-count // HASHES))
        if count + headers - bool(own) > self.used.count(0):
            self.take(count + headers)  # says that it is full
        heads = ([own] if own else self.take(1)) + self.take(headers - 1)
        blocks = self.take(count)
        for i, n in enumerate(blocks):
            part = data[i * per : (i + 1) * per]
            if self.fast:
                self.data[n * BLOCK : (n + 1) * BLOCK] = part.ljust(BLOCK, b"\0")
            else:
                b = bytearray(BLOCK)
                struct.pack_into(">5I", b, 0, 8, heads[0], i + 1, len(part), blocks[i + 1] if i + 1 < count else 0)
                b[24 : 24 + len(part)] = part
                self.put_block(n, b)
        for i, n in enumerate(heads):
            part = blocks[i * HASHES : (i + 1) * HASHES]
            if i:
                b = bytearray(BLOCK)
                struct.pack_into(">II", b, 0, 16, n)
                struct.pack_into(">I", b, 500, heads[0])
                struct.pack_into(">I", b, 508, FILE)
            else:
                b = self.header(n, new, parent, FILE)
                struct.pack_into(">I", b, 16, blocks[0] if blocks else 0)
                struct.pack_into(">I", b, 324, len(data))
            struct.pack_into(">I", b, 8, len(part))
            struct.pack_into(f">{HASHES}I", b, 24, *[0] * (HASHES - len(part)), *part[::-1])
            struct.pack_into(">I", b, 504, heads[i + 1] if i + 1 < headers else 0)
            self.put_block(n, b)
        return heads[0]

    def change(self, n, at, value):
        b = bytearray(self.data[n * BLOCK : (n + 1) * BLOCK])
        struct.pack_into(">I", b, at, value)
        self.put_block(n, b)

    def link(self, folder, e):
        h = len(e.name)
        for c in self.fold(e.name):
            h = (h * 13 + c) & 0x7FF
        n, at = folder.block, 24 + h % HASHES * 4
        while True:  # to the end of the list with this hash
            following = struct.unpack_from(">I", self.data, n * BLOCK + at)[0]
            if not following:
                break
            n, at = following, 496
        self.change(n, at, e.block)
        folder.items.append(e)

    def make_folder(self, folder, new):
        n = self.take(1)[0]
        self.put_block(n, self.header(n, new, folder.block, FOLDER))
        e = Entry(new.name, True, n, 0)
        e.source = new
        self.link(folder, e)
        return e

    def folder(self, path):
        """The folder with this path, a list of names; it is made if it isn't there"""
        at = self.root
        for name in path:
            there = self.find(at, name)
            if there and there.items is None:
                raise DiskError(f"{text(name)} on the hard disk is a file, not a folder")
            at = there or self.make_folder(at, New(name))
        return at

    def add(self, items, folder, there="refuse"):
        """Adds New items to a folder. For files that are there already: "refuse", "replace"
        or "keep"; returns how many were kept."""
        if not self.valid:
            raise DiskError("the Amiga hasn't finished its last work on this disk. Start the Amiga once with Kickstart 2.04, which repairs it")
        kept = 0
        for new in items:
            check_name(new.name)
            old = self.find(folder, new.name)
            if old and (old.items is None) != (new.items is None):
                raise DiskError(f"{text(new.name)} is a file in one place and a folder in the other")
            if new.items is not None:
                kept += self.add(new.items, old or self.make_folder(folder, new), there)
            elif not old:
                e = Entry(new.name, False, self.store(new, folder.block), len(new.data))
                e.source = new
                self.link(folder, e)
            elif there == "keep":
                kept += 1
            elif there == "refuse":
                raise Exists(text(new.name))
            else:
                # Its header stays where it is, as the list of the folder goes through it
                following = self.long(self.block(old.block, own=False), 496)
                for n in self.file_blocks(old) + self.extensions(old):
                    self.used[n] = 0
                new.name = old.name
                self.store(new, folder.block, old.block)
                self.change(old.block, 496, following)
                old.size, old.source = len(new.data), new
        return kept

    def write_map(self):
        for i, p in enumerate(self.maps):
            b = bytearray(BLOCK)
            part = self.used[RESERVED + i * MAP_BITS : RESERVED + (i + 1) * MAP_BITS].ljust(MAP_BITS, b"\1")
            for w in range(127):
                bits = part[32 * w : 32 * w + 32]
                value = sum(1 << k for k, used in enumerate(bits) if not used) if any(bits) else 0xFFFFFFFF
                struct.pack_into(">I", b, 4 + 4 * w, value)
            struct.pack_into(">I", b, 0, checksum(b))
            self.data[p * BLOCK : (p + 1) * BLOCK] = b

    def image(self):
        self.write_map()
        second = self.data[BLOCK : 2 * BLOCK]
        if second.startswith(STAMP) or not any(second):
            self.data[BLOCK : BLOCK + 12] = STAMP + os.urandom(4)
        root = self.root_block
        b = bytearray(self.data[root * BLOCK : (root + 1) * BLOCK])
        b[420:432] = b[472:484] = amiga_date(time.time())
        self.put_block(root, b)
        HardDisk(self.data)  # is all of it still in order?
        return self.data


# ---- What to add


def check_name(name):
    if not name or len(name) > 30 or any(c < 32 or c in b":/" for c in name):
        raise DiskError(f"{text(name)} can't be a name on the Amiga: 30 letters at most, without : and /")


def amiga_name(name):
    try:
        return name.encode("latin-1")
    except UnicodeEncodeError:
        pass
    # A Mac has umlauts as two characters
    import unicodedata

    try:
        return unicodedata.normalize("NFC", name).encode("latin-1")
    except UnicodeEncodeError:
        raise DiskError(f"{name} has characters that the Amiga doesn't have") from None


def from_archive(path):
    """The files and folders of an .lha, as a list of New"""
    top = []
    with open(path, "rb") as f:
        data = f.read()
    try:
        for names, contents, protection, comment in amiga_lha.members(data):
            if not names:
                continue
            items = top
            for name in names[: None if contents is None else -1]:
                there = next((i for i in items if i.name.lower() == name.lower()), None)
                if there and there.items is None:
                    raise DiskError(f"{path} has a file and a folder with the same name")
                if not there:
                    there = New(name, items=[], path=path)
                    items.append(there)
                items = there.items
            if contents is not None:
                items[:] = [i for i in items if i.name.lower() != names[-1].lower()]
                items.append(New(names[-1], contents, path=path, protection=protection, comment=comment))
    except (amiga_lha.LhaError, struct.error, IndexError) as e:
        raise DiskError(f"{os.path.basename(path)} can't be unpacked: {e if str(e) else 'it is damaged'}") from None
    return top


def scan(path, packed=False):
    """A file or a folder of this computer, as a list of New; an archive's contents"""
    name = os.path.basename(os.path.abspath(path))
    date = amiga_date(os.stat(path).st_mtime)
    if os.path.isdir(path):
        items = []
        for n in sorted(os.listdir(path)):
            if not n.startswith("."):
                items += scan(os.path.join(path, n), True)
        return [New(amiga_name(name), items=items, path=path, date=date)]
    if not packed and name.lower().endswith((".lha", ".lzh")):
        return from_archive(path)
    with open(path, "rb") as f:
        return [New(amiga_name(name), f.read(), path=path, date=date)]


def floppies(path):
    """(name, HardDisk) of each disk in an .adf, .adz or .zip"""
    with open(path, "rb") as f:
        data = f.read()
    found = [(os.path.basename(path), data)]
    try:
        if data[:2] == b"PK":
            with zipfile.ZipFile(io.BytesIO(data)) as z:
                names = sorted(n for n in z.namelist() if n.lower().endswith((".adf", ".adz")))
                found = [(os.path.basename(n), z.read(n)) for n in names if z.getinfo(n).file_size <= 2 * FLOPPY]
        found = [(n, gzip.GzipFile(fileobj=io.BytesIO(d)).read(FLOPPY + 1) if d[:2] == b"\x1f\x8b" else d) for n, d in found]
    except (OSError, EOFError, zipfile.BadZipFile, zlib.error, RuntimeError) as e:
        raise DiskError(f"{path} can't be unpacked: {e}") from None
    if not found:
        raise DiskError(f"{path} has no Amiga disks in it")
    disks = []
    for n, d in found:
        if len(d) != FLOPPY:
            raise DiskError(f"{n} isn't an Amiga disk of 880 KB")
        try:
            disks.append((n, HardDisk(d)))
        except DiskError as e:
            raise DiskError(f"{n}: {e}") from None
    return disks


def unplaced(data):
    """An icon that Workbench finds a free place for"""
    if data[:2] != b"\xe3\x10" or len(data) < 78:
        return data
    return data[:58] + b"\x80\0\0\0" * 2 + data[66:]


def give_icon(disk, folder, name):
    """Workbench shows only what has an icon. A new folder gets a copy of another one's."""
    icon = name + b".info"
    if len(icon) > 30 or disk.find(folder, icon):
        return
    for known in (b"Utilities.info", b"System.info", b"Tools.info"):
        e = disk.find(disk.root, known)
        if e and e.items is None:
            disk.add([New(icon, unplaced(disk.contents(e)))], folder)
            return


def give_icons(disk, folder, items):
    """To the new folders, and to those in them. Where some have icons, whoever made them
    didn't want the others to be seen."""
    for i in items:
        inside = i.items is not None and disk.find(folder, i.name)
        if inside:
            give_icon(disk, folder, i.name)
            if not any(k.name.lower().endswith(b".info") for k in i.items):
                give_icons(disk, inside, i.items)


def add_files(disk, items, to=(), there="refuse"):
    """What scan() found, into the folder with the path `to`"""
    folder = disk.root
    for name in to:
        if not disk.find(folder, name):
            check_name(name)
            give_icon(disk, folder, name)
        above, folder = folder, disk.find(folder, name)
        if folder and folder.items is None:
            raise DiskError(f"{text(name)} on the hard disk is a file, not a folder")
        folder = folder or disk.make_folder(above, New(name))
    items = [i.copy() for i in items]
    disk.add(items, folder, there)
    give_icons(disk, folder, items)


def copy_of(disk, folder):
    items = []
    for e in folder.items:
        b = disk.block(e.block, own=False)
        more = {"date": bytes(b[420:432]), "protection": disk.long(b, 320), "comment": bytes(b[329 : 329 + min(b[328], 79)])}
        if e.items is not None:
            items.append(New(e.name, items=copy_of(disk, e), **more))
        elif disk.long(b, 508) == FILE:  # no links
            items.append(New(e.name, disk.contents(e), **more))
    return items


def add_workbench(disk, disks):
    """What floppies() found. Returns what was done, as lines of text"""
    told, top = [], False
    for name, floppy in disks:
        label = (floppy.label.decode("latin-1") + " " + name).lower()
        own = floppy.label.decode("latin-1").lower()
        items = copy_of(floppy, floppy.root)
        if "install" in own or ("install" in label and "workbench" not in own):
            told.append(f"{name}: left out, it is only for installing on an Amiga")
            continue
        to = []
        # Some of those disks have at their top what belongs into the folder, others the folder itself
        for word, folder in (("font", b"Fonts"), ("locale", b"Locale"), ("storage", b"Storage")):
            if word in own and not disk_has(items, folder):
                to = [folder]
        if to:
            items = [i for i in items if i.name.lower() not in (b"disk.info", b".info")]
        if disk.root.items:  # the icons of two disks may have the same place
            for i in items:
                if i.items is None and i.name.lower().endswith(b".info"):
                    i.data = unplaced(i.data)
        kept = disk.add(items, disk.folder(to), "keep")
        top = top or disk_has(items, b"S")
        told.append(f"{name}: added{' to ' + text(to[0]) if to else ''}" + (f", already there: {kept}" if kept else ""))
    # Workbench 2.04 would ask for the keyboard at its first start. Retro_Metro translates the
    # keys of a German one itself, for an Amiga with the American one.
    archive = disk.root
    for name in (b"Prefs", b"Env-Archive"):
        archive = archive and archive.items is not None and disk.find(archive, name)
    if archive and archive.items is not None:
        kept = disk.add([New(b"sys", items=[New(b"keyboard", b"usa\n")])], archive, "keep")
        if not kept:
            told.append("The keyboard is set to American: for a German one, choose USB keyboard layout in the in-game menu")
    s = disk.find(disk.root, b"S")
    if not (s and s.items is not None and disk.find(s, b"Startup-Sequence")):
        told.append("There is no S/Startup-Sequence on the hard disk yet, so the Amiga can't start Workbench from it: the Workbench disk is missing")
    return told


def disk_has(items, name):
    return any(i.name.lower() == name.lower() and i.items is not None for i in items)


def read_whdload(paths):
    """(name, path, contents) of each file: a list of New for an archive, else its bytes"""
    found = []
    for path in paths:
        if path.lower().endswith((".lha", ".lzh")):
            contents = from_archive(path)
        else:
            with open(path, "rb") as f:
                contents = f.read(1 << 20)
        found.append((os.path.basename(path), path, contents))
    return found


def add_whdload(disk, files):
    """What read_whdload() found: WHDLoad's archive, the one with the relocation files, and
    Kickstarts, in any order"""
    told = []
    for name, path, contents in files:
        if isinstance(contents, list):
            items = [i.copy() for i in contents]
            own = next((i for i in items if i.name.lower() == b"whdload" and i.items is not None), None)
            kicks = next((i for i in items if i.name.lower() == b"kickstarts" and i.items is not None), None)
            if own:
                for folder in (b"C", b"S"):
                    part = next((i for i in own.items if i.name.upper() == folder and i.items is not None), None)
                    if part:
                        # The player's own settings stay
                        disk.add(part.items, disk.folder([folder]), "replace" if folder == b"C" else "keep")
                told.append(f"{name}: WHDLoad is in C, its settings are S/WHDLoad.prefs")
                continue
            wanted = {(k + ".RTB").lower().encode() for k in KICKSTARTS.values()}
            tables = [i for i in kicks.items if i.name.lower() in wanted] if kicks else []
            if tables:
                disk.add(tables, disk.folder([b"Devs", b"Kickstarts"]), "replace")
                told.append(f"{name}: {len(tables)} relocation files added to Devs/Kickstarts")
                continue
            raise DiskError(f"{name} is neither WHDLoad nor the relocation files. Add a game without --whdload")
        kick = KICKSTARTS.get(zlib.crc32(contents))
        if not kick:
            raise DiskError(f"{name} isn't a Kickstart that WHDLoad uses: 34.5 (1.3), 33.180 (1.2) or 40.63 (3.1), unchanged")
        disk.add([New(kick.encode(), contents, path=path)], disk.folder([b"Devs", b"Kickstarts"]), "replace")
        told.append(f"{name}: added as Devs/Kickstarts/{kick}")
    return told


def folder_path(path):
    """Games/Action, or DH0:Games/Action as on the Amiga, as a list of names"""
    names = [amiga_name(n) for n in path.replace("\\", "/").split(":")[-1].split("/") if n]
    for n in names:
        check_name(n)
    return names


# ---- The file


def read(path):
    """The disk in a file, and the file's stamp for write()"""
    before = stamp(path)
    if before[0] > MAX_SIZE << 20:
        raise DiskError(f"{path} is larger than {MAX_SIZE} MB")
    with open(path, "rb") as f:
        return HardDisk(f.read()), before


def write(disk, path, before=None):
    """Puts the disk in the place of the file, all of it or nothing. With `before`,
    only if nobody has changed the file since it was read."""
    path, image = os.path.realpath(path), disk.image()
    handle, new = tempfile.mkstemp(".tmp", "amiga_hard_", os.path.dirname(path))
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
    for e in sorted(folder.items, key=lambda e: (e.items is None, e.name.lower())):
        print(f"{indent}{text(e.name)}/" if e.items is not None else f"{indent}{text(e.name):<31}{e.size:>10}")
        if e.items is not None:
            show(e, indent + "  ")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("image", metavar="IMAGE", help='usually "Hard disk.hdf"')
    p.add_argument("files", nargs="*", metavar="FILE_OR_FOLDER", help="what to add; without anything, the disk's contents are listed")
    p.add_argument("--workbench", nargs="+", default=[], metavar="DISK", help="put these disks of a Workbench on it")
    p.add_argument("--whdload", nargs="+", default=[], metavar="FILE", help="WHDLoad_usr.lha, skick346.lha, and Kickstarts")
    p.add_argument("--to", default="", metavar="FOLDER", help="the folder on the hard disk for FILE_OR_FOLDER, such as Games")
    p.add_argument("--replace", action="store_true", help="replace files that are on the hard disk already")
    p.add_argument("--packed", action="store_true", help="add .lha archives as they are")
    p.add_argument("--new", action="store_true", help="make an empty hard disk first; IMAGE must not exist")
    p.add_argument("--size", type=int, default=100, metavar="MB", help=f"with --new: 10 to {MAX_SIZE}, normally 100")
    p.add_argument("--ofs", action="store_true", help="with --new: the old file system, for Kickstart 1.3")
    a = p.parse_intermixed_args()
    told = []
    try:
        if a.new and os.path.exists(a.image):
            raise DiskError(f"{a.image} exists already")
        if not 10 <= a.size <= MAX_SIZE:
            raise DiskError(f"--size has to be from 10 to {MAX_SIZE}")
        disk, before = (HardDisk.new(a.size, not a.ofs), None) if a.new else read(a.image)
        if not (a.files or a.to or a.new or a.workbench or a.whdload):
            show(disk.root)
            print(f"{text(disk.label)}: {SYSTEMS[disk.data[3]]}, {disk.free() // 1024} KB free")
            return
        told += add_workbench(disk, [d for path in a.workbench for d in floppies(path)]) if a.workbench else []
        told += add_whdload(disk, read_whdload(a.whdload)) if a.whdload else []
        paths = []
        for path in a.files:
            paths += inside(path) if os.path.isdir(path) and path.endswith(("/", os.sep)) else [path]
        add_files(disk, [i for path in paths for i in scan(path, a.packed)], folder_path(a.to), "replace" if a.replace else "refuse")
        write(disk, a.image, before)
    except Exists as e:
        sys.exit(f"amiga_hard: {e}; --replace replaces files. Nothing was added.")
    except (DiskError, OSError) as e:
        sys.exit(f"amiga_hard: {e}")
    for line in told:
        print(line)
    print(f"{a.image}: {disk.free() // 1024} KB free")


if __name__ == "__main__":
    main()
