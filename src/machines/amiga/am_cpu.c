// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// The Amiga's 68000: the Atari ST's Musashi (../st/core) and its loop (../st/st_cpu.c)
// with the Amiga's memory.

#include <stdlib.h>
#include <string.h>

#include "machines/amiga/am.h"

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"

#include "machines/amiga/am_prefix.h"

uint16_t *am_chip, *am_slow, *am_rom;
uint32_t am_chip_size;  // what the CPU sees of it at 0: nothing while the ROM is there
uint32_t am_slow_size;
uint16_t* am_fast;
uint32_t am_fast_base, am_fast_size;

static void address_error(unsigned address, bool write);
static unsigned next_pc(void);
static void overwritten(unsigned short now);

#define SLOW __attribute__((noinline, cold))

#ifdef __APPLE__
#define SET_JUMP _setjmp
#define LONG_JUMP _longjmp
#else
#define SET_JUMP setjmp
#define LONG_JUMP longjmp
#endif

// ---- Memory -------------------------------------------------------------------------

// The fast RAM is here and not with the others below, so that games without it, nearly
// all, don't pay for it in every instruction.
// Nothing on the Amiga answers with a bus error
static __attribute__((noinline)) unsigned read_other(unsigned a, bool word) {
	if (word && (a & 1)) address_error(a, false);
	const unsigned f = a - am_fast_base;
	if (f < am_fast_size) return word ? am_fast[f >> 1] : ((const uint8_t*)am_fast)[f ^ 1];
	return am_io_read(a, word);
}

static __attribute__((noinline)) void write_other(unsigned a, bool word, unsigned v) {
	if (word && (a & 1)) address_error(a, true);
	const unsigned f = a - am_fast_base;
	if (f < am_fast_size) {
		if (word) {
			if (__builtin_expect(a == next_pc(), 0)) overwritten(am_fast[f >> 1]);
			am_fast[f >> 1] = (uint16_t)v;
		} else {
			((uint8_t*)am_fast)[f ^ 1] = (uint8_t)v;
		}
		return;
	}
	am_io_write(a, word, v);
}

static inline unsigned m68k_read_memory_16(unsigned a) {
	if (a & 1) return read_other(a, true);
	if (a < am_chip_size) return am_chip[a >> 1];
	if (a >= 0xf80000) return am_rom[(a & 0x7ffff) >> 1];
	if (a - 0xc00000 < am_slow_size) return am_slow[(a - 0xc00000) >> 1];
	return read_other(a, true);
}

static inline unsigned m68k_read_memory_8(unsigned a) {
	if (a < am_chip_size) return ((const uint8_t*)am_chip)[a ^ 1];
	if (a >= 0xf80000) return ((const uint8_t*)am_rom)[(a & 0x7ffff) ^ 1];
	if (a - 0xc00000 < am_slow_size) return ((const uint8_t*)am_slow)[(a - 0xc00000) ^ 1];
	return read_other(a, false);
}

static inline unsigned m68k_read_memory_32(unsigned a) {
	const unsigned high = m68k_read_memory_16(a);
	return high << 16 | m68k_read_memory_16((a + 2) & 0xffffff);
}

static inline void m68k_write_memory_16(unsigned a, unsigned v) {
	if (a & 1) {
		write_other(a, true, v & 0xffff);
	} else if (a < am_chip_size) {
		if (__builtin_expect(a == next_pc(), 0)) overwritten(am_chip[a >> 1]);
		am_chip[a >> 1] = (uint16_t)v;
	} else if (a - 0xc00000 < am_slow_size) {
		if (__builtin_expect(a == next_pc(), 0)) overwritten(am_slow[(a - 0xc00000) >> 1]);
		am_slow[(a - 0xc00000) >> 1] = (uint16_t)v;
	} else {
		write_other(a, true, v & 0xffff);
	}
}

static inline void m68k_write_memory_8(unsigned a, unsigned v) {
	if (a < am_chip_size) ((uint8_t*)am_chip)[a ^ 1] = (uint8_t)v;
	else if (a - 0xc00000 < am_slow_size) ((uint8_t*)am_slow)[(a - 0xc00000) ^ 1] = (uint8_t)v;
	else write_other(a, false, v & 0xff);
}

