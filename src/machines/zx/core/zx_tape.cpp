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

// Tape playback. Retro_Metro: from memory rather than a file on the card,
// every block found by its listed position, lengths checked, and the tape
// starts and stops by itself.

#include "zx_core.h"

#include <stdlib.h>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

namespace zx {

MemFile Tape::tape;
MemFile Tape::cswBlock;
uint8_t* Tape::cswData = nullptr;
int Tape::tapeFileType = TAPE_FTYPE_EMPTY;
uint8_t Tape::tapeEarBit = TAPEHIGH;
uint8_t Tape::tapeStatus = TAPE_STOPPED;
int Tape::tapeCurBlock = 0;
int Tape::tapeNumBlocks = 0;
uint8_t Tape::tapePhase = TAPE_PHASE_STOPPED;
std::vector<uint32_t> Tape::TapeListing;
uint16_t Tape::tapeSyncLen, Tape::tapeSync1Len, Tape::tapeSync2Len;
uint16_t Tape::tapeBit0PulseLen, Tape::tapeBit1PulseLen;
uint16_t Tape::tapeHdrPulses;
uint32_t Tape::tapeBlkPauseLen;
uint8_t Tape::tapeLastByteUsedBits, Tape::tapeEndBitMask, Tape::tapeBitMask;
uint32_t Tape::tapeNext = 0xFFFFFFFF;
uint64_t Tape::tapeStart;
uint8_t Tape::tapeCurByte;
uint32_t Tape::tapeBlockEnd;
uint16_t Tape::nLoops;
int Tape::loopStart;
uint16_t Tape::callIndex;
int Tape::callBlock = -1;
uint32_t Tape::CSW_SampleRate;
uint8_t Tape::CSW_CompressionType;
uint32_t Tape::totp, Tape::totd, Tape::curGDBSymbol;
uint8_t Tape::npp, Tape::npd, Tape::nb, Tape::curBit;
uint16_t Tape::asp, Tape::asd;
uint8_t Tape::curGDBPulse, Tape::GDBsymbol;
bool Tape::GDBEnd = false;
std::vector<uint8_t> Tape::symFlags;
std::vector<uint16_t> Tape::symPulses;
uint8_t Tape::symN;
uint64_t Tape::earLast, Tape::earDense;
uint8_t Tape::earB, Tape::earCount, Tape::earRun;

// Tapes are timed in T-states of the 48K's 3.5 MHz; the 128K's clock is faster.
static uint32_t comp(uint32_t t) { return Z80Ops::is48 ? t : (uint32_t)(t * 1.013376779); }
// The same for a pulse, whose length has 16 bits (in saved states too): the
// longest ones end up at most 1.3 % short.
static uint16_t compPulse(uint32_t t) { return (uint16_t)std::min<uint32_t>(comp(t), 0xffff); }
static uint32_t pauseMs(uint32_t ms) { return comp(ms * 3500); }

///////////////////////////////////////////////////////////////////////////////
// The file
///////////////////////////////////////////////////////////////////////////////

bool Tape::Open(const uint8_t* data, size_t size) {
    Eject();
    tape.set(data, size);
    if (OpenTzx() || OpenTap()) {
        tapeNumBlocks = (int)TapeListing.size();
        return true;
    }
    Eject();
    return false;
}

// Only a game that loads differently on the two has a block that stops the
// tape on the 48K. Leaves no tape open.
bool Tape::For128(const uint8_t* data, size_t size) {
    bool found = false;
    if (Open(data, size) && tapeFileType == TAPE_FTYPE_TZX)
        for (uint32_t at : TapeListing) found |= data[at] == 0x2A;
    Eject();
    return found;
}

void Tape::Eject() {
    Stop();
    Rewind();
    tape.set(nullptr, 0);
    cswBlock.set(nullptr, 0);
    free(cswData);
    cswData = nullptr;
    tapeFileType = TAPE_FTYPE_EMPTY;
    tapeNumBlocks = 0;
    TapeListing.clear();
    earLast = earDense = 0;
    earB = earCount = earRun = 0;
}

bool Tape::OpenTap() {
    TapeListing.clear();
    tape.seek(0);
    while (tape.pos + 2 < tape.size) {
        const uint32_t at = tape.pos, len = tape.u16();
        // The first block must be whole; a damaged end is no reason to refuse the rest.
        if (len < 2 || at + 2 + len > tape.size) {
            if (TapeListing.empty()) return false;
            break;
        }
        TapeListing.push_back(at);
        tape.skip(len);
    }
    tapeFileType = TAPE_FTYPE_TAP;
    return !TapeListing.empty();
}

bool Tape::OpenTzx() {
    if (tape.size < 11 || memcmp(tape.p, "ZXTape!\x1a", 8)) return false;
    TapeListing.clear();
    tape.seek(10);
    while (tape.pos < tape.size) {
        TapeListing.push_back(tape.pos);
        TZXBlock b;
        TZX_BlockLen(b);
        tape.seek(TapeListing.back());
        tape.skip(b.BlockLenght);
    }
    tapeFileType = TAPE_FTYPE_TZX;
    return !TapeListing.empty();
}

// Length of the block at the current position, its ID byte included
void Tape::TZX_BlockLen(TZXBlock& blockdata) {
    uint32_t len;
    const uint8_t id = tape.u8();
    switch (id) {
        case 0x10: tape.skip(2); len = tape.u16() + 0x4; break;     // Standard Speed Data
        case 0x11: tape.skip(0xf); len = tape.u24() + 0x12; break;  // Turbo Speed Data
        case 0x12: len = 0x4; break;                                // Pure Tone
        case 0x13: len = tape.u8() * 2 + 0x1; break;                // Pulse sequence
        case 0x14: tape.skip(0x7); len = tape.u24() + 0x0a; break;  // Pure Data
        case 0x15: tape.skip(0x5); len = tape.u24() + 0x08; break;  // Direct recording
        case 0x20: len = 0x2; break;                                // Pause or Stop the tape
        case 0x21: len = tape.u8() + 0x1; break;                    // Group start
        case 0x22:                                                  // Group end
        case 0x25:                                                  // Loop end
        case 0x27: len = 0; break;                                  // Return from sequence
        case 0x23:                                                  // Jump to block
        case 0x24: len = 0x2; break;                                // Loop start
        case 0x26: len = tape.u16() * 2 + 0x2; break;               // Call sequence
        case 0x28: len = tape.u16() + 0x2; break;                   // Select block
        case 0x30: len = tape.u8() + 0x1; break;                    // Text description
        case 0x31: tape.skip(1); len = tape.u8() + 0x2; break;      // Message
        case 0x32: len = tape.u16() + 0x2; break;                   // Archive info
        case 0x33: len = tape.u8() * 0x3 + 0x1; break;              // Hardware type
        case 0x34: len = 0x8; break;                                // Emulation info
        case 0x35: tape.skip(0x10); len = tape.u32() + 0x14; break; // Custom info
        case 0x5a: len = 0x9; break;                                // Glue
        // 0x18 CSW, 0x19 generalized data, 0x2A stop if 48K, 0x2B signal
        // level, and by the format's rule any later addition
        default: len = tape.u32() + 0x4; break;
    }
    blockdata.BlockType = id;
    blockdata.BlockLenght = len < 0xfffffffe ? len + 1 : len;
}

///////////////////////////////////////////////////////////////////////////////
// Playback
///////////////////////////////////////////////////////////////////////////////

void Tape::Rewind() {
    tapeCurBlock = 0;
    nLoops = 0;
    callBlock = -1;
    callIndex = 0;
}

// Retro_Metro: blocks and pulses gone through since the last pulse that had a
// length. Too many: the tape goes round in a loop that takes no time.
static int idle;

void Tape::Play() {
    if (TapeListing.empty()) return;
    tapeEarBit = TAPEHIGH;
    GDBEnd = false;
    tapeBlkPauseLen = 0;
    tapeStatus = TAPE_LOADING;
    tapeStart = earDense = CPU::now();
    idle = 0;
    GetBlock();
}

void Tape::Stop() {
    tapeStatus = TAPE_STOPPED;
    tapePhase = TAPE_PHASE_STOPPED;
    tapeEarBit = TAPEHIGH;
    tapeNext = 0xFFFFFFFF;
}

void Tape::NextBlock() {
    tapeCurBlock++;
    GetBlock();
}

void Tape::DataEnd() {
    if (tapeBlkPauseLen == 0) {
        NextBlock();
    } else {
        tapePhase = TAPE_PHASE_TAIL;
        tapeNext = TAPE_PHASE_TAIL_LEN;
    }
}

void Tape::SetEndBits() {
    tapeEndBitMask = 0x80;
    if (tape.pos == tapeBlockEnd && tapeLastByteUsedBits < 8) tapeEndBitMask >>= tapeLastByteUsedBits;
}

bool Tape::NextByte() {
    if (tape.pos >= tapeBlockEnd || tape.pos >= tape.size) return false;
    tapeCurByte = tape.u8();
    SetEndBits();
    return true;
}

// Sets up the pulse the current block begins with, going through any blocks
// that have none.
void Tape::GetBlock() {

    for (;;) {

        if (++idle > 0xffff) {  // jumps in a circle
            Rewind();
            Stop();
            return;
        }

        if (tapeCurBlock < 0) tapeCurBlock = 0;

        if (tapeCurBlock >= tapeNumBlocks) {
            // The last edge must be followed by something, or the loader misses it.
            if (GDBEnd) tapeEarBit ^= 1;
            if (GDBEnd || tapeBlkPauseLen == 0) {
                tapePhase = TAPE_PHASE_END;
                tapeNext = TAPE_PHASE_TAIL_LEN;
            } else {
                Rewind();
                Stop();
            }
            return;
        }

        tape.seek(TapeListing[tapeCurBlock]);
        tapeBitMask = 0x80;
        tapeLastByteUsedBits = 8;
        uint32_t len;

        const uint8_t id = tapeFileType == TAPE_FTYPE_TAP ? 0x10 : tape.u8();

        switch (id) {

            case 0x10:  // Standard Speed Data, and .tap

                tapeSyncLen = comp(TAPE_SYNC_LEN);
                tapeSync1Len = comp(TAPE_SYNC1_LEN);
                tapeSync2Len = comp(TAPE_SYNC2_LEN);
                tapeBit0PulseLen = comp(TAPE_BIT0_PULSELEN);
                tapeBit1PulseLen = comp(TAPE_BIT1_PULSELEN);
                tapeBlkPauseLen = tapeFileType == TAPE_FTYPE_TAP ? comp(TAPE_BLK_PAUSELEN) : pauseMs(tape.u16());
                len = tape.u16();
                tapeBlockEnd = tape.pos + len;
                NextByte();
                tapeHdrPulses = tapeCurByte & 0x80 ? TAPE_HDR_SHORT : TAPE_HDR_LONG;
                tapePhase = TAPE_PHASE_SYNC;
                tapeNext = tapeSyncLen;
                return;

            case 0x11:  // Turbo Speed Data

                tapeSyncLen = compPulse(tape.u16());
                tapeSync1Len = compPulse(tape.u16());
                tapeSync2Len = compPulse(tape.u16());
                tapeBit0PulseLen = compPulse(tape.u16());
                tapeBit1PulseLen = compPulse(tape.u16());
                tapeHdrPulses = tape.u16();
                tapeLastByteUsedBits = tape.u8();
                tapeBlkPauseLen = pauseMs(tape.u16());
                len = tape.u24();
                tapeBlockEnd = tape.pos + len;
                NextByte();
                if (tapeHdrPulses) {
                    tapePhase = TAPE_PHASE_SYNC;
                    tapeNext = tapeSyncLen;
                } else {
                    tapePhase = TAPE_PHASE_SYNC1;
                    tapeNext = tapeSync1Len;
                }
                return;

            case 0x12:  // Pure Tone

                tapeSyncLen = compPulse(tape.u16());
                tapeHdrPulses = tape.u16();
                tapeBlkPauseLen = 0;
                if (!tapeHdrPulses) break;
                tapePhase = TAPE_PHASE_PURETONE;
                tapeNext = tapeSyncLen;
                return;

            case 0x13:  // Pulse sequence

                tapeHdrPulses = tape.u8();
                tapeBlkPauseLen = 0;
                if (!tapeHdrPulses) break;
                tapePhase = TAPE_PHASE_PULSESEQ;
                tapeNext = comp(tape.u16());
                return;

            case 0x14:  // Pure Data

                tapeBit0PulseLen = compPulse(tape.u16());
                tapeBit1PulseLen = compPulse(tape.u16());
                tapeLastByteUsedBits = tape.u8();
                tapeBlkPauseLen = pauseMs(tape.u16());
                len = tape.u24();
                tapeBlockEnd = tape.pos + len;
                if (!NextByte()) break;
                tapePhase = TAPE_PHASE_DATA1;
                tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen : tapeBit0PulseLen;
                return;

            case 0x15:  // Direct recording

                tapeSyncLen = compPulse(tape.u16());
                tapeBlkPauseLen = pauseMs(tape.u16());
                tapeLastByteUsedBits = tape.u8();
                len = tape.u24();
                tapeBlockEnd = tape.pos + len;
                if (!NextByte()) break;
                tapeEarBit = tapeCurByte & tapeBitMask ? TAPEHIGH : TAPELOW;
                tapePhase = TAPE_PHASE_DRB;
                tapeNext = tapeSyncLen;
                return;

            case 0x18:  // CSW recording

                len = tape.u32();
                tapeBlockEnd = tape.pos + std::min(len, (uint32_t)(tape.size - tape.pos));
                tapeBlkPauseLen = pauseMs(tape.u16());
                CSW_SampleRate = tape.u24();
                CSW_CompressionType = tape.u8();
                tape.skip(4);  // stored pulses
                if (!CSW_SampleRate || tape.pos >= tapeBlockEnd) break;
                if (CSW_CompressionType == 2) {  // Z-RLE
                    if (!inflateCSW(tape.pos, tapeBlockEnd - tape.pos)) break;
                } else {
                    cswBlock.set(tape.p + tape.pos, tapeBlockEnd - tape.pos);
                }
                tapePhase = TAPE_PHASE_CSW;
                CSW_Pulse(cswBlock);
                return;

            case 0x19:  // Generalized Data Block

                len = tape.u32();
                tapeBlockEnd = tape.pos + len;
                tapeBlkPauseLen = pauseMs(tape.u16());
                totp = tape.u32();
                npp = tape.u8();
                asp = tape.u8();
                if (asp == 0) asp = 256;
                totd = tape.u32();
                npd = tape.u8();
                asd = tape.u8();
                if (asd == 0) asd = 256;

                // Bits a symbol: ceil(log2(asd))
                for (nb = 0; (1 << nb) < asd; nb++) {}

                if (totp > 0) {
                    LoadSymDefs(asp, npp);
                    curGDBSymbol = 0;
                    StartSymbol(tape.u8());
                    tapeHdrPulses = tape.u16();  // repetitions
                    tapePhase = TAPE_PHASE_GDB_PILOTSYNC;
                } else if (totd > 0) {
                    StartGDBData();
                } else
                    break;
                return;

            case 0x20:  // Pause (silence) or 'Stop the Tape' command

                tapeBlkPauseLen = pauseMs(tape.u16());
                if (tapeBlkPauseLen == 0) {
                    Stop();
                    if (++tapeCurBlock >= tapeNumBlocks) Rewind();
                } else {
                    tapeEarBit = TAPELOW;
                    tapePhase = TAPE_PHASE_PAUSE;
                    tapeNext = tapeBlkPauseLen;
                }
                return;

            case 0x23: {  // Jump to block

                const int16_t distance = (int16_t)tape.u16();
                tapeCurBlock += distance ? distance : 1;
                continue;
            }

            case 0x24:  // Loop Start

                nLoops = tape.u16();
                loopStart = tapeCurBlock;
                break;

            case 0x25:  // Loop End

                if (nLoops > 1) {
                    nLoops--;
                    tapeCurBlock = loopStart;
                }
                break;

            case 0x26:    // Call Sequence
            case 0x27: {  // Return from Sequence

                if (id == 0x26) {
                    callBlock = tapeCurBlock;
                    callIndex = 0;
                } else {
                    if (callBlock < 0) break;
                    callIndex++;
                }
                tape.seek(TapeListing[callBlock] + 1);
                if (callIndex < tape.u16()) {
                    tape.skip(callIndex * 2);
                    tapeCurBlock = callBlock + (int16_t)tape.u16();
                } else {
                    tapeCurBlock = callBlock + 1;
                    callBlock = -1;
                }
                continue;
            }

            case 0x2A:  // Stop the tape if in 48K mode

                if (Z80Ops::is48) {
                    Stop();
                    if (++tapeCurBlock >= tapeNumBlocks) Rewind();
                    return;
                }
                break;

            case 0x2B:  // Set Signal Level

                tape.skip(4);
                tapeEarBit = tape.u8() & 1 ? TAPEHIGH : TAPELOW;  // Retro_Metro: upstream has it the other way round
                break;

            default:  // information
                break;
        }

        tapeCurBlock++;

    }

}

///////////////////////////////////////////////////////////////////////////////
// Compressed square wave
///////////////////////////////////////////////////////////////////////////////

bool Tape::inflateCSW(size_t pos, size_t len) {
    const size_t kMax = 8 * 1024 * 1024;
    free(cswData);
    cswData = nullptr;
    cswBlock.set(nullptr, 0);

    tinfl_decompressor* d = (tinfl_decompressor*)malloc(sizeof(tinfl_decompressor));
    if (!d) return false;
    tinfl_init(d);

    size_t cap = 0, out = 0, in = 0;
    tinfl_status st = TINFL_STATUS_HAS_MORE_OUTPUT;
    while (st == TINFL_STATUS_HAS_MORE_OUTPUT && cap < kMax) {
        cap = cap ? cap * 2 : 64 * 1024;
        uint8_t* p = (uint8_t*)realloc(cswData, cap);
        if (!p) break;
        cswData = p;
        size_t nin = len - in, nout = cap - out;
        st = tinfl_decompress(d, tape.p + pos + in, &nin, cswData, cswData + out, &nout,
                              TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        in += nin;
        out += nout;
    }
    free(d);
    if (st != TINFL_STATUS_DONE || !out) {
        free(cswData);
        cswData = nullptr;
        return false;
    }
    cswBlock.set(cswData, out);
    return true;
}

void Tape::CSW_Pulse(MemFile& f) {
    uint32_t n = f.u8();
    if (n == 0) n = f.u32();
    const double t = n * (Z80Ops::is48 ? 3500000.0 : 3546900.0) / CSW_SampleRate;
    tapeNext = t < 4e9 ? (uint32_t)t : 4000000000u;
}

///////////////////////////////////////////////////////////////////////////////
// Generalized data
///////////////////////////////////////////////////////////////////////////////

void Tape::LoadSymDefs(uint16_t symbols, uint8_t pulses) {
    symN = pulses;
    symFlags.assign(symbols, 0);
    symPulses.assign((size_t)symbols * pulses, 0);
    for (int i = 0; i < symbols && !tape.end; i++) {
        symFlags[i] = tape.u8() & 3;
        for (int j = 0; j < pulses; j++) symPulses[i * pulses + j] = compPulse(tape.u16());
    }
}

uint32_t Tape::SymPulse(uint8_t i) {
    const size_t at = (size_t)GDBsymbol * symN + i;
    return i < symN && at < symPulses.size() ? symPulses[at] : 0;
}

void Tape::StartSymbol(uint8_t symbol) {
    GDBsymbol = symbol;
    switch (symbol < symFlags.size() ? symFlags[symbol] : 1) {
        case 0: tapeEarBit ^= 1; break;
        case 1: break;
        case 2: tapeEarBit = TAPELOW; break;
        case 3: tapeEarBit = TAPEHIGH; break;
    }
    curGDBPulse = 0;
    tapeNext = SymPulse(0);
}

uint8_t Tape::ReadGDBSymbol() {
    uint8_t symbol = 0;
    for (int i = nb; i > 0; i--) {
        if (curBit == 7) tapeCurByte = tape.u8();
        symbol = (symbol << 1) | ((tapeCurByte >> curBit) & 0x01);
        curBit = (curBit - 1) & 7;
    }
    return symbol;
}

void Tape::StartGDBData() {
    LoadSymDefs(asd, npd);
    curGDBSymbol = 0;
    curBit = 7;
    StartSymbol(ReadGDBSymbol());
    tapePhase = TAPE_PHASE_GDB_DATA;
}

///////////////////////////////////////////////////////////////////////////////

IRAM_ATTR void Tape::Read() {
    uint64_t tapeCurrent = CPU::now() - tapeStart;
    if (tapeCurrent < tapeNext) return;

    idle = 0;
    do {
        if (tapeNext != 0)
            idle = 0;
        else if (++idle > 0xffff) {
            Rewind();
            Stop();
            return;
        }

        tapeCurrent -= tapeNext;
        switch (tapePhase) {

        case TAPE_PHASE_CSW:
            tapeEarBit ^= 1;
            if (cswBlock.pos >= cswBlock.size)
                DataEnd();
            else
                CSW_Pulse(cswBlock);
            break;

        case TAPE_PHASE_GDB_PILOTSYNC:
        case TAPE_PHASE_GDB_DATA:

            // Next pulse of the current symbol
            if (++curGDBPulse < symN && SymPulse(curGDBPulse) != 0) {
                tapeEarBit ^= 1;
                tapeNext = SymPulse(curGDBPulse);
                break;
            }

            if (tapePhase == TAPE_PHASE_GDB_PILOTSYNC) {

                if (tapeHdrPulses > 1) {  // Next repetition
                    tapeHdrPulses--;
                    StartSymbol(GDBsymbol);
                } else if (++curGDBSymbol < totp && !tape.end) {
                    StartSymbol(tape.u8());
                    tapeHdrPulses = tape.u16();
                } else if (totd > 0 && !tape.end) {
                    StartGDBData();
                } else {
                    tapeEarBit ^= 1;
                    tapePhase = TAPE_PHASE_TAIL_GDB;
                    tapeNext = TAPE_PHASE_TAIL_LEN_GDB;
                }

            } else if (++curGDBSymbol < totd && !tape.end) {

                StartSymbol(ReadGDBSymbol());

            } else if (tapeBlkPauseLen == 0) {

                // This is needed for Basil, maybe for others (next block == Pulse sequence)
                if (tapeCurBlock + 1 < tapeNumBlocks && tape.p[TapeListing[tapeCurBlock + 1]] == 0x13) tapeEarBit ^= 1;
                GDBEnd = true;  // special end to GDB data blocks with pause 0
                NextBlock();

            } else {

                GDBEnd = false;
                tapeEarBit ^= 1;
                tapePhase = TAPE_PHASE_TAIL_GDB;
                tapeNext = TAPE_PHASE_TAIL_LEN_GDB;

            }
            break;

        case TAPE_PHASE_TAIL_GDB:
            tapeEarBit = TAPELOW;
            tapePhase = TAPE_PHASE_PAUSE_GDB;
            tapeNext = tapeBlkPauseLen;
            break;

        case TAPE_PHASE_DRB:
            tapeBitMask = (tapeBitMask >> 1) | (tapeBitMask << 7);
            if (tapeBitMask == tapeEndBitMask && !NextByte()) {
                // Retro_Metro: a pause begins with the opposite level, or the last pulse has no end
                if (tapeBlkPauseLen) tapeEarBit ^= 1;
                DataEnd();
                break;
            }
            tapeEarBit = tapeCurByte & tapeBitMask ? TAPEHIGH : TAPELOW;
            break;

        case TAPE_PHASE_SYNC:
            tapeEarBit ^= 1;
            if (--tapeHdrPulses == 0) {
                tapePhase = TAPE_PHASE_SYNC1;
                tapeNext = tapeSync1Len;
            }
            break;

        case TAPE_PHASE_SYNC1:
            tapeEarBit ^= 1;
            tapePhase = TAPE_PHASE_SYNC2;
            tapeNext = tapeSync2Len;
            break;

        case TAPE_PHASE_SYNC2:
            if (tapeBlockEnd <= TapeListing[tapeCurBlock] + (tapeFileType == TAPE_FTYPE_TAP ? 2u : tape.p[TapeListing[tapeCurBlock]] == 0x10 ? 5u : 19u)) {
                DataEnd();  // blocks without data
                break;
            }
            tapeEarBit ^= 1;
            tapePhase = TAPE_PHASE_DATA1;
            tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen : tapeBit0PulseLen;
            break;

        case TAPE_PHASE_DATA1:
            tapeEarBit ^= 1;
            tapePhase = TAPE_PHASE_DATA2;
            break;

        case TAPE_PHASE_DATA2:
            tapeEarBit ^= 1;
            tapeBitMask = tapeBitMask >> 1 | tapeBitMask << 7;
            if (tapeBitMask == tapeEndBitMask) {
                if (!NextByte()) {
                    DataEnd();
                    break;
                }
                tapeBitMask = 0x80;
            }
            tapePhase = TAPE_PHASE_DATA1;
            tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen : tapeBit0PulseLen;
            break;

        case TAPE_PHASE_PURETONE:
            tapeEarBit ^= 1;
            if (--tapeHdrPulses == 0) NextBlock();
            break;

        case TAPE_PHASE_PULSESEQ:
            tapeEarBit ^= 1;
            if (--tapeHdrPulses == 0)
                NextBlock();
            else
                tapeNext = comp(tape.u16());
            break;

        case TAPE_PHASE_TAIL:
            tapeEarBit = TAPELOW;
            tapePhase = TAPE_PHASE_PAUSE;
            tapeNext = tapeBlkPauseLen;
            break;

        case TAPE_PHASE_PAUSE:
        case TAPE_PHASE_PAUSE_GDB:
            tapeEarBit = TAPEHIGH;
            NextBlock();
            break;

        default:  // TAPE_PHASE_END
            Rewind();
            Stop();
            break;
        }

    } while (tapeStatus == TAPE_LOADING && tapeCurrent >= tapeNext);

    tapeStart = CPU::now() - tapeCurrent;
}

///////////////////////////////////////////////////////////////////////////////
// Starting and stopping by itself
///////////////////////////////////////////////////////////////////////////////

bool Tape::RomLoad() {

    if (TapeListing.empty() || tapeStatus == TAPE_LOADING) return false;

    for (int n = 0; n <= tapeNumBlocks; n++) {
        if (tapeCurBlock >= tapeNumBlocks) Rewind();
        tape.seek(TapeListing[tapeCurBlock]);
        const uint8_t id = tapeFileType == TAPE_FTYPE_TAP ? 0x10 : tape.u8();
        if (id == 0x10) {
            if (tapeFileType == TAPE_FTYPE_TZX) tape.skip(2);
            size_t len = tape.u16();
            len = std::min(len, tape.size - tape.pos);  // the file may end early
            if (len >= 2) return FlashLoad(len);
        } else if (id < 0x20 || (id >= 0x23 && id <= 0x27)) {
            break;  // needs playing
        }
        tapeCurBlock++;
    }

    Play();
    return false;

}

// The block at the tape's position, `len` bytes (2 or more: flag, parity), in
// place of the ROM's LD-BYTES: A' the flag wanted, IX where to, DE how much.
bool Tape::FlashLoad(size_t len) {

    const uint8_t* d = tape.p + tape.pos;
    const uint8_t flag = d[0];

    tapeCurBlock++;  // wraps when next used

    if (Z80::getRegAx() != flag) {
        Z80::setFlags(0x00);
        Z80::setRegA(Z80::getRegAx() ^ flag);
        return true;
    }

    const bool load = Z80::getRegFx() & 0x01;  // otherwise VERIFY
    const size_t have = len - 2, want = Z80::getRegDE();
    const size_t n = std::min(have, want);
    uint16_t addr = Z80::getRegIX();
    uint8_t parity = flag;
    bool same = true;

    for (size_t i = 0; i < n; i++, addr++) {
        const uint8_t b = d[1 + i];
        parity ^= b;
        if (load)
            MemESP::writebyte(addr, b);
        else if (MemESP::readbyte(addr) != b)
            same = false;
    }

    Z80::setRegA(parity);
    if (want > have) {
        // The tape has less than asked for: LD-SAMPLE's timeout, which is
        // CARRY reset and ZERO set.
        Z80::setFlags(0x50);
    } else {
        Z80::Xor(d[1 + n]);  // the parity byte
        Z80::Cp(0x01);
        if (!same) Z80::setFlags(0x00);
    }

    Z80::setRegIX(addr);
    Z80::setRegDE(want - n);
    return true;

}

// Loaders time the pulses by counting B up or down between reads of the port,
// as the ROM does; a scan of the keyboard doesn't.
IRAM_ATTR void Tape::EarRead() {

    if (TapeListing.empty()) return;

    const uint64_t t = CPU::now();
    const bool tight = t - earLast < 500;
    earLast = t;

    const uint8_t b = Z80::getRegB();
    const uint8_t step = b - earB;
    earB = b;

    earRun = !tight ? 0 : earRun < 255 ? earRun + 1 : 255;
    if (earRun >= 16) earDense = t;

    if (tapeStatus == TAPE_LOADING) return;

    earCount = tight && (step == 1 || step == 0xff) ? earCount + 1 : 0;
    if (earCount >= 16) {
        earCount = 0;
        if (tapeCurBlock >= tapeNumBlocks) Rewind();
        Play();
    }

}

void Tape::EndFrame() {

    if (tapeStatus != TAPE_LOADING) return;
    Read();
    if (tapeStatus != TAPE_LOADING || CPU::now() - earDense < 50 * 70000) return;

    switch (tapePhase) {  // nowhere in the middle of a block's data
        case TAPE_PHASE_TAIL:
        case TAPE_PHASE_PAUSE:
        case TAPE_PHASE_TAIL_GDB:
        case TAPE_PHASE_PAUSE_GDB:
            tapeCurBlock++;
            Stop();
            break;
        case TAPE_PHASE_SYNC:
        case TAPE_PHASE_PURETONE:
            Stop();
            break;
        default:
            break;
    }

}

}  // namespace zx
