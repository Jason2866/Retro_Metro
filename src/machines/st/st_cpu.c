// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The ST's 68000: Musashi (core/VENDORED.md), all in this one file, so that the
// compiler can put the memory accesses into the instructions, and no name of it
// meets the Genesis core's older copy.

#include <stdlib.h>
#include <string.h>

#include "machines/st/st.h"
#include "machines/st/st_hard.h"

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"

#include "machines/st/core/st_prefix.h"

uint16_t* st_ram;
uint32_t st_ram_size;
uint16_t* st_rom;
uint32_t st_rom_base, st_rom_size;

// ---- Memory -------------------------------------------------------------------------

static void bus_error(unsigned address, bool write);
static void address_error(unsigned address, bool write);
static unsigned next_pc(void);
static void overwritten(void);
static unsigned cartridge(unsigned a);

#define SLOW __attribute__((noinline, cold))

// macOS's setjmp also saves the signal mask, which takes longer than a line of the picture
#ifdef __APPLE__
#define SET_JUMP _setjmp
#define LONG_JUMP _longjmp
#else
#define SET_JUMP setjmp
#define LONG_JUMP longjmp
#endif

// Anything but RAM and ROM
static SLOW unsigned read_other(unsigned a, bool word) {
	uint32_t v;
	if (word && (a & 1)) address_error(a, false);
	if (a >= 0xff8000) {
		if (!st_io_read(a, word, &v)) bus_error(a, false);
		return v;
	}
	// Up to 4 MB the memory controller answers, and the cartridge port always does
	if (a >= 0x400000 && !(a >= 0xfa0000 && a < 0xfc0000)) bus_error(a, false);
	if (a >= 0xfa0000 && a < 0xfc0000) return word ? cartridge(a) : cartridge(a & ~1u) >> (a & 1 ? 0 : 8) & 0xff;
	return word ? 0xffff : 0xff;
}

// Pictures with more than 16 colors change them with instructions that write
// several words. Each takes the memory for 4 cycles, and the core counts them
// for the whole instruction. This is for the one that is being written, from
// the instruction's last place for an access (st_cpu_access).
static int g_access_shift;
static int movem_shift(unsigned a, bool word);

static SLOW void write_other(unsigned a, bool word, unsigned v) {
	if (word && (a & 1)) address_error(a, true);
	if (a >= 0xff8000) {
		const int before = g_access_shift;
		g_access_shift += movem_shift(a, word);
		const bool there = st_io_write(a, word, v);
		g_access_shift = before;
		if (!there) {
			g_access_shift = 0;
			bus_error(a, true);
		}
	} else if (a >= 0x400000) {
		bus_error(a, true);
	}
}

static inline unsigned m68k_read_memory_16(unsigned a) {
	if (a & 1) return read_other(a, true);
	if (a < st_ram_size) return st_ram[a >> 1];
	if (a - st_rom_base < st_rom_size) return st_rom[(a - st_rom_base) >> 1];
	return read_other(a, true);
}

static inline unsigned m68k_read_memory_8(unsigned a) {
	if (a < st_ram_size) return ((const uint8_t*)st_ram)[a ^ 1];
	if (a - st_rom_base < st_rom_size) return ((const uint8_t*)st_rom)[(a - st_rom_base) ^ 1];
	return read_other(a, false);
}

static inline unsigned m68k_read_memory_32(unsigned a) {
	const unsigned high = m68k_read_memory_16(a);
	return high << 16 | m68k_read_memory_16((a + 2) & 0xffffff);
}

// The first 8 bytes show the ROM's (the reset vector) and can't be written.
static inline void m68k_write_memory_16(unsigned a, unsigned v) {
	if (a < st_ram_size && !(a & 1)) {
		if (__builtin_expect(a == next_pc(), 0)) overwritten();
		if (a >= 8) st_ram[a >> 1] = (uint16_t)v;
	} else {
		write_other(a, true, v & 0xffff);
	}
}

