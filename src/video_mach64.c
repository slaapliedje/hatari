/*
  Hatari - video_mach64.c

  This file is distributed under the GNU General Public License, version 2.
  Read the file gpl.txt for details.  (Version 2 only, like video_et4000.c
  whose VGA core it runs on.)

  ATI Mach64 GX emulation, for the Nova/Mach64 VME graphics card of the TT
  (see vme_nova.c for the bus side): what an Atari driver needs to find,
  set up and show the card.

  The card as the TT sees it, from EmuTOS's bios/nova.c:
    registers  A24 0x900000 (CPU 0xFE900000): the card's ISA I/O space,
               byte for byte (ISA port P at +P)
    memory     A24 0x800000 (CPU 0xFE800000): the first 1 MB of its ISA
               memory space: the VGA window at +0xA0000, the BIOS ROM at
               +0xC0000
  No byte lanes are swapped: a 68000 word at +P is ISA bytes P (bits 7:0 of
  the chip's register) and P+1 (bits 15:8).

  Measured on a real Nova/Mach64 straight from power-up (under ASV, with no
  driver having touched it): byte READS at odd addresses give 0xFF, in the
  I/O space, the memory window and the ROM alike (EmuTOS: "After power-up,
  only even bytes are accessible").  The card answers 8-bit until a driver
  sets it up; EmuTOS's init_mach64() writes BUS_CNTL byte 1 = 0x20, "Enable
  16 bit IO", so here odd bytes read back once BUS_CNTL bit 13 is set.
  That trigger is an inference, not a measurement.  Writes to odd
  addresses are taken at any time (EmuTOS's set-up needs them).  The ROM's
  odd bytes stay 0xFF.  EmuTOS's init_mach64() only
  makes sense that way (its CRTC_GEN_CNTL word 0x0002 is "8 bpp", bits
  10:8; DAC_CNTL+2 is the DAC type, bits 18:16).

  The Mach64 registers, their I/O addresses, reset values and meaning come
  from ATI's mach64 Register Reference Guide as 86Box applies it
  (86Box src/video/vid_ati_mach64.c, GPL version 2 or later:
  (c) Sarah Walker, Miran Grca, Connor Hyde, Avastrap2).  No code was
  copied; the structure is Hatari's.

  Emulated:
  - the chip identification and configuration registers EmuTOS and the
    Nova drivers probe (CONFIG_CHIP_ID = GX, CONFIG_STAT0, scratch
    registers, DAC_CNTL with an ATI-68860 DAC)
  - all the I/O-mapped ("sparse") registers, the 1 KB memory-mapped
    register block (at B000:FC00 while the small apertures are on)
  - VGA mode: the standard VGA of video_et4000.c on the Mach64's memory,
    plus the ATI extended registers at 0x1CE/0x1CF (RS2/RS3 of the DAC)
  - accelerator mode display: CRTC_H/V_TOTAL_DISP, CRTC_OFF_PITCH,
    CRTC_GEN_CNTL pixel widths 4, 8, 15, 16, 24 and 32 bits
  - the small apertures (MEM_VGA_WP_SEL / RP_SEL, two 32 KB pages) and the
    linear aperture (CONFIG_CNTL) where it falls inside the card's window
  - the vertical blank status and interrupt-pending bits (polled; no VME
    interrupt is raised)
  Not emulated (yet): the drawing engine (it reads idle and does nothing),
  the hardware cursor, the ICS2595 clock (programming is accepted, the
  screen refreshes with Hatari's VBL), the ATI-68860's own pixel modes
  (the depth comes from CRTC_PIX_WIDTH), the video BIOS ROM (reads 0xFF).
  Whether the real card's linear aperture is reachable from the TT at all
  is still to be found out (tools/novaprobe in atari-sysv-sp1).
*/
const char VideoMach64_fileid[] = "Hatari video_mach64.c";

#include "main.h"
#include "configuration.h"
#include "conv_gen.h"
#include "log.h"
#include "m68000.h"
#include "memorySnapShot.h"
#include "screen.h"
#include "video.h"
#include "video_et4000.h"
#include "video_mach64.h"

