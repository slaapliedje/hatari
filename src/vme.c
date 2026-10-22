/*
  Hatari - vme.c

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.

  The VME bus of the MegaSTE and TT, and the cards in its slots.

  The MegaSTE and TT decode two windows onto the VME bus (see also the
  notes in scu_vme.c and cpu/memory.c):
  - TT :      0xFE000000-0xFEFEFFFF A24:D16 and 0xFEFF0000-0xFEFFFFFF A16:D16
  - MegaSTE : 0x00A00000-0x00DEFFFF A24:D16 and 0x00DF0000-0x00DFFFFF A16:D16
  In the A24 window the low 24 bits of the CPU address are the A24
  address, and in the A16 window the low 16 bits are the A16 address. So
  a card answers at the same VME address whichever host it is plugged
  into: a card at A24 0xA00000 is at 0x00A00000 on a MegaSTE and at
  0xFEA00000 on a TT.

  Each bus cycle is offered to the cards in turn (VME_CARD in vme.h), and
  a cycle no card answers ends with a bus error, as on the real bus.
  Without any card, cpu/memory.c maps the windows to its bus error bank.
  The bus is D16: a long access is two word cycles, and a word at an odd
  address two byte cycles.  The second word of a long access past the end
  of a window is not on the bus: it goes to whatever is mapped there.

  The "vme" trace flag logs every bus cycle (space, VME address, size,
  R/W, value, PC), whichever card answers it.  "--vme trace" puts a card
  in the slot that answers everywhere: plain RAM for all of A24 and A16.
  A driver for a card Hatari does not know then gets far enough to show
  which registers it wants, instead of stopping at its first bus error.

  References :
    - Atari TT030 Hardware Reference Manual - June 1990
    - The Atari Compendium, memory map pages 737 / 754 / 761 / 766
*/
const char Vme_fileid[] = "Hatari vme.c";

#include "main.h"
#include "configuration.h"
#include "conv_gen.h"
#include "log.h"
#include "m68000.h"
#include "memorySnapShot.h"
#include "screen.h"
#include "stMemory.h"
#include "vme.h"
#include "vme_nova.h"
#include "vme_atw800.h"
#include "vme_lightning.h"


#define VME_A24_SIZE	0x1000000		/* the A24 space: 16 MB */
#define VME_A16_SIZE	0x10000			/* the A16 space: 64 kB */

/* The windows in the host's address space, and where A16 starts */
#define VME_START_TT		0xFE000000
#define VME_END_TT		0xFF000000
#define VME_START_MEGASTE	0x00A00000
#define VME_END_MEGASTE		0x00E00000
#define VME_A16_START_TT	0xFEFF0000
#define VME_A16_START_MEGASTE	0x00DF0000

#define VME_MAX_CARDS	4

static const VME_CARD *VmeCards[VME_MAX_CARDS];
static int	VmeCardCount;

static uint64_t	VmeReadCount;			/* bus cycles since reset, for 'info vme' */
static uint64_t	VmeWriteCount;

static int	VmeScreenW, VmeScreenH;		/* the card picture's size, as last set */
static int	VmeHostW, VmeHostH;		/* and the host screen's size it gave */

#if ENABLE_TRACING
static const char * const VmeSpaceName[] = { "a24", "a16" };
#endif


/*-----------------------------------------------------------------------*/
/* "--vme trace": RAM for all of A24, followed by all of A16 */

static uint8_t	*pVmeTraceRam;

static bool	VME_Trace_Decode ( VME_SPACE space, uint32_t addr, uint32_t *pOffset )
{
	*pOffset = ( space == VME_SPACE_A16 ) ? VME_A24_SIZE + addr : addr;
	return true;
}

static uint8_t	VME_Trace_ReadByte ( uint32_t offset )
{
	return pVmeTraceRam[ offset ];
}

static void	VME_Trace_WriteByte ( uint32_t offset, uint8_t val )
{
	pVmeTraceRam[ offset ] = val;
}

static uint8_t	*VME_Trace_Xlate ( uint32_t offset )
{
	return pVmeTraceRam + offset;
}

static void	VME_Trace_UnInit ( void )
{
	free ( pVmeTraceRam );
	pVmeTraceRam = NULL;
}

static void	VME_Trace_MemorySnapShot_Capture ( bool bSave )
{
	MemorySnapShot_Store ( pVmeTraceRam, VME_A24_SIZE + VME_A16_SIZE );
}

static const VME_CARD VmeTraceCard =
{
	.name = "trace (RAM in all of A24 and A16)",
	.Decode = VME_Trace_Decode,
	.ReadByte = VME_Trace_ReadByte,
	.WriteByte = VME_Trace_WriteByte,
	.Xlate = VME_Trace_Xlate,
	.UnInit = VME_Trace_UnInit,
	.MemorySnapShot_Capture = VME_Trace_MemorySnapShot_Capture,
};