static inline void m68k_write_memory_8(unsigned a, unsigned v) {
	if (a < st_ram_size) {
		if (__builtin_expect((a & ~1u) == next_pc(), 0)) overwritten();
		if (a >= 8) ((uint8_t*)st_ram)[a ^ 1] = (uint8_t)v;
	} else {
		write_other(a, false, v & 0xff);
	}
}

static SLOW void write_other_32(unsigned a, unsigned v) {
	g_access_shift = -4;
	m68k_write_memory_16(a, v >> 16);
	g_access_shift = 0;
	m68k_write_memory_16((a + 2) & 0xffffff, v & 0xffff);
}

static inline void m68k_write_memory_32(unsigned a, unsigned v) {
	if (__builtin_expect(a >= 0xff8000, 0)) return write_other_32(a, v);
	m68k_write_memory_16(a, v >> 16);
	m68k_write_memory_16((a + 2) & 0xffffff, v & 0xffff);
}

// ---- The core -----------------------------------------------------------------------

// Musashi's own tables take 320 KB, more than the board's cache has. Here an
// opcode's number leads to its line in a small table, where both the function
// and the cycles are. m68ki_cycles is left for exceptions, which are rare.
typedef struct {
	void (*handler)(void);
	uint16_t cycles;
	uint8_t idle;  // IDLE_FIRST, IDLE_LAST
} instruction_t;
static instruction_t* g_instructions;
static uint16_t* g_number;  // of every opcode

static unsigned char (*m68ki_cycles)[0x10000];
static void (**m68ki_instruction_jump_table)(void);  // never set: only m68k_execute() uses it, which nothing calls
static void m68ki_build_opcode_table(void);

#include "machines/st/core/m68kcpu.inc"

static unsigned cartridge(unsigned a) {
	return st_hard_cartridge(a, REG_PC, REG_A[7]);
}

// MOVEM's registers come one after the other, from the end of the cycles that
// it takes without any. The core adds theirs when all are written.
static int movem_shift(unsigned a, bool word) {
	static unsigned pc, next;
	static int cycles, count;
	if ((REG_IR & 0xfb80) != 0x4880 || !word) return 0;
	if (pc != REG_PPC || cycles != GET_CYCLES() || next != a) count = 0;
	pc = REG_PPC;
	cycles = GET_CYCLES();
	next = a + 2;
	return 4 + 4 * count++ - g_access_shift;
}

uint32_t st_cpu_d0(void) {
	return REG_D[0];
}

// The other trace bit, which branches look at, is the 68020's
#undef m68ki_trace_t0
#define m68ki_trace_t0()
#include "machines/st/core/m68kops.inc"

#define INSTRUCTIONS (sizeof(OPCODES) / sizeof(OPCODES[0]))

// Where an instruction of 6, 10, 14... cycles doesn't use the memory for 2 of
// them. Two that follow each other share the wait if the first has them at its
// end and the second at its beginning: LSL.W #2,D1 and MOVE.W (A0,D1.W),D0
// take 10 + 14 cycles and not 12 + 16. Pictures that change the colors all along
// a line count on it.
enum { IDLE_FIRST = 1, IDLE_LAST = 2 };

