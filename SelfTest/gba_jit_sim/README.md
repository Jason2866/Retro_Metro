# GBA JIT against interpreter, on the computer

Checks that the GBA core's translator (`arm_jit.c`) and its native sound mixer
(`arm_mixer*.S`) do exactly what the interpreter does. No board needed. The
firmware's own core is compiled for RISC-V and runs in a small simulator,
`rvsim.c`, so the generated code really runs.

## Run it

    python3 SelfTest/gba_jit_sim/run.py                 # random tests
    python3 SelfTest/gba_jit_sim/run.py ~/roms/gba      # and games: files or folders

It takes about two and a half minutes with eight games on eight cores, most of it for
the interpreter. Its results are kept in `build/interpreter` until something in it
changes; then it takes half a minute. The last line is
`all the same` or `FAILED`, and the exit code is 0 or 1. Run it after every
change to the CPU, the block cache, the JIT or the mixer.

It needs Python 3, a C compiler (`cc`, or set `CC`) and the RISC-V compiler that
PlatformIO installs for the firmware (or `--gcc`). Games are not in the
repository. `--help` lists the options. For other random tests use `--first`,
for other buttons in the games `--seed`.

## What it checks

| test | compared |
| --- | --- |
| `cpu`: random ARM and Thumb programs in ROM, IWRAM and EWRAM, with random wait states and flags, N and Z at once included | registers, flags and time at every event; IWRAM and the used part of EWRAM at the end |
| `jumps`: pieces of code in ROM pages, the ROM's mirrors, the BIOS, IWRAM and EWRAM that branch to each other, ARM and Thumb mixed, while the RAM code counts as rewritten at every fifth event; then again with other code in some of the RAM, as after loading a state | the same as `cpu` |
| `mixer`: the three mixer loops with random pitch, volume, addresses and event times, alone and called from translated code | registers, flags, time and RAM, native against interpreted |
| `gpio`: a loop through the instructions that the GPIO port's registers happen to be, which it changes each time | registers, flags and time at every event, against single steps of the interpreter |
| ROM cache: a second thread reads pages ahead while others are used, with room for all, some or few of them; on this computer, not in the simulator | the contents of the pages, no access outside of memory |
| games with random buttons, no BIOS file; states are loaded four times and the game is reset once | save state, picture and all sound, every 10 frames |

Games on the board always run translated. The interpreter is not in the firmware, only
here, as the reference: `interpreter.c` takes the place of the core's run loop. The random
tests use the core's `ARMRun()` for that, which does one instruction. For each game `stepped` is the share of the time that passed in the C
handlers of single instructions: the last few before an event, and those that translated code calls a handler for.

Each game runs four times: in the interpreter without native
mixer, translated (`normal`), translated without any internal RAM for the code, as on
the ESP32-P4 board (`psram`), and translated with little internal RAM and a small ROM
cache (`stress`), so that hot blocks and ROM pages are thrown out often. The random
tests run as `normal` and as `psram`.

If a random test fails, `--first <its number> --programs 1` repeats it. For a
game the first frames that differ and the words of the save state are printed.
If a program never ends, `RVLIMIT=<n> SelfTest/gba_jit_sim/build/rvsim ...` stops it after n
instructions and shows where it was.

To see whether the tests notice anything, five faults were put in on purpose: a
wrong carry, mixer events that come late, links left pointing to code that is
gone, blocks kept although a state changed their code, and a ROM page put where the
reader is still writing. Each made the run fail. So did a real one that was in
the JIT: N was lost where `MSR` set N and Z at once.

## What it does not check

- **Speed.** Use the benchmark on the board, see `GBA_PERFORMANCE.md`.
- **Caches.** The simulator has none. If the JIT forgot to publish code, it would
  only show on the board.
- **The second core.** The picture is drawn by the same one.
- **The original BIOS** and its native division (`arm_bios.c`).
- Self-modifying code in the random programs. Games do that, though.

## Files

| file | |
| --- | --- |
| `run.py` | builds everything to `build/`, runs it and compares |
| `rom_cache_threads.c` | the ROM cache with two threads |
| `rvsim.c` | the simulator: RV32IMAC and a few system calls |
| `random.c`, `game.c` | the test programs, run in it |
| `interpreter.c` | the interpreter, for the reference; the launcher preview (`extras/tools/launcher_host`) plays GBA games with it |
| `sys.c`, `include/` | in place of ESP-IDF |