static const VME_CARD	*VME_Trace_Init ( void )
{
	pVmeTraceRam = calloc ( 1, VME_A24_SIZE + VME_A16_SIZE );
	if ( !pVmeTraceRam )
		Main_ErrorExit ( "Out of memory (VME trace RAM)", NULL, 1 );
	return &VmeTraceCard;
}


/*-----------------------------------------------------------------------*/
/* The cards that --vme / nVMEType can put in the slot */
static const struct
{
	VMETYPE type;
	const VME_CARD *(*Init)(void);
} VmeCardTypes[] =
{
	{ VME_TYPE_TRACE, VME_Trace_Init },
	{ VME_TYPE_ET4000, Nova_Init },
	{ VME_TYPE_ATW800, ATW800_Init },
};


/**
 * Return true if the configuration puts a card on a machine with a VME bus
 */
bool	VME_IsAvailable ( void )
{
	return ( Config_IsMachineTT() || Config_IsMachineMegaSTE() )
	       && ( ConfigureParams.System.nVMEType != VME_TYPE_NONE
	            || ConfigureParams.Usb.nUsbType == USB_TYPE_LIGHTNING );
}


static void	VME_AddCard ( const VME_CARD *card )
{
	if ( VmeCardCount >= VME_MAX_CARDS )
	{
		Log_Printf ( LOG_ERROR, "VME: no slot left for the %s card\n", card->name );
		if ( card->UnInit )
			card->UnInit ();
		return;
	}
	VmeCards[ VmeCardCount++ ] = card;
}


/**
 * Put the configuration's cards on the bus.  Called by memory_init(), at
 * each cold reset; VME_Reset() follows from Reset_ST(), once the cycle
 * interrupts are set up.
 */
void	VME_Init ( void )
{
	unsigned int i;

	VME_UnInit ();
	VmeReadCount = 0;
	VmeWriteCount = 0;
	if ( !VME_IsAvailable() )
		return;

	/* the USB card first: the trace card would answer for it */
	if ( ConfigureParams.Usb.nUsbType == USB_TYPE_LIGHTNING )
		VME_AddCard ( Lightning_Init () );
	for ( i = 0; i < ARRAY_SIZE ( VmeCardTypes ); i++ )
		if ( VmeCardTypes[ i ].type == ConfigureParams.System.nVMEType )
			VME_AddCard ( VmeCardTypes[ i ].Init () );
}


void	VME_UnInit ( void )
{
	int i;

	for ( i = 0; i < VmeCardCount; i++ )
		if ( VmeCards[ i ]->UnInit )
			VmeCards[ i ]->UnInit ();
	VmeCardCount = 0;
}


/**
 * Reset the cards.  What a card keeps across a warm reset (video memory,
 * say) is up to its Reset function.
 */
void	VME_Reset ( bool bCold )
{
	int i;

	VmeReadCount = 0;
	VmeWriteCount = 0;
	for ( i = 0; i < VmeCardCount; i++ )
		if ( VmeCards[ i ]->Reset )
			VmeCards[ i ]->Reset ( bCold );
}


/**
 * Let a card show its own screen in the Hatari window.  Returns false
 * when no card does, and the machine's own video is shown.
 */
bool	VME_Render ( void )
{
	int i;

	for ( i = 0; i < VmeCardCount; i++ )
		if ( VmeCards[ i ]->Render && VmeCards[ i ]->Render () )
			return true;
	VmeScreenW = VmeScreenH = 0;		/* set it again next time */
	return false;
}


/**
 * For a card's Render: the size of its picture.  The host screen gets it
 * when it changed, and when something else has resized the host screen
 * since (a reset, a memory snapshot, the GUI), as the machine's own video
 * does at those times.
 */
void	VME_SetScreenSize ( int width, int height )
{
	int w, h;

	Screen_GetDimension ( NULL, &w, &h, NULL );
	if ( width == VmeScreenW && height == VmeScreenH && w == VmeHostW && h == VmeHostH )
		return;
	ConvGen_SetSize ( width, height, false );
	VmeScreenW = width;
	VmeScreenH = height;
	Screen_GetDimension ( NULL, &VmeHostW, &VmeHostH, NULL );
}


/*-----------------------------------------------------------------------*/
/**
 * Find the card that answers a bus cycle at a CPU address inside the VME
 * windows.  Gives the cycle's VME space and address, and the card's own
 * offset; NULL when no card answers.
 */
