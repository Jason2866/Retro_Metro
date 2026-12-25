// What the JIT has to match: runs games instruction by instruction. The firmware
// has no such loop. This one is linked in place of the core's ARMRunLoop() (run.py,
// --wrap) and shares the instructions' handlers with it, isa-arm.c and isa-thumb.c.
#include <mgba/internal/arm/arm.h>
#include <mgba/internal/arm/isa-arm.h>
#include <mgba/internal/arm/isa-inlines.h>
#include <mgba/internal/arm/isa-thumb.h>

extern uint32_t g_rom_cache_pc_lo, g_rom_cache_pc_hi, g_rom_cache_check_mask;

static bool condition_met(const struct ARMCore* cpu, uint32_t condition) {
	bool n = cpu->cpsr.n, z = cpu->cpsr.z, c = cpu->cpsr.c, v = cpu->cpsr.v;
	switch (condition) {
		case 0: return z;
		case 1: return !z;
		case 2: return c;
		case 3: return !c;
		case 4: return n;
		case 5: return !n;
		case 6: return v;
		case 7: return !v;
		case 8: return c && !z;
		case 9: return !c || z;
		case 10: return n == v;
		case 11: return n != v;
		case 12: return !z && n == v;
		case 13: return z || n != v;
		case 14: return true;
		default: return false;
	}
}

static void step(struct ARMCore* cpu) {
	bool thumb = cpu->executionMode == MODE_THUMB;
	uint32_t width = thumb ? WORD_SIZE_THUMB : WORD_SIZE_ARM;
	uint32_t opcode = cpu->prefetch[0];
	cpu->prefetch[0] = cpu->prefetch[1];
	cpu->gprs[ARM_PC] += width;
	uint32_t pc = cpu->gprs[ARM_PC];
	if (g_rom_cache_check_mask) {
		if (pc < g_rom_cache_pc_lo || pc >= g_rom_cache_pc_hi) cpu->memory.setActiveRegion(cpu, pc, true);
		if (!cpu->memory.activeMask) {
			// Only the prefetch is beyond the ROM, not this instruction
			cpu->memory.setActiveRegion(cpu, pc - 2 * width, false);
			if (!cpu->memory.activeMask) return;
		}
	}
	if (thumb) {
		LOAD_16(cpu->prefetch[1], pc & cpu->memory.activeMask, cpu->memory.activeRegion);
		_thumbTable[opcode >> 6](cpu, opcode);
		return;
	}
	LOAD_32(cpu->prefetch[1], pc & cpu->memory.activeMask, cpu->memory.activeRegion);
	if (condition_met(cpu, opcode >> 28)) {
		_armTable[((opcode >> 16) & 0xFF0) | ((opcode >> 4) & 0x00F)](cpu, opcode);
	} else {
		cpu->cycles += ARM_PREFETCH_CYCLES;
	}
}

void __wrap_ARMRunLoop(struct ARMCore* cpu) {
	while (cpu->cycles < cpu->nextEvent) step(cpu);
	cpu->irqh.processEvents(cpu);
}
