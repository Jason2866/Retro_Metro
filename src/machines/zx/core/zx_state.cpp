// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

// Save states of the Spectrum core. Taken between frames, where the drawing
// is at its start and has no state of its own.

#include "zx_core.h"

namespace zx {

namespace {

struct Writer {
    std::vector<uint8_t>& out;
    void raw(const void* p, size_t n) { out.insert(out.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
    template <class T> void operator()(T& v) { raw(&v, sizeof v); }
    template <class T> void vec(std::vector<T>& v, size_t) {
        uint32_t n = (uint32_t)v.size();
        (*this)(n);
        if (n) raw(v.data(), n * sizeof(T));
    }
};

struct Reader {
    const uint8_t* p;
    size_t left;
    bool ok = true;
    void raw(void* d, size_t n) {
        if (n > left) {
            ok = false;
            return;
        }
        memcpy(d, p, n);
        p += n;
        left -= n;
    }
    template <class T> void operator()(T& v) { raw(&v, sizeof v); }
    void operator()(bool& v) {  // any other byte in a bool is undefined
        uint8_t b = 0;
        raw(&b, 1);
        v = b != 0;
    }
    template <class T> void vec(std::vector<T>& v, size_t max) {
        uint32_t n = 0;
        (*this)(n);
        if (n > max || n * sizeof(T) > left) ok = false;
        if (!ok) return;
        v.resize(n);
        if (n) raw(v.data(), n * sizeof(T));
    }
};

}  // namespace

static const uint32_t kMagic = 0x3153585a;  // "ZXS1"; change it with the fields below

template <class A> void StateIO::Fields(A& a) {
    a(Z80::opCode); a(Z80::prefixOpcode); a(Z80::execDone);
    a(Z80::regA); a(Z80::sz5h3pnFlags); a(Z80::carryFlag);
    a(Z80::regBC); a(Z80::regBCx); a(Z80::regDE); a(Z80::regDEx); a(Z80::regHL); a(Z80::regHLx);
    a(Z80::flagQ); a(Z80::lastFlagQ); a(Z80::regAFx);
    a(Z80::regPC); a(Z80::regIX); a(Z80::regIY); a(Z80::regSP);
    a(Z80::regI); a(Z80::regR); a(Z80::regRbit7);
    a(Z80::ffIFF1); a(Z80::ffIFF2); a(Z80::pendingEI); a(Z80::activeNMI);
    a(Z80::modeINT); a(Z80::halted); a(Z80::pinReset); a(Z80::memptr);

    a(CPU::tstates); a(CPU::global_tstates); a(CPU::stFrame);

    a(MemESP::bankLatch); a(MemESP::videoLatch); a(MemESP::romLatch); a(MemESP::pagingLock);
    for (int i = 0; i < 8; i++)
        if (Z80Ops::is128 || i == 0 || i == 2 || i == 5) a.raw(MemESP::ram[i], MEM_PG_SZ);

    a(VIDEO::borderColor); a(VIDEO::flashing); a(VIDEO::flash_ctr);
    a(Ports::port254);
    a(Audio::level); a(Audio::due); a(Audio::dc);

    a(AySound::ayregs); a(AySound::regs); a(AySound::selectedRegister); a(AySound::tick_acc);
    a(AySound::bit_a); a(AySound::bit_b); a(AySound::bit_c); a(AySound::bit_n);
    a(AySound::cnt_a); a(AySound::cnt_b); a(AySound::cnt_c); a(AySound::cnt_n); a(AySound::cnt_e);
    a(AySound::env_pos); a(AySound::Cur_Seed);

    a(Tape::tapeEarBit); a(Tape::tapeStatus); a(Tape::tapeCurBlock); a(Tape::tapePhase);
    a(Tape::tapeSyncLen); a(Tape::tapeSync1Len); a(Tape::tapeSync2Len);
    a(Tape::tapeBit0PulseLen); a(Tape::tapeBit1PulseLen); a(Tape::tapeHdrPulses);
    a(Tape::tapeBlkPauseLen); a(Tape::tapeLastByteUsedBits); a(Tape::tapeEndBitMask); a(Tape::tapeBitMask);
    a(Tape::tapeNext); a(Tape::tapeStart); a(Tape::tapeCurByte); a(Tape::tapeBlockEnd);
    a(Tape::nLoops); a(Tape::loopStart); a(Tape::callIndex); a(Tape::callBlock);
    a(Tape::CSW_SampleRate); a(Tape::CSW_CompressionType);
    a(Tape::totp); a(Tape::totd); a(Tape::curGDBSymbol);
    a(Tape::npp); a(Tape::npd); a(Tape::nb); a(Tape::curBit); a(Tape::asp); a(Tape::asd);
    a(Tape::curGDBPulse); a(Tape::GDBsymbol); a(Tape::GDBEnd); a(Tape::symN);
    a.vec(Tape::symFlags, 256);
    a.vec(Tape::symPulses, 256 * 255);
    a(Tape::earLast); a(Tape::earDense); a(Tape::earB); a(Tape::earCount); a(Tape::earRun);
}

void StateIO::Save(std::vector<uint8_t>& out) {
    Writer w{out};
    uint32_t magic = kMagic, tape = (uint32_t)Tape::tape.size;
    uint8_t is128 = Z80Ops::is128;
    uint32_t pos = (uint32_t)Tape::tape.pos, csw = (uint32_t)Tape::cswBlock.pos;
    bool end = Tape::tape.end;
    w(magic); w(is128); w(tape); w(pos); w(end); w(csw);
    Fields(w);
}

size_t StateIO::Load(const uint8_t* d, size_t n) {
    Reader r{d, n};
    uint32_t magic = 0, tape = 0, pos = 0, csw = 0;
    uint8_t is128 = 0;
    bool end = false;
    r(magic); r(is128); r(tape); r(pos); r(end); r(csw);
    if (!r.ok || magic != kMagic || (is128 != 0) != Z80Ops::is128 || tape != Tape::tape.size) return 0;
    Fields(r);

    // Nothing in a damaged file may index outside its table.
    MemESP::bankLatch &= 7;
    MemESP::videoLatch &= 1;
    MemESP::romLatch &= 1;
    if ((unsigned)Z80::modeINT > 2) Z80::modeINT = Z80::IntMode::IM1;
    AySound::selectedRegister &= 0x0f;
    AySound::ayregs.env_style &= 0x0f;
    AySound::ayregs.vol_a &= 0x0f;
    AySound::ayregs.vol_b &= 0x0f;
    AySound::ayregs.vol_c &= 0x0f;
    AySound::env_pos &= 127;
    Tape::tapeEarBit &= 1;
    Tape::curBit &= 7;
    Tape::nb &= 15;
    if (CPU::tstates >= CPU::statesInFrame) CPU::tstates = 0;
    if (Tape::callBlock >= Tape::tapeNumBlocks) Tape::callBlock = -1;
    if (Tape::loopStart < 0) Tape::loopStart = 0;
    if (Tape::tapeCurBlock < 0) Tape::tapeCurBlock = 0;
    if (!r.ok || (Tape::tapeStatus == TAPE_LOADING && Tape::tapeCurBlock >= Tape::tapeNumBlocks && Tape::tapePhase != TAPE_PHASE_END)) {
        Tape::Stop();
        r.ok = false;
    }

    MemESP::Map();
    const uint8_t border = VIDEO::borderColor & 7, flashing = VIDEO::flashing, ctr = VIDEO::flash_ctr;
    VIDEO::Reset();
    VIDEO::SetBorder(border);
    VIDEO::flashing = flashing;
    VIDEO::flash_ctr = ctr;
    if (!r.ok) return 0;

    // The pulses of a compressed square wave aren't in the state, only the place.
    if (Tape::tapeStatus == TAPE_LOADING && Tape::tapePhase == TAPE_PHASE_CSW) {
        const size_t at = Tape::TapeListing[Tape::tapeCurBlock] + 15;
        if (Tape::CSW_CompressionType == 2) {
            if (at >= Tape::tapeBlockEnd || Tape::tapeBlockEnd > Tape::tape.size || !Tape::inflateCSW(at, Tape::tapeBlockEnd - at))
                Tape::Stop();
        } else if (at < Tape::tapeBlockEnd && Tape::tapeBlockEnd <= Tape::tape.size) {
            Tape::cswBlock.set(Tape::tape.p + at, Tape::tapeBlockEnd - at);
        }
        if (!Tape::CSW_SampleRate) Tape::Stop();
        Tape::cswBlock.seek(csw);
    }
    Tape::tape.seek(pos);
    Tape::tape.end = end;
    return n - r.left;
}

}  // namespace zx