static uint8_t idle_of(unsigned op) {
	const unsigned group = op >> 12, mode = op >> 3 & 7, size = op >> 6 & 7;
	const bool indexed = mode == 6 || (mode == 7 && (op & 7) == 3);
	const bool first = indexed || mode == 4;  // computes the address before it reads
	switch (group) {
		case 0:
			if ((op & 0xf1f8) == 0x0100 || (op & 0xfff8) == 0x0800) return IDLE_LAST;  // BTST Dn
			return (op & 0xfff8) == 0x0c80 ? IDLE_LAST : 0;                            // CMPI.L Dn
		case 1:
		case 2:
		case 3: return first || (mode < 2 && size == 6) ? IDLE_FIRST : 0;  // MOVE
		case 4:
			if ((op & 0xff80) == 0x4e80) return IDLE_FIRST;                                      // JSR, JMP
			if ((op & 0xf9f8) == 0x4080) return IDLE_LAST;  // NEGX.L, CLR.L, NEG.L, NOT.L Dn
			return first && size < 3 && (op & 0xf00) != 0x800 && (op & 0xf00) != 0xc00 ? IDLE_FIRST : 0;
		case 5:
			if (mode == 1 && (size & 3) == 3) return IDLE_FIRST;  // DBcc
			if (mode == 0 && (size & 3) == 3) return IDLE_LAST;  // Scc Dn that is true
			return first ? IDLE_FIRST : 0;
		case 6: return IDLE_FIRST;
		case 14: return (size & 3) != 3 ? IDLE_LAST : first ? IDLE_FIRST : 0;
		case 8:
		case 12:
			if ((size & 3) == 3) return group == 12 && !first ? IDLE_LAST : 0;  // MULU, MULS; not DIVU, DIVS
			if (group == 12 && ((op & 0x1f0) == 0x140 || (op & 0x1f8) == 0x188)) return IDLE_LAST;  // EXG
			break;
		case 9:
		case 11:
		case 13: break;
		default: return 0;
	}
	if (first) return IDLE_FIRST;
	if (group == 11) return size == 2 || size == 3 || size == 7 ? IDLE_LAST : 0;  // CMP.L, CMPA
	// The core has 6 and 14 cycles for sums with a register or a number, but the
	// 68000 takes 8 and 16
	if (mode < 2 || (op & 0x3f) == 0x3c) return 0;
	return size == 2 || size == 7 ? IDLE_LAST : 0;  // the 32 bit sum
}

static void m68ki_build_opcode_table(void) {
	g_instructions[0] = (instruction_t){m68k_op_illegal, 4, 0};
	memset(g_number, 0, 0x10000 * sizeof(*g_number));
	memset(m68ki_cycles, 4, 0x10000);
	for (size_t i = 0; i < INSTRUCTIONS; i++) {
		const opcode_t* o = &OPCODES[i];
		g_instructions[i + 1] = (instruction_t){o->handler, o->cycles, idle_of(o->match)};
		const unsigned open = ~o->mask & 0xffff;
		unsigned bits = open;
		for (;;) {  // every value of the bits that the mask leaves open
			g_number[o->match | bits] = (uint16_t)(i + 1);
			m68ki_cycles[0][o->match | bits] = o->cycles;
			if (!bits) break;
			bits = (bits - 1) & open;
		}
	}
}

// Musashi has the 68010's bus error only. The 68000's frame is shorter, and the
// instruction isn't undone. TOS finds out what hardware there is this way.
static SLOW void access_error(unsigned address, bool write, unsigned vector, unsigned function) {
	if (CPU_RUN_MODE == RUN_MODE_BERR_AERR_RESET_WSF) {  // while writing the frame: the CPU stops
		CPU_STOPPED = STOP_LEVEL_HALT;
		SET_CYCLES(0);
		LONG_JUMP(m68ki_bus_error_jmp_buf, 1);
	}
	CPU_RUN_MODE = RUN_MODE_BERR_AERR_RESET_WSF;
	m68ki_aerr_address = address;
	m68ki_aerr_write_mode = write ? MODE_WRITE : MODE_READ;
	m68ki_aerr_fc = FLAG_S | function;
	const uint sr = m68ki_init_exception();
	m68ki_stack_frame_buserr(sr);
	m68ki_jump_vector(vector);
	CPU_RUN_MODE = RUN_MODE_NORMAL;
	USE_CYCLES(CYC_EXCEPTION[vector]);
	LONG_JUMP(m68ki_bus_error_jmp_buf, 1);
}