/* Memory-mapped register block: byte offsets (RRG) */
#define M64_CRTC_H_TOTAL_DISP		0x00
#define M64_CRTC_H_SYNC_STRT_WID	0x04
#define M64_CRTC_V_TOTAL_DISP		0x08
#define M64_CRTC_V_SYNC_STRT_WID	0x0C
#define M64_CRTC_VLINE_CRNT_VLINE	0x10
#define M64_CRTC_OFF_PITCH		0x14
#define M64_CRTC_INT_CNTL		0x18
#define M64_CRTC_GEN_CNTL		0x1C
#define M64_SCRATCH_REG0		0x80
#define M64_SCRATCH_REG1		0x84
#define M64_CLOCK_CNTL			0x90
#define M64_BUS_CNTL			0xA0
#define M64_MEM_CNTL			0xB0
#define M64_MEM_VGA_WP_SEL		0xB4
#define M64_MEM_VGA_RP_SEL		0xB8
#define M64_DAC_REGS			0xC0
#define M64_DAC_CNTL			0xC4
#define M64_GEN_TEST_CNTL		0xD0
#define M64_CONFIG_CNTL			0xDC
#define M64_CONFIG_CHIP_ID		0xE0
#define M64_CONFIG_STAT0		0xE4
#define M64_CONFIG_STAT1		0xE8
#define M64_FIFO_STAT			0x310
#define M64_GUI_STAT			0x338

#define M64_REGS_SIZE			0x400

/* CRTC_GEN_CNTL */
#define GEN_DBL_SCAN		(1u << 0)
#define GEN_INTERLACE		(1u << 1)
#define GEN_DISPLAY_DIS		(1u << 6)
#define GEN_BYTE_PIX_ORDER	(1u << 11)
#define GEN_EXT_DISP_EN		(1u << 24)
#define GEN_CRTC_EN		(1u << 25)

/* CRTC_INT_CNTL: live status, and the pending bits a write of 1 clears */
#define INT_VBLANK		(1u << 0)
#define INT_VBLANK_INT		(1u << 2)
#define INT_VLINE		(1u << 3)
#define INT_VLINE_INT		(1u << 4)
#define INT_ACKS		( INT_VBLANK_INT | INT_VLINE_INT | (1u << 9) | (1u << 11) | (1u << 13) | (1u << 15) )

typedef struct {
	uint32_t	regs[M64_REGS_SIZE / 4];	/* the memory-mapped block */
	uint8_t		ati_idx;			/* 0x1CE */
	uint8_t		ati[256];			/* ATI extended VGA registers */
	uint8_t		gdc_idx;			/* VGA GDC index, tracked here */
	uint8_t		gdc6;				/* VGA GDC 6: the memory map */
	uint8_t		gdc_ext[2];			/* GDC 0x50/0x51: the ATI index port */
	uint8_t		dac_ext[16];			/* ATI-68860 registers 4-15 */
	uint8_t		rom_page_sel;			/* 0x46E8 */
	uint8_t		setup_control;			/* 0x102 */
	int		vbl_acked;			/* nVBLs when VBLANK_INT was last cleared */
	uint32_t	ics_bits;			/* ICS2595 programming word, as clocked in */
	uint32_t	ics_word;			/* the last complete one */
	int		ics_nbits;
	uint8_t		ics_last;
	bool		bus16;				/* odd-address bytes readable (see top) */
} MACH64_STATE;

static MACH64_STATE	m64;
static uint8_t		*pM64Vram;
static uint32_t		M64VramSize, M64VramMask;
static uint8_t		M64UnsupportedLogged;

#define REG(off)	( m64.regs[(off) >> 2] )


/*-----------------------------------------------------------------------*/

void	MACH64_Init ( void )
{
	int mb = ConfigureParams.System.nVMEVram;

	if ( mb != 1 && mb != 2 && mb != 4 && mb != 8 )
		mb = 2;
	ET4000_InitVram ( (uint32_t)mb << 20 );
	ET4000_SetSierraDac ( false );
	pM64Vram = ET4000_GetVram ( &M64VramSize );
	M64VramMask = M64VramSize - 1;
}


void	MACH64_UnInit ( void )
{
	ET4000_UnInit ();
	pM64Vram = NULL;
}


/**
 * Reset the chip to its power-up state (as an ISA Mach64 GX with an
 * ATI-68860 DAC and VRAM).  VRAM content is kept.
 */
void	MACH64_Reset ( bool bCold )
{
	ET4000_Reset ( bCold );
	ET4000_SetSierraDac ( false );
	ET4000_SetDac8Bit ( false );
	memset ( &m64, 0, sizeof(m64) );
	REG(M64_CONFIG_CHIP_ID) = 0x000000D7;		/* GX */
	/* ATI-68860 DAC (bits 11:9 = 5), VRAM (5:3 = 1), ISA (2:0 = 0); straps
	 * 23, 25, 27: VGA and the chip on, ROM at C0000; 31: ISA, no 4 GB
	 * aperture (86Box, RRG 3-10, 3-11) */
	REG(M64_CONFIG_STAT0) = (5u << 9) | (1u << 3) | (1u << 23) | (1u << 25) | (1u << 27) | (1u << 31);
	REG(M64_DAC_CNTL) = 5u << 16;			/* DAC type: ATI-68860 */
	REG(M64_BUS_CNTL) = 0x000000FF;
	REG(M64_MEM_CNTL) = 0x00000400;
	m64.vbl_acked = nVBLs;
	M64UnsupportedLogged = 0;
}


