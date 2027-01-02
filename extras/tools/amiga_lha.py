#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""Unpacks .lha archives, as Amiga programs come in, for amiga_hard.py."""

import struct


class LhaError(Exception):
    pass


WINDOW_BITS = {b"-lh4-": 12, b"-lh5-": 13, b"-lh6-": 15, b"-lh7-": 16}


class Bits:
    """The highest bit first. Behind the end there are zeros, for a while."""

    def __init__(self, data):
        self.data, self.at, self.value, self.count = data, 0, 0, 0

    def fill(self, n):
        while self.count < n:
            part = self.data[self.at : self.at + 8]
            if not part and self.at > len(self.data) + 64:
                raise LhaError("it is cut off")
            self.at += 8
            self.value = (self.value & ((1 << self.count) - 1)) << 64 | int.from_bytes(part.ljust(8, b"\0"), "big")
            self.count += 64

    def peek(self, n):
        if self.count < n:
            self.fill(n)
        return self.value >> (self.count - n) & ((1 << n) - 1)

    def get(self, n):
        if not n:
            return 0
        v = self.peek(n)
        self.count -= n
        return v


class Code:
    """A Huffman code from the lengths of its symbols: a table with the longest one's size"""

    def __init__(self, lengths):
        self.longest = max(lengths, default=0)
        if self.longest > 16:  # before the table gets too large
            raise LhaError("it is damaged")
        self.table = []
        for length in range(1, self.longest + 1):
            for symbol, n in enumerate(lengths):
                if n == length:
                    self.table += [(symbol, n)] * (1 << (self.longest - n))
        if len(self.table) != 1 << self.longest:
            raise LhaError("it is damaged")

    def get(self, bits):
        symbol, n = self.table[bits.peek(self.longest)]
        bits.count -= n
        return symbol


class Single:
    """If there is only one symbol, it takes no bits"""

    def __init__(self, symbol):
        self.symbol = symbol

    def get(self, _bits):
        return self.symbol


def small_code(bits, count_bits, gap_at):
    n = bits.get(count_bits)
    if not n:
        return Single(bits.get(count_bits))
    lengths = []
    while len(lengths) < n:
        length = bits.get(3)
        if length == 7:
            while bits.get(1):
                length += 1
                if length > 16:
                    raise LhaError("it is damaged")
        lengths.append(length)
        if len(lengths) == gap_at:
            lengths += [0] * bits.get(2)
    return Code(lengths)


def symbol_code(bits):
    lengths_code = small_code(bits, 5, 3)
    n = bits.get(9)
    if not n:
        return Single(bits.get(9))
    lengths = []
    while len(lengths) < n:
        v = lengths_code.get(bits)
        if v > 2:
            lengths.append(v - 2)
        else:
            lengths += [0] * (1 if v == 0 else 3 + bits.get(4) if v == 1 else 20 + bits.get(9))
    return Code(lengths)


def unpack(data, size, window_bits):
    bits, out = Bits(data), bytearray()
    while len(out) < size:
        block = bits.get(16) or 65536
        symbols = symbol_code(bits)
        distances = small_code(bits, 5 if window_bits > 14 else 4, -1)
        for _ in range(block):
            if len(out) >= size:
                break
            v = symbols.get(bits)
            if v < 256:
                out.append(v)
                continue
            n = v - 253
            d = distances.get(bits)
            if d > 1:
                d = (1 << (d - 1)) + bits.get(d - 1)
            at = len(out) - d - 1
            if at < 0:
                # Before the beginning there are spaces
                out += b" " * min(n, -at)
                n -= min(n, -at)
                at = 0
            if d >= n:
                out += out[at : at + n]
            else:
                for i in range(n):
                    out.append(out[at + i])
    return bytes(out[:size])


def crc16(data):
    c = 0
    for b in data:
        c = c >> 8 ^ CRC[(c ^ b) & 0xFF]
    return c


CRC = []
for _i in range(256):
    _c = _i
    for _ in range(8):
        _c = _c >> 1 ^ (0xA001 if _c & 1 else 0)
    CRC.append(_c)


def members(data):
    """(path as a list of bytes, contents or None for a folder, protection bits, comment) of each file"""
    at = 0
    while at < len(data) and data[at]:
        if len(data) - at < 22 or data[at + 2 : at + 3] != b"-" or data[at + 6 : at + 7] != b"-":
            raise LhaError("it isn't an .lha archive, or it is damaged")
        method, level = data[at + 2 : at + 7], data[at + 20]
        packed, size = struct.unpack_from("<II", data, at + 7)
        name = folder = b""
        system = 0
        if level < 2:
            end = at + data[at] + 2
            n = data[at + 21]
            name = data[at + 22 : at + 22 + n]
            crc = struct.unpack_from("<H", data, at + 22 + n)[0]
            if level == 1:
                system = data[at + 24 + n]
                extra = end - 2
            elif end > at + 24 + n:
                system = data[at + 24 + n]
        elif level == 2:
            end = at + struct.unpack_from("<H", data, at)[0]
            crc, system = struct.unpack_from("<HB", data, at + 21)
            extra = at + 24
        else:
            raise LhaError("it is a kind of .lha archive that this tool doesn't know")
        if level:
            length = struct.unpack_from("<H", data, extra)[0]
            p = extra + 2
            while length:
                if length < 3 or p + length > len(data):
                    raise LhaError("it is damaged")
                kind, body = data[p], data[p + 1 : p + length - 2]
                if kind == 1:
                    name = body
                elif kind == 2:
                    folder = body.replace(b"\xff", b"/")
                if level == 1:
                    packed -= length
                p += length
                length = struct.unpack_from("<H", data, p - 2)[0]
            if level == 1:
                end = p
        contents = data[end : end + packed]
        if len(contents) != packed:
            raise LhaError("it is cut off")
        name, _, comment = name.partition(b"\0")
        whole = folder + (b"/" if folder and not folder.endswith(b"/") else b"") + name
        path = [p for p in whole.replace(b"\\", b"/").split(b"/") if p]
        if any(p in (b".", b"..") for p in path):
            raise LhaError("it has a path that leads out of it")
        protection = data[at + 19] if system == ord("A") else 0
        if method == b"-lhd-":
            yield path, None, protection, comment
        else:
            if method == b"-lh0-":
                plain = contents
            elif method in WINDOW_BITS:
                if size > 64 << 20:
                    raise LhaError("a file in it is too large")
                plain = unpack(contents, size, WINDOW_BITS[method])
            else:
                raise LhaError(f"it is packed with {method.decode('ascii', 'replace')}, which this tool doesn't know")
            if len(plain) != size or crc16(plain) != crc:
                raise LhaError("it is damaged: a file's checksum is wrong")
            yield path, plain, protection, comment
        at = end + packed