static const VME_CARD	*VME_Decode ( uaecptr addr, VME_SPACE *pSpace, uint32_t *pVmeAddr, uint32_t *pOffset )
{
	int i;

	if ( Config_IsMachineTT() ? addr >= VME_A16_START_TT
	                          : ( addr & 0x00ff0000 ) == VME_A16_START_MEGASTE )
	{
		*pSpace = VME_SPACE_A16;
		*pVmeAddr = addr & ( VME_A16_SIZE - 1 );
	}
	else
	{
		*pSpace = VME_SPACE_A24;
		*pVmeAddr = addr & ( VME_A24_SIZE - 1 );
	}

	for ( i = 0; i < VmeCardCount; i++ )
		if ( VmeCards[ i ]->Decode ( *pSpace, *pVmeAddr, pOffset ) )
			return VmeCards[ i ];
	return NULL;
}


/**
 * One read cycle of 1 or 2 bytes.  Returns false when no card answers.
 */
static bool	VME_ReadCycle ( uaecptr addr, int size, uint32_t *pVal )
{
	const VME_CARD *card;
	VME_SPACE space;
	uint32_t vaddr, offset, val;

	if ( size == 2 && ( addr & 1 ) )
	{
		uint32_t hi, lo;

		if ( !VME_ReadCycle ( addr, 1, &hi ) || !VME_ReadCycle ( addr + 1, 1, &lo ) )
			return false;
		*pVal = ( hi << 8 ) | lo;
		return true;
	}

	card = VME_Decode ( addr, &space, &vaddr, &offset );
	if ( !card )
	{
		LOG_TRACE(TRACE_VME, "vme %s rd.%c $%06x bus error pc=%x\n",
		          VmeSpaceName[ space ], size == 1 ? 'b' : 'w', vaddr, M68000_GetPC());
		return false;
	}

	if ( size == 1 )
		val = card->ReadByte ( offset );
	else if ( card->ReadWord )
		val = card->ReadWord ( offset );
	else
		val = ( card->ReadByte ( offset ) << 8 ) | card->ReadByte ( offset + 1 );

	VmeReadCount++;
	LOG_TRACE(TRACE_VME, "vme %s rd.%c $%06x val=0x%0*x pc=%x\n",
	          VmeSpaceName[ space ], size == 1 ? 'b' : 'w', vaddr, size * 2, val, M68000_GetPC());
	*pVal = val;
	return true;
}


/**
 * One write cycle of 1 or 2 bytes.  Returns false when no card answers.
 */
static bool	VME_WriteCycle ( uaecptr addr, int size, uint32_t val )
{
	const VME_CARD *card;
	VME_SPACE space;
	uint32_t vaddr, offset;

	if ( size == 2 && ( addr & 1 ) )
		return VME_WriteCycle ( addr, 1, ( val >> 8 ) & 0xff )
		       && VME_WriteCycle ( addr + 1, 1, val & 0xff );

	card = VME_Decode ( addr, &space, &vaddr, &offset );
	if ( !card )
	{
		LOG_TRACE(TRACE_VME, "vme %s wr.%c $%06x val=0x%0*x bus error pc=%x\n",
		          VmeSpaceName[ space ], size == 1 ? 'b' : 'w', vaddr, size * 2, val, M68000_GetPC());
		return false;
	}

	if ( size == 1 )
		card->WriteByte ( offset, val );
	else if ( card->WriteWord )
		card->WriteWord ( offset, val );
	else
	{
		card->WriteByte ( offset, val >> 8 );
		card->WriteByte ( offset + 1, val );
	}

	VmeWriteCount++;
	LOG_TRACE(TRACE_VME, "vme %s wr.%c $%06x val=0x%0*x pc=%x\n",
	          VmeSpaceName[ space ], size == 1 ? 'b' : 'w', vaddr, size * 2, val, M68000_GetPC());
	return true;
}


/**
 * Whether a CPU address is inside the VME windows
 */
static bool	VME_InWindows ( uaecptr addr )
{
	if ( Config_IsMachineTT() )
		return addr >= VME_START_TT && addr < VME_END_TT;
	addr &= 0x00ffffff;
	return addr >= VME_START_MEGASTE && addr < VME_END_MEGASTE;
}


/**
 * Read / write handlers of the VME memory bank in cpu/memory.c
 */
uae_u32 REGPARAM3 VME_Mem_bget ( uaecptr addr )
{
	uint32_t val;

	if ( !VME_ReadCycle ( addr, 1, &val ) )
	{
		M68000_BusError ( addr, BUS_ERROR_READ, BUS_ERROR_SIZE_BYTE, BUS_ERROR_ACCESS_DATA, 0 );
		return -1;
	}
	return val;
}

uae_u32 REGPARAM3 VME_Mem_wget ( uaecptr addr )
{
	uint32_t val;

	if ( !VME_ReadCycle ( addr, 2, &val ) )
	{
		M68000_BusError ( addr, BUS_ERROR_READ, BUS_ERROR_SIZE_WORD, BUS_ERROR_ACCESS_DATA, 0 );
		return -1;
	}
	return val;
}

