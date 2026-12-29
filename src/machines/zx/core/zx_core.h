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

// The Spectrum core taken from ESPectrum, cut down to the 48K and 128K, for
// Retro_Metro. See VENDORED.md for what was changed.

#ifndef ZX_CORE_H
#define ZX_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

// Retro_Metro: the board has little internal RAM left for code
// (RetroMetro/iram_limit.ld), so the core runs from flash.
#undef IRAM_ATTR
#define IRAM_ATTR

// In a namespace: names like CPU, Tape and Ports are too common for a
// firmware that links a dozen emulators.
namespace zx {

#include "zx_z80.h"

#define bitRead(value, bit) (((value) >> (bit)) & 0x01)

#define TSTATES_PER_FRAME_48 69888
#define TSTATES_PER_FRAME_128 70908
#define INT_END48 32
#define INT_END128 36

class CPU {
public:
    static void loop();   // one frame's worth of instructions
    static void reset();
    static void FlushOnHalt();

    static uint32_t tstates;         // elapsed in the current frame
    static uint64_t global_tstates;  // elapsed since reset, up to this frame
    static uint32_t statesInFrame;
    static uint8_t IntEnd;           // INT signal length
    static uint32_t stFrame;         // statesInFrame - IntEnd, 0 on HALT

    static uint64_t now() { return global_tstates + tstates; }
};

#define MEM_PG_SZ 0x4000

class MemESP {
public:
    static uint8_t* rom[2];
    static uint8_t* ram[8];
    static uint8_t* ramCurrent[4];
    static bool ramContended[4];
    static uint8_t bankLatch, videoLatch, romLatch, pagingLock, romInUse;

    static bool Init();  // allocates; false: out of memory
    static void Free();
    static void Reset();
    static void Map();   // ramCurrent, contention and screen from the latches

    // The 48K BASIC ROM, which holds the tape routines, is paged in.
    static bool rom48InUse() { return Z80Ops::is48 || romInUse == 1; }

    static uint8_t readbyte(uint16_t addr) { return ramCurrent[addr >> 14][addr & 0x3fff]; }
    static uint16_t readword(uint16_t addr) { return (readbyte(addr + 1) << 8) | readbyte(addr); }
    static void writebyte(uint16_t addr, uint8_t data) {
        if (addr >> 14) ramCurrent[addr >> 14][addr & 0x3fff] = data;
    }
};

#define SPEC_W 256
#define SPEC_H 192
#define ZX_FRAME_W 320
#define ZX_FRAME_H 240

class VIDEO {
public:
    static void Reset();
    static void SetBorder(uint8_t color);
    static void EndFrame();
    static void Blank(unsigned int statestoadd, bool contended);
    static void Blank_Opcode(bool contended);
    static void MainScreen_Blank(unsigned int statestoadd, bool contended);
    static void MainScreen_Blank_Opcode(bool contended);
    static void MainScreen(unsigned int statestoadd, bool contended);
    static void MainScreen_Opcode(bool contended);

    static void TopBorder_Blank();
    static void TopBorder();
    static void MiddleBorder();
    static void BottomBorder();
    static void Border_Blank();

    static void (*Draw)(unsigned int, bool);
    static void (*Draw_Opcode)(bool);
    static void (*DrawBorder)();

    static uint16_t* frame;  // ZX_FRAME_W x ZX_FRAME_H, RGB565; the caller's
    static uint8_t* grmem;   // the screen's RAM bank
    static uint16_t offBmp[SPEC_H];
    static uint16_t offAtt[SPEC_H];

    static uint8_t borderColor;
    static bool brdChange;
    static bool brdnextframe;
    static bool hidden;  // Retro_Metro: this frame is not shown, so its pixels are not drawn
    static uint32_t lastBrdTstate;
    static uint8_t brdnextline;
    static uint8_t tStatesPerLine;
    static unsigned int tStatesScreen;
    static unsigned int tStatesBorder;
    static uint8_t flashing;
    static uint8_t flash_ctr;
};

class Ports {
public:
    static uint8_t input(uint16_t address);
    static void output(uint16_t address, uint8_t data);
    static uint8_t getFloatBusData();

    static uint8_t port[8];   // the keyboard's half rows, a 0 bit is a key held
    static uint8_t kempston;  // 000FUDLR
    static uint8_t port254;

private:
    static const uint8_t speaker_values[8];
};

// Retro_Metro: the beeper and the AY, straight to 16-bit samples at the
// output rate (upstream: 8 bits at about 31 kHz, for the ESP32's DAC/PWM).
#define ZX_AUDIO_MAX 1024
class Audio {
public:
    static void Reset();
    static void BeginFrame(uint32_t rate, double fps);
    static void Beeper(int level);  // the speaker's level from now on
    static void AYSync();           // the AY's sound up to now, before a register changes
    static void EndFrame();

    static int16_t out[ZX_AUDIO_MAX];
    static uint32_t count;