static inline void m68k_write_memory_32(unsigned a, unsigned v) {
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

// Games wait for the next picture in a loop like TST.W flag; BEQ back, or for a button with BTST. While the
// CPU runs, nothing else changes the memory, and no interrupt comes: once round
// means round until the run ends. All whole rounds but the last are skipped here,
// with what they take, so that everything after them is as it would have been.
// Returns the cycles of a round that begins at pc, or 0 if it isn't such a loop.
static inline bool in_ram(unsigned a) {
	return a < am_chip_size || a - 0xc00000 < am_slow_size || a - am_fast_base < am_fast_size;
}

// The mouse button and the joystick's, whether the blitter is busy, and the right
// button: they change between runs only, too
static inline bool is_status(unsigned a) {
	return a == 0xbfe001 || a == 0xdff002 || a == 0xdff016;
}

// The line that the beam is in, without the place in it. An instruction that goes
// beyond the end of a line already sees the next one: one more round is left for it.
static inline bool is_beam(unsigned a, unsigned size) {
	return (a == 0xdff004 && size < 2) || (size == 0 && (a == 0xdff005 || a == 0xdff006));
}
static bool g_beam_loop;

static int waiting_loop(const unsigned start) {
	unsigned pc = start;
	g_beam_loop = false;
	bool zero = false;
	int cycles = 0;
	for (int i = 0; i < 6; i++) {
		if (!in_ram(pc) || !in_ram(pc + 10)) return 0;
		const unsigned op = m68k_read_memory_16(pc);
		pc += 2;
		if ((op & 0xfe00) == 0x6600 || (op & 0xff00) == 0x6000) {  // BNE, BEQ, BRA
			const bool far = !(op & 0xff);
			const int by = far ? (int16_t)m68k_read_memory_16(pc) : (int8_t)op;
			if (by & 1) return 0;
			if ((op >> 8) == 0x60 || zero == (op >> 8 & 1)) {
				cycles += 12;
				pc += (unsigned)by;
				if (pc == start) return cycles;
			} else {
				cycles += far ? 12 : 8;
				if (far) pc += 2;
			}
			continue;
		}
		if (op == 0x0839 || (op & 0xfff8) == 0x0828) {  // BTST #n,address and #n,d(An)
			const unsigned bit = m68k_read_memory_16(pc) & 7;
			unsigned a = m68k_read_memory_16(pc + 2);
			pc += 4;
			if (op == 0x0839) a = a << 16 | m68k_read_memory_16(pc), pc += 2;
			else a = REG_A[op & 7] + (unsigned)(int16_t)a;
			a &= 0xffffff;
			if (is_beam(a, 0)) g_beam_loop = true;
			else if (!in_ram(a) && !is_status(a)) return 0;
			zero = !(m68k_read_memory_8(a) >> bit & 1);
			cycles += (m68ki_cycles[0][op] + 3) & ~3;
			continue;
		}
		const unsigned size = op >> 6 & 3;  // TST and CMPI with an address
		const bool relative = (op & 0x38) == 0x28;  // to an address register
		const unsigned kind = op & (relative ? 0xff38 : 0xff3e);
		const bool compare = kind == 0x0c38 || kind == 0x0c28;
		if (size == 3 || (!compare && kind != 0x4a38 && kind != 0x4a28)) return 0;
		unsigned want = 0;
		if (compare) {
			if (size == 2) return 0;
			want = m68k_read_memory_16(pc) & (size ? 0xffff : 0xff);
			pc += 2;
		}
		unsigned a = m68k_read_memory_16(pc);
		pc += 2;
		if (relative) a = (REG_A[op & 7] + (unsigned)(int16_t)a) & 0xffffff;
		else if (op & 1) a = (a << 16 | m68k_read_memory_16(pc)) & 0xffffff, pc += 2;
		else a = (unsigned)(int16_t)a & 0xffffff;
		if (is_beam(a, size)) g_beam_loop = true;
		else if (!in_ram(a) || (size && (a & 1)) || (size == 2 && !in_ram(a + 2))) return 0;
		zero = (size == 0   ? m68k_read_memory_8(a)
		        : size == 1 ? m68k_read_memory_16(a)
		                    : m68k_read_memory_32(a)) == want;
		cycles += (m68ki_cycles[0][op] + 3) & ~3;
	}
	return 0;
}

static void after_tst(void) {
	const unsigned next = ADDRESS_68K(REG_PC), start = ADDRESS_68K(REG_PPC);
	const int left = GET_CYCLES();
	if (!in_ram(next) || (m68k_read_memory_16(next) & 0xfe00) != 0x6600 || (left & 3) || left < 64 || FLAG_T1) return;
	const int round = waiting_loop(start);
	if (round) SET_CYCLES(left - ((left - 1) / round - (g_beam_loop && left > round)) * round);
}

#define WAITING(name) \
	static void name##_waiting(void) { \
		name(); \
		after_tst(); \
	}
