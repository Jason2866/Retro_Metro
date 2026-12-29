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
// checked; 48K and 128K machines only.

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

}  // namespace zx