static SLOW void bus_error(unsigned address, bool write) {
	access_error(address, write, EXCEPTION_BUS_ERROR, FUNCTION_CODE_USER_DATA);
}

// Words are at even addresses only. Some copy protections do it on purpose.
static SLOW void address_error(unsigned address, bool write) {
	access_error(address, write, EXCEPTION_ADDRESS_ERROR, FUNCTION_CODE_USER_DATA);
}

// A jump to an odd address. The 68000 fetches from there while it still executes
// the jump, so the error is the jump's: it comes before a trace exception and has
// the jump's place. Rob Northen's protection jumps there while it traces itself.
static SLOW void odd_jump(void) {
	const unsigned to = REG_PC;
	REG_PC = REG_PPC + 2;
	access_error(to, false, EXCEPTION_ADDRESS_ERROR, FUNCTION_CODE_USER_PROGRAM);
}

static inline unsigned next_pc(void) {
	return REG_PC;
}

// The 68000 has already fetched the next instruction when this one writes. Who
// overwrites it still gets the old one, which copy protections use to find
// debuggers. st_cpu_run() is left, so that it needn't look for this every time.
static struct {
	unsigned pc;  // 1: none
	uint16_t opcode;
} g_fetched = {1, 0};

static SLOW void overwritten(void) {
	if (g_fetched.pc == REG_PC) return;  // the second half of the word
	g_fetched.pc = REG_PC;
	g_fetched.opcode = st_ram[REG_PC >> 1];
	st_cpu_cut();
}

// The last instruction, if it ended with idle cycles
static struct {
	unsigned pc;  // what follows it; 1: none
	int left;  // GET_CYCLES() there
} g_idle = {1, 0};

static inline bool shares_wait(const instruction_t* i, int before) {
	return (i->idle & IDLE_FIRST) && g_idle.pc == REG_PPC && g_idle.left == before;
}

// The ST lets the CPU at the memory every 4 cycles: what is left is always a
// multiple of that, and an instruction of 6 or 10 cycles takes 8 or 12.
static int wait_for_memory(const instruction_t* i, int before, int left) {
	left &= ~3;
	if (shares_wait(i, before)) left += 4;
	if (i->idle & IDLE_LAST) {
		g_idle.pc = REG_PC;
		g_idle.left = left;
	}
	return left;
}

static inline void execute(unsigned opcode) {
	REG_IR = opcode;
	const instruction_t* i = &g_instructions[g_number[opcode]];
	const int before = GET_CYCLES();
	i->handler();
	int left = GET_CYCLES() - (int)i->cycles;
	if (left & 3) left = wait_for_memory(i, before, left);
	SET_CYCLES(left);
}

static inline void step(void) {
	const unsigned pc = REG_PC, a = ADDRESS_68K(pc);
	if (__builtin_expect(a & 1, 0)) odd_jump();
	REG_PPC = pc;
	REG_PC = pc + 2;
	execute(__builtin_expect(a < st_ram_size, 1) ? st_ram[a >> 1] : m68k_read_memory_16(a));
}

// An exception after every instruction, for debuggers, and for copy protections
// that decrypt themselves this way
static SLOW void step_traced(void) {
	m68ki_tracing = FLAG_T1;
	step();
	if (REG_PC & 1) odd_jump();
	m68ki_exception_if_trace();  // not after one that raised an exception itself
	m68ki_tracing = 0;
}

bool st_cpu_init(void) {
	g_instructions = malloc((INSTRUCTIONS + 1) * sizeof(*g_instructions));
	g_number = malloc(0x10000 * sizeof(*g_number));
	m68ki_cycles = malloc(0x10000);
	if (!g_instructions || !g_number || !m68ki_cycles) return st_cpu_free(), false;
	m68ki_build_opcode_table();
	m68k_set_cpu_type(M68K_CPU_TYPE_68000);
	return true;
}

