/*
  Hatari - video_mach64.h

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.
*/

#ifndef HATARI_VIDEO_MACH64_H
#define HATARI_VIDEO_MACH64_H

#include "sysdeps.h"

extern void MACH64_Init(void);
extern void MACH64_UnInit(void);
extern void MACH64_Reset(bool bCold);

extern uint8_t MACH64_IO_ReadByte(uint16_t port);
extern void MACH64_IO_WriteByte(uint16_t port, uint8_t val);
extern uint8_t MACH64_Mem_ReadByte(uint32_t offset);
extern void MACH64_Mem_WriteByte(uint32_t offset, uint8_t val);

extern bool MACH64_UseCardScreen(void);
extern void MACH64_Render(void);

extern void MACH64_MemorySnapShot_Capture(bool bSave);
extern void MACH64_Info(FILE *fp, uint32_t arg);

#endif /* HATARI_VIDEO_MACH64_H */
