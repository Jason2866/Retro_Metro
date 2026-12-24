// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// See rm_game_runner.h.

#include "game/rm_game_runner.h"

#include <atomic>

#include "game/rm_game.h"

namespace {

std::atomic<int> g_state{RM_RUNNER_UI};
std::atomic<uint32_t> g_held{0};

}  // namespace

void rm_game_runner_begin(void) {
	g_state.store(RM_RUNNER_RUN, std::memory_order_release);
}

void rm_game_runner_set_input(uint32_t held) {
	g_held.store(held, std::memory_order_relaxed);
}

bool rm_game_runner_take_menu(void) {
	int expected = RM_RUNNER_MENU;
	return g_state.compare_exchange_strong(expected, RM_RUNNER_UI, std::memory_order_acquire,
	                                       std::memory_order_relaxed);
}

void rm_game_runner_resume(void) {
	int expected = RM_RUNNER_UI;
	g_state.compare_exchange_strong(expected, RM_RUNNER_RESUME, std::memory_order_release, std::memory_order_relaxed);
}

void rm_game_runner_end(void) {
	g_state.store(RM_RUNNER_UI, std::memory_order_release);
}

bool rm_game_runner_playing(void) {
	return g_state.load(std::memory_order_acquire) != RM_RUNNER_UI;
}

rm_runner_state_t rm_game_runner_state(void) {
	return (rm_runner_state_t)g_state.load(std::memory_order_acquire);
}

bool rm_game_runner_step(void) {
	int s = g_state.load(std::memory_order_acquire);
	if (s == RM_RUNNER_RESUME) {
		rm_game_resume();
		s = RM_RUNNER_RUN;
		g_state.store(s, std::memory_order_relaxed);  // only this thread leaves RESUME
	}
	if (s != RM_RUNNER_RUN) return false;
	if (rm_game_tick(g_held.load(std::memory_order_relaxed)) == RM_GAME_MENU) {
		rm_game_pause();
		g_state.store(RM_RUNNER_MENU, std::memory_order_release);
	}
	return true;
}

bool rm_game_runner_behind(void) {
	// Only this thread leaves RUN, so the game is still ours to look at.
	return g_state.load(std::memory_order_acquire) == RM_RUNNER_RUN && rm_game_behind();
}
