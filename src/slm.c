/*
  Hatari - slm.c

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.

  Atari SLM laser printer (SLM804 and compatibles) on the ACSI bus.

  The SLM has no page memory: the computer renders the whole page and
  streams it to the printer by DMA while the paper moves.  This device
  answers the printer's ACSI commands and writes every page it receives
  to a PBM image file, or adds it to a PCL file for a LaserJet.

  The protocol was learned from what Atari's SLM.SYS GDOS driver sends:

  REQUEST SENSE 0x03  status byte only, 0 = no error.  Calamus's SLM
                    driver reports the printer off line without it.
  INQUIRY     0x12  reply: 4 bytes, length N, then N bytes starting with
                    "PAGE PRINTER", read byte by byte from the status
                    register after the status byte (control bit 7 set).
                    With bit 7 clear the driver wants the reply by DMA;
                    the printer answers status 2 and the driver asks again
                    with bit 7 set.
  MODE SENSE  0x1A  status byte, then length N and N bytes: lines (word),
                    dots per line (word), ..., byte 9 bit 0 is a flag the
                    driver clears with MODE SELECT.  Status 0 = ready.
  MODE SELECT 0x15  with control bit 7 set: no data.  Otherwise length N
                    and N bytes follow, each written as a command byte.
  PRINT       0x0A  byte 4 = 0xFF: more copies of the page follow, until a
                    0x1B command says the next page is the last.  The page
                    is then pulled by DMA (direction write), 4 lines per
                    DMA start; the driver restarts the DMA when the DMA
                    address shows that one block has been taken.  Calamus
                    instead starts one DMA for the whole page and keeps
                    rewriting the sector count before it runs out.  At
                    the end of the page the printer raises its IRQ and
                    gives the status.
  0x1B              the next page is the last one of a multi-copy job.

  The DMA chip reads ahead 32 bytes (two 16-byte FIFO halves) of what the
  printer has taken; this is modelled here because the driver compares the
  DMA address against "block start + block length + 32".
*/
const char Slm_fileid[] = "Hatari slm.c";

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <strings.h>

#include "main.h"
#include "configuration.h"
#include "cycles.h"
#include "cycInt.h"
#include "fdc.h"
#include "hdc.h"
#include "log.h"
#include "stMemory.h"
#include "slm.h"

/* CPU cycles (at 8 MHz) per 16 bytes taken by the printer.  The SLM804
 * prints 8 pages a minute: an A4 page of 3508 lines of 300 bytes in 7.5 s
 * is about 140 KB/s, 16 bytes every 114 us.  The driver needs the speed
 * to be about right: after starting the DMA it sends a keyboard command
 * (5 ms under emulation) before it starts watching the DMA address. */
#define SLM_CYCLES_PER_BLOCK	912
/* With the DMA count used up and nothing to take, the engine runs dry */
#define SLM_UNDERRUN_BLOCKS	64

#define SLM_STATUS_OK		0x00
#define SLM_STATUS_ERROR	0x02
#define SLM_STATUS_UNDERRUN	0x08

enum { SLM_IDLE, SLM_PRINT, SLM_STREAM };

static struct
{
	bool enabled;
	int id;
	/* command */
	uint8_t cmd[6];
	int ncmd;
	int sel_left;		/* MODE SELECT data bytes still to come */
	uint8_t status;
	/* bytes read back through the status register */
	uint8_t out[64];
	int nout, pos;
	/* page */
	int state;
	bool multi, last;
	int width, lines, bpl;
	uint8_t *page;
	long size, got;
	int pageno;
	/* DMA */
	uint32_t addr;
	int insector;		/* bytes taken of the current DMA sector */
	uint8_t fifo[32];
	int nfifo;
	int dry;
} Slm;

static const char inquiry_name[] = "PAGE PRINTER    SLM804  ";

bool Slm_Enabled(void)
{
	return Slm.enabled;
}

bool Slm_IsId(int id)
{
	return Slm.enabled && id == Slm.id;
}

