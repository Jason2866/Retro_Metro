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

#include <stdlib.h>

namespace zx {

uint32_t CPU::tstates = 0;
uint64_t CPU::global_tstates = 0;
uint32_t CPU::statesInFrame = 0;
uint8_t CPU::IntEnd = 0;
uint32_t CPU::stFrame = 0;

bool Z80Ops::is48;
bool Z80Ops::is128;

void CPU::reset() {
    Z80::reset();
    statesInFrame = Z80Ops::is48 ? TSTATES_PER_FRAME_48 : TSTATES_PER_FRAME_128;
    IntEnd = Z80Ops::is48 ? INT_END48 : INT_END128;
    stFrame = statesInFrame - IntEnd;
    tstates = 0;
    global_tstates = 0;
}

IRAM_ATTR void CPU::loop() {

    while (tstates < IntEnd) Z80::execute();

    if (!Z80::isHalted()) {
        stFrame = statesInFrame - IntEnd;
        Z80::exec_nocheck();
        if (stFrame == 0) FlushOnHalt();
    } else {
        FlushOnHalt();
    }

    while (tstates < statesInFrame) Z80::execute();

    VIDEO::EndFrame();
    if (!(VIDEO::flash_ctr++ & 0x0f)) VIDEO::flashing ^= 0x80;

    global_tstates += statesInFrame;
    tstates -= statesInFrame;

}

IRAM_ATTR void CPU::FlushOnHalt() {

    uint32_t stEnd = statesInFrame - IntEnd;

    if (MemESP::ramContended[Z80::getRegPC() >> 14]) {

        while (tstates < stEnd) {
            VIDEO::Draw_Opcode(true);
            Z80::incRegR(1);
        }

    } else if (tstates < stEnd) {  // Retro_Metro: upstream doesn't check, and stEnd - tstates could wrap

        // Flush the rest of frame
        uint32_t pre_tstates = tstates;
        while (VIDEO::Draw != &VIDEO::Blank)
            VIDEO::Draw(VIDEO::tStatesPerLine, false);
        tstates = pre_tstates;

        uint32_t incr = (stEnd - pre_tstates) >> 2;
        if (pre_tstates & 0x03) incr++;
        tstates += (incr << 2);
        Z80::incRegR(incr & 0x000000FF);

    }

}

///////////////////////////////////////////////////////////////////////////////
// Memory
///////////////////////////////////////////////////////////////////////////////

uint8_t* MemESP::rom[2];
uint8_t* MemESP::ram[8];
uint8_t* MemESP::ramCurrent[4];
bool MemESP::ramContended[4];
uint8_t MemESP::bankLatch = 0;
uint8_t MemESP::videoLatch = 0;
uint8_t MemESP::romLatch = 0;
uint8_t MemESP::pagingLock = 0;
uint8_t MemESP::romInUse = 0;

bool MemESP::Init() {
    for (int i = 0; i < 2; i++)
        if (!rom[i] && !(rom[i] = (uint8_t*)calloc(1, MEM_PG_SZ))) return false;
    for (int i = 0; i < 8; i++)
        if (!ram[i] && !(ram[i] = (uint8_t*)calloc(1, MEM_PG_SZ))) return false;
    return true;
}

void MemESP::Free() {
    for (uint8_t*& p : rom) free(p), p = nullptr;
    for (uint8_t*& p : ram) free(p), p = nullptr;
}

void MemESP::Reset() {
    for (int i = 0; i < 8; i++) memset(ram[i], 0, MEM_PG_SZ);
    romLatch = bankLatch = videoLatch = 0;
    pagingLock = Z80Ops::is48 ? 1 : 0;
    Map();
}

void MemESP::Map() {
    romInUse = romLatch;
    ramCurrent[0] = rom[romInUse];
    ramCurrent[1] = ram[5];
    ramCurrent[2] = ram[2];
    ramCurrent[3] = ram[bankLatch];
    ramContended[0] = ramContended[2] = false;
    ramContended[1] = true;
    ramContended[3] = Z80Ops::is128 && (bankLatch & 0x01);
    VIDEO::grmem = videoLatch ? ram[7] : ram[5];
}

///////////////////////////////////////////////////////////////////////////////
// Z80Ops
///////////////////////////////////////////////////////////////////////////////

IRAM_ATTR uint8_t Z80Ops::fetchOpcode() {
    uint8_t pg = Z80::getRegPC() >> 14;
    VIDEO::Draw_Opcode(MemESP::ramContended[pg]);
    return MemESP::ramCurrent[pg][Z80::getRegPC() & 0x3fff];
}

IRAM_ATTR uint8_t Z80Ops::peek8(uint16_t address) {
    uint8_t page = address >> 14;
    VIDEO::Draw(3,MemESP::ramContended[page]);
    return MemESP::ramCurrent[page][address & 0x3fff];
}

IRAM_ATTR void Z80Ops::poke8(uint16_t address, uint8_t value) {

    uint8_t page = address >> 14;

    if (page == 0) {
        VIDEO::Draw(3, false);
        return;
    }

    VIDEO::Draw(3, MemESP::ramContended[page]);
    MemESP::ramCurrent[page][address & 0x3fff] = value;

}

IRAM_ATTR uint16_t Z80Ops::peek16(uint16_t address) {

    uint8_t page = address >> 14;
    if (page == ((address + 1) >> 14)) {    // Check if address is between two different pages

        if (MemESP::ramContended[page]) {
            VIDEO::Draw(3, true);
            VIDEO::Draw(3, true);
        } else
            VIDEO::Draw(6, false);

        return ((MemESP::ramCurrent[page][(address & 0x3fff) + 1] << 8) | MemESP::ramCurrent[page][address & 0x3fff]);

    } else {

        // Order matters, first read lsb, then read msb, don't "optimize"
        uint8_t lsb = Z80Ops::peek8(address);
        uint8_t msb = Z80Ops::peek8(address + 1);
        return (msb << 8) | lsb;

    }

}

IRAM_ATTR void Z80Ops::poke16(uint16_t address, RegisterPair word) {

    uint8_t page = address >> 14;
    uint16_t page_addr = address & 0x3fff;

    if (page_addr < 0x3fff) {    // Check if address is between two different pages

        if (page == 0) {
            VIDEO::Draw(6, false);
            return;
        }

        if (MemESP::ramContended[page]) {
            VIDEO::Draw(3, true);
            VIDEO::Draw(3, true);
        } else
            VIDEO::Draw(6, false);

        MemESP::ramCurrent[page][page_addr] = word.byte8.lo;
        MemESP::ramCurrent[page][page_addr + 1] = word.byte8.hi;

    } else {

        // Order matters, first write lsb, then write msb, don't "optimize"
        Z80Ops::poke8(address, word.byte8.lo);
        Z80Ops::poke8(address + 1, word.byte8.hi);

    }

}

IRAM_ATTR void Z80Ops::addressOnBus(uint16_t address, int32_t wstates) {
    if (MemESP::ramContended[address >> 14]) {
        for (int i = 0; i < wstates; i++)
            VIDEO::Draw(1, true);
    } else
        VIDEO::Draw(wstates, false);
}

// Callback to know when the INT signal is active
IRAM_ATTR bool Z80Ops::isActiveINT(void) {
    uint32_t tmp = CPU::tstates;
    if (tmp >= CPU::statesInFrame) tmp -= CPU::statesInFrame;
    return tmp < CPU::IntEnd;
}

}  // namespace zx
