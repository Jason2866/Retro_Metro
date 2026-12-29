/*

ESPectrum, a Sinclair ZX Spectrum emulator for Espressif ESP32 SoC

Copyright (c) 2023-2025 Víctor Iborra [Eremus] and 2023 David Crespo [dcrespo3d]
https://github.com/EremusOne/ESPectrum

Based on ZX-ESPectrum-Wiimote
Copyright (c) 2020-2022 David Crespo [dcrespo3d]
https://github.com/dcrespo3d/ZX-ESPectrum-Wiimote

Based on previous work by Ramón Martinez and Jorge Fuertes
https://github.com/rampa069/ZX-ESPectrum

Original project by Pete Todd
https://github.com/retrogubbins/paseVGA

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.

To Contact the dev team you can write to zxespectrum@gmail.com
*/

// .sna and .z80 snapshots. Retro_Metro: from memory, with every length
// checked; 48K and 128K machines only. Save() is Retro_Metro's.

#include "zx_core.h"

namespace zx {

static uint16_t word(const uint8_t* p) { return p[0] | p[1] << 8; }

Snapshot::Kind Snapshot::Identify(const uint8_t* d, size_t n) {
    if (n == 49179) return SNA48;
    if (n == 131103 || n == 147487) return SNA128;
    if (n < 35) return NONE;
    if (word(d + 6)) return Z80_48;  // version 1
    const int ext = word(d + 30), m = d[34];
    if (ext != 23 && ext != 54 && ext != 55) return NONE;
    if (n < 32u + ext) return NONE;
    if (m == 0 || m == 1) return Z80_48;
    if (ext == 23) return m == 3 || m == 4 ? Z80_128 : NONE;
    if (m == 3) return Z80_48;
    return m == 4 || m == 5 || m == 6 || m == 12 ? Z80_128 : NONE;
}

static void setPaging(uint8_t b) {
    MemESP::bankLatch = b & 0x07;
    MemESP::videoLatch = bitRead(b, 3);
    MemESP::romLatch = bitRead(b, 4);
    MemESP::pagingLock = bitRead(b, 5);
    MemESP::Map();
}

static void loadSna(const uint8_t* d, size_t n) {
    Z80::setRegI(d[0]);
    Z80::setRegHLx(word(d + 1));
    Z80::setRegDEx(word(d + 3));
    Z80::setRegBCx(word(d + 5));
    Z80::setRegAFx(word(d + 7));
    Z80::setRegHL(word(d + 9));
    Z80::setRegDE(word(d + 11));
    Z80::setRegBC(word(d + 13));
    Z80::setRegIY(word(d + 15));
    Z80::setRegIX(word(d + 17));
    Z80::setIFF1(d[19] & 0x04);
    Z80::setIFF2(d[19] & 0x04);
    Z80::setRegR(d[20]);
    Z80::setRegAF(word(d + 21));
    Z80::setRegSP(word(d + 23));
    Z80::setIM((Z80::IntMode)(d[25] % 3));
    VIDEO::SetBorder(d[26] & 0x07);

    const uint8_t* m = d + 27;
    if (n > 49179) setPaging(d[49181]);
    memcpy(MemESP::ram[5], m, MEM_PG_SZ);
    memcpy(MemESP::ram[2], m + MEM_PG_SZ, MEM_PG_SZ);
    memcpy(MemESP::ram[MemESP::bankLatch], m + 2 * MEM_PG_SZ, MEM_PG_SZ);

    if (n > 49179) {
        Z80::setRegPC(word(d + 49179));
        size_t at = 49183;
        for (int b = 0; b < 8; b++) {
            if (b == 2 || b == 5 || b == MemESP::bankLatch) continue;
            if (at + MEM_PG_SZ > n) break;
            memcpy(MemESP::ram[b], d + at, MEM_PG_SZ);
            at += MEM_PG_SZ;
        }
    } else {  // PC is on the stack
        const uint16_t sp = Z80::getRegSP();
        Z80::setRegPC(MemESP::readword(sp));
        Z80::setRegSP(sp + 2);
    }
}

// ED ED count byte. How much came out.
static size_t unpack(const uint8_t* s, const uint8_t* end, uint8_t* out, size_t max) {
    size_t o = 0;
    while (s < end && o < max) {
        if (end - s >= 4 && s[0] == 0xED && s[1] == 0xED) {
            for (int k = s[2]; k > 0 && o < max; k--) out[o++] = s[3];
            s += 4;
        } else
            out[o++] = *s++;
    }
    return o;
}

static bool loadZ80(const uint8_t* d, size_t n) {
    const uint8_t b12 = d[12] == 0xff ? 1 : d[12];
    Z80::setRegA(d[0]);
    Z80::setFlags(d[1]);
    Z80::setRegBC(word(d + 2));
    Z80::setRegHL(word(d + 4));
    Z80::setRegPC(word(d + 6));
    Z80::setRegSP(word(d + 8));
    Z80::setRegI(d[10]);
    Z80::setRegR((d[11] & 0x7f) | (b12 & 0x01 ? 0x80 : 0));
    VIDEO::SetBorder((b12 >> 1) & 0x07);
    Z80::setRegDE(word(d + 13));
    Z80::setRegBCx(word(d + 15));
    Z80::setRegDEx(word(d + 17));
    Z80::setRegHLx(word(d + 19));
    Z80::setRegAx(d[21]);
    Z80::setRegFx(d[22]);
    Z80::setRegIY(word(d + 23));
    Z80::setRegIX(word(d + 25));
    Z80::setIFF1(d[27] != 0);
    Z80::setIFF2(d[28] != 0);
    Z80::setIM((Z80::IntMode)((d[29] & 0x03) % 3));

    if (word(d + 6)) {  // version 1
        // The three banks need not be next to each other in memory
        std::vector<uint8_t> all(3 * MEM_PG_SZ);
        size_t got = std::min(all.size(), n - 30);
        if (b12 & 0x20)
            got = unpack(d + 30, d + n, all.data(), all.size());
        else
            memcpy(all.data(), d + 30, got);
        if (got < all.size()) return false;
        memcpy(MemESP::ram[5], &all[0], MEM_PG_SZ);
        memcpy(MemESP::ram[2], &all[MEM_PG_SZ], MEM_PG_SZ);
        memcpy(MemESP::ram[0], &all[2 * MEM_PG_SZ], MEM_PG_SZ);
        return true;
    }

    Z80::setRegPC(word(d + 32));
    if (Z80Ops::is128) {
        setPaging(d[35]);
        for (int i = 0; i < 16; i++) {
            AySound::selectedRegister = i;
            AySound::setRegisterData(d[39 + i]);
        }
        AySound::selectedRegister = d[38] & 0x0f;
    }

    size_t at = 32 + word(d + 30);
    const unsigned ALL = Z80Ops::is128 ? 0xff : 1 << 0 | 1 << 2 | 1 << 5;
    unsigned banks = 0;  // those loaded
    while (banks != ALL && at + 3 <= n) {
        size_t len = word(d + at);
        const int page = d[at + 2];
        at += 3;
        const bool raw = len == 0xffff;
        if (raw) len = MEM_PG_SZ;
        if (len > n - at) return false;
        int bank = -1;
        if (Z80Ops::is128) {
            if (page >= 3 && page <= 10) bank = page - 3;
        } else
            bank = page == 4 ? 2 : page == 5 ? 0 : page == 8 ? 5 : -1;
        if (bank >= 0) {
            if (raw)
                memcpy(MemESP::ram[bank], d + at, len);
            else if (unpack(d + at, d + at + len, MemESP::ram[bank], MEM_PG_SZ) < MEM_PG_SZ)
                return false;
            banks |= 1u << bank;
        }
        at += len;
    }
    return banks == ALL;
}

bool Snapshot::Load(Kind k, const uint8_t* d, size_t n) {
    switch (k) {
        case SNA48:
        case SNA128: loadSna(d, n); return true;
        case Z80_48:
        case Z80_128: return loadZ80(d, n);
        default: return false;
    }
}

// The opposite of unpack(): runs of 5 and more, and of 2 and more EDs. The
// byte after a single ED is never the start of a run.
static void pack(const uint8_t* s, size_t n, std::vector<uint8_t>& out) {
    for (size_t i = 0; i < n;) {
        size_t run = 1;
        while (i + run < n && run < 255 && s[i + run] == s[i]) run++;
        if (run >= 5 || (run >= 2 && s[i] == 0xED)) {
            out.insert(out.end(), {0xED, 0xED, (uint8_t)run, s[i]});
            i += run;
        } else {
            const bool ed = s[i] == 0xED;
            out.push_back(s[i++]);
            if (ed && i < n) out.push_back(s[i++]);
        }
    }
}

void Snapshot::Save(std::vector<uint8_t>& out) {
    out.assign(32 + 54, 0);
    uint8_t* d = out.data();
    const auto put = [d](int at, uint16_t v) { d[at] = v & 0xff, d[at + 1] = v >> 8; };
    // Waiting in a HALT: PC is past it already, a snapshot has it on it.
    const uint16_t pc = Z80::getRegPC() - (Z80::isHalted() ? 1 : 0);
    d[0] = Z80::getRegA();
    d[1] = Z80::getFlags();
    put(2, Z80::getRegBC());
    put(4, Z80::getRegHL());
    put(8, Z80::getRegSP());  // 6, PC: 0, not version 1
    d[10] = Z80::getRegI();
    d[11] = Z80::getRegR() & 0x7f;
    d[12] = Z80::getRegR() >> 7 | VIDEO::borderColor << 1;
    put(13, Z80::getRegDE());
    put(15, Z80::getRegBCx());
    put(17, Z80::getRegDEx());
    put(19, Z80::getRegHLx());
    d[21] = Z80::getRegAx();
    d[22] = Z80::getRegFx();
    put(23, Z80::getRegIY());
    put(25, Z80::getRegIX());
    d[27] = Z80::isIFF1();
    d[28] = Z80::isIFF2();
    d[29] = (uint8_t)Z80::getIM() | 1 << 6;  // the joystick: Kempston
    put(30, 54);
    put(32, pc);
    d[34] = Z80Ops::is128 ? 4 : 0;
    if (Z80Ops::is128) {
        d[35] = MemESP::bankLatch | MemESP::videoLatch << 3 | MemESP::romLatch << 4 | MemESP::pagingLock << 5;
        d[38] = AySound::selectedRegister;
        memcpy(d + 39, AySound::regs, 16);
    }
    std::vector<uint8_t> page;
    for (int bank = 0; bank < 8; bank++) {
        if (!Z80Ops::is128 && bank != 0 && bank != 2 && bank != 5) continue;
        page.clear();
        pack(MemESP::ram[bank], MEM_PG_SZ, page);
        const bool raw = page.size() >= MEM_PG_SZ;
        if (raw) page.assign(MemESP::ram[bank], MemESP::ram[bank] + MEM_PG_SZ);
        const uint16_t len = raw ? 0xffff : (uint16_t)page.size();
        const uint8_t number = Z80Ops::is128 ? bank + 3 : bank == 2 ? 4 : bank == 0 ? 5 : 8;
        out.insert(out.end(), {(uint8_t)len, (uint8_t)(len >> 8), number});
        out.insert(out.end(), page.begin(), page.end());
    }
}

}  // namespace zx