void Slm_Init(void)
{
	memset(&Slm, 0, sizeof(Slm));
	Slm.id = ConfigureParams.Printer.nSlmAcsiId;
	if (!ConfigureParams.Printer.bSlm || Slm.id < 0 || Slm.id > 7)
		return;
	if (ConfigureParams.Acsi[Slm.id].bUseDevice)
	{
		Log_AlertDlg(LOG_ERROR, "SLM: ACSI ID %d is used by a hard disk image", Slm.id);
		return;
	}
	Slm.width = ConfigureParams.Printer.nSlmWidth & ~31;
	Slm.lines = ConfigureParams.Printer.nSlmLines & ~3;	/* sent 4 lines at a time */
	if (Slm.width < 32 || Slm.width > 2400 || Slm.lines < 4 || Slm.lines > 8000)
	{
		Log_AlertDlg(LOG_ERROR, "SLM: page size %dx%d is not supported",
			     ConfigureParams.Printer.nSlmWidth, Slm.lines);
		return;
	}
	Slm.bpl = Slm.width / 8;
	Slm.size = (long)Slm.bpl * Slm.lines;
	Slm.page = malloc(Slm.size);
	if (!Slm.page)
		return;
	Slm.enabled = true;
	Log_Printf(LOG_INFO, "SLM: laser printer on ACSI ID %d, %dx%d dots\n",
		   Slm.id, Slm.width, Slm.lines);
}

void Slm_UnInit(void)
{
	free(Slm.page);
	memset(&Slm, 0, sizeof(Slm));
}

void Slm_Reset(void)
{
	if (!Slm.enabled)
		return;
	CycInt_RemovePendingInterrupt(INTERRUPT_SLM);
	Slm.state = SLM_IDLE;
	Slm.ncmd = Slm.sel_left = Slm.nout = Slm.pos = 0;
	Slm.status = SLM_STATUS_OK;
}

static void Slm_Irq(bool on)
{
	HDC_Set_Line_IRQ_MFP(on ? HDC_IRQ_ON : HDC_IRQ_OFF);
}

/* Queue bytes to be read through the status register */
static void Slm_Reply(uint8_t status, const uint8_t *data, int n)
{
	Slm.status = status;
	Slm.out[0] = status;
	if (n > (int)sizeof(Slm.out) - 1)
		n = sizeof(Slm.out) - 1;
	if (n > 0)
		memcpy(&Slm.out[1], data, n);
	Slm.nout = 1 + n;
	Slm.pos = 0;
}

/* PackBits (PCL raster compression mode 2) */
static int Slm_PackBits(const uint8_t *in, int n, uint8_t *out)
{
	int i = 0, o = 0;

	while (i < n)
	{
		int run = 1;
		while (i + run < n && run < 128 && in[i + run] == in[i])
			run++;
		if (run >= 2)
		{
			out[o++] = (uint8_t)(1 - run);
			out[o++] = in[i];
			i += run;
		}
		else
		{
			int lit = 1;
			while (i + lit < n && lit < 128
			       && !(i + lit + 1 < n && in[i + lit] == in[i + lit + 1]))
				lit++;
			out[o++] = lit - 1;
			memcpy(&out[o], &in[i], lit);
			o += lit;
			i += lit;
		}
	}
	return o;
}

/* Append the page to a PCL file, 300 dpi raster, ready for a LaserJet */
static void Slm_WritePcl(const char *name)
{
	uint8_t packed[2400 / 8 * 2];
	FILE *fp = fopen(name, "ab");
	int y, blank = 0;

	if (!fp)
	{
		Log_Printf(LOG_ERROR, "SLM: can't write %s: %s\n", name, strerror(errno));
		return;
	}
	if (ftell(fp) == 0)
		fputs("\033E", fp);
	/* no top margin; raster at the top left of the printable area */
	fputs("\033&l0O\033&l0E\033*t300R\033*p0x0Y\033*r1A\033*b2M", fp);
	for (y = 0; y < Slm.lines; y++)
	{
		const uint8_t *row = &Slm.page[(long)y * Slm.bpl];
		int n = Slm.bpl;
		while (n > 0 && row[n - 1] == 0)
			n--;
		if (n == 0)
		{
			blank++;
			continue;
		}
		if (blank)
			fprintf(fp, "\033*b%dY", blank);
		blank = 0;
		n = Slm_PackBits(row, n, packed);
		fprintf(fp, "\033*b%dW", n);
		fwrite(packed, 1, n, fp);
	}
	fputs("\033*rC\f", fp);
	if (fclose(fp) != 0)
		Log_Printf(LOG_ERROR, "SLM: short write to %s\n", name);
	Log_Printf(LOG_INFO, "SLM: page %d added to %s\n", Slm.pageno, name);
}

/* A PBM image per page: <prefix>-NNN.pbm */
static void Slm_WritePbm(const char *prefix)
{
	char name[FILENAME_MAX + 16];
	FILE *fp;

	snprintf(name, sizeof(name), "%s-%03d.pbm", prefix, Slm.pageno);
	fp = fopen(name, "wb");
	if (!fp)
	{
		Log_Printf(LOG_ERROR, "SLM: can't write %s: %s\n", name, strerror(errno));
		return;
	}
	fprintf(fp, "P4\n%d %d\n", Slm.width, Slm.lines);
	if (fwrite(Slm.page, 1, Slm.size, fp) != (size_t)Slm.size)
		Log_Printf(LOG_ERROR, "SLM: short write to %s\n", name);
	fclose(fp);
	Log_Printf(LOG_INFO, "SLM: page %d written to %s\n", Slm.pageno, name);
}