/*-----------------------------------------------------------------------*/
/* Timing                                                                */
/*-----------------------------------------------------------------------*/

/* Is the beam in the vertical blank? (Hatari's own beam: the screen is
 * redrawn once per Hatari VBL, whatever the card's dot clock says) */
static bool MACH64_InVblank ( int *pLine )
{
	int FrameCycles, HblCounterVideo, LineCycles;
	int vdisp = ( ( REG(M64_CRTC_V_TOTAL_DISP) >> 16 ) & 0x7FF ) + 1;
	int vtotal = ( REG(M64_CRTC_V_TOTAL_DISP) & 0x7FF ) + 1;
	int span = nEndHBL - nStartHBL;

	Video_GetPosition ( &FrameCycles, &HblCounterVideo, &LineCycles );
	if ( pLine )
	{
		if ( span <= 0 )
			span = 1;
		if ( HblCounterVideo < nStartHBL )
			*pLine = vdisp + ( vtotal > vdisp ? ( vtotal - vdisp ) / 2 : 0 );
		else if ( HblCounterVideo >= nEndHBL )
			*pLine = vdisp;
		else
			*pLine = ( HblCounterVideo - nStartHBL ) * vdisp / span;
	}
	return HblCounterVideo < nStartHBL || HblCounterVideo >= nEndHBL;
}


/*-----------------------------------------------------------------------*/
/* The register block                                                    */
/*-----------------------------------------------------------------------*/

static uint8_t MACH64_RegReadByte ( uint32_t off )
{
	uint32_t val;
	int line;

	off &= M64_REGS_SIZE - 1;
	switch ( off & ~3 )
	{
	 case M64_CRTC_VLINE_CRNT_VLINE:
		MACH64_InVblank ( &line );
		val = ( REG(off) & 0x7FF ) | ( (uint32_t)( line & 0x7FF ) << 16 );
		break;
	 case M64_CRTC_INT_CNTL:
		val = REG(off) & ~( INT_VBLANK | INT_VLINE );
		if ( MACH64_InVblank ( NULL ) )
			val |= INT_VBLANK;
		if ( nVBLs != m64.vbl_acked )
			val |= INT_VBLANK_INT;		/* a vertical blank since the last ack */
		break;
	 case M64_DAC_REGS:
	 {
		/* the DAC: RS1:0 = the byte, RS3:2 = DAC_CNTL bits 1:0 */
		int rs = REG(M64_DAC_CNTL) & 3;
		static const uint16_t port[4] = { 0x3C8, 0x3C9, 0x3C6, 0x3C7 };

		if ( rs )
			return m64.dac_ext[( rs << 2 ) | ( off & 3 )];
		return ET4000_IO_ReadByte ( port[off & 3] );
	 }
	 case M64_FIFO_STAT:
	 case M64_GUI_STAT:
		val = 0;				/* the engine: idle, FIFO empty */
		break;
	 default:
		val = REG(off);
		break;
	}
	return val >> ( ( off & 3 ) * 8 );
}


