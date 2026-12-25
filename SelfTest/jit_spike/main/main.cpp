// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Feasibility spike for a GBA dynarec (see GBA_PERFORMANCE.md): can the
// ESP32-P4 run RISC-V code generated at run time in internal RAM, what does it
// take to make that code visible to the instruction fetch, and what does it
// cost? Prints one report and a verdict; README.md explains how to read it.

#include <inttypes.h>
#include <stdio.h>

#include <atomic>

#include "esp_attr.h"
#include "esp_chip_info.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jit_buffer.h"
#include "mixer_bench.h"
#include "rv_emit.h"

typedef uint32_t (*jit_fn)(uint32_t);

static const size_t BUF_BYTES = 16384;
static const uint32_t PATCHES = 20000;

static uint32_t *g_buf;
static int g_failed;

static jit_fn as_fn(const uint32_t *code) { return (jit_fn)(uintptr_t)code; }

static void check(const char *what, bool ok) {
  printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok) g_failed++;
}

// Announced first: if generated code traps, the last line names the test.
static void begin(const char *what) {
  printf("\n-- %s\n", what);
  fflush(stdout);
  vTaskDelay(pdMS_TO_TICKS(20));
}

// uint32_t f(uint32_t) { return value; }, for value < 2048. Two words.
static void emit_const(uint32_t *at, uint32_t value) {
  RvEmit e(at, 2);
  e.addi(A0, ZERO, (int32_t)value);
  e.ret();
}

// ---- 1. Generated code runs: straight line, call into C, loop ---------------------

static __attribute__((noinline)) uint32_t helper(uint32_t x) {
  __asm__ volatile("" ::: "memory");
  return x * 3 + 1;
}

// The reference for the loop, in internal RAM like the generated one.
static IRAM_ATTR __attribute__((noinline)) uint32_t xorshift_c(uint32_t n) {
  uint32_t x = 1;
  do {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
  } while (--n);
  return x;
}

static size_t emit_xorshift(uint32_t *at, size_t words) {
  RvEmit e(at, words);
  e.addi(A1, ZERO, 1);
  size_t top = e.words();
  e.slli(T0, A1, 13);
  e.xor_(A1, A1, T0);
  e.srli(T0, A1, 17);
  e.xor_(A1, A1, T0);
  e.slli(T0, A1, 5);
  e.xor_(A1, A1, T0);
  e.addi(A0, A0, -1);
  e.bnez_back(A0, top);
  e.addi(A0, A1, 0);
  e.ret();
  return e.overflow() ? 0 : e.bytes();
}

static void test_basic() {
  begin("generated code runs");

  RvEmit leaf(g_buf, 16);
  leaf.addi(A0, A0, 42);
  leaf.ret();
  check("publish", jit_publish(g_buf, leaf.bytes()));
  check("leaf: x + 42", as_fn(g_buf)(1000) == 1042);

  // return helper(x) + x, with a stack frame and a saved register
  RvEmit c(g_buf, 32);
  c.addi(SP, SP, -16);
  c.sw(RA, SP, 12);
  c.sw(S0, SP, 8);
  c.addi(S0, A0, 0);
  c.call((uint32_t)(uintptr_t)&helper);
  c.add(A0, A0, S0);
  c.lw(S0, SP, 8);
  c.lw(RA, SP, 12);
  c.addi(SP, SP, 16);
  c.ret();
  bool ok = !c.overflow() && jit_publish(g_buf, c.bytes());
  check("call into C in flash and back", ok && as_fn(g_buf)(7) == helper(7) + 7);

  size_t n = emit_xorshift(g_buf, 32);
  ok = n && jit_publish(g_buf, n);
  check("loop with a backward branch", ok && as_fn(g_buf)(1000) == xorshift_c(1000));
}

// ---- 2. What it takes: the same address, patched over and over --------------------
//
// Old and new code are both valid and differ in one word, so a missing sync
// returns an old value instead of trapping.

enum Sync { SYNC_NONE, SYNC_FENCE_I, SYNC_CACHE, SYNC_FULL };

static uint32_t stale_after(Sync how) {
  emit_const(g_buf, 2047);
  if (!jit_publish(g_buf, 8)) return UINT32_MAX;
  uint32_t stale = as_fn(g_buf)(0) != 2047;
  for (uint32_t i = 0; i < PATCHES; i++) {
    uint32_t want = i % 2047;
    bool ok = true;
    emit_const(g_buf, want);
    __asm__ volatile("" ::: "memory");
    if (how == SYNC_CACHE || how == SYNC_FULL) ok = jit_cache_sync(g_buf, 8);
    if (how == SYNC_FENCE_I || how == SYNC_FULL) jit_fence_i();
    if (!ok || as_fn(g_buf)(0) != want) stale++;
  }
  jit_publish(g_buf, 8);
  return stale;
}

