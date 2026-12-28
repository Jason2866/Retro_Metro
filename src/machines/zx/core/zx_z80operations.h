///////////////////////////////////////////////////////////////////////////////
//
// z80cpp - Z80 emulator core
//
// Copyright (c) 2017, 2018, 2019, 2020 jsanchezv - https://github.com/jsanchezv
//
// Heretic optimizations and minor adaptations
// Copyright (c) 2021 dcrespo3d - https://github.com/dcrespo3d
//

#ifndef ZX_Z80OPERATIONS_H
#define ZX_Z80OPERATIONS_H

#include <stdint.h>

// Class grouping callbacks for Z80 operations
// methods declared here should be defined elsewhere... for example, in CPU.cpp

// Retro_Metro: 48K and 128K only, so these are plain functions instead of
// function pointers (upstream switches them for the +2A/+3).
class Z80Ops
{
public:
    static uint8_t fetchOpcode();
    static uint8_t peek8(uint16_t address);
    static void poke8(uint16_t address, uint8_t value);
    static uint16_t peek16(uint16_t address);
    static void poke16(uint16_t address, RegisterPair word);
    // Put an address on bus lasting 'tstates' cycles
    static void addressOnBus(uint16_t address, int32_t wstates);
    // Callback to know when the INT signal is active
    static bool isActiveINT(void);

    static bool is48;
    static bool is128;
};

#endif // ZX_Z80OPERATIONS_H