static void Slm_WritePage(void)
{
	const char *out = ConfigureParams.Printer.szSlmOutPrefix;
	size_t len = strlen(out);

	Slm.pageno++;
	if (len > 4 && strcasecmp(out + len - 4, ".pcl") == 0)
		Slm_WritePcl(out);
	else
		Slm_WritePbm(out);
}

static void Slm_EndPage(uint8_t status)
{
	CycInt_RemovePendingInterrupt(INTERRUPT_SLM);
	if (status == SLM_STATUS_OK)
		Slm_WritePage();
	else
		Log_Printf(LOG_WARN, "SLM: page aborted, %ld of %ld bytes received\n",
			   Slm.got, Slm.size);
	if (status == SLM_STATUS_OK && Slm.multi && !Slm.last)
		Slm.state = SLM_PRINT;		/* next copy follows */
	else
		Slm.state = SLM_IDLE;
	Slm.got = 0;
	Slm_Reply(status, NULL, 0);
	Slm_Irq(true);
}

static void Slm_Command(void)
{
	uint8_t d[32];
	int op = Slm.cmd[0] & 0x1f;
	bool pio = (Slm.cmd[5] & 0x80) != 0;
	int n;

	LOG_TRACE(TRACE_SCSI_CMD, "SLM: command %02x %02x %02x %02x %02x %02x\n",
		  Slm.cmd[0], Slm.cmd[1], Slm.cmd[2], Slm.cmd[3], Slm.cmd[4], Slm.cmd[5]);

	switch (op)
	{
	 case 0x00:			/* TEST UNIT READY */
	 case 0x03:			/* REQUEST SENSE */
		Slm_Reply(SLM_STATUS_OK, NULL, 0);
		break;

	 case 0x12:			/* INQUIRY */
		memset(d, 0, sizeof(d));
		d[0] = 0x02;		/* printer */
		n = strlen(inquiry_name);
		d[4] = n;
		memcpy(&d[5], inquiry_name, n);
		n += 5;
		/* SLM.SYS asks first with control 0 (reply by DMA) and only
		 * on a non-zero status asks again with bit 7 set.  The reply
		 * is not sent by DMA: the DMA chip writes memory 16 bytes at a
		 * time and reaches only 24-bit addresses, so a driver in
		 * TT-RAM would never see it. */
		if (pio)
			Slm_Reply(SLM_STATUS_OK, d, n);
		else
			Slm_Reply(SLM_STATUS_ERROR, NULL, 0);
		break;

	 case 0x1a:			/* MODE SENSE */
		memset(d, 0, sizeof(d));
		d[0] = 10;
		d[1] = Slm.lines >> 8;
		d[2] = Slm.lines;
		d[3] = Slm.width >> 8;
		d[4] = Slm.width;
		Slm_Reply(Slm.state == SLM_STREAM ? SLM_STATUS_UNDERRUN : SLM_STATUS_OK,
			  d, 11);
		break;

	 case 0x15:			/* MODE SELECT */
		if (!pio)
		{
			Slm.sel_left = -1;	/* length byte comes first */
			Slm_Irq(true);
			return;
		}
		Slm_Reply(SLM_STATUS_OK, NULL, 0);
		break;

	 case 0x0a:			/* PRINT */
		Slm.multi = Slm.cmd[4] != 0;
		Slm.last = false;
		Slm.state = SLM_PRINT;
		Slm.got = 0;
		Slm_Reply(SLM_STATUS_OK, NULL, 0);
		break;

	 case 0x1b:			/* the next page is the last copy */
		Slm.last = true;
		Slm_Reply(SLM_STATUS_OK, NULL, 0);
		break;

	}
	Slm_Irq(true);
}

static bool Slm_KnownOpcode(int op)
{
	return op == 0x00 || op == 0x03 || op == 0x0a || op == 0x12 || op == 0x15
	       || op == 0x1a || op == 0x1b;
}

/**
 * A byte written to the ACSI bus while the SLM is selected.
 * A1 low starts a new command.
 */
