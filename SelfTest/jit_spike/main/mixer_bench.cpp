// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// The JIT's translation against code written by hand, on the hottest loop in
// Spyro: Season of Ice: the sample loop of the MP2K sound mixer. Both are in the
// firmware's own core, compiled from src/ (arm_jit.c, arm_mixer.c). README.md
// explains the numbers.

#include "mixer_bench.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp32p4/rom/cache.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mixer_guest.h"

extern "C" {
#include <mgba/core/core.h>
#include <mgba/gba/core.h>
#include <mgba/internal/arm/arm.h>
#include <mgba/internal/gba/gba.h>
#include <mgba-util/vfs.h>

#include "arm/arm_blockcache.h"
#include "arm/arm_jit.h"
#include "arm/arm_mixer.h"
}

namespace {

// The guest code, at its address in the game. From the profile; the stretch
// before 34 (a channel's setup) is not part of the loop.
const uint32_t LOOP = 0x03000F34, LOOP_38 = 0x03000F38, AFTER = 0x03000F8C, SAMPLE_END = 0x03000EB8;
const uint32_t GUEST[] = {
    0xe5956000, 0xe009019e, 0xe0809bc9, 0xe00c099a, 0xe3ccc8ff, 0xe08c6466, 0xe08ee004, 0xe1b09bae,
    0x0a000007, 0xe3cee5fe, 0xe0522009, 0xdaffffd4, 0xe2599001, 0x00800001, 0x11b300d9, 0xe1f310d1,
    0xe0411000, 0xe2955101, 0x3affffed, 0xe4856004, 0xe2588004, 0xcaffffe9,
};
const uint32_t BKPT = 0xE1200070;

const uint32_t ROM_BYTES = 2u << 20;  // not 1 MiB: mGBA copies those into a 32 MiB block
const uint32_t MIX_AT = 0x03001000;  // mixing buffer
const uint32_t OUT_SAMPLES = 176;    // one channel, one frame

mCore *s_core;
ARMCore *s_cpu;
GBA *s_gba;
int32_t s_slice;       // guest cycles between events
uint32_t s_events;
bool s_stopped;
uint32_t s_stop_at;
uint8_t *s_evict;      // PSRAM, larger than the L2 cache
const size_t EVICT_BYTES = 768 * 1024;

struct Case {
  const char *name;
  uint32_t step;       // source samples per output sample, Q23
  uint32_t left;       // source samples until the sample ends
  uint32_t from;       // guest address of the sample
};
const Case CASES[] = {
    {"pitch 0.50", 0x00400000, 100000, 0x08012345},
    {"pitch 1.00", 0x00800000, 100000, 0x08012345},
    {"pitch 1.37", 0x00AF5C28, 100000, 0x08012345},
    {"sample ends", 0x00AF5C28, 150, 0x08012345},
    {"64K border", 0x00AF5C28, 100000, 0x0801FFC0},
    {"mirror, ROM1", 0x00800000, 100000, 0x0A0000F0},
    {"past the ROM", 0x00800000, 100000, 0x081FFFC0},
    {"EWRAM", 0x00AF5C28, 100000, 0x02012345},
    {"EWRAM mirror", 0x00800000, 100000, 0x0203FFC0},
    {"IWRAM", 0x00800000, 100000, 0x03004001},
};

struct Result {
  int32_t regs[15];
  uint32_t flags;
  int32_t cycles;
  uint32_t stop, events;
  uint32_t mix[OUT_SAMPLES / 4 + 4];
};

// ---- stand-ins for the machine around the loop ----

void next_slice(ARMCore *cpu) {
  s_events++;
  cpu->nextEvent += s_slice;
}

void on_events(ARMCore *cpu) {
  if (!s_stopped) next_slice(cpu);
}

void on_bkpt(ARMCore *cpu, int) {
  s_stopped = true;
  s_stop_at = (uint32_t)cpu->gprs[ARM_PC] - 8;
  cpu->nextEvent = cpu->cycles;
}

void run() {
  while (!s_stopped) ARMRunLoop(s_cpu);
}

// ---- set-up ----

void guest_word(uint32_t addr, uint32_t v) { s_gba->memory.iwram[(addr & 0x7FFF) >> 2] = v; }

void prepare(const Case &c) {
  ARMCore *cpu = s_cpu;
  for (int i = 0; i < 13; i++) cpu->gprs[i] = 0;
  cpu->gprs[0] = 5;
  cpu->gprs[1] = -9;
  cpu->gprs[2] = (int32_t)c.left;
  cpu->gprs[3] = (int32_t)c.from;
  cpu->gprs[4] = (int32_t)c.step;
  cpu->gprs[5] = (int32_t)MIX_AT;
  cpu->gprs[8] = (int32_t)OUT_SAMPLES;
  cpu->gprs[10] = 0x00500030;  // right and left volume
  cpu->gprs[ARM_LR] = 0x00123456;
  cpu->cpsr.flags = 0;
  for (uint32_t i = 0; i < OUT_SAMPLES / 4 + 4; i++) guest_word(MIX_AT + i * 4, i * 0x01030507u);
  cpu->cycles = 0;
  cpu->nextEvent = s_slice;
  s_events = 0;
  s_stopped = false;
  guest_write_pc(cpu, LOOP);
}

void collect(Result *r) {
  for (int i = 0; i < 15; i++) r->regs[i] = s_cpu->gprs[i];
  r->flags = s_cpu->cpsr.flags >> 4;
  r->cycles = s_cpu->cycles;
  r->stop = s_stop_at;
  r->events = s_events;
  for (uint32_t i = 0; i < OUT_SAMPLES / 4 + 4; i++) r->mix[i] = s_gba->memory.iwram[((MIX_AT & 0x7FFF) >> 2) + i];
}

// Other code and data push the loop out of the caches between two calls.
void evict_caches() {
  for (size_t i = 0; i < EVICT_BYTES; i += 64) s_evict[i]++;
  Cache_Invalidate_All(CACHE_MAP_L1_ICACHE_MASK);
  __asm__ volatile("fence.i" ::: "memory");
}

// Host cycles per output sample, averaged over `rounds` channels.
double time_it(const Case &c, bool cold, bool native, Result *out) {
  g_arm_mixer_native = native;
  ARMBlockCacheFlush();
  const int rounds = 60;
  uint64_t sum = 0;
  uint32_t samples = 0;
  for (int r = 0; r < rounds + 2; r++) {
    prepare(c);
    if (cold) evict_caches();
    uint32_t t = esp_cpu_get_cycle_count();
    run();
    t = esp_cpu_get_cycle_count() - t;
    if (r < 2) continue;  // the block cache fills
    sum += t;
    samples++;
    if (r % 16 == 0) vTaskDelay(1);
  }
  collect(out);
  // r8 and the buffer's top bits give the position the loop stopped at
  uint32_t words = ((uint32_t)out->regs[5] & 0x00FFFFFF) - (MIX_AT & 0x00FFFFFF);
  uint32_t done = words + ((uint32_t)out->regs[5] >> 30);
  return (double)sum / samples / (done ? done : 1);
}

bool same(const Result &a, const Result &b) {
  bool ok = true;
  for (int i = 0; i < 15; i++) {
    if (a.regs[i] != b.regs[i]) {
      printf("info    r%d differs: translated %08" PRIx32 ", native %08" PRIx32 "\n", i, a.regs[i], b.regs[i]);
      ok = false;
    }
  }
  if (a.flags != b.flags || a.cycles != b.cycles || a.stop != b.stop) {
    printf("info    flags %" PRIx32 "/%" PRIx32 ", guest cycles %" PRId32 "/%" PRId32 ", stop %08" PRIx32 "/%08" PRIx32 "\n",
           a.flags, b.flags, a.cycles, b.cycles, a.stop, b.stop);
    ok = false;
  }
  if (memcmp(a.mix, b.mix, sizeof(a.mix))) {
    printf("info    the mixed samples differ\n");
    ok = false;
  }
  return ok;
}

bool start_core() {
  uint8_t *rom = (uint8_t *)heap_caps_calloc(1, ROM_BYTES, MALLOC_CAP_SPIRAM);
  uint16_t *fb = (uint16_t *)heap_caps_calloc(240 * 160, 2, MALLOC_CAP_SPIRAM);
  s_evict = (uint8_t *)heap_caps_calloc(1, EVICT_BYTES, MALLOC_CAP_SPIRAM);
  if (!rom || !fb || !s_evict) return false;
  uint32_t x = 1;
  for (uint32_t i = 0x200; i < ROM_BYTES; i++) {  // any signal will do
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rom[i] = (uint8_t)x;
  }
  if (!ARMJitInit()) return false;  // the core only runs translated code
  s_core = GBACoreCreate();
  if (!s_core) return false;
  mCoreConfigSetDefaultValue(&s_core->config, "idleOptimization", "ignore");
  if (!s_core->init(s_core)) return false;
  s_core->setVideoBuffer(s_core, fb, 240);
  if (!s_core->loadROM(s_core, VFileFromMemory(rom, ROM_BYTES))) return false;
  s_core->reset(s_core);
  s_cpu = (ARMCore *)s_core->cpu;
  s_gba = (GBA *)s_core->board;
  s_cpu->irqh.processEvents = on_events;
  s_cpu->irqh.bkpt32 = on_bkpt;
  guest_arm_mode(s_cpu);
  for (uint32_t i = 0; i < sizeof(GUEST) / 4; i++) guest_word(LOOP + i * 4, GUEST[i]);
  guest_word(AFTER, BKPT);
  guest_word(SAMPLE_END, BKPT);
  ARMBlockCacheFlush();

  // samples in RAM
  for (uint32_t i = 0; i < 0x40000 / 4; i++) s_gba->memory.wram[i] = i * 0x9E3779B1u;
  for (uint32_t i = 0; i < 0x1000; i += 4) guest_word(0x03004000 + i, i * 0x85EBCA77u);
  return true;
}

}  // namespace

int mixer_bench() {
  if (!start_core()) {
    printf("FAIL  start the mGBA core\n");
    return 1;
  }
  printf("info  host cycles per mixed sample:        translated    native  factor\n");
  int failed = 0;
  static const int32_t SLICES[] = {1000000, 500, 100};  // guest cycles between events
  static Result a, b;
  for (int32_t slice : SLICES) {
    s_slice = slice;
    for (const Case &c : CASES) {
      for (int cold = 0; cold < 2; cold++) {
        fflush(stdout);
        double i = time_it(c, cold, false, &a);
        double j = time_it(c, cold, true, &b);
        printf("info  event/%-7" PRId32 " %-12s %-5s %11.1f %8.1f %6.1fx  (events %" PRIu32 "/%" PRIu32 ")\n", slice, c.name,
               cold ? "cold" : "warm", i, j, i / j, a.events, b.events);
        bool ok = same(a, b);
        if (!ok) {
          printf("FAIL  same registers, flags, samples and guest cycles\n");
          failed++;
        }
      }
    }
  }
  if (!failed) printf("PASS  same registers, flags, samples and guest cycles in every case\n");
  return failed;
}