    static int level;
    static double due;
    static int32_t dc;  // DC blocker state, 16.16

private:
    static void BeeperTo(uint32_t t);
    static uint32_t cur_t, cur_n;
    static uint64_t acc;
    static int16_t beep[ZX_AUDIO_MAX];
};

/** parsed by #ayemu_set_regs() AY registers data \internal */
typedef struct
{
    int tone_a;       /**< R0, R1 */
    int tone_b;       /**< R2, R3 */
    int tone_c;       /**< R4, R5 */
    int noise;        /**< R6 */
    int R7_tone_a;    /**< R7 bit 0 */
    int R7_tone_b;    /**< R7 bit 1 */
    int R7_tone_c;    /**< R7 bit 2 */
    int R7_noise_a;   /**< R7 bit 3 */
    int R7_noise_b;   /**< R7 bit 4 */
    int R7_noise_c;   /**< R7 bit 5 */
    int vol_a;        /**< R8 bits 3-0 */
    int vol_b;        /**< R9 bits 3-0 */
    int vol_c;        /**< R10 bits 3-0 */
    int env_a;        /**< R8 bit 4 */
    int env_b;        /**< R9 bit 4 */
    int env_c;        /**< R10 bit 4 */
    int env_freq;     /**< R11, R12 */
    int env_style;    /**< R13 */
    int IOPortA;      /**< R14 */
    int IOPortB;      /**< R15 */
}
ayemu_regdata_t;

class AySound {
public:
    static void updToneA();
    static void updToneB();
    static void updToneC();
    static void updNoisePitch();
    static void updMixer();
    static void updVolA();
    static void updVolB();
    static void updVolC();
    static void updEnvFreq();
    static void updEnvType();
    static void updIOPortA();
    static void updIOPortB();

    static void init(uint32_t rate);
    static void reset();
    static uint8_t getRegisterData();
    static void setRegisterData(uint8_t data);
    static void gen_sound(int count, int pos);

    static void (*updateReg[16])();
    static uint8_t SamplebufAY[ZX_AUDIO_MAX];
    static uint8_t regs[16];
    static uint8_t selectedRegister;

    static int table[32];
    static ayemu_regdata_t ayregs;
    static uint32_t rate, tick_acc;
    static int bit_a, bit_b, bit_c, bit_n;
    static int cnt_a, cnt_b, cnt_c, cnt_n, cnt_e;
    static int env_pos;
    static int Cur_Seed;
};

// Retro_Metro: a tape in memory instead of a FILE on the card.
struct MemFile {
    const uint8_t* p = nullptr;
    size_t size = 0, pos = 0;
    bool end = false;

    void set(const uint8_t* data, size_t n) { p = data, size = n, pos = 0, end = false; }
    uint8_t u8() {
        if (pos < size) return p[pos++];
        end = true;
        return 0xff;
    }
    uint32_t u16() { uint32_t a = u8(); return a | (uint32_t)u8() << 8; }
    uint32_t u24() { uint32_t a = u16(); return a | (uint32_t)u8() << 16; }
    uint32_t u32() { uint32_t a = u16(); return a | u16() << 16; }
    void seek(size_t at) { pos = at < size ? at : size; end = false; }
    void skip(size_t n) { pos = n < size - pos ? pos + n : size; }
};

// Tape file types
#define TAPE_FTYPE_EMPTY 0
#define TAPE_FTYPE_TAP 1
#define TAPE_FTYPE_TZX 2

// Tape status definitions
#define TAPE_STOPPED 0
#define TAPE_LOADING 1


// Tape phases
#define TAPE_PHASE_STOPPED 0
#define TAPE_PHASE_SYNC 1
#define TAPE_PHASE_SYNC1 2
#define TAPE_PHASE_SYNC2 3
#define TAPE_PHASE_DRB 4
#define TAPE_PHASE_PAUSE 5
#define TAPE_PHASE_TAIL 6
#define TAPE_PHASE_DATA1 7
#define TAPE_PHASE_DATA2 8
#define TAPE_PHASE_PURETONE 9
#define TAPE_PHASE_PULSESEQ 10
#define TAPE_PHASE_CSW 11
#define TAPE_PHASE_GDB_PILOTSYNC 12
#define TAPE_PHASE_GDB_DATA 13
#define TAPE_PHASE_TAIL_GDB 14
#define TAPE_PHASE_PAUSE_GDB 15
#define TAPE_PHASE_END 16

#define TAPE_PHASE_TAIL_LEN_GDB 945

// Tape sync phases lenght in microseconds
#define TAPE_SYNC_LEN 2168 // 620 microseconds for 2168 tStates (48K)
#define TAPE_SYNC1_LEN 667 // 190 microseconds for 667 tStates (48K)
#define TAPE_SYNC2_LEN 735 // 210 microseconds for 735 tStates (48K)

#define TAPE_HDR_LONG 8063   // Header sync lenght in pulses
#define TAPE_HDR_SHORT 3223  // Data sync lenght in pulses

#define TAPE_BIT0_PULSELEN 855 // tstates = 244 ms, lenght of pulse for bit 0
#define TAPE_BIT1_PULSELEN 1710 // tstates = 488 ms, lenght of pulse for bit 1

#define TAPE_PHASE_TAIL_LEN 7000 // 7000 -> 2 ms. (It seems more solid with some loader than 1 ms.)

#define TAPE_BLK_PAUSELEN 3500000UL // 1000 ms. of pause between blocks






#define FACTOR128K  1.013376779 // Pulse length compensation for Spectrum 128K

// #define TAPEHIGH 1
// #define TAPELOW 0

#define TAPEHIGH 0
#define TAPELOW 1

struct TZXBlock {
    uint8_t BlockType;
    uint16_t PauseLenght;
    uint32_t BlockLenght;
};

class Tape {
public:
    static bool Open(const uint8_t* data, size_t size);  // .tap or .tzx, by content; the data stays the caller's
    static bool For128(const uint8_t* data, size_t size);  // made for the 128K as well as the 48K
    static void Eject();
    static void Play();
    static void Stop();
    static void Read();