static void test_coherence() {
  begin("patching code in place: stale results per sync method");
  static const struct {
    Sync how;
    const char *name;
  } METHODS[] = {{SYNC_NONE, "nothing"},
                 {SYNC_FENCE_I, "fence.i only"},
                 {SYNC_CACHE, "cache sync only"},
                 {SYNC_FULL, "cache sync + fence.i"}};
  uint32_t full = 0;
  for (const auto &m : METHODS) {
    uint32_t stale = stale_after(m.how);
    printf("info  %-22s %5" PRIu32 " / %" PRIu32 " stale\n", m.name, stale, PATCHES);
    if (m.how == SYNC_FULL) full = stale;
    vTaskDelay(1);
  }
  check("cache sync + fence.i is never stale", full == 0);
}

// ---- 3. A code cache: many blocks, one sync, then all of it reused ----------------

static void test_code_cache() {
  begin("code cache: fill, run, flush, refill");
  const size_t blocks = BUF_BYTES / 8;
  uint32_t wrong = 0;
  bool ok = true;
  for (uint32_t round = 0; round < 50; round++) {
    for (size_t b = 0; b < blocks; b++) emit_const(g_buf + b * 2, (b * 7 + round * 13) & 2047);
    ok &= jit_publish(g_buf, BUF_BYTES);
    for (size_t b = 0; b < blocks; b++) wrong += as_fn(g_buf + b * 2)(0) != ((b * 7 + round * 13) & 2047);
    vTaskDelay(1);
  }
  printf("info  %u blocks x 50 rounds, %" PRIu32 " wrong\n", (unsigned)blocks, wrong);
  check("every block returns its own value", ok && wrong == 0);
}

// ---- 4. Written on this core, run on the other ------------------------------------
//
// fence.i acts on its own hart only, so the core that runs the code needs one.

static std::atomic<uint32_t> g_request, g_reply;  // sequence numbers
static std::atomic<bool> g_remote_fence, g_remote_stop, g_remote_gone;
static volatile uint32_t g_remote_result;

static void remote_task(void *) {
  uint32_t seen = 0;
  while (!g_remote_stop.load(std::memory_order_acquire)) {
    uint32_t r = g_request.load(std::memory_order_acquire);
    if (r == seen) continue;
    seen = r;
    if (g_remote_fence.load(std::memory_order_relaxed)) jit_fence_i();
    g_remote_result = as_fn(g_buf)(0);
    g_reply.store(r, std::memory_order_release);
  }
  g_remote_gone.store(true, std::memory_order_release);
  vTaskDelete(nullptr);
}

static uint32_t stale_remote(bool fence, uint32_t *seq) {
  uint32_t stale = 0;
  g_remote_fence.store(fence, std::memory_order_relaxed);
  for (uint32_t i = 0; i < PATCHES; i++) {
    uint32_t want = i % 2047;
    emit_const(g_buf, want);
    bool ok = jit_cache_sync(g_buf, 8);
    g_request.store(++*seq, std::memory_order_release);
    while (g_reply.load(std::memory_order_acquire) != *seq) {}
    if (!ok || g_remote_result != want) stale++;
  }
  return stale;
}

static void test_other_core() {
  begin("written on core 0, run on core 1");
  if (xTaskCreatePinnedToCore(remote_task, "jit_remote", 4096, nullptr, 2, nullptr, 1) != pdPASS) {
    check("start the task on core 1", false);
    return;
  }
  uint32_t seq = 0;
  uint32_t without = stale_remote(false, &seq);
  uint32_t with = stale_remote(true, &seq);
  g_remote_stop.store(true, std::memory_order_release);
  while (!g_remote_gone.load(std::memory_order_acquire)) vTaskDelay(1);
  printf("info  no fence.i on core 1    %5" PRIu32 " / %" PRIu32 " stale\n", without, PATCHES);
  printf("info  fence.i on core 1       %5" PRIu32 " / %" PRIu32 " stale\n", with, PATCHES);
  check("cache sync + fence.i on the running core", with == 0);
}

// ---- 5. What it costs --------------------------------------------------------------