WAITING(m68k_op_tst_8_aw)
WAITING(m68k_op_tst_8_al)
WAITING(m68k_op_tst_16_aw)
WAITING(m68k_op_tst_16_al)
WAITING(m68k_op_tst_32_aw)
WAITING(m68k_op_tst_32_al)
WAITING(m68k_op_tst_8_di)
WAITING(m68k_op_tst_16_di)
WAITING(m68k_op_tst_32_di)
WAITING(m68k_op_cmpi_8_al)
WAITING(m68k_op_cmpi_8_di)
WAITING(m68k_op_btst_8_s_al)
WAITING(m68k_op_btst_8_s_di)

// Loops that count: DBRA to itself, and the wait for the disk with a time limit,
// MOVE.W status,Dn; BTST #n,Dn; DBNE back. A round takes as long as the one before
// the last, since two can share idle cycles: so they are skipped in pairs.
static struct {
	unsigned pc;  // of the last DBcc; 1: none in this run
	int left;
	int rounds[4];  // what the last ones took
} g_count = {1, 0, {0}};

static void after_count(void) {
	const unsigned at = REG_PPC, to = REG_PC;
	if (to - at == 4) return;  // it is over
	const int left = GET_CYCLES();
	int* const took = g_count.rounds;
	if (g_count.pc != at) memset(took, 0, sizeof(g_count.rounds));
	else memmove(took + 1, took, 3 * sizeof(*took)), took[0] = g_count.left - left;
	g_count.pc = at;
	g_count.left = left;
	if (left < 128 || !took[3] || took[0] != took[2] || took[1] != took[3] || FLAG_T1) return;
	if (to != at) {
		const unsigned a = ADDRESS_68K(to);
		if (at - to != 8 || !in_ram(a) || !in_ram(a + 8)) return;
		const unsigned op = m68k_read_memory_16(a);
		if ((op & 0xf1f8) != 0x3028 || m68k_read_memory_16(a + 4) != (0x0800 | (op >> 9 & 7))) return;
		const unsigned from = (REG_A[op & 7] + (unsigned)(int16_t)m68k_read_memory_16(a + 2)) & 0xffffff;
		if (from != 0xdff01e || (op >> 9 & 7) == (REG_IR & 7)) return;
	}
	uint* const count = &REG_D[REG_IR & 7];
	const int pair = took[0] + took[1];
	int pairs = (left - 64) / pair;
	if (pairs > (int)(*count & 0xffff) / 2) pairs = (int)(*count & 0xffff) / 2;
	*count -= (uint)pairs * 2;
	SET_CYCLES(left - pairs * pair);
	g_count.left = left - pairs * pair;
}

#define COUNTING(name) \
	static void name##_counting(void) { \
		name(); \
		after_count(); \
	}
COUNTING(m68k_op_dbf_16)
COUNTING(m68k_op_dbne_16)

static void (*handler_of(const opcode_t* o))(void) {
	switch (o->match) {
		case 0x4a38: return m68k_op_tst_8_aw_waiting;
		case 0x4a39: return m68k_op_tst_8_al_waiting;
		case 0x4a78: return m68k_op_tst_16_aw_waiting;
		case 0x4a79: return m68k_op_tst_16_al_waiting;
		case 0x4ab8: return m68k_op_tst_32_aw_waiting;
		case 0x4ab9: return m68k_op_tst_32_al_waiting;
		case 0x4a28: return m68k_op_tst_8_di_waiting;
		case 0x4a68: return m68k_op_tst_16_di_waiting;
		case 0x4aa8: return m68k_op_tst_32_di_waiting;
		case 0x0c39: return m68k_op_cmpi_8_al_waiting;
		case 0x0c28: return m68k_op_cmpi_8_di_waiting;
		case 0x0839: return m68k_op_btst_8_s_al_waiting;
		case 0x0828: return m68k_op_btst_8_s_di_waiting;
		case 0x51c8: return m68k_op_dbf_16_counting;
		case 0x56c8: return m68k_op_dbne_16_counting;
		default: return o->handler;
	}
}

