// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// What an STE has and an ST hasn't: the blitter, sound that the hardware plays
// from memory, with a volume control, and the registers for scrolling, which
// st_machine.c uses for the picture. Between st_ste.c and st_machine.c only.

#ifndef ST_STE_H
#define ST_STE_H

#include "machines/st/st.h"

extern st_ste_t g_ste;
extern int64_t g_ste_next;  // when st_ste_due() has something to do; never on an ST

void st_ste_reset(void);
bool st_ste_answers(uint32_t a);  // whether the address is one of its registers
uint32_t st_ste_read(uint32_t a, bool word);
void st_ste_write(uint32_t a, bool word, uint32_t v);
void st_ste_due(void);

// Sound: made in step with the YM2149's, and added to it when a picture is over
void st_ste_sound_begin(int64_t at, uint32_t frac, uint32_t rate);
void st_ste_sound_until(int64_t t);
void st_ste_sound_mix(int16_t* audio, uint32_t n);

// ---- In st_machine.c ----------------------------------------------------------------

int64_t st_now(void);
void st_bus_taken(int cycles);  // by the blitter: the CPU stands still
uint8_t st_gpip(void);          // before a change of g_ste.playing or blit_irq, for the next one
void st_gpip_changed(uint8_t before);
void st_timer_a_input(bool high);
void st_find_steps(void);  // after a change of g_ste.on

#endif  // ST_STE_H
