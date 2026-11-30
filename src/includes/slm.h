/*
  Hatari - slm.h

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.
*/

#ifndef HATARI_SLM_H
#define HATARI_SLM_H

#include <stdbool.h>
#include <stdint.h>

extern void Slm_Init(void);
extern void Slm_UnInit(void);
extern void Slm_Reset(void);
extern bool Slm_Enabled(void);
extern bool Slm_IsId(int id);
extern void Slm_WriteCommandByte(int addr, uint8_t byte);
extern uint8_t Slm_ReadCommandByte(void);
extern void Slm_DmaTransfer(void);
extern void Slm_InterruptHandler(void);

#endif /* HATARI_SLM_H */