static void MACH64_RegWriteByte ( uint32_t off, uint8_t val )
{
	int sh = ( off & 3 ) * 8;
	uint32_t mask = 0xFFu << sh, v = (uint32_t)val << sh;
	uint32_t old;

	off &= M64_REGS_SIZE - 1;
	old = REG(off);
	switch ( off & ~3 )
	{
	 case M64_CONFIG_CHIP_ID:
	 case M64_CONFIG_STAT0:
	 case M64_CONFIG_STAT1:
	 case M64_FIFO_STAT:
	 case M64_GUI_STAT:
		return;					/* read-only */

	 case M64_CRTC_VLINE_CRNT_VLINE:
		REG(off) = ( old & ~mask ) | ( v & mask & 0x7FF );	/* CRTC_VLINE only */
		return;

	 case M64_CRTC_INT_CNTL:
		REG(off) = ( old & ~( mask & ~INT_ACKS ) ) | ( v & mask & ~INT_ACKS );
		REG(off) &= ~( v & INT_ACKS );
		if ( v & INT_VBLANK_INT )
			m64.vbl_acked = nVBLs;
		return;

	 case M64_DAC_REGS:
	 {
		int rs = REG(M64_DAC_CNTL) & 3;
		static const uint16_t port[4] = { 0x3C8, 0x3C9, 0x3C6, 0x3C7 };

		if ( rs )
			m64.dac_ext[( rs << 2 ) | ( off & 3 )] = val;
		else
			ET4000_IO_WriteByte ( port[off & 3], val );
		return;
	 }

	 case M64_DAC_CNTL:
		REG(off) = ( ( old & ~mask ) | ( v & mask ) ) & ~( 7u << 16 );
		REG(off) |= old & ( 7u << 16 );		/* the DAC type stays */
		ET4000_SetDac8Bit ( REG(off) & ( 1u << 8 ) );
		return;

	 case M64_CLOCK_CNTL:
		REG(off) = ( old & ~mask ) | ( v & mask );
		if ( sh == 0 )
		{
			/* ICS2595: FS2 (bit 2) is the data, latched on each rise
			 * of FS3 (bit 3); a programming word is 20 bits */
			if ( !( m64.ics_last & 8 ) && ( val & 8 ) )
			{
				m64.ics_bits |= (uint32_t)( ( val >> 2 ) & 1 ) << m64.ics_nbits++;
				if ( m64.ics_nbits == 20 )
				{
					LOG_TRACE(TRACE_VME, "mach64 ics2595 word 0x%05x\n", m64.ics_bits);
					m64.ics_word = m64.ics_bits;
					m64.ics_bits = 0;
					m64.ics_nbits = 0;
				}
			}
			m64.ics_last = val;
		}
		return;

	 case M64_CRTC_GEN_CNTL:
		REG(off) = ( old & ~mask ) | ( v & mask );
		if ( ( old ^ REG(off) ) & ( GEN_EXT_DISP_EN | GEN_CRTC_EN | ( 7u << 8 ) ) )
		{
			LOG_TRACE(TRACE_VME, "mach64 crtc_gen_cntl 0x%08x (%s mode) pc=%x\n", REG(off),
			          ( REG(off) & GEN_EXT_DISP_EN ) ? "accelerator" : "VGA", M68000_GetPC());
			M64UnsupportedLogged = 0;
		}
		return;

	 case M64_BUS_CNTL:
		REG(off) = ( old & ~mask ) | ( v & mask );
		if ( ( REG(off) & ( 1u << 13 ) ) && !m64.bus16 )
		{
			LOG_TRACE(TRACE_VME, "mach64 16 bit ISA cycles on (BUS_CNTL 0x%08x) pc=%x\n",
			          REG(off), M68000_GetPC());
			m64.bus16 = true;
		}
		return;

	 default:
		REG(off) = ( old & ~mask ) | ( v & mask );
		return;
	}
}


/*-----------------------------------------------------------------------*/
/* I/O space                                                             */
/*-----------------------------------------------------------------------*/

/**
 * The I/O addresses of the Mach64 registers (base 0x2EC, "sparse" I/O):
 * select S at port (S << 10) | 0x2EC, its 4 bytes at 0x2EC-0x2EF.  Return
 * the memory-mapped offset of PORT's byte, or -1 for no register.
 */
static int MACH64_SparseOffset ( uint16_t port )
{
	int hi = ( port >> 8 ) & 0xFE, lane = port & 3;

	if ( ( port & 0xFC ) != 0xEC )
		return -1;
	if ( hi <= 0x1E )			return ( hi - 0x02 ) | lane;	/* CRTC 00-1C */
	if ( hi >= 0x22 && hi <= 0x2A )		return ( hi + 0x1E ) | lane;	/* OVR 40-48 */
	if ( hi >= 0x2E && hi <= 0x3E )		return ( hi + 0x32 ) | lane;	/* CUR 60-70 */
	if ( hi >= 0x42 && hi <= 0x46 )		return ( hi + 0x3E ) | lane;	/* SCRATCH 80-84 */
	switch ( hi )
	{
	 case 0x4A:	return M64_CLOCK_CNTL | lane;
	 case 0x4E:	return M64_BUS_CNTL | lane;
	 case 0x52:	return M64_MEM_CNTL | lane;
	 case 0x56:	/* only the two page bytes: EC (WPS0) and EE (WPS1) */
		return ( lane & 1 ) ? -1 : ( M64_MEM_VGA_WP_SEL | lane );
	 case 0x5A:
		return ( lane & 1 ) ? -1 : ( M64_MEM_VGA_RP_SEL | lane );
	 case 0x5E:	return M64_DAC_REGS | lane;
	 case 0x62:	return M64_DAC_CNTL | lane;
	 case 0x66:	return M64_GEN_TEST_CNTL | lane;
	 case 0x6A:	return M64_CONFIG_CNTL | lane;
	 case 0x6E:	return M64_CONFIG_CHIP_ID | lane;
	 case 0x72:	return M64_CONFIG_STAT0 | lane;
	 case 0x76:	return M64_CONFIG_STAT1 | lane;
	 default:	return -1;
	}
}


