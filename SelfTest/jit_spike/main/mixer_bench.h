// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#pragma once

// Runs the GBA mixer loop in the real mGBA core, translated by the JIT and with
// its native version, compares the results and prints both costs. Returns the
// number of failed checks.
int mixer_bench();
