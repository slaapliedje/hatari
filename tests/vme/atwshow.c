/*
 * ATWSHOW.TOS - what the ATW800/2 graphics card shows: colour bars in a
 * 256x128 mode, from video memory at 0x10000, in each of the card's
 * depths: 1 bpp and 8 bpp through the LUT (big-endian RGB565 words),
 * 16 bpp (little-endian RGB565 pixels) and 32 bpp (bytes R, G, B, x).
 * Each is screenshotted with XBIOS Scrdmp, which "--bios-intercept on"
 * makes Hatari's screenshot shortcut.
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
extern void wait_vbls(long n);

#define W	256
#define H	128
#define START	0x10000UL		/* the display start */
#define VTG	(0x200000UL - 0x800)	/* in the 2 MB layout */
#define LUT	(0x200000UL - 0x1000)

/* black, red, green, blue, yellow, cyan, magenta, white */
static const unsigned char rgb[8][3] = {
	{ 0, 0, 0 }, { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 },
	{ 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 }, { 255, 255, 255 }
};

static unsigned long card;		/* the card in the CPU's address space */

static void wr(unsigned long a, long size, unsigned long v)
{
	vme_write(card + a, size, v);
}

static unsigned rgb565(int i)
{
	return (rgb[i][0] >> 3) << 11 | (rgb[i][1] >> 2) << 5 | rgb[i][2] >> 3;
}

/* one mode: depth code 0 = 1 bpp, 1 = 8 bpp, 2 = 16 bpp, 3 = 32 bpp */
static void show(int depth)
{
	unsigned long a = START;
	int x, y, bar;

	wr(VTG + 0x00, 2, 0);			/* off: the start latches when it goes on */
	for (y = 0; y < H; y++)
		for (x = 0; x < W; )
		{
			bar = x / (W / 8);
			switch (depth)
			{
			 case 0:			/* bars of LUT 0 and 1 */
				wr(a, 1, (bar & 1) ? 0xff : 0x00);
				a += 1;
				x += 8;
				break;
			 case 1:
				wr(a, 1, bar);
				a += 1;
				x += 1;
				break;
			 case 2:
				wr(a, 2, (rgb565(bar) & 0xff) << 8 | rgb565(bar) >> 8);
				a += 2;
				x += 1;
				break;
			 default:
				wr(a, 4, (unsigned long)rgb[bar][0] << 24 | rgb[bar][1] << 16 | rgb[bar][2] << 8);
				a += 4;
				x += 1;
				break;
			}
		}
	wr(VTG + 0x08, 2, W);			/* register 4: width */
	wr(VTG + 0x10, 2, H);			/* register 8: height */
	wr(VTG + 0x18, 2, START & 0xffff);	/* registers 12, 13: start */
	wr(VTG + 0x1a, 2, START >> 16);
	wr(VTG + 0x00, 2, 0x01 | depth << 4);	/* on */
	wait_vbls(3);
	Scrdmp();
}

static void __attribute__((noinline)) test(void)
{
	int i;

	card = (cpu_has_movec() ? 0xfe000000 : 0) + 0xa00000;
	for (i = 0; i < 8; i++)
		wr(LUT + 2 * i, 2, rgb565(i));
	for (i = 0; i < 4; i++)
		show(i);
	wr(VTG + 0x00, 2, 0);
}

int main(void)
{
	long ssp;

	/* Super(ssp) goes back to the user stack as it was at Super(0L),
	 * so the stack has to be as deep at both: the test is a call (not
	 * inlined, or GCC may leave pushed arguments for later) */
	ssp = Super(0L);
	test();
	Super(ssp);
	return 0;
}
