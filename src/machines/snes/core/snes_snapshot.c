#include "rm_snes_config.h"  /* Retro_Metro: build settings, see that file */
/* Retro_Metro: from retro-go's snes9x (commit 4ced120); pico-snesPlus had dropped it. */
/* This file is part of Snes9x. See LICENSE file. */

#include <stdlib.h>  /* Retro_Metro: aligned_alloc */
#include <stdio.h>   /* Retro_Metro: retro-go's headers brought these in */
#include <string.h>
#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "cpuexec.h"
#include "apu.h"
#include "dma.h"
#include "dsp.h"  /* Retro_Metro */
#include "display.h"
#include "srtc.h"
#include "soundux.h"

static const char header[16] = "SNES9X_000000002";

/* Retro_Metro: a state is read through one aligned buffer, never straight
 * into the emulator's memory. On the ESP32-P4 the SD card's DMA lands in
 * the destination, and big reads into FillRAM (internal RAM, beside the
 * task stacks) or unaligned PSRAM blocks crashed the board with game data
 * over a stack; saving (DMA out of memory) was fine. 128: the P4's L2
 * cache line, so the buffer shares no line with anything else. */
#define STATE_BOUNCE 16384
static uint8_t* bounce;

static int read_chunk(void* dst, size_t size, FILE* fp) {
	uint8_t* out = (uint8_t*)dst;
	while (size) {
		size_t n = size < STATE_BOUNCE ? size : STATE_BOUNCE;
		if (fread(bounce, 1, n, fp) != n) return 0;
		memcpy(out, bounce, n);
		out += n;
		size -= n;
	}
	return 1;
}


bool S9xSaveState(const char* filename) {
	int chunks = 0;
	FILE* fp = NULL;

	if (!(fp = fopen(filename, "wb"))) return false;
	/* Retro_Metro: write in large pieces. In stdio's small ones a state took
	 * 5 to 10 s to reach the SD card. */
	char* buffer = (char*)aligned_alloc(128, STATE_BOUNCE);
	if (buffer) setvbuf(fp, buffer, _IOFBF, STATE_BOUNCE);

	chunks += fwrite(&header, sizeof(header), 1, fp);
	chunks += fwrite(&CPU, sizeof(CPU), 1, fp);
	chunks += fwrite(&ICPU, sizeof(ICPU), 1, fp);
	chunks += fwrite(&PPU, sizeof(PPU), 1, fp);
	chunks += fwrite(&DMA, sizeof(DMA), 1, fp);
	chunks += fwrite(Memory.VRAM, VRAM_SIZE, 1, fp);
	chunks += fwrite(Memory.RAM, RAM_SIZE, 1, fp);
	chunks += fwrite(Memory.SRAM, SRAM_SIZE, 1, fp);
	chunks += fwrite(Memory.FillRAM, FILLRAM_SIZE, 1, fp);
	chunks += fwrite(&APU, sizeof(APU), 1, fp);
	chunks += fwrite(&IAPU, sizeof(IAPU), 1, fp);
	chunks += fwrite(IAPU.RAM, 0x10000, 1, fp);
	chunks += fwrite(&SoundData, sizeof(SoundData), 1, fp);

	/* Retro_Metro: for DSP-1 carts, that chip's state at the end. */
	size_t dsp_size;
	void* dsp = S9xDSP1State(&dsp_size);
	if (dsp) chunks += fwrite(dsp, dsp_size, 1, fp);

	printf("Saved chunks = %d\n", chunks);

	bool closed = fclose(fp) == 0;
	free(buffer);

	return closed && chunks == (dsp ? 14 : 13);
}

