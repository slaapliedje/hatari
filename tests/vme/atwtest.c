/*
 * ATWTEST.TOS - the ATW800/2 graphics card in the VME slot of a MegaSTE or
 * TT: how a driver finds it and its size, where it must give bus errors,
 * its registers, and the 2D engine's copies and fills.  The result goes
 * to ATWTEST.TXT.
 *
 * A 68000 gets the MegaSTE's VME windows, a later CPU the TT's.
 *
 * Build: make -f Makefile.gcc CC=m68k-atari-mint-gcc
 *
 * This file is distributed under the GNU General Public License, version 2
 * or at your option any later version. Read the file gpl.txt for details.
 */
#include <osbind.h>

extern long vme_read(unsigned long addr, long size, unsigned long *val);
extern long vme_write(unsigned long addr, long size, unsigned long val);
extern long cpu_has_movec(void);

#define ID_CPM		0x2063706dUL	/* " cpm" */
#define TOP_INFO	0xe00		/* the structures, from the top of the memory */
#define TOP_LUT		0x1000
#define TOP_VTG		0x800
#define TOP_BLIT	0x700

static unsigned long a24, a16;		/* the windows in the CPU's address space */
static unsigned long card, size;	/* the card's A24 base and memory layout */
static long fh;

static void out(const char *s)
{
	const char *e = s;

	while (*e)
		e++;
	Fwrite(fh, e - s, s);
}

static void hex(unsigned long v, int digits)
{
	char b[9];
	int i;

	for (i = digits - 1; i >= 0; i--)
	{
		b[i] = "0123456789abcdef"[v & 15];
		v >>= 4;
	}
	b[digits] = 0;
	out(b);
}

/* read and write the card's A24 space; 0xbad... after a bus error */
static unsigned long rd(unsigned long a, long sz)
{
	unsigned long v;

	if (vme_read(a24 + a, sz, &v) < 0)
		return 0xbadbad;
	return v;
}

static void wr(unsigned long a, long sz, unsigned long v)
{
	vme_write(a24 + a, sz, v);
}

static void a24_answers(unsigned long a)
{
	unsigned long v;

	out("A24 ");
	hex(a, 6);
	out(vme_read(a24 + a, 1, &v) < 0 ? ": bus error\r\n" : ": answers\r\n");
}

/* the 2D engine: a copy or fill, then the engine's status */
static void blit(unsigned long src, unsigned long dst, int sstride, int dstride,
                 unsigned width, unsigned rows, unsigned cmd)
{
	unsigned long r = card + size - TOP_BLIT;

	wr(r + 0x00, 4, src);
	wr(r + 0x04, 4, dst);
	wr(r + 0x08, 2, sstride & 0xffff);
	wr(r + 0x0a, 2, dstride & 0xffff);
	wr(r + 0x0c, 2, width);
	wr(r + 0x0e, 2, rows);
	wr(r + 0x10, 2, cmd);
}

static void show(const char *what, unsigned long a, int n)
{
	int i;

	out(what);
	for (i = 0; i < n; i++)
	{
		out(" ");
		hex(rd(card + a + i, 1), 2);
	}
	out("\r\n");
}