/* Do the VGA addresses 3C6-3C9 reach the DAC? In accelerator mode only
 * with DAC_VGA_ADR_EN (DAC_CNTL bit 13); DAC_REGS always does (RRG 3-32) */
static bool MACH64_VgaDacDecoded ( void )
{
	return !( REG(M64_CRTC_GEN_CNTL) & GEN_EXT_DISP_EN ) || ( REG(M64_DAC_CNTL) & ( 1u << 13 ) );
}


void	MACH64_IO_WriteByte ( uint16_t port, uint8_t val )
{
	int off = MACH64_SparseOffset ( port );

	LOG_TRACE(TRACE_VME, "mach64 out port=%04x val=0x%02x pc=%x\n", port, val, M68000_GetPC());

	if ( off >= 0 )
	{
		MACH64_RegWriteByte ( off, val );
		return;
	}
	switch ( port )
	{
	 case 0x1CE:
		m64.ati_idx = val;
		return;
	 case 0x1CF:
		m64.ati[m64.ati_idx] = val;
		return;
	 case 0x102:
		m64.setup_control = val;
		return;
	 case 0x46E8:
		m64.rom_page_sel = val;
		return;
	 case 0x3C6: case 0x3C7: case 0x3C8: case 0x3C9:
	 {
		/* in VGA mode, ATI A0 bits 6:5 are the DAC's RS3:RS2 */
		int rs = ( m64.ati[0xA0] >> 5 ) & 3;
		static const uint8_t lane[4] = { 2, 3, 0, 1 };	/* 3C6 mask, 3C7, 3C8, 3C9 */

		if ( !MACH64_VgaDacDecoded () )
			return;
		if ( rs )
		{
			m64.dac_ext[( rs << 2 ) | lane[port - 0x3C6]] = val;
			return;
		}
		break;
	 }
	 case 0x3CE:
		m64.gdc_idx = val;
		break;
	 case 0x3CF:
		if ( m64.gdc_idx == 0x50 || m64.gdc_idx == 0x51 )
		{
			m64.gdc_ext[m64.gdc_idx & 1] = val;	/* the ATI index port: 1CE */
			return;
		}
		if ( m64.gdc_idx > 0x0F )
			return;
		if ( m64.gdc_idx == 6 )
			m64.gdc6 = val;
		break;
	 default:
		if ( port < 0x3B0 || port > 0x3DF )
			return;				/* nothing there */
		break;
	}
	ET4000_IO_WriteByte ( port, val );
}


uint8_t	MACH64_IO_ReadByte ( uint16_t port )
{
	int off = MACH64_SparseOffset ( port );
	uint8_t val = 0xFF;

	if ( ( port & 1 ) && !m64.bus16 )
		;					/* 8-bit card: nothing on the odd lane */
	else if ( off >= 0 )
		val = MACH64_RegReadByte ( off );
	else switch ( port )
	{
	 case 0x1CE:
		val = m64.ati_idx;
		break;
	 case 0x1CF:
		val = m64.ati[m64.ati_idx];
		break;
	 case 0x102:
		val = m64.setup_control;
		break;
	 case 0x46E8:
		val = m64.rom_page_sel;
		break;
	 case 0x3C6: case 0x3C7: case 0x3C8: case 0x3C9:
	 {
		int rs = ( m64.ati[0xA0] >> 5 ) & 3;
		static const uint8_t lane[4] = { 2, 3, 0, 1 };

		if ( !MACH64_VgaDacDecoded () )
			break;
		if ( rs )
			val = m64.dac_ext[( rs << 2 ) | lane[port - 0x3C6]];
		else
			val = ET4000_IO_ReadByte ( port );
		break;
	 }
	 case 0x3CF:
		if ( m64.gdc_idx == 0x50 || m64.gdc_idx == 0x51 )
			val = m64.gdc_ext[m64.gdc_idx & 1];
		else if ( m64.gdc_idx > 0x0F )
			val = 0xFF;
		else
			val = ET4000_IO_ReadByte ( port );
		break;
	 default:
		if ( port >= 0x3B0 && port <= 0x3DF )
			val = ET4000_IO_ReadByte ( port );
		break;
	}
	LOG_TRACE(TRACE_VME, "mach64 in  port=%04x val=0x%02x pc=%x\n", port, val, M68000_GetPC());
	return val;
}