bool S9xLoadState(const char* filename) {
	uint8_t buffer[512];
	int chunks = 0;
	FILE* fp = NULL;

	if (!(fp = fopen(filename, "rb"))) return false;
	if (!(bounce = (uint8_t*)aligned_alloc(128, STATE_BOUNCE))) {
		fclose(fp);
		return false;
	}

	if (!fread(buffer, 16, 1, fp) || memcmp(header, buffer, sizeof(header)) != 0) {
		printf("Wrong header found\n");
		goto fail;
	}

	/* Retro_Metro: a file that is too short is refused here, while the game can go on. */
	size_t dsp_size;
	void* dsp = S9xDSP1State(&dsp_size);
	size_t size = sizeof(header) + sizeof(CPU) + sizeof(ICPU) + sizeof(PPU) + sizeof(DMA) + VRAM_SIZE + RAM_SIZE +
	              SRAM_SIZE + FILLRAM_SIZE + sizeof(APU) + sizeof(IAPU) + 0x10000 + sizeof(SoundData) +
	              (dsp ? dsp_size : 0);
	if (fseek(fp, 0, SEEK_END) || ftell(fp) < (long)size || fseek(fp, sizeof(header), SEEK_SET)) {
		printf("State file too short\n");
		goto fail;
	}

	// At this point we can't go back and a failure will corrupt the state anyway
	S9xReset();

	uint8_t* IAPU_RAM = IAPU.RAM;

	chunks += read_chunk(&CPU, sizeof(CPU), fp);
	chunks += read_chunk(&ICPU, sizeof(ICPU), fp);
	chunks += read_chunk(&PPU, sizeof(PPU), fp);
	chunks += read_chunk(&DMA, sizeof(DMA), fp);
	chunks += read_chunk(Memory.VRAM, VRAM_SIZE, fp);
	chunks += read_chunk(Memory.RAM, RAM_SIZE, fp);
	chunks += read_chunk(Memory.SRAM, SRAM_SIZE, fp);
	chunks += read_chunk(Memory.FillRAM, FILLRAM_SIZE, fp);
	chunks += read_chunk(&APU, sizeof(APU), fp);
	chunks += read_chunk(&IAPU, sizeof(IAPU), fp);
	/* Retro_Metro: not to IAPU.RAM, which now is the address from the saving run.
	 * When the sound RAM had moved since, this wrote 64 KB over other memory. */
	chunks += read_chunk(IAPU_RAM, 0x10000, fp);
	chunks += read_chunk(&SoundData, sizeof(SoundData), fp);
	if (dsp) chunks += read_chunk(dsp, dsp_size, fp);

	printf("Loaded chunks = %d\n", chunks);

	// Fixing up registers and pointers:

	IAPU.PC = IAPU.PC - IAPU.RAM + IAPU_RAM;
	IAPU.DirectPage = IAPU.DirectPage - IAPU.RAM + IAPU_RAM;
	if (IAPU.WaitAddress1) IAPU.WaitAddress1 = IAPU.WaitAddress1 - IAPU.RAM + IAPU_RAM;
	if (IAPU.WaitAddress2) IAPU.WaitAddress2 = IAPU.WaitAddress2 - IAPU.RAM + IAPU_RAM;
	IAPU.RAM = IAPU_RAM;

	FixROMSpeed();
	IPPU.ColorsChanged = true;
	IPPU.OBJChanged = true;
	S9xVRAMAllDirty();
	CPU.InDMA = false;
	S9xFixColourBrightness();
	S9xAPUUnpackStatus();
	S9xFixSoundAfterSnapshotLoad();
	ICPU.ShiftedPB = ICPU.Registers.PB << 16;
	ICPU.ShiftedDB = ICPU.Registers.DB << 16;
	S9xSetPCBase(ICPU.ShiftedPB + ICPU.Registers.PC);
	/* Retro_Metro: addresses from the saving run (only compared, never read). */
	CPU.PCAtOpcodeStart = CPU.PC;
	CPU.WaitAddress = NULL;
	S9xUnpackStatus();
	S9xFixCycles();
	S9xReschedule();

	fclose(fp);
	free(bounce);
	bounce = NULL;
	return true;

fail:
	fclose(fp);
	free(bounce);
	bounce = NULL;
	return false;
}
