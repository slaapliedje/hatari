/*
 * NOVATEST.TOS - the Nova/ET4000 card in the VME slot of a MegaSTE or TT:
 * where it answers on the bus, its registers, its colour DAC, and its
 * video memory through the linear window in a packed 8 bit mode.  The
 * result goes to NOVATEST.TXT.
 *
 * A 68000 gets the MegaSTE's VME window, a later CPU the TT's.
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

#define NOVA_IO		0xdc0000	/* A24: the ISA I/O ports */
#define NOVA_MEM	0xc00000	/* A24: the video memory */

static unsigned long a24;		/* the A24 window in the CPU's address space */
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

static unsigned long inb(unsigned port)
{
	unsigned long v;

	if (vme_read(a24 + NOVA_IO + port, 1, &v) < 0)
		return 0xbad;
	return v;
}

static void outb(unsigned port, unsigned long v)
{
	vme_write(a24 + NOVA_IO + port, 1, v);
}

/* where on the bus the card answers */
static void answers(const char *space, unsigned long addr, unsigned long vme)
{
	unsigned long v;

	out(space);
	out(" ");
	hex(vme, space[1] == '2' ? 6 : 4);
	out(vme_read(addr, 1, &v) < 0 ? ": bus error\r\n" : ": answers\r\n");
}

/* an indexed register: write it and read it back */
static void indexed(const char *name, unsigned port, unsigned index, unsigned val)
{
	out(name);
	out(" ");
	hex(index, 2);
	out(": wrote ");
	hex(val, 2);
	outb(port, index);
	outb(port + 1, val);
	out(", read ");
	hex(inb(port + 1), 2);
	out("\r\n");
}

static void port(unsigned wport, unsigned rport, unsigned val)
{
	out("port ");
	hex(wport, 3);
	out(": wrote ");
	hex(val, 2);
	outb(wport, val);
	out(", read ");
	hex(rport, 3);
	out(" ");
	hex(inb(rport), 2);
	out("\r\n");
}

static void vram(unsigned long offset, long size, unsigned long val)
{
	unsigned long v;

	out("video memory ");
	hex(offset, 5);
	out(size == 1 ? ".b" : size == 2 ? ".w" : ".l");
	out(": wrote ");
	hex(val, size * 2);
	if (vme_write(a24 + NOVA_MEM + offset, size, val) < 0
	    || vme_read(a24 + NOVA_MEM + offset, size, &v) < 0)
		out(", bus error\r\n");
	else
	{
		out(", read ");
		hex(v, size * 2);
		out("\r\n");
	}
}

static void __attribute__((noinline)) test(void)
{
	unsigned long a16;
	int i;

	if (cpu_has_movec())
	{
		out("Nova in a TT\r\n");
		a24 = 0xfe000000;
		a16 = 0xfeff0000;
	}
	else
	{
		out("Nova in a MegaSTE\r\n");
		a24 = 0;
		a16 = 0xdf0000;
	}

	answers("A24", a24 + 0xa00000, 0xa00000);
	answers("A24", a24 + 0xbfffff, 0xbfffff);
	answers("A24", a24 + 0xc00000, 0xc00000);
	answers("A24", a24 + 0xcfffff, 0xcfffff);
	answers("A24", a24 + 0xd00000, 0xd00000);
	answers("A24", a24 + 0xdbffff, 0xdbffff);
	answers("A24", a24 + 0xdc0000, 0xdc0000);
	answers("A24", a24 + 0xdcffff, 0xdcffff);
	answers("A24", a24 + 0xdd0000, 0xdd0000);
	answers("A16", a16, 0);
	answers("A16", a16 + 0xffff, 0xffff);

	/* the setup of a packed 8 bit mode, as the drivers do it */
	port(0x3c3, 0x3c3, 0x01);		/* video subsystem on */
	port(0x3c2, 0x3cc, 0x63);		/* colour register addresses */
	outb(0x3bf, 0x03);			/* the KEY */
	outb(0x3d8, 0xa0);
	indexed("sequencer", 0x3c4, 0x02, 0x0f);	/* all planes */
	indexed("sequencer", 0x3c4, 0x04, 0x0e);	/* chain 4 */
	indexed("graphics", 0x3ce, 0x05, 0x40);	/* 256 colours, write mode 0 */
	indexed("graphics", 0x3ce, 0x06, 0x05);
	indexed("graphics", 0x3ce, 0x08, 0xff);	/* bit mask */
	indexed("CRTC", 0x3d4, 0x13, 0x50);	/* offset */
	indexed("CRTC", 0x3d4, 0x36, 0x10);	/* linear video memory */
	port(0x3cd, 0x3cd, 0x00);		/* segment select */

	/* colour 0x10 of the DAC */
	outb(0x3c8, 0x10);
	outb(0x3c9, 0x3f);
	outb(0x3c9, 0x20);
	outb(0x3c9, 0x01);
	outb(0x3c7, 0x10);
	out("DAC 10: wrote 3f 20 01, read");
	for (i = 0; i < 3; i++)
	{
		out(" ");
		hex(inb(0x3c9), 2);
	}
	out("\r\n");

	vram(0x00000, 1, 0x11);
	vram(0x00001, 1, 0x22);
	vram(0x00002, 1, 0x33);
	vram(0x00003, 1, 0x44);
	vram(0x00010, 2, 0xa5c3);
	vram(0x00020, 4, 0x01234567);
	vram(0xffffc, 4, 0x89abcdef);
	vram(0xfffff, 1, 0x5a);
}

int main(void)
{
	long ssp;

	fh = Fcreate("NOVATEST.TXT", 0);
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