void st_cpu_free(void) {
	free(g_instructions);
	free(g_number);
	free(m68ki_cycles);
	g_instructions = NULL;
	g_number = NULL;
	m68ki_cycles = NULL;
}

void st_cpu_reset(void) {
	m68k_pulse_reset();
	g_fetched.pc = 1;
	g_idle.pc = 1;
	RESET_CYCLES = 0;
}

int st_cpu_run(int cycles) {
	SET_CYCLES(cycles);
	m68ki_initial_cycles = cycles;
	// A bus error comes back here
	(void)SET_JUMP(m68ki_bus_error_jmp_buf);
	if (GET_CYCLES() > 0) {
		if (REG_PC & 1) odd_jump();
		m68ki_check_interrupts();
	}
	g_idle.left = GET_CYCLES();
	if (CPU_STOPPED) {
		if (GET_CYCLES() > 0) SET_CYCLES(0);
	} else {
		if (g_fetched.pc != 1 && GET_CYCLES() > 0) {
			const bool next = g_fetched.pc == REG_PC;  // no interrupt came between
			g_fetched.pc = 1;
			if (next) {
				REG_PPC = REG_PC;
				REG_PC += 2;
				execute(g_fetched.opcode);
			}
		}
		while (GET_CYCLES() > 0) {
			if (__builtin_expect(FLAG_T1 != 0, 0)) step_traced();
			else step();
		}
	}
	if (g_idle.left != GET_CYCLES()) g_idle.pc = 1;  // not the last one
	return m68ki_initial_cycles - GET_CYCLES();
}

void st_cpu_done(void) {
	m68ki_initial_cycles = 0;
	SET_CYCLES(0);
}

int st_cpu_elapsed(void) {
	return m68ki_initial_cycles - GET_CYCLES();
}

int st_cpu_access(void) {
	const instruction_t* i = &g_instructions[g_number[REG_IR]];
	int all = (int)(i->cycles + 3) & ~3;
	if ((i->cycles & 3) && shares_wait(i, GET_CYCLES())) all -= 4;
	return st_cpu_elapsed() + (all > 4 ? all - 4 : 0) + g_access_shift;
}

void st_cpu_use(int cycles) {
	USE_CYCLES(cycles);
}

void st_cpu_cut(void) {
	const int left = GET_CYCLES();
	if (left <= 0) return;
	m68ki_initial_cycles -= left;
	SET_CYCLES(0);
}

void st_cpu_irq(unsigned level) {
	CPU_INT_LEVEL = level << 8;
}

// g_fetched is kept in two fields that this core doesn't use. They hold other
// values in older states, so this marks it.
#define FETCHED_MARK 0x5afe0000u

bool st_cpu_context_usable(const void* data) {
	m68ki_cpu_core c;
	memcpy(&c, data, sizeof(c));
	return (c.s_flag == 0 || c.s_flag == SFLAG_SET) && c.m_flag == 0;  // the stack pointers' index
}

size_t st_cpu_context(void* data, bool load) {
	if (data && load) {
		const m68ki_cpu_core now = m68ki_cpu;
		memcpy(&m68ki_cpu, data, sizeof(m68ki_cpu));
		m68ki_cpu.cyc_instruction = now.cyc_instruction;  // the pointers are this run's
		m68ki_cpu.cyc_exception = now.cyc_exception;
		const bool fetched = (CPU_PREF_DATA & 0xffff0000u) == FETCHED_MARK;
		g_fetched.pc = fetched ? CPU_PREF_ADDR : 1;
		g_fetched.opcode = (uint16_t)CPU_PREF_DATA;
		g_idle.pc = 1;
	} else if (data) {
		CPU_PREF_ADDR = g_fetched.pc;
		CPU_PREF_DATA = g_fetched.pc == 1 ? 0 : FETCHED_MARK | g_fetched.opcode;
		memcpy(data, &m68ki_cpu, sizeof(m68ki_cpu));
	}
	return sizeof(m68ki_cpu);
}
