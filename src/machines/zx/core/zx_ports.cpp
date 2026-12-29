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

#include "zx_core.h"

namespace zx {

const uint8_t Ports::speaker_values[8] = {0, 19, 34, 53, 97, 101, 130, 134};
uint8_t Ports::port[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
uint8_t Ports::kempston = 0;
uint8_t Ports::port254 = 0;

uint8_t Ports::getFloatBusData() {

    if (Z80Ops::is48) {

        uint32_t line = CPU::tstates / 224;
        if (line < 64 || line >= 256) return 0xFF;

        uint8_t halfpix = CPU::tstates % 224;
        if (halfpix & 0x80) return 0xFF;
        halfpix -= 3;
        if (halfpix & 0x84) return 0xFF;  // Retro_Metro: 0x80 too, halfpix may have wrapped below 0

        line -= 64;
        return VIDEO::grmem[(halfpix & 0x01 ? VIDEO::offAtt[line] : VIDEO::offBmp[line]) + (halfpix >> 2) + ((halfpix >> 1) & 0x01)];

    }

    uint32_t currentTstates = CPU::tstates - 1;

    uint32_t line = currentTstates / 228;
    if (line < 63 || line >= 255) return 0xFF;

    uint8_t halfpix = currentTstates % 228;
    if (halfpix & 0x84) return 0xFF;

    line -= 63;
    return VIDEO::grmem[(halfpix & 0x01 ? VIDEO::offAtt[line] : VIDEO::offBmp[line]) + (halfpix >> 2) + ((halfpix >> 1) & 0x01)];

}

// Port 0x7FFD: RAM bank, screen, ROM, lock
static void page7ffd(uint8_t data) {
    if (MemESP::pagingLock) return;
    MemESP::pagingLock = bitRead(data, 5);
    MemESP::bankLatch = data & 0x7;
    MemESP::videoLatch = bitRead(data, 3);
    MemESP::romLatch = bitRead(data, 4);
    MemESP::Map();
}

static inline void ioContentionLate(bool contend) {
    if (contend) {
        VIDEO::Draw(1, true);
        VIDEO::Draw(1, true);
        VIDEO::Draw(1, true);
    } else
        VIDEO::Draw(3, false);
}

IRAM_ATTR uint8_t Ports::input(uint16_t address) {

    uint8_t data;
    uint8_t rambank = address >> 14;

    VIDEO::Draw(1, MemESP::ramContended[rambank]);  // I/O Contention (Early)

    // ULA PORT
    if ((address & 0x0001) == 0) {

        VIDEO::Draw(3, true);  // I/O Contention (Late)

        data = 0xff;

        uint8_t portHigh = ~(address >> 8) & 0xff;
        for (int row = 0, mask = 0x01; row < 8; row++, mask <<= 1) {
            if ((portHigh & mask) != 0) data &= port[row];
        }

        Tape::EarRead();
        if (Tape::tapeStatus == TAPE_LOADING) Tape::Read();

        data = port254 & 0x10 ? data | 0x40 : data & 0xbf;
        if (Tape::tapeEarBit) data ^= 0x40;

        return data;

    }

    ioContentionLate(MemESP::ramContended[rambank]);

    // Kempston Joystick
    if ((address & 0x00E0) == 0 || (address & 0xFF) == 0xDF) return kempston;

    // Sound (AY-3-8912)
    if (Z80Ops::is128 && (address & 0xC002) == 0xC000) return AySound::getRegisterData();

    data = getFloatBusData();

    // On the 128K, the value read from port 0x7ffd is written back to it.
    // http://www.speccy.org/foro/viewtopic.php?f=8&t=2374
    if (Z80Ops::is128 && (address & 0x8002) == 0) page7ffd(data);

    return data;

}

IRAM_ATTR void Ports::output(uint16_t address, uint8_t data) {

    uint8_t rambank = address >> 14;

    VIDEO::Draw(1, MemESP::ramContended[rambank]);  // I/O Contention (Early)

    const bool ay = Z80Ops::is128 && (address & 0x8002) == 0x8000;

    // ULA =======================================================================
    if (!(address & 0x1)) {

        port254 = data;

        // Border color
        if (VIDEO::borderColor != (data & 0x07)) {

            VIDEO::brdChange = true;
            VIDEO::Draw(0, true);
            VIDEO::DrawBorder();
            VIDEO::SetBorder(data & 0x07);

        }

        // Beeper Audio
        Audio::Beeper(speaker_values[((data >> 2) & 0x04) | (Tape::tapeEarBit << 1) | ((data >> 3) & 0x01)]);

    }

    // AY ========================================================================
    if (ay) {
        if ((address & 0x4000) != 0)
            AySound::selectedRegister = data & 0x0f;
        else {
            Audio::AYSync();
            AySound::setRegisterData(data);
        }
    }

    if (!(address & 0x1))
        VIDEO::Draw(3, true);  // I/O Contention (Late)
    else
        ioContentionLate(MemESP::ramContended[rambank]);

    // Spectrum 128: port 0x7FFD for memory paging. Partially decoded: bits 1 and 15 must be reset.
    if (Z80Ops::is128 && (address & 0x8002) == 0) page7ffd(data);

}

}  // namespace zx
