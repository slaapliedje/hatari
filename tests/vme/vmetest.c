/*
 * VMETEST.TOS - what a program finds in the VME windows of a MegaSTE or a
 * TT: for each access size, a bus error or the value read back after a
 * write, at the start and the end of the A24 and the A16 window.  The
 * result goes to VMETEST.TXT.
 *
 * A 68000 gets the MegaSTE's windows, a later CPU the TT's.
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

/* a byte at addr, a word at addr+2 and a long at addr+4 */
static void probe(const char *what, unsigned long addr)
{
	static const unsigned long pattern[] = { 0, 0x5a, 0xa512, 0, 0x3c96c33c };
	unsigned long v;
	long size;

	for (size = 1; size <= 4; size *= 2)
	{
		unsigned long a = addr + (size == 1 ? 0 : size);

		out(what);
		out(" ");
		hex(a, 8);
		out(size == 1 ? ".b" : size == 2 ? ".w" : ".l");
		if (vme_read(a, size, &v) < 0)
			out(" read: bus error");
		else
		{
			out(" read ");
			hex(v, size * 2);
		}
		if (vme_write(a, size, pattern[size]) < 0)
			out(", write: bus error");
		else if (vme_read(a, size, &v) < 0)
			out(", read back: bus error");
		else
		{
			out(", read back ");
			hex(v, size * 2);
		}
		out("\r\n");
	}
}

/* a 68030's word and long at odd addresses: byte cycles on the bus */
static void odd(unsigned long addr)
{
	unsigned long b[6];
	int i;

	out("odd     ");
	hex(addr, 8);
	if (vme_write(addr, 2, 0xa512) < 0 || vme_write(addr + 2, 4, 0x3c96c33c) < 0)
	{
		out(": bus error\r\n");
		return;
	}
	for (i = 0; i < 6; i++)
		if (vme_read(addr + i, 1, &b[i]) < 0)
			b[i] = 0xbad;
	out(".w + .l, bytes");
	for (i = 0; i < 6; i++)
	{
		out(" ");
		hex(b[i], 2);
	}
	out("\r\n");
}

/* a long across the end of A24 and the start of A16: a word in each */
static void straddle(unsigned long addr)
{
	unsigned long hi, lo;

	out("across  ");
	hex(addr, 8);
	if (vme_write(addr, 4, 0x11223344) < 0
	    || vme_read(addr, 2, &hi) < 0 || vme_read(addr + 2, 2, &lo) < 0)
		out(".l: bus error\r\n");
	else
	{
		out(".l, words ");
		hex(hi, 4);
		out(" ");
		hex(lo, 4);
		out("\r\n");
	}
}

/* the same offset in A24 and A16 must be two different places */
static void apart(unsigned long a24, unsigned long a16)
{
	unsigned long v24, v16;

	out("A24 ");
	hex(a24, 8);
	out(" and A16 ");
	hex(a16, 8);
	if (vme_write(a24, 4, 0x24242424) < 0 || vme_write(a16, 4, 0x16161616) < 0
	    || vme_read(a24, 4, &v24) < 0 || vme_read(a16, 4, &v16) < 0)
		out(": bus error\r\n");
	else if (v24 == 0x24242424 && v16 == 0x16161616)
		out(": apart\r\n");
	else
		out(": the same memory\r\n");
}

static void __attribute__((noinline)) test(void)
{
	if (cpu_has_movec())
	{
		out("TT VME windows\r\n");
		probe("A24 start", 0xfe000000);
		probe("A24 end  ", 0xfefefff8);
		probe("A16 start", 0xfeff0000);
		probe("A16 end  ", 0xfefffff8);
		apart(0xfe000010, 0xfeff0010);
		odd(0xfe000021);
		straddle(0xfefefffe);
	}
	else
	{
		out("MegaSTE VME windows\r\n");
		probe("A24 start", 0x00a00000);
		probe("A24 end  ", 0x00defff8);
		probe("A16 start", 0x00df0000);
		probe("A16 end  ", 0x00dffff8);
		apart(0x00a00010, 0x00df0010);
	}
}

int main(void)
{
	long ssp;

	fh = Fcreate("VMETEST.TXT", 0);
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