uae_u32 REGPARAM3 VME_Mem_lget ( uaecptr addr )
{
	uint32_t hi, lo;

	if ( !VME_InWindows ( addr + 2 ) )
	{
		if ( !VME_ReadCycle ( addr, 2, &hi ) )
		{
			M68000_BusError ( addr, BUS_ERROR_READ, BUS_ERROR_SIZE_LONG, BUS_ERROR_ACCESS_DATA, 0 );
			return -1;
		}
		return ( hi << 16 ) | ( get_word ( addr + 2 ) & 0xffff );
	}
	if ( !VME_ReadCycle ( addr, 2, &hi ) || !VME_ReadCycle ( addr + 2, 2, &lo ) )
	{
		M68000_BusError ( addr, BUS_ERROR_READ, BUS_ERROR_SIZE_LONG, BUS_ERROR_ACCESS_DATA, 0 );
		return -1;
	}
	return ( hi << 16 ) | lo;
}

void REGPARAM3 VME_Mem_bput ( uaecptr addr, uae_u32 val )
{
	if ( !VME_WriteCycle ( addr, 1, val & 0xff ) )
		M68000_BusError ( addr, BUS_ERROR_WRITE, BUS_ERROR_SIZE_BYTE, BUS_ERROR_ACCESS_DATA, val );
}

void REGPARAM3 VME_Mem_wput ( uaecptr addr, uae_u32 val )
{
	if ( !VME_WriteCycle ( addr, 2, val & 0xffff ) )
		M68000_BusError ( addr, BUS_ERROR_WRITE, BUS_ERROR_SIZE_WORD, BUS_ERROR_ACCESS_DATA, val );
}

void REGPARAM3 VME_Mem_lput ( uaecptr addr, uae_u32 val )
{
	if ( !VME_InWindows ( addr + 2 ) )
	{
		if ( !VME_WriteCycle ( addr, 2, val >> 16 ) )
			M68000_BusError ( addr, BUS_ERROR_WRITE, BUS_ERROR_SIZE_LONG, BUS_ERROR_ACCESS_DATA, val );
		else
			put_word ( addr + 2, val & 0xffff );
		return;
	}
	if ( !VME_WriteCycle ( addr, 2, val >> 16 ) || !VME_WriteCycle ( addr + 2, 2, val & 0xffff ) )
		M68000_BusError ( addr, BUS_ERROR_WRITE, BUS_ERROR_SIZE_LONG, BUS_ERROR_ACCESS_DATA, val );
}

int REGPARAM3 VME_Mem_check ( uaecptr addr, uae_u32 size )
{
	return 0;
}

uae_u8 * REGPARAM3 VME_Mem_xlate ( uaecptr addr )
{
	const VME_CARD *card;
	VME_SPACE space;
	uint32_t vaddr, offset;

	card = VME_Decode ( addr, &space, &vaddr, &offset );
	if ( card && card->Xlate )
		return card->Xlate ( offset );

	Log_Printf ( LOG_WARN, "VME_Mem_xlate($%x): no direct access to a VME card\n", addr );
	return STRam;				/* So we don't crash */
}


/*-----------------------------------------------------------------------*/
/**
 * Save/Restore snapshot of the bus and its cards.  The cards are those of
 * the configuration, which the snapshot restores before this.
 */
void	VME_MemorySnapShot_Capture ( bool bSave )
{
	int i;

	MemorySnapShot_Store(&VmeReadCount, sizeof(VmeReadCount));
	MemorySnapShot_Store(&VmeWriteCount, sizeof(VmeWriteCount));

	for ( i = 0; i < VmeCardCount; i++ )
		if ( VmeCards[ i ]->MemorySnapShot_Capture )
			VmeCards[ i ]->MemorySnapShot_Capture ( bSave );
}


/**
 * Show the cards on the bus
 */
void	VME_Info ( FILE *fp, uint32_t arg )
{
	int i;

	if ( !Config_IsMachineTT() && !Config_IsMachineMegaSTE() )
	{
		fprintf(fp, "No MegaSTE/TT -> no VME bus\n");
		return;
	}
	if ( VmeCardCount == 0 )
	{
		fprintf(fp, "No VME card (the VME windows return bus errors)\n");
		return;
	}

	fprintf(fp, "VME bus cycles since reset: %llu reads, %llu writes\n",
	        (unsigned long long)VmeReadCount, (unsigned long long)VmeWriteCount);
	for ( i = 0; i < VmeCardCount; i++ )
	{
		fprintf(fp, "VME card: %s\n", VmeCards[ i ]->name);
		if ( VmeCards[ i ]->Info )
			VmeCards[ i ]->Info ( fp, arg );
	}
}
