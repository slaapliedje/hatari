/*
  Hatari - vme_nova.c

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.

  The Nova graphics card in the VME slot of the MegaSTE and TT: a Tseng
  ET4000AX (video_et4000.c) behind a VME adapter.  The adapter puts the
  chip's ISA I/O ports at A24 0xDC0000 + port, and its 1 MB of video
  memory as a linear window at A24 0xC00000.  That is the layout EmuTOS's
  bios/nova.c calls "Nova/ET4000 in Atari MegaSTe or TT" (no code taken
  from it).  The card does not answer anywhere else, and drivers' probes
  depend on the bus errors there.

  A word cycle goes to the chip as two byte cycles, the high byte first.
  Whether the real adapter swaps the byte lanes of 16 bit register
  accesses (EmuTOS notes that it does) is open; EmuTOS itself uses byte
  accesses for the registers.
*/
const char VmeNova_fileid[] = "Hatari vme_nova.c";

#include "main.h"
#include "video_et4000.h"
#include "vme.h"
#include "vme_nova.h"

#define NOVA_REG_BASE	0x00DC0000		/* the ISA I/O ports */
#define NOVA_REG_SIZE	0x00010000
#define NOVA_MEM_BASE	0x00C00000		/* the video memory */
#define NOVA_MEM_SIZE	0x00100000
#define NOVA_IO		0x80000000		/* in an offset: an I/O port */


static bool	Nova_Decode ( VME_SPACE space, uint32_t addr, uint32_t *pOffset )
{
	if ( space != VME_SPACE_A24 )
		return false;
	if ( addr >= NOVA_MEM_BASE && addr < NOVA_MEM_BASE + NOVA_MEM_SIZE )
	{
		*pOffset = addr - NOVA_MEM_BASE;
		return true;
	}
	if ( addr >= NOVA_REG_BASE && addr < NOVA_REG_BASE + NOVA_REG_SIZE )
	{
		*pOffset = NOVA_IO | ( addr - NOVA_REG_BASE );
		return true;
	}
	return false;
}

static uint8_t	Nova_ReadByte ( uint32_t offset )
{
	if ( offset & NOVA_IO )
		return ET4000_IO_ReadByte ( offset & 0xffff );
	return ET4000_Mem_ReadByte ( offset );
}

static void	Nova_WriteByte ( uint32_t offset, uint8_t val )
{
	if ( offset & NOVA_IO )
		ET4000_IO_WriteByte ( offset & 0xffff, val );
	else
		ET4000_Mem_WriteByte ( offset, val );
}

static void	Nova_Info ( FILE *fp, uint32_t arg )
{
	fprintf(fp, "Nova: ET4000 I/O ports at A24 0x%06x, video memory at A24 0x%06x\n",
	        NOVA_REG_BASE, NOVA_MEM_BASE);
	ET4000_Info ( fp, arg );
}

static const VME_CARD NovaCard =
{
	.name = "Nova (ET4000AX)",
	.Decode = Nova_Decode,
	.ReadByte = Nova_ReadByte,
	.WriteByte = Nova_WriteByte,
	.Reset = ET4000_Reset,
	.UnInit = ET4000_UnInit,
	.MemorySnapShot_Capture = ET4000_MemorySnapShot_Capture,
	.Info = Nova_Info,
	.Render = ET4000_Render,
};

const VME_CARD	*Nova_Init ( void )
{
	ET4000_Init ();
	return &NovaCard;
}