    // The ROM is about to load a block: true if it was copied into memory;
    // otherwise the tape has been started, for the ROM to read.
    static bool RomLoad();
    // A read of the ULA port: starts the tape for loaders other than the ROM's.
    static void EarRead();
    // Once a frame: stops the tape when nothing has listened for a while.
    static void EndFrame();

    static uint8_t tapeEarBit;
    static uint8_t tapeStatus;
    static int tapeNumBlocks;

private:
    friend struct StateIO;

    static bool OpenTap();
    static bool OpenTzx();
    static void TZX_BlockLen(TZXBlock& blockdata);
    static bool FlashLoad(size_t len);
    static void Rewind();
    static void NextBlock();
    static void DataEnd();   // the block's data is through: pause, or the next block
    static bool NextByte();  // false: that was the block's last
    static void GetBlock();
    static void SetEndBits();
    static bool inflateCSW(size_t pos, size_t len);
    static void CSW_Pulse(MemFile& f);

    static MemFile tape;
    static MemFile cswBlock;
    static uint8_t* cswData;  // the block being played, inflated
    static int tapeFileType;
    static int tapeCurBlock;
    static uint8_t tapePhase;
    static std::vector<uint32_t> TapeListing;  // every block's position

    static uint16_t tapeSyncLen, tapeSync1Len, tapeSync2Len;
    static uint16_t tapeBit0PulseLen, tapeBit1PulseLen;
    static uint16_t tapeHdrPulses;
    static uint32_t tapeBlkPauseLen;
    static uint8_t tapeLastByteUsedBits, tapeEndBitMask, tapeBitMask;
    static uint32_t tapeNext;   // the current pulse's length
    static uint64_t tapeStart;  // and when it began
    static uint8_t tapeCurByte;
    static uint32_t tapeBlockEnd;  // position after the block's data

    static uint16_t nLoops;
    static int loopStart;
    static uint16_t callIndex;
    static int callBlock;

    static uint32_t CSW_SampleRate;
    static uint8_t CSW_CompressionType;

    // Generalized data block
    static uint32_t totp, totd, curGDBSymbol;
    static uint8_t npp, npd, nb, curBit;
    static uint16_t asp, asd;
    static uint8_t curGDBPulse, GDBsymbol;
    static bool GDBEnd;
    static std::vector<uint8_t> symFlags;
    static std::vector<uint16_t> symPulses;  // symN of them a symbol
    static uint8_t symN;
    static void LoadSymDefs(uint16_t symbols, uint8_t pulses);
    static uint32_t SymPulse(uint8_t i);
    static void StartSymbol(uint8_t symbol);
    static void StartGDBData();
    static uint8_t ReadGDBSymbol();

    static uint64_t earLast, earDense;  // the last read, and the last one in a run of reads
    static uint8_t earB, earCount, earRun;
};

// Snapshots, from memory. The machine must have been reset as the model the
// snapshot is of, which Identify() tells.
class Snapshot {
public:
    enum Kind { NONE, SNA48, SNA128, Z80_48, Z80_128 };
    static Kind Identify(const uint8_t* d, size_t n);
    static bool Load(Kind k, const uint8_t* d, size_t n);
    // Retro_Metro: the machine now, as a version 3 .z80 file.
    static void Save(std::vector<uint8_t>& out);
};

// The whole machine's state, except the ROMs and the tape's data.
struct StateIO {
    static void Save(std::vector<uint8_t>& out);
    // The bytes read; 0: damaged, or from another model or tape. The machine
    // is then in no usable state, and must be reset, unless the start already
    // told (the model, the tape).
    static size_t Load(const uint8_t* d, size_t n);

private:
    template <class A> static void Fields(A& a);
};

}  // namespace zx

#endif  // ZX_CORE_H