static void __attribute__((noinline)) test(void)
{
	static const unsigned long bases[] = { 0xa00000, 0xc00000 };
	unsigned long cpld, v;
	int i;

	if (cpu_has_movec())
	{
		out("ATW800/2 in a TT\r\n");
		a24 = 0xfe000000;
		a16 = 0xfeff0000;
		cpld = 0xfad8;
	}
	else
	{
		out("ATW800/2 in a MegaSTE\r\n");
		a24 = 0;
		a16 = 0xdf0000;
		cpld = 0xfa98;
	}

	/* the CPLD version register answers whatever the jumpers */
	out("CPLD version: ");
	if (vme_read(a16 + cpld, 2, &v) < 0)
		out("bus error\r\n");
	else
	{
		hex(v & 7, 1);
		out("\r\n");
	}

	/* find the card the way the manual's set_adr() does: the id at the
	 * top of 2 MB at either ADDR jumper setting */
	card = size = 0;
	for (i = 0; i < 2; i++)
	{
		v = rd(bases[i] + 0x200000 - TOP_INFO + 24, 4);
		out("id at ");
		hex(bases[i] + 0x200000 - TOP_INFO + 24, 6);
		out(": ");
		hex(v, 8);
		out(v == ID_CPM ? " (the card)\r\n" : "\r\n");
		if (v == ID_CPM && !card)
		{
			card = bases[i];
			size = 0x200000;
		}
	}
	if (!card)
		return;

	/* the window: 2 MB, or 4 MB that starts in the 2 MB layout, its
	 * upper half mirroring the lower */
	a24_answers(card - 1);
	a24_answers(card + 0x1fffff);
	a24_answers(card + 0x200000);
	if (a24 == 0xfe000000 && card == 0xa00000)
	{
		/* the 4 MB window, a TT's only, ends below its A16 window */
		a24_answers(card + 0x3fffff);
		a24_answers(card + 0x400000);
		a24_answers(0xdffad8);		/* not the CPLD on a TT: A24 */
	}

	out("info block: \"");
	for (i = 0; i < 32; i++)
	{
		char c[2] = { 0, 0 };

		c[0] = rd(card + size - TOP_INFO + i, 1);
		out(c[0] >= ' ' && c[0] < 127 ? c : ".");
	}
	out("\"\r\n");

	/* video memory, the LUT (RGB565 words), and the write-only VTG and
	 * 2D engine registers */
	wr(card + 0x10, 4, 0x01234567);
	wr(card + size - TOP_LUT - 4, 4, 0x89abcdef);
	out("video memory: ");
	hex(rd(card + 0x10, 4), 8);
	out(" ");
	hex(rd(card + size - TOP_LUT - 4, 4), 8);
	out("\r\n");
	wr(card + size - TOP_LUT + 2, 2, 0xf81f);
	out("LUT 1: ");
	hex(rd(card + size - TOP_LUT + 2, 2), 4);
	out("\r\n");
	wr(card + size - TOP_VTG + 8, 2, 640);
	out("VTG 4 after writing 640: ");
	hex(rd(card + size - TOP_VTG + 8, 2), 4);
	out("\r\n");
	out("2D engine status: ");
	hex(rd(card + size - TOP_BLIT + 0x10, 2), 4);
	out("\r\n");

	/* a 64-byte source 0x00..0x3f at 0x1000 */
	for (i = 0; i < 64; i += 4)
		wr(card + 0x1000 + i, 4, (unsigned long)i << 24 | (i + 1) << 16 | (i + 2) << 8 | (i + 3));
	blit(0x1000, 0x2000, 0, 0, 8, 1, 1);
	show("copy up:   ", 0x2000, 9);
	blit(0x1007, 0x3007, 0, 0, 8, 1, 3);
	show("copy down: ", 0x3000, 9);
	blit(0x1000, 0x4000, 0, 0, 100, 1, 5);
	show("fill 60:   ", 0x403c, 8);
	show("fill 92:   ", 0x405c, 9);
	blit(0x1000, 0x5000, 0, 0x100, 4, 3, 1);
	show("3 rows:    ", 0x5100, 5);
	show("           ", 0x5200, 5);

	/* the 4 MB layout: VTG 15 = 3 moves the structures to the top of
	 * 4 MB, on a card with the 4 MB window */
	wr(card + size - TOP_VTG + 30, 2, 3);
	v = rd(card + 0x400000 - TOP_INFO + 24, 4);
	out("VTG 15 = 3, id at the top of 4 MB: ");
	hex(v, 8);
	out("\r\n");
	if (v == ID_CPM)
		wr(card + 0x400000 - TOP_VTG + 30, 2, 0);
	else
		wr(card + size - TOP_VTG + 30, 2, 0);
}

int main(void)
{
	long ssp;

	fh = Fcreate("ATWTEST.TXT", 0);
	if (fh < 0)
		return 1;
	/* Super(ssp) goes back to the user stack as it was at Super(0L),
	 * so the stack has to be as deep at both: the test is a call (not
	 * inlined, or GCC may leave pushed arguments for later) */
	ssp = Super(0L);
	test();
	Super(ssp);
	Fclose(fh);
	return 0;
}
