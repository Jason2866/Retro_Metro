// The GBA core only runs games translated to RISC-V, which a desktop computer can't
// run. The preview has this in place of the core's arm_blockcache.c and arm_jit.c:
// the interpreter that the JIT's test uses as its reference.
#define __wrap_ARMRunLoop ARMBlockCacheRunLoop
#include "../../../SelfTest/gba_jit_sim/interpreter.c"

#include "arm/arm_blockcache.h"
#include "arm/arm_jit.h"

uint32_t g_arm_bc_wram_pages[144];  // no page is marked: there is no code to drop
bool g_arm_jit_stale;
struct ARMJitStats g_arm_jit_stats;

void ARMBlockCacheReset(struct ARMCore* cpu) {
	(void)cpu;
}
void ARMBlockCacheFlush(void) {}
void ARMBlockCacheReplaceWRAM(const void* ewram, const void* newEwram, const void* iwram, const void* newIwram) {
	(void)ewram, (void)newEwram, (void)iwram, (void)newIwram;
}
void ARMBlockCacheInvalidateWRAM(uint32_t bit) {
	(void)bit;
}
void ARMBlockCacheSyncPrefetch(struct ARMCore* cpu) {
	(void)cpu;  // the interpreter keeps it up to date
}

bool ARMJitInit(void) {
	return true;
}
void ARMJitDeinit(void) {}