/*-----------------------------------------------------------------------*/
/* Memory space                                                          */
/*-----------------------------------------------------------------------*/

/**
 * Where an ISA memory address goes: video memory (returns true and the
 * VRAM offset), the register block (*pReg set), or the VGA core (*pVga).
 */
enum { M64_NONE, M64_VRAM, M64_REG, M64_VGA, M64_ROM };

static int MACH64_DecodeMem ( uint32_t isa, bool bWrite, uint32_t *pOut )
{
	uint32_t cfg = REG(M64_CONFIG_CNTL);
	int apsize = cfg & 3;

	/* the linear aperture: 4 or 8 MB at CFG_MEM_AP_LOC (bits 13:4, 4 MB
	 * steps; an 8 MB one sits on 8 MB), its top 1 KB the registers */
	if ( apsize == 1 || apsize == 2 )
	{
		uint32_t size = apsize == 2 ? 0x800000 : 0x400000;
		uint32_t base = ( ( cfg & 0x3FF0 ) << 18 ) & ~( size - 1 );

		if ( isa >= base && isa - base < size )
		{
			uint32_t o = isa - base;
			if ( o >= size - M64_REGS_SIZE )
			{
				*pOut = o & ( M64_REGS_SIZE - 1 );
				return M64_REG;
			}
			if ( o >= M64VramSize )
				return M64_NONE;
			*pOut = o;
			return M64_VRAM;
		}
	}

	if ( isa >= 0xC0000 && isa < 0xC8000 )
		return M64_ROM;
	if ( isa < 0xA0000 || isa >= 0xC0000 )
		return M64_NONE;

	if ( cfg & 4 )
	{
		/* the small apertures (CFG_MEM_VGA_AP_EN): two 32 KB pages over
		 * video memory, the registers in the top 1 KB at B000:FC00 */
		uint32_t a = isa - 0xA0000, page;
		int map = ( m64.gdc6 >> 2 ) & 3;

		if ( isa >= 0xBFC00 )
		{
			*pOut = isa - 0xBFC00;
			return M64_REG;
		}
		if ( map == 1 && a >= 0x10000 )		return M64_NONE;
		if ( map == 2 ) { if ( a < 0x10000 || a >= 0x18000 ) return M64_NONE; a -= 0x10000; }
		if ( map == 3 ) { if ( a < 0x18000 ) return M64_NONE; a -= 0x18000; }
		page = bWrite ? REG(M64_MEM_VGA_WP_SEL) : REG(M64_MEM_VGA_RP_SEL);
		page = ( ( a >> 15 ) & 1 ) ? ( ( page >> 16 ) & 0xFF ) : ( page & 0xFF );
		*pOut = ( ( a & 0x7FFF ) + ( page << 15 ) ) & M64VramMask;
		return M64_VRAM;
	}

	/* the VGA's own window, as GDC 6 maps it */
	switch ( ( m64.gdc6 >> 2 ) & 3 )
	{
	 case 0:	*pOut = isa - 0xA0000; return M64_VGA;
	 case 1:	if ( isa >= 0xB0000 ) return M64_NONE; *pOut = isa - 0xA0000; return M64_VGA;
	 case 2:	if ( isa < 0xB0000 || isa >= 0xB8000 ) return M64_NONE; *pOut = isa - 0xB0000; return M64_VGA;
	 default:	if ( isa < 0xB8000 ) return M64_NONE; *pOut = isa - 0xB8000; return M64_VGA;
	}
}


void	MACH64_Mem_WriteByte ( uint32_t offset, uint8_t val )
{
	uint32_t o;

	switch ( MACH64_DecodeMem ( offset, true, &o ) )
	{
	 case M64_VRAM:	pM64Vram[o] = val; break;
	 case M64_REG:	MACH64_RegWriteByte ( o, val ); break;
	 case M64_VGA:	ET4000_Mem_WriteByte ( o, val ); break;
	 default:	break;
	}
}


uint8_t	MACH64_Mem_ReadByte ( uint32_t offset )
{
	uint32_t o;

	if ( ( offset & 1 ) && !m64.bus16 )
		return 0xFF;				/* 8-bit card: nothing on the odd lane */
	switch ( MACH64_DecodeMem ( offset, false, &o ) )
	{
	 case M64_VRAM:	return pM64Vram[o];
	 case M64_REG:	return MACH64_RegReadByte ( o );
	 case M64_VGA:	return ET4000_Mem_ReadByte ( o );
	 default:	return 0xFF;		/* no ROM image, nothing there */
	}
}