static void m68ki_build_opcode_table(void) {
	g_instructions[0] = (instruction_t){m68k_op_illegal, 4, 0};
	memset(g_number, 0, 0x10000 * sizeof(*g_number));
	memset(m68ki_cycles, 4, 0x10000);
	for (size_t i = 0; i < INSTRUCTIONS; i++) {
		const opcode_t* o = &OPCODES[i];
		g_instructions[i + 1] = (instruction_t){handler_of(o), o->cycles, idle_of(o->match)};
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
// debuggers. am_cpu_run() is left, so that it needn't look for this every time.
static struct {
	unsigned pc;  // 1: none
	uint16_t opcode;
} g_fetched = {1, 0};

static SLOW void overwritten(unsigned short now) {
	if (g_fetched.pc == REG_PC) return;  // the second half of the word
	g_fetched.pc = REG_PC;
	g_fetched.opcode = now;
	am_cpu_cut();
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
	execute(m68k_read_memory_16(a));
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

bool am_cpu_init(void) {
	g_instructions = malloc((INSTRUCTIONS + 1) * sizeof(*g_instructions));
	g_number = malloc(0x10000 * sizeof(*g_number));
	m68ki_cycles = malloc(0x10000);
	if (!g_instructions || !g_number || !m68ki_cycles) return am_cpu_free(), false;
	memset(&m68ki_cpu, 0, sizeof(m68ki_cpu));  // nothing of the game before
	m68ki_build_opcode_table();
	m68k_set_cpu_type(M68K_CPU_TYPE_68000);
	return true;
}

void am_cpu_free(void) {
	free(g_instructions);
	free(g_number);
	free(m68ki_cycles);
	g_instructions = NULL;
	g_number = NULL;
	m68ki_cycles = NULL;
}

void am_cpu_reset(void) {
	m68k_pulse_reset();
	g_fetched.pc = 1;
	g_idle.pc = 1;
	RESET_CYCLES = 0;
}

int am_cpu_run(int cycles) {
	SET_CYCLES(cycles);
	m68ki_initial_cycles = cycles;
	g_count.pc = 1;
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

void am_cpu_done(void) {
	m68ki_initial_cycles = 0;
	SET_CYCLES(0);
}

int am_cpu_elapsed(void) {
	return m68ki_initial_cycles - GET_CYCLES();
}

int am_cpu_access(void) {
	const instruction_t* i = &g_instructions[g_number[REG_IR]];
	int all = (int)(i->cycles + 3) & ~3;
	if ((i->cycles & 3) && shares_wait(i, GET_CYCLES())) all -= 4;
	return am_cpu_elapsed() + (all > 4 ? all - 4 : 0);
}

void am_cpu_use(int cycles) {
	USE_CYCLES(cycles);
}

uint32_t am_cpu_register(int n) {
	return n < 16 ? m68ki_cpu.dar[n] : REG_PC;
}

void am_cpu_cut(void) {
	const int left = GET_CYCLES();
	if (left <= 0) return;
	m68ki_initial_cycles -= left;
	SET_CYCLES(0);
}

void am_cpu_irq(unsigned level) {
	CPU_INT_LEVEL = level << 8;
}

// What of the core changes while it runs. Not its pointers, which are this
// program's, nor what am_cpu_init() sets.
typedef struct {
	uint32_t data[16], ppc, pc, sp[7], ir;
	uint32_t t1, s, x, n, not_z, v, c, mask, level, stopped, instr_mode, run_mode, reset_cycles;
	uint32_t virq, nmi;
	uint32_t fetched_pc, fetched_opcode, idle_pc;
	int32_t idle_left;
	int32_t cycles;
} context_t;

bool am_cpu_state(am_io_t io, void* ctx, bool load) {
	context_t c;
	m68ki_cpu_core* const m = &m68ki_cpu;
#define FIELDS(X) \
	X(ppc, ppc) X(pc, pc) X(ir, ir) X(t1, t1_flag) X(s, s_flag) X(x, x_flag) X(n, n_flag) X(not_z, not_z_flag) \
	X(v, v_flag) X(c, c_flag) X(mask, int_mask) X(level, int_level) X(stopped, stopped) X(instr_mode, instr_mode) \
	X(run_mode, run_mode) X(reset_cycles, reset_cycles) X(virq, virq_state) X(nmi, nmi_pending)
	if (!load) {
		memcpy(c.data, m->dar, sizeof(c.data));
		memcpy(c.sp, m->sp, sizeof(c.sp));
#define TAKE(a, b) c.a = m->b;
		FIELDS(TAKE)
		c.fetched_pc = g_fetched.pc;
		c.fetched_opcode = g_fetched.opcode;
		c.idle_pc = g_idle.pc;
		c.idle_left = g_idle.left;
		c.cycles = GET_CYCLES();
	}
	if (!io(ctx, &c, sizeof(c))) return false;
	if (!load) return true;
	if ((c.s != 0 && c.s != SFLAG_SET) || c.ir > 0xffff) return false;  // indexes into sp and g_number
	memcpy(m->dar, c.data, sizeof(c.data));
	memcpy(m->sp, c.sp, sizeof(c.sp));
#define GIVE(a, b) m->b = c.a;
	FIELDS(GIVE)
	g_fetched.pc = c.fetched_pc;
	g_fetched.opcode = (uint16_t)c.fetched_opcode;
	g_idle.pc = c.idle_pc;
	g_idle.left = c.idle_left;
	m68ki_initial_cycles = 0;
	SET_CYCLES(c.cycles);
	return true;
}
