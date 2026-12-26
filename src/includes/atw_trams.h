/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HATARI_ATW_TRAMS_H
#define HATARI_ATW_TRAMS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Experimental two-slot T805 transport and functional FPU.
 * The physical C011 is independent of the FPGA link.  Only 0 or 2
 * slots are accepted, and allocation is all-or-nothing. */
void ATWTRAM_SetLog(void (*log)(const char *));
bool ATWTRAM_SetCount(unsigned count);
unsigned ATWTRAM_Count(void);
void ATWTRAM_ColdReset(void);
void ATWTRAM_Run(uint64_t host_cycles, uint32_t host_hz);
uint8_t ATWTRAM_Read(unsigned reg);
void ATWTRAM_Write(unsigned reg, uint8_t value);
void ATWTRAM_Info(FILE *fp);
bool ATWTRAM_Snapshot(bool save, void (*store)(void *, int));

#endif