void Slm_WriteCommandByte(int addr, uint8_t byte)
{
	if ((addr & 2) == 0)
	{
		Slm.ncmd = 0;
		Slm.sel_left = 0;
	}

	if (Slm.sel_left)
	{
		/* MODE SELECT data: a length byte, then that many */
		if (Slm.sel_left < 0)
			Slm.sel_left = byte + 1;
		LOG_TRACE(TRACE_SCSI_CMD, "SLM: mode select data %02x\n", byte);
		if (--Slm.sel_left == 0)
		{
			Slm_Reply(SLM_STATUS_OK, NULL, 0);
		}
		Slm_Irq(true);
		return;
	}

	if (Slm.ncmd == 0 && !Slm_KnownOpcode(byte & 0x1f))
	{
		/* Not a printer command (e.g. the boot ROM reading sector 0):
		 * stay silent like an empty ID.  Even acknowledging the bytes
		 * makes TOS 2.06 lose its boot drive. */
		LOG_TRACE(TRACE_SCSI_CMD, "SLM: ignoring command 0x%02x\n", byte & 0x1f);
		Slm.ncmd = -1;
		return;
	}
	if (Slm.ncmd < 0)
		return;
	if (Slm.ncmd < 6)
		Slm.cmd[Slm.ncmd++] = byte;
	if (Slm.ncmd == 6)
	{
		Slm.ncmd = 0;
		Slm_Command();
	}
	else
	{
		Slm_Irq(true);
	}
}

/**
 * The status register read while the SLM is selected: the status byte,
 * then any reply bytes.
 */
uint8_t Slm_ReadCommandByte(void)
{
	uint8_t b = Slm.status;

	if (Slm.pos < Slm.nout)
		b = Slm.out[Slm.pos++];
	if (Slm.pos >= Slm.nout)
		Slm_Irq(false);
	return b;
}

/* The DMA chip reads 16 bytes ahead into its FIFO while its sector
 * count is not zero, counting it down every 512 bytes.  The count is read
 * live: Calamus rewrites it while the page streams. */
static bool Slm_Fetch(void)
{
	if (Slm.addr == 0xffffffff || Slm.nfifo > 16
	    || FDC_DMA_GetSectorCount() == 0)
		return false;
	if (FDC_GetDMAAddress() != Slm.addr)
	{
		/* the CPU is setting up the next DMA */
		Slm.addr = 0xffffffff;
		return false;
	}
	if (!STMemory_CheckAreaType(Slm.addr, 16, ABFLAG_RAM | ABFLAG_ROM))
	{
		Log_Printf(LOG_WARN, "SLM: DMA from invalid address 0x%x\n", Slm.addr);
		Slm.addr = 0xffffffff;
		return false;
	}
	memcpy(&Slm.fifo[Slm.nfifo], &STRam[Slm.addr], 16);
	Slm.nfifo += 16;
	Slm.addr += 16;
	Slm.insector += 16;
	if (Slm.insector == 512)
	{
		Slm.insector = 0;
		FDC_DMA_SectorDone();
	}
	FDC_WriteDMAAddress(Slm.addr);
	return true;
}

/**
 * The DMA has been started (or restarted) while the SLM is selected.
 */
void Slm_DmaTransfer(void)
{
	if (Slm.state == SLM_IDLE || (FDC_DMA_GetMode() & 0x100) == 0)
		return;
	Slm_Irq(false);
	Slm.state = SLM_STREAM;
	Slm.addr = FDC_GetDMAAddress();
	Slm.insector = 0;
	Slm.nfifo = 0;
	Slm.dry = 0;
	Slm_Fetch();
	Slm_Fetch();
	CycInt_RemovePendingInterrupt(INTERRUPT_SLM);
	CycInt_AddRelativeInterrupt(SLM_CYCLES_PER_BLOCK, INT_CPU8_CYCLE, INTERRUPT_SLM);
}

/**
 * The printer takes the next 16 bytes.
 */
void Slm_InterruptHandler(void)
{
	CycInt_AcknowledgeInterrupt();
	if (Slm.state != SLM_STREAM)
		return;

	if (Slm.nfifo >= 16)
	{
		long n = Slm.size - Slm.got;
		if (n > 16)
			n = 16;
		memcpy(&Slm.page[Slm.got], Slm.fifo, n);
		Slm.got += n;
		Slm.nfifo -= 16;
		memmove(Slm.fifo, &Slm.fifo[16], Slm.nfifo);
		Slm.dry = 0;
		if (Slm.got >= Slm.size)
		{
			Slm_EndPage(SLM_STATUS_OK);
			return;
		}
	}
	else if (++Slm.dry >= SLM_UNDERRUN_BLOCKS)
	{
		Slm_EndPage(SLM_STATUS_UNDERRUN);
		return;
	}
	Slm_Fetch();
	CycInt_AddRelativeInterrupt(SLM_CYCLES_PER_BLOCK, INT_CPU8_CYCLE, INTERRUPT_SLM);
}