/*-----------------------------------------------------------------------*/
/* Rendering the accelerator CRTC                                        */
/*-----------------------------------------------------------------------*/

typedef struct {
	int width, height;		/* displayed */
	int srcheight;			/* lines read from video memory */
	int bpp;			/* 4, 8, 15, 16, 24, 32; 0 = unsupported */
	uint32_t start;			/* bytes */
	uint32_t pitch;			/* bytes per line */
} MACH64_GEO;

static void MACH64_GetGeometry ( MACH64_GEO *g )
{
	uint32_t gen = REG(M64_CRTC_GEN_CNTL), op = REG(M64_CRTC_OFF_PITCH);
	uint32_t pitchpix = ( op >> 22 ) * 8;
	static const int depth[8] = { 0, 4, 8, 15, 16, 24, 32, 0 };

	g->width = ( ( ( REG(M64_CRTC_H_TOTAL_DISP) >> 16 ) & 0xFF ) + 1 ) * 8;
	g->height = ( ( REG(M64_CRTC_V_TOTAL_DISP) >> 16 ) & 0x7FF ) + 1;
	g->srcheight = ( gen & GEN_DBL_SCAN ) ? ( g->height + 1 ) / 2 : g->height;
	g->bpp = depth[( gen >> 8 ) & 7];
	g->start = ( op & 0xFFFFF ) * 8;
	g->pitch = g->bpp == 15 ? pitchpix * 2 : pitchpix * (uint32_t)g->bpp / 8;

	if ( g->width > 2048 )		g->width = 2048;
	if ( g->height > 2048 )		g->height = 2048;
	if ( g->width < 64 )		g->width = 64;
	if ( g->height < 64 )		g->height = 64;
}


/**
 * True while the accelerator CRTC drives the screen (CRTC_EXT_DISP_EN
 * and CRTC_EN); in VGA mode video_et4000.c renders.
 */
bool	MACH64_UseCardScreen ( void )
{
	if ( ConfigureParams.System.nVMEType != VME_TYPE_MACH64 || !pM64Vram )
		return false;
	return ( REG(M64_CRTC_GEN_CNTL) & ( GEN_EXT_DISP_EN | GEN_CRTC_EN ) ) == ( GEN_EXT_DISP_EN | GEN_CRTC_EN );
}


static inline uint32_t M64_Pixel ( const MACH64_GEO *g, uint32_t a, int x, const uint32_t *pal, bool lofirst )
{
	uint8_t *v = pM64Vram;
	uint32_t p;

	switch ( g->bpp )
	{
	 case 4:
		p = v[( a + ( x >> 1 ) ) & M64VramMask];
		p = ( ( x & 1 ) ^ lofirst ) ? ( p & 15 ) : ( p >> 4 );
		return pal[p];
	 case 8:
		return pal[v[( a + x ) & M64VramMask]];
	 case 15:
		a += x * 2;
		p = v[a & M64VramMask] | ( v[( a + 1 ) & M64VramMask] << 8 );
		return Screen_MapRGB ( ( ( p >> 10 ) & 31 ) << 3, ( ( p >> 5 ) & 31 ) << 3, ( p & 31 ) << 3 );
	 case 16:
		a += x * 2;
		p = v[a & M64VramMask] | ( v[( a + 1 ) & M64VramMask] << 8 );
		return Screen_MapRGB ( ( ( p >> 11 ) & 31 ) << 3, ( ( p >> 5 ) & 63 ) << 2, ( p & 31 ) << 3 );
	 case 24:
		a += x * 3;
		return Screen_MapRGB ( v[( a + 2 ) & M64VramMask], v[( a + 1 ) & M64VramMask], v[a & M64VramMask] );
	 case 32:
		a += x * 4;
		return Screen_MapRGB ( v[( a + 2 ) & M64VramMask], v[( a + 1 ) & M64VramMask], v[a & M64VramMask] );
	 default:
		return pal[0];
	}
}


