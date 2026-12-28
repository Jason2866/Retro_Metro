// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

// Retro_Metro's sound output for the Spectrum core, in place of ESPectrum's:
// the beeper averaged over each output sample, plus the AY, as 16-bit
// samples at the output rate.

#include "zx_core.h"

namespace zx {

int16_t Audio::out[ZX_AUDIO_MAX];
int16_t Audio::beep[ZX_AUDIO_MAX];
uint32_t Audio::count = 0;
int Audio::level = 0;
double Audio::due = 0;
int32_t Audio::dc = 0;
uint32_t Audio::cur_t = 0, Audio::cur_n = 0;
uint64_t Audio::acc = 0;

static uint32_t ay_n;

void Audio::Reset() {
    count = 0;
    level = 0;
    due = 0;
    dc = 0;
}

void Audio::BeginFrame(uint32_t rate, double fps) {
    due += rate / fps;
    count = (uint32_t)due;
    due -= count;
    if (count > ZX_AUDIO_MAX) count = ZX_AUDIO_MAX;
    cur_t = cur_n = 0;
    acc = 0;
    ay_n = 0;
}

// Sample n covers the T-states from n to n + 1 times statesInFrame / count.
void Audio::BeeperTo(uint32_t t) {
    if (t > CPU::statesInFrame) t = CPU::statesInFrame;
    while (cur_t < t && cur_n < count) {
        const uint32_t from = cur_n * CPU::statesInFrame / count, to = (cur_n + 1) * CPU::statesInFrame / count;
        const uint32_t upto = std::min(t, to);
        acc += (uint64_t)level * (upto - cur_t);
        cur_t = upto;
        if (cur_t == to) {
            beep[cur_n++] = (int16_t)(acc * 64 / (to - from));  // 6 fraction bits
            acc = 0;
        }
    }
}

void Audio::Beeper(int l) {
    if (l == level) return;
    BeeperTo(CPU::tstates);
    level = l;
}

void Audio::AYSync() {
    const uint32_t n = std::min(count, (uint32_t)((uint64_t)CPU::tstates * count / CPU::statesInFrame));
    if (n > ay_n) {
        AySound::gen_sound(n - ay_n, ay_n);
        ay_n = n;
    }
}

void Audio::EndFrame() {
    BeeperTo(CPU::statesInFrame);
    if (Z80Ops::is128 && ay_n < count) AySound::gen_sound(count - ay_n, ay_n);
    for (uint32_t i = 0; i < count; i++) {
        // Beeper 0-134, AY 0-140, both unsigned: take the DC out, then scale.
        int32_t v = beep[i] + (Z80Ops::is128 ? AySound::SamplebufAY[i] * 64 : 0);
        dc += ((v << 12) - dc) >> 9;  // about 10 Hz at 32 kHz
        v = (v - (dc >> 12)) * 5 / 3;
        out[i] = (int16_t)std::max<int32_t>(-32768, std::min<int32_t>(32767, v));
    }
}

}  // namespace zx