static void measure() {
  begin("cost (CPU cycles, best of 200)");
  static const size_t SIZES[] = {64, 256, 1024, 4096, BUF_BYTES};
  for (size_t bytes : SIZES) {
    uint32_t emit = UINT32_MAX, sync = UINT32_MAX;
    for (int r = 0; r < 200; r++) {
      uint32_t t0 = esp_cpu_get_cycle_count();
      for (size_t w = 0; w < bytes / 4; w += 2) emit_const(g_buf + w, (w + r) & 2047);
      uint32_t t1 = esp_cpu_get_cycle_count();
      jit_publish(g_buf, bytes);
      uint32_t t2 = esp_cpu_get_cycle_count();
      if (t1 - t0 < emit) emit = t1 - t0;
      if (t2 - t1 < sync) sync = t2 - t1;
    }
    printf("info  %5u bytes: write %6" PRIu32 ", publish %6" PRIu32 "\n", (unsigned)bytes, emit, sync);
  }

  uint32_t fence = UINT32_MAX, call = UINT32_MAX;
  emit_const(g_buf, 1);
  jit_publish(g_buf, 8);
  for (int r = 0; r < 200; r++) {
    uint32_t t0 = esp_cpu_get_cycle_count();
    jit_fence_i();
    uint32_t t1 = esp_cpu_get_cycle_count();
    as_fn(g_buf)(0);
    uint32_t t2 = esp_cpu_get_cycle_count();
    if (t1 - t0 < fence) fence = t1 - t0;
    if (t2 - t1 < call) call = t2 - t1;
  }
  printf("info  fence.i alone %" PRIu32 ", call + return %" PRIu32 "\n", fence, call);

  const uint32_t LOOPS = 100000;
  size_t n = emit_xorshift(g_buf, 32);
  jit_publish(g_buf, n);
  uint32_t jit = UINT32_MAX, ref = UINT32_MAX;
  bool same = true;
  for (int r = 0; r < 20; r++) {
    uint32_t t0 = esp_cpu_get_cycle_count();
    uint32_t a = as_fn(g_buf)(LOOPS);
    uint32_t t1 = esp_cpu_get_cycle_count();
    uint32_t b = xorshift_c(LOOPS);
    uint32_t t2 = esp_cpu_get_cycle_count();
    same &= a == b;
    if (t1 - t0 < jit) jit = t1 - t0;
    if (t2 - t1 < ref) ref = t2 - t1;
    vTaskDelay(1);
  }
  printf("info  8-instruction loop, cycles per pass: generated %.2f, compiled C %.2f\n",
         (double)jit / LOOPS, (double)ref / LOOPS);
  check("generated and compiled loop agree", same);
}

// ---- 6. A real GBA loop (mixer_bench.cpp) ------------------------------------------
//
// On core 1 with a 32 KB internal stack, like the firmware's game task.

static TaskHandle_t g_main_task;

static void mixer_task(void *) {
  g_failed += mixer_bench();
  xTaskNotifyGive(g_main_task);
  vTaskDelete(nullptr);
}

static void test_mixer() {
  g_main_task = xTaskGetCurrentTaskHandle();
  if (xTaskCreatePinnedToCore(mixer_task, "jit_mixer", 32768, nullptr, 5, nullptr, 1) != pdPASS) {
    check("start the mixer task", false);
    return;
  }
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

extern "C" void app_main() {
  vTaskDelay(pdMS_TO_TICKS(1500));  // time for a serial monitor to attach
  esp_chip_info_t chip;
  esp_chip_info(&chip);
  printf("\n==== JIT spike: generated RISC-V code in internal RAM ====\n");
  printf("ESP32-P4 rev %u.%u, %" PRIu32 " MHz, core %d\n", chip.revision / 100, chip.revision % 100,
         esp_rom_get_cpu_ticks_per_us(), (int)xPortGetCoreID());
  // For counting, DMA leaves out LP RAM; it can't be asked for when allocating.
  const uint32_t caps = MALLOC_CAP_EXEC | MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
  printf("executable internal heap: %u free, largest block %u\n", (unsigned)heap_caps_get_free_size(caps),
         (unsigned)heap_caps_get_largest_free_block(caps));

  g_buf = jit_buffer_alloc(BUF_BYTES);
  check("allocate an executable buffer", g_buf != nullptr);
  if (g_buf) {
    printf("buffer: %u bytes at %p\n", (unsigned)BUF_BYTES, (void *)g_buf);
    test_basic();
    // The rest patches and times what test_basic() just proved to run.
    if (!g_failed) {
      test_coherence();
      test_code_cache();
      test_other_core();
      measure();
    }
    if (!g_failed) {
      begin("GBA mixer loop: the JIT's code against the one by hand");
      test_mixer();
    }
    jit_buffer_free(g_buf);
  }
  printf("\n==== %s (%d failed) ====\n", g_failed ? "NOT FEASIBLE AS TESTED" : "FEASIBLE", g_failed);
}
