/*
  Hatari - vme.h

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.
*/

#ifndef HATARI_VME_H
#define HATARI_VME_H

#include "sysdeps.h"

/* The VME address spaces a card can answer in */
typedef enum
{
	VME_SPACE_A24,			/* 16 MB, A24:D16 */
	VME_SPACE_A16			/* 64 kB, A16:D16 (short I/O) */
} VME_SPACE;

/*
 * A card on the bus.  Decode() tells whether the card answers at an
 * address of a VME space, and gives the card's own offset for it; a bus
 * cycle no card answers is a bus error.  A NULL ReadWord/WriteWord makes
 * a word two byte cycles, the high byte first.  The other functions may
 * be NULL too.  Reset() also follows the card's creation at a cold
 * reset (cycle interrupts can be set from there).  Render() draws the card's screen into Hatari's window
 * (its size set with VME_SetScreenSize()) and returns true, or returns
 * false while the card shows nothing.
 */
typedef struct
{
	const char *name;
	bool (*Decode)(VME_SPACE space, uint32_t addr, uint32_t *pOffset);
	uint8_t (*ReadByte)(uint32_t offset);
	void (*WriteByte)(uint32_t offset, uint8_t val);
	uint16_t (*ReadWord)(uint32_t offset);
	void (*WriteWord)(uint32_t offset, uint16_t val);
	uint8_t *(*Xlate)(uint32_t offset);
	void (*Reset)(bool bCold);
	void (*UnInit)(void);
	void (*MemorySnapShot_Capture)(bool bSave);
	void (*Info)(FILE *fp, uint32_t arg);
	bool (*Render)(void);
} VME_CARD;

extern bool VME_IsAvailable(void);
extern void VME_Init(void);
extern void VME_UnInit(void);
extern void VME_Reset(bool bCold);
extern bool VME_Render(void);
extern void VME_SetScreenSize(int width, int height);
extern void VME_MemorySnapShot_Capture(bool bSave);
extern void VME_Info(FILE *fp, uint32_t arg);

extern uae_u32 REGPARAM3 VME_Mem_bget(uaecptr addr);
extern uae_u32 REGPARAM3 VME_Mem_wget(uaecptr addr);
extern uae_u32 REGPARAM3 VME_Mem_lget(uaecptr addr);
extern void REGPARAM3 VME_Mem_bput(uaecptr addr, uae_u32 val);
extern void REGPARAM3 VME_Mem_wput(uaecptr addr, uae_u32 val);
extern void REGPARAM3 VME_Mem_lput(uaecptr addr, uae_u32 val);
extern int REGPARAM3 VME_Mem_check(uaecptr addr, uae_u32 size);
extern uae_u8 * REGPARAM3 VME_Mem_xlate(uaecptr addr);

#endif /* HATARI_VME_H */