void	MACH64_Render ( void )
{
	static int prev_w, prev_h;
	MACH64_GEO g;
	const uint32_t *pal;
	uint32_t *hvram;
	int scrwidth, scrheight, pitch, x, y;
	bool blank, lofirst;

	MACH64_GetGeometry ( &g );
	blank = ( REG(M64_CRTC_GEN_CNTL) & GEN_DISPLAY_DIS ) || g.bpp == 0;
	lofirst = ( REG(M64_CRTC_GEN_CNTL) & GEN_BYTE_PIX_ORDER ) != 0;

	if ( g.bpp == 0 && !( M64UnsupportedLogged & 1 ) )
	{
		Log_Printf(LOG_WARN, "Mach64: unsupported pixel width (crtc_gen_cntl=%08x), showing blank\n",
		           REG(M64_CRTC_GEN_CNTL));
		M64UnsupportedLogged |= 1;
	}

	if ( g.width != prev_w || g.height != prev_h )
	{
		ConvGen_SetSize ( g.width, g.height, false );
		prev_w = g.width;
		prev_h = g.height;
	}
	pal = ET4000_GetHostPalette ();

	if ( ConfigureParams.Screen.DisableVideo || !Screen_Lock() )
		return;

	Screen_GetDimension ( &hvram, NULL, NULL, &pitch );
	scrwidth = Screen_GetGenConvWidth ();
	scrheight = Screen_GetGenConvHeight ();
	pitch /= sizeof(uint32_t);

	for ( y = 0 ; y < scrheight ; y++ )
	{
		uint32_t *dst = hvram + y * pitch;
		int srcy = (int)( (int64_t)y * g.srcheight / scrheight );
		uint32_t a = g.start + (uint32_t)srcy * g.pitch;

		for ( x = 0 ; x < scrwidth ; x++ )
			dst[x] = blank ? pal[0]
			         : M64_Pixel ( &g, a, (int)( (int64_t)x * g.width / scrwidth ), pal, lofirst );
	}

	Screen_UnLock ();
	Screen_GenConvUpdate ( true );
}


/*-----------------------------------------------------------------------*/

void	MACH64_MemorySnapShot_Capture ( bool bSave )
{
	/* the VGA core and its VRAM are saved by ET4000_MemorySnapShot_Capture() */
	MemorySnapShot_Store(&m64, sizeof(m64));
	if ( !bSave && ConfigureParams.System.nVMEType == VME_TYPE_MACH64 )
	{
		pM64Vram = ET4000_GetVram ( &M64VramSize );
		M64VramMask = M64VramSize - 1;
		ET4000_SetSierraDac ( false );
		ET4000_SetDac8Bit ( REG(M64_DAC_CNTL) & ( 1u << 8 ) );
	}
}


void	MACH64_Info ( FILE *fp, uint32_t arg )
{
	MACH64_GEO g;
	uint32_t gen = REG(M64_CRTC_GEN_CNTL);

	MACH64_GetGeometry ( &g );
	fprintf(fp, "Mach64 GX, %u MB: %s mode, crtc_gen_cntl=0x%08x\n", M64VramSize >> 20,
	        ( gen & GEN_EXT_DISP_EN ) ? "accelerator" : "VGA", gen);
	fprintf(fp, "  accelerator CRTC: %dx%d %d bpp, start 0x%x, %u bytes a line%s\n",
	        g.width, g.height, g.bpp, g.start, g.pitch,
	        ( gen & GEN_DISPLAY_DIS ) ? " (display off)" : "");
	fprintf(fp, "  config_cntl=0x%08x mem_cntl=0x%08x bus_cntl=0x%08x dac_cntl=0x%08x gen_test_cntl=0x%08x\n",
	        REG(M64_CONFIG_CNTL), REG(M64_MEM_CNTL), REG(M64_BUS_CNTL), REG(M64_DAC_CNTL),
	        REG(M64_GEN_TEST_CNTL));
	fprintf(fp, "  wp_sel=0x%08x rp_sel=0x%08x clock_cntl=0x%08x last ics2595 word 0x%05x\n",
	        REG(M64_MEM_VGA_WP_SEL), REG(M64_MEM_VGA_RP_SEL), REG(M64_CLOCK_CNTL), m64.ics_word);
	fprintf(fp, "  ATI A0=0x%02x (DAC RS3:2 %d), 68860 regs 8-11: %02x %02x %02x %02x\n",
	        m64.ati[0xA0], ( m64.ati[0xA0] >> 5 ) & 3,
	        m64.dac_ext[8], m64.dac_ext[9], m64.dac_ext[10], m64.dac_ext[11]);
	fprintf(fp, "  card screen: %s\n", MACH64_UseCardScreen() ? "accelerator CRTC"
	        : ( ET4000_UseCardScreen() ? "VGA" : "inactive" ));
	if ( !( gen & GEN_EXT_DISP_EN ) )
		ET4000_Info ( fp, arg );
}
