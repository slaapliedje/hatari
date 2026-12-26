/*
  Hatari - t425.c

  This file is distributed under the GNU General Public License, version 2
  or at your option any later version. Read the file gpl.txt for details.

  An INMOS IMS T425 transputer, as inside the ATW800/2's FPGA (the card's
  "virtual" transputer). Written from the IMS T425 data sheet (instruction
  tables, memory map, boot, peek and poke) and the Transputer Instruction
  Set - A Compiler Writer's Guide. Julian Highfield's and Andras Pahi's t4
  emulator was read to check behaviour; no code comes from it.

  What a real FPGA card showed (sp1 tools/tram, 2026-09-25): lddevid
  answers 2, the timers stand still until sttimer, and an FPU instruction
  stops the processor. Not emulated: the links' speed (a byte moves as
  soon as the far end takes the last one), instructions interrupted part
  way (a high priority process waits for the instruction to finish), the
  external memory's wait states, the Event pin and j0 breakpoints.

  The scheduler keeps its state where the real one does: the timer queues
  in TPtrLoc0/1, an interrupted low priority process in the IntSaveLocs,
  and the process queues in the Fptr/Bptr registers, which software reads
  and writes with saveh/savel and sthf/sthb/stlf/stlb (Helios does).
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "t425.h"

#define MINT		0x80000000u
#define NOTPROCESS	MINT
#define ENABLING	(MINT + 1)
#define WAITING		(MINT + 2)
#define READY		(MINT + 3)
#define TIMESET		(MINT + 1)
#define TIMENOTSET	(MINT + 2)
#define NONESELECTED	0xFFFFFFFFu
#define MEMSTART	0x80000070u
#define LINK_OUT0	0x80000000u
#define LINK_IN0	0x80000010u
#define TPTRLOC(p)	( 0x80000024u + 4 * (p) )
#define INTSAVE_W	0x8000002Cu
#define INTSAVE_I	0x80000030u
#define INTSAVE_A	0x80000034u
#define INTSAVE_B	0x80000038u
#define INTSAVE_C	0x8000003Cu
#define INTSAVE_ST	0x80000040u
#define INTSAVE_E	0x80000044u
#define DEVICE_ID	2		/* what the FPGA's lddevid answers */
/* Diagnostic S register flags. TESTSTS/TESTLDS transfer the full
 * status word, including bit 0 as expected by the original RSPY
 * integer datapath test. The reference interpreter drops bit 0.
 * Error and halt-on-error are maintained separately. */
#define S_ERROR_FLAG	0x80000000u
#define S_HALT_FLAG	0x01000000u
#define S_DIAG_MASK	(~(S_ERROR_FLAG | S_HALT_FLAG))

/* Workspace slots below Wptr, in bytes */
#define S_IPTR		(-4)
#define S_LINK		(-8)
#define S_STATE		(-12)		/* also Pointer.s: a message's address */
#define S_TLINK		(-16)
#define S_TIME		(-20)

#define SLICE_US	1024		/* a low priority timeslice */

#define AFTER(a, b)	( (int32_t)( (a) - (b) ) > 0 )

enum { BOOT_RUN, BOOT_WAIT, BOOT_POKE, BOOT_PEEK, BOOT_LOAD };

typedef struct
{
	uint32_t outPtr, outLen;	/* a message going out */
	uint32_t inPtr, inLen;		/* a message coming in */
	uint8_t outActive, inActive;
	int16_t outBuf;			/* sent, not yet taken by the far end; -1 */
	int16_t inBuf;			/* received, not yet taken here; -1 */
	uint8_t reply[4];		/* a peek's answer */
	uint8_t replyN, replyPos;
} link_t;

typedef struct {
    uint64_t bits, rawbits;
    uint32_t wide, rawflags;
    uint8_t rawvalid, initialized;
} fp_value;
typedef struct {
    fp_value r[3], rem_result, rem_quotient, scratch[3], saved[3];
    uint64_t diag_mantissa;
    uint8_t diag_mantissa_valid, saved_error, saved_round, saved_diag_round;
    uint8_t error,round,sqrt_pending,rem_steps, diagnostic_mode, diagnostic_round;
} fp_state;

typedef struct
{
	uint32_t A, B, C, O, I, W;	/* W: Wptr, word aligned */
	uint32_t D, E, S;		/* inner registers, seen by the test
					 * instructions (Helios uses them) */
	int pri;			/* 0: high, 1: low */
	uint8_t running;		/* a current process (else idle) */
	uint8_t interrupted;		/* a low priority process is saved */
	uint8_t highPreempt;	/* a real high-priority scheduling request */
	uint8_t halted, reset, analyse;
	uint8_t error, haltOnError, j0break;
	uint8_t timersGo, timerOn[2];
	uint8_t boot, bootLink, bootN;
	uint8_t bootBuf[8];
	uint32_t bootAddr, bootLeft;
	uint32_t haltI, haltW;		/* where it stopped, for Analyse */
	uint32_t Fptr[2], Bptr[2];
	uint32_t Clock[2];
	uint32_t lowTick;		/* microseconds into the low clock's tick */
	uint64_t cyc;
	uint64_t tickDue;		/* the cycle of the next microsecond */
	uint64_t sliceStart;
	uint32_t m2dRows, m2dDstStride, m2dSrcStride;
	link_t link[T425_LINKS];
	/* Quiescent-link TESTHARDCHAN diagnostic register stacks:
	 * CountReg, PtrReg, DBuffReg. The byte-level transport has no
	 * microarchitecture-level word buffers, so keep its state separate. */
	uint32_t hardChan[2 * T425_LINKS][3];
	uint32_t diagData, diagNextLow;
	uint8_t diagTimeout, diagLowEnabled;
	uint8_t diagWBit; /* T805 diagnostic descriptor bit 1, not part of aligned Wptr */
	uint8_t model805; /* zero is the existing FPGA T425 */
	fp_state fp, fp_interrupted;
    uint32_t lastIP,lastOP,faultA;
    uint8_t lastIns,lastValid,unsupported;
} t425_t;

/* All mutable processor state belongs to one instance.  The root
 * context preserves the original single-processor API.
 * Callers select only on the emulator thread; never switch inside a bus
 * callback or re-enter the core while an instruction is executing. */
struct t425_context
{
	t425_t state;
	uint8_t *ram, *shm;
	uint32_t ram_size, shm_base, shm_size;
	t425_bus_t bus;
	int cycles_per_us;
	bool trace_enabled;
#ifdef T425_HISTORY
	uint32_t watch;
	struct { uint32_t I, A, B, C, W; uint8_t ins; } hist[4096];
	unsigned hist_n;
	bool dumped_word, dumped_byte;
#endif
};

static t425_context_t Root = { .cycles_per_us = 25 };
static t425_context_t *Active = &Root;
#define T (Active->state)
#define Ram (Active->ram)
#define RamSize (Active->ram_size)
#define Shm (Active->shm)
#define ShmBase (Active->shm_base)
#define ShmSize (Active->shm_size)
#define Bus (Active->bus)
#define CycPerUs (Active->cycles_per_us)
#define Trace (Active->trace_enabled)
#ifdef T425_HISTORY
#define Watch (Active->watch)
#define Hist (Active->hist)
#define HistN (Active->hist_n)
#endif
#ifdef T425_HISTORY
static void history_dump(void);
#endif
static void boot_poll(void);


static void tlog(const char *fmt, ...)
{
	char buf[256];
	va_list ap;

	if (!Bus.log)
		return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	Bus.log(buf);
}


/* ---- memory (little-endian) ---- */

static uint32_t rd32_slow(uint32_t a)
{
	uint32_t o = a - ShmBase;

	if (Shm && o < ShmSize)
		return Shm[o] | Shm[o+1] << 8 | Shm[o+2] << 16 | (uint32_t)Shm[o+3] << 24;
	return Bus.read ? Bus.read(a, 4) : 0;
}

static inline uint32_t rd32(uint32_t a)
{
	uint32_t o;

	a &= ~3u;
	o = a - MINT;
	if (o < RamSize)
		return Ram[o] | Ram[o+1] << 8 | Ram[o+2] << 16 | (uint32_t)Ram[o+3] << 24;
	return rd32_slow(a);
}

static void wr32_slow(uint32_t a, uint32_t v)
{
	uint32_t o = a - ShmBase;

	if (Shm && o < ShmSize)
	{
		Shm[o] = v; Shm[o+1] = v >> 8; Shm[o+2] = v >> 16; Shm[o+3] = v >> 24;
	}
	else
	{
#ifdef T425_HISTORY
		if (( a >> 28 ) != 4 && !Active->dumped_word)
		{
			Active->dumped_word = true;
			tlog("t425: write to %08x, nothing there\n", a);
			history_dump();
		}
#endif
		if (Bus.write)
			Bus.write(a, v, 4);
	}
}

#ifdef T425_HISTORY
#define WATCH(a, v)	do { if (Watch && ( (a) & ~3u ) == Watch) tlog("t425: watch %08x <- %08x at %08x\n", (a), (v), T.I); } while (0)
#else
#define WATCH(a, v)
#endif

static inline void wr32(uint32_t a, uint32_t v)
{
	uint32_t o;

	a &= ~3u;
	WATCH(a, v);
	o = a - MINT;
	if (o < RamSize)
	{
		Ram[o] = v; Ram[o+1] = v >> 8; Ram[o+2] = v >> 16; Ram[o+3] = v >> 24;
	}
	else
		wr32_slow(a, v);
}

static inline uint8_t rd8(uint32_t a)
{
	uint32_t o = a - MINT;

	if (o < RamSize)
		return Ram[o];
	o = a - ShmBase;
	if (Shm && o < ShmSize)
		return Shm[o];
	return Bus.read ? Bus.read(a, 1) : 0;
}

static inline void wr8(uint32_t a, uint8_t v)
{
	uint32_t o = a - MINT;

	WATCH(a, v);
	if (o < RamSize)
		Ram[o] = v;
	else if (Shm && ( o = a - ShmBase ) < ShmSize)
		Shm[o] = v;
	else
	{
#ifdef T425_HISTORY
		if (( a >> 28 ) != 4 && !Active->dumped_byte)
		{
			Active->dumped_byte = true;
			tlog("t425: byte write to %08x, nothing there\n", a);
			history_dump();
		}
#endif
		if (Bus.write)
			Bus.write(a, v, 1);
	}
}

/* A block move (move, messages), from the start: a move to just above
 * its source repeats the first bytes, which programs use to fill memory */
static void copy(uint32_t dst, uint32_t src, uint32_t n)
{
	uint32_t d = dst - MINT, s = src - MINT;

	if (d < RamSize && s < RamSize && n <= RamSize - d && n <= RamSize - s)
	{
		if (d <= s || d - s >= n)
			memmove(Ram + d, Ram + s, n);
		else
		{
			uint8_t *p = Ram + d, *q = Ram + s;

			while (n--)
				*p++ = *q++;
		}
		return;
	}
	while (n--)
		wr8(dst++, rd8(src++));
}


/* ---- the scheduler ---- */

static void schedule(uint32_t wdesc)
{
	uint32_t w = wdesc & ~3u;
	int p = wdesc & 1;

	if (T.Fptr[p] == NOTPROCESS)
		T.Fptr[p] = w;
	else
		wr32(T.Bptr[p] + S_LINK, w);
	T.Bptr[p] = w;
	if (p == 0)
		T.highPreempt = 1;
}

/* The current process stops; the main loop picks the next */
static void deschedule(void)
{
	wr32(T.W + S_IPTR, T.I);
	T.running = 0;
}

static uint32_t status(void)
{
	return ( T.error ? 1 : 0 ) | ( T.haltOnError ? 2 : 0 );
}

static void set_error(void)
{
	T.error = 1;
	if (T.haltOnError)
	{
		T.halted = 1;
		T.haltI = T.I;
		T.haltW = T.W | T.pri;
		tlog("t425: halted on error at %08x\n", T.I);
#ifdef T425_HISTORY
		history_dump();
#endif
	}
}

/* A high priority process is ready: the low priority one stops where it is */
static void interrupt_low(void)
{
	wr32(INTSAVE_W, T.W | 1 | (T.model805 ? T.diagWBit : 0));
	wr32(INTSAVE_I, T.I);
	wr32(INTSAVE_A, T.A);
	wr32(INTSAVE_B, T.B);
	wr32(INTSAVE_C, T.C);
	wr32(INTSAVE_ST, status());
	wr32(INTSAVE_E, T.E);
	if(T.model805) { T.fp_interrupted=T.fp; }
	T.interrupted = 1;
	T.running = 0;
}

static bool pick(void)
{
	int p;

	/* No running low-priority process to interrupt here. */
	T.highPreempt = 0;

	if (T.Fptr[0] != NOTPROCESS)
		p = 0;
	else if (T.interrupted)
	{
		uint32_t st = rd32(INTSAVE_ST);

		uint32_t desc = rd32(INTSAVE_W);
		T.W = desc & ~3u;
		T.diagWBit = T.model805 ? desc & 2u : 0;
		T.I = rd32(INTSAVE_I);
		T.A = rd32(INTSAVE_A);
		T.B = rd32(INTSAVE_B);
		T.C = rd32(INTSAVE_C);
		T.E = rd32(INTSAVE_E);
		T.error = st & 1;
		T.haltOnError = ( st >> 1 ) & 1;
		if(T.model805) { T.fp=T.fp_interrupted; }
		T.interrupted = 0;
		T.pri = 1;
		T.running = 1;
		return true;
	}
	else if (T.Fptr[1] != NOTPROCESS)
	{
		p = 1;
		T.sliceStart = T.cyc;
	}
	else
	{
		T.pri = 1;
		return false;
	}
	T.W = T.Fptr[p];
	T.diagWBit = 0;
	if (T.W == T.Bptr[p])
		T.Fptr[p] = NOTPROCESS;
	else
		T.Fptr[p] = rd32(T.W + S_LINK);
	T.I = rd32(T.W + S_IPTR);
	T.pri = p;
	T.running = 1;
#ifdef T425_HISTORY
	if (T.W - MINT >= RamSize || T.I - MINT >= RamSize)
	{
		tlog("t425: picked W=%08x I=%08x from the %s queue (next %08x)\n",
		     T.W, T.I, p ? "low" : "high", T.Fptr[p]);
		history_dump();
		T.halted = 1;
	}
#endif
	return true;
}

/* At j and lend: a low priority process that has had its timeslice goes
 * to the back of the queue */
static void timeslice(void)
{
	if (T.pri == 1 && T.Fptr[1] != NOTPROCESS
	    && T.cyc - T.sliceStart >= (uint64_t)SLICE_US * CycPerUs)
	{
		wr32(T.W + S_IPTR, T.I);
		schedule(T.W | 1);
		T.running = 0;
	}
}


/* ---- timers ---- */

/* Wait in the timer queue of priority p until the clock is AFTER time
 * (Time.s holds the first clock value that is) */
static void timer_insert(uint32_t w, int p, uint32_t time)
{
	uint32_t prev = 0, q = rd32(TPTRLOC(p));

	time++;
	wr32(w + S_TIME, time);
	while (q != NOTPROCESS && (int32_t)( time - rd32(q + S_TIME) ) >= 0)
	{
		prev = q;
		q = rd32(q + S_TLINK);
	}
	wr32(w + S_TLINK, q);
	if (prev)
		wr32(prev + S_TLINK, w);
	else
		wr32(TPTRLOC(p), w);
}

static void timer_remove(uint32_t w, int p)
{
	uint32_t prev = 0, q = rd32(TPTRLOC(p));

	while (q != NOTPROCESS)
	{
		uint32_t next = rd32(q + S_TLINK);

		if (q == w)
		{
			if (prev)
				wr32(prev + S_TLINK, next);
			else
				wr32(TPTRLOC(p), next);
			return;
		}
		prev = q;
		q = next;
	}
}

static void timers_check(void)
{
	int p;

	for (p = 0; p < 2; p++)
	{
		uint32_t q;

		if (!T.timerOn[p])
			continue;
		while (( q = rd32(TPTRLOC(p)) ) != NOTPROCESS
		       && (int32_t)( T.Clock[p] - rd32(q + S_TIME) ) >= 0)
		{
			wr32(TPTRLOC(p), rd32(q + S_TLINK));
			/* an ALT waiting on a time: its time has come */
			if (rd32(q + S_STATE) == WAITING)
				wr32(q + S_STATE, READY);
			schedule(q | p);
		}
	}
}

static void clocks_advance(uint32_t us)
{
	if (!T.timersGo)
		return;
	if ((T.Clock[0] & 1023u) + (uint64_t)us >= 1024u)
		T.diagTimeout = 1;
	T.Clock[0] += us;
	T.lowTick += us;
	T.Clock[1] += T.lowTick / 64;
	T.lowTick %= 64;
}

/* The microseconds until a timer queue wakes something (UINT32_MAX: none) */
static uint32_t timers_next(void)
{
	uint32_t best = UINT32_MAX;
	int p;

	if (!T.timersGo)
		return best;
	for (p = 0; p < 2; p++)
	{
		uint32_t q = rd32(TPTRLOC(p));
		int32_t d;
		uint32_t us;

		if (!T.timerOn[p] || q == NOTPROCESS)
			continue;
		d = (int32_t)( rd32(q + S_TIME) - T.Clock[p] );
		if (d <= 0)
			return 0;
		us = p == 0 ? (uint32_t)d : (uint32_t)d * 64 - T.lowTick;
		if (us < best)
			best = us;
	}
	return best;
}

static inline void tick(void)
{
	uint64_t us = ( T.cyc - T.tickDue ) / CycPerUs + 1;

	clocks_advance((uint32_t)us);
	T.tickDue += us * CycPerUs;
	/* START stops delivery of timer alarms while the CPU is booting.
	 * Keep the timer clocks and the software timer-enable flags intact. */
	if (T.boot == BOOT_RUN)
		timers_check();
}


/* ---- channels and ALTs ---- */

static inline int link_out_of(uint32_t chan)
{
	return chan - LINK_OUT0 < 16 && !( chan & 3 ) ? (int)( chan - LINK_OUT0 ) / 4 : -1;
}

static inline int link_in_of(uint32_t chan)
{
	return chan - LINK_IN0 < 16 && !( chan & 3 ) ? (int)( chan - LINK_IN0 ) / 4 : -1;
}

/* A guard of the ALTing process wdesc became ready */
static void alt_ready(uint32_t wdesc)
{
	uint32_t w = wdesc & ~3u;
	uint32_t st = rd32(w + S_STATE);

	if (st == ENABLING)
		wr32(w + S_STATE, READY);
	else if (st == WAITING)
	{
		wr32(w + S_STATE, READY);
		timer_remove(w, wdesc & 1);
		schedule(wdesc);
	}
}

static void link_pump_out(int l)
{
	link_t *k = &T.link[l];

	if (!k->outActive || k->outBuf >= 0)
		return;
	if (k->outLen)
	{
		k->outBuf = rd8(k->outPtr++);
		k->outLen--;
	}
	else
	{
		uint32_t wd = rd32(LINK_OUT0 + 4 * l);

		k->outActive = 0;
		wr32(LINK_OUT0 + 4 * l, NOTPROCESS);
		schedule(wd);
	}
}

static void link_pump_in(int l)
{
	link_t *k = &T.link[l];
	uint32_t wd;

	if (k->inActive)
	{
		while (k->inLen && k->inBuf >= 0)
		{
			wr8(k->inPtr++, k->inBuf);
			k->inLen--;
			k->inBuf = -1;
		}
		if (!k->inLen)
		{
			wd = rd32(LINK_IN0 + 4 * l);
			k->inActive = 0;
			wr32(LINK_IN0 + 4 * l, NOTPROCESS);
			schedule(wd);
		}
	}
	else if (k->inBuf >= 0 && ( wd = rd32(LINK_IN0 + 4 * l) ) != NOTPROCESS)
		alt_ready(wd);
}

/* out/in: A = length, B = channel, C = the message */
static void chan_out(uint32_t len, uint32_t chan, uint32_t ptr)
{
	uint32_t wd, w, st;
	int l = link_out_of(chan);

	T.cyc += 19 + ( len + 3 ) / 2;
	if (l >= 0)
	{
		link_t *k = &T.link[l];

		wr32(chan, T.W | T.pri);
		k->outPtr = ptr;
		k->outLen = len;
		k->outActive = 1;
		deschedule();
		link_pump_out(l);
		return;
	}
	wd = rd32(chan);
	if (wd == NOTPROCESS)
	{
		wr32(chan, T.W | T.pri);
		wr32(T.W + S_STATE, ptr);
		deschedule();
		return;
	}
	w = wd & ~3u;
	st = rd32(w + S_STATE);
	if (st == ENABLING || st == WAITING || st == READY)
	{
		/* the other end is ALTing: wait in the channel for it */
		wr32(chan, T.W | T.pri);
		wr32(T.W + S_STATE, ptr);
		alt_ready(wd);
		deschedule();
		return;
	}
	copy(st, ptr, len);
	wr32(chan, NOTPROCESS);
	schedule(wd);
}

static void chan_in(uint32_t len, uint32_t chan, uint32_t ptr)
{
	uint32_t wd;
	int l = link_in_of(chan);

	T.cyc += 19 + ( len + 3 ) / 2;
	if (l >= 0)
	{
		link_t *k = &T.link[l];

		wr32(chan, T.W | T.pri);
		k->inPtr = ptr;
		k->inLen = len;
		k->inActive = 1;
		deschedule();
		link_pump_in(l);
		return;
	}
	wd = rd32(chan);
	if (wd == NOTPROCESS)
	{
		wr32(chan, T.W | T.pri);
		wr32(T.W + S_STATE, ptr);
		deschedule();
		return;
	}
	copy(ptr, rd32(( wd & ~3u ) + S_STATE), len);
	wr32(chan, NOTPROCESS);
	schedule(wd);
}


/* ---- arithmetic helpers ---- */

static inline void push(uint32_t v)
{
	T.C = T.B;
	T.B = T.A;
	T.A = v;
}

static inline void pop(void)
{
	T.A = T.B;
	T.B = T.C;
}

static uint32_t bitcount(uint32_t x)
{
	uint32_t n = 0;

	while (x)
	{
		x &= x - 1;
		n++;
	}
	return n;
}

static uint32_t bitrev(uint32_t x)
{
	uint32_t r = 0;
	int i;

	for (i = 0; i < 32; i++, x >>= 1)
		r = ( r << 1 ) | ( x & 1 );
	return r;
}

static int highbit(uint32_t x)
{
	int n = -1;

	while (x)
	{
		x >>= 1;
		n++;
	}
	return n;
}

/* the CRC step of crcword/crcbyte: A = data (from its top), B = CRC,
 * C = generator */
static void crc(int bits)
{
	uint32_t data = T.A, c = T.B;

	while (bits--)
	{
		uint32_t carry = c >> 31;

		c = ( c << 1 ) | ( data >> 31 );
		data <<= 1;
		if (carry)
			c ^= T.C;
	}
	T.A = c;
	T.B = T.C;
}


/* ---- instructions ---- */

static void bad(uint32_t op)
{
	T.unsupported=1;
    T.faultA=T.A;
    if(T.model805)
        tlog("T805: unsupported OPR #%x at %08x (A=%08x B=%08x C=%08x W=%08x); halted\n",op,T.lastIP,T.A,T.B,T.C,T.W);
    else
        tlog("t425: no instruction opr #%x at %08x: halted\n", op, T.I);
#ifdef T425_HISTORY
	history_dump();
#endif
	T.halted = 1;
	T.haltI = T.I;
	T.haltW = T.W | T.pri;
}

/* T425C single-microinstruction diagnostic entries (OPR 0x800 | MPC).
 * This is a functional implementation of the observed subset, not a
 * gate-level model. Conditional target bits appear in S[30:29].
 * An entry may leave O unchanged, so the instruction after it consumes O.
 * Reference: T425C decoded microcode listing and differential boot probes.
 */
static bool diagnostic_microstep(uint32_t op)
{
	uint32_t a = T.A, b = T.B, c = T.C, d = T.D;
	uint64_t x;
	unsigned cond = 0;
	uint32_t oldO = op;

	switch (op)
	{
	case 0x9D4: /* constant zero into A */
	case 0x9D2:
		T.A = 0;
		T.O = 0;
		goto finish;
	case 0x80E: /* copy A to data latch; constant one into A */
		T.diagData = a;
		T.A = 1;
		cond = 1;
		break;
	/* A status-writing microstep exposes the written status bits.
	 * The reference interpreter additionally exposes its branch-target
	 * latch on some writes; the physical-chip RSPY checks expect only
	 * the status write. Keep the existing stored condition bits. */
	case 0x946:
		T.S |= 2u;
		goto status_written;
	case 0x864:
		T.S |= 4u;
		goto status_written;
	case 0x9A3:
		T.S |= 16u;
		goto status_written;
	case 0x8FB:
		T.S |= 32u;
		goto status_written;
	case 0xAAB:
		T.S |= 64u;
		goto status_written;
	case 0x858:
		T.S |= 128u;
		T.O = 0;
		return true;
	case 0x85C:
		T.S |= 0x0000ff00u;
		goto status_written;
	case 0x85D:
		T.S |= 0x007f0000u;
		goto status_written;
	case 0x9D7: /* two's complement of B */
		T.B = 0u - b;
		cond = 2;
		break;
	case 0x9BE: /* shift left B, insert one */
		T.B = (b << 1) | 1u;
		cond = 3;
		break;
	case 0x967: /* logical right shift C, clear operand */
		T.C = c >> 1;
		T.O = 0;
		goto finish;
	case 0x953: /* right shift C:B, insert one in C */
		T.B = (b >> 1) | (c << 31);
		T.C = (c >> 1) | MINT;
		cond = 1;
		break;
	case 0x83B: /* subtract setup: exchange A/B, move C to O */
		T.A = b;
		T.B = a;
		T.C = 0;
		T.O = c;
		cond = 1;
		goto finish;
	case 0x9B7: /* unsigned multiply add/shift microstep */
	case 0x89B: /* signed multiply add/shift microstep */
		if (op == 0x9B7)
			x = (uint64_t)c + a;
		else
			x = (uint64_t)((int64_t)(int32_t)c + (int64_t)(int32_t)a);
		T.B = (b >> 1) | ((uint32_t)x << 31);
		T.C = (uint32_t)(x >> 1);
		T.D = d + 4;
		cond = (T.D >= d) | ((b & 2) ? 2 : 0);
		break;
	case 0x96E: /* one add-with-carry microstep */
		x = (uint64_t)a + b;
		T.A = (uint32_t)x;
		cond = (x >> 32) == 0;
		break;
	case 0x809: /* comparison setup, signed A - B */
		T.E = a - b;
		T.B = c;
		cond = (int32_t)a >= (int32_t)b;
		break;
	case 0x841: /* shift-left setup */
		T.E = a;
		cond = 2 | (a != 0);
		break;
	case 0xA30: /* block move counter/decrement */
		T.D = d - (b & 3u);
		T.O = oldO + 4;
		/* No outstanding two-read sequence in the byte-level model. */
		cond = 2 | (T.O >= oldO);
		goto finish;
	case 0x931: /* word increment and logical right shift */
		T.B = b >> 1;
		T.D = d + 4;
		cond = T.D >= d;
		break;
	case 0x9ED: /* nonrestoring division add step */
	case 0x9EF: /* nonrestoring division subtract step */
		x = ((uint64_t)c << 1) | (b >> 31);
		x = op == 0x9ED ? x + a : x - a;
		T.C = (uint32_t)x;
		T.B = (b << 1) | (op == 0x9EF);
		T.D = d + 4;
		cond = (T.D >= d) | ((x & (UINT64_C(1) << 32)) == 0 ? 2 : 0);
		break;
	case 0x808: /* product setup */
		T.D = a & MINT;
		T.A = a >> 1;
		cond = ((a & 1) ? 2 : 0) | (T.D != 0);
		break;
	case 0xAC5: /* signed multiplication setup */
		T.D = 0u - 124;
		cond = 1 | ((b & 1) ? 2 : 0);
		break;
	case 0x899: /* multiplier pair shift */
		T.B = (b >> 1) | (c << 31);
		T.C = (c >> 1) | (c & MINT);
		T.D = d + 4;
		cond = (T.D >= d) | ((b & 2) ? 2 : 0);
		break;
	case 0xA68: /* capture sign of B, copy A to O */
		T.O = a;
		cond = 1 | ((b & MINT) ? 2 : 0);
		goto finish;
	case 0x951: /* double-word left shift, O increment */
		T.C = (c << 1) | (b >> 31);
		T.B = b << 1;
		T.O = oldO + 4;
		cond = 1 | ((c & MINT) ? 2 : 0);
		goto finish;
	case 0x8C6: /* mark block move state */
		T.S |= 8;
		/* Status write takes precedence over branch-target latch. */
		goto status_written;
	case 0x83C: /* GAJW entry only: capture proposed descriptor */
		T.diagData = a;
		T.A = T.W;
		cond = 1 | (T.pri ? 2 : 0);
		break;
	case 0x919:
	case 0x91B: /* finish descriptor write at selected priority */
		T.W = T.diagData & ~3u;
		T.pri = (T.diagData + (op == 0x91B)) & 1u;
		T.O = 0;
		goto finish;
	case 0x868: /* channel vs timer request selection */
		T.D = 0u - 4;
		/* Link requests are serviced synchronously; no pending
		 * microarchitecture-level channel arbitration in this model. */
		break;
	case 0x8EA: /* load low-priority diagnostic timer compare latch */
		T.diagNextLow = T.diagData;
		T.diagLowEnabled = 1;
		cond = 2;
		break;
	case 0x91A: /* clear low-priority diagnostic timer compare latch */
		T.diagLowEnabled = 0;
		T.diagData = rd32(TPTRLOC(1));
		cond = 3;
		break;
	case 0x8AA: /* request selection, with workspace priority in O */
		T.O = (uint32_t)T.pri;
		cond = (unsigned)T.pri | (T.highPreempt ? 2 : 0);
		goto finish;
	case 0x8F6: /* reset timeslice timeout latch, inspect low run queue */
		T.diagTimeout = 0;
		cond = T.Fptr[1] != NOTPROCESS;
		break;
	case 0x99B: /* timeout latch branch */
		cond = 1 | (T.diagTimeout ? 2 : 0);
		break;
	default:
		return false;
	}
	T.O = oldO;
	goto finish;
status_written:
	T.O = oldO;
	return true;
finish:
	T.S = (T.S & ~0x60000000u) | ((uint32_t)cond << 29);
	return true;
}

/* Measured T805 reference single-microinstruction entries. The
 * numeric microaddresses are model-specific; never apply these to T425.
 * Only the observed effects are modeled. Unknown entries still halt. */
static bool diagnostic_microstep805(uint32_t op)
{
    unsigned cond = 0;
    uint32_t a = T.A, b = T.B, c = T.C, d = T.D;
    uint64_t sum;
    T.O = op;
    switch (op) {
    /* T805 datapath and condition-latch entries. The same numeric
     * addresses can have very different effects on the T425. */
    case 0x931:
    case 0x933:
    case 0x95e: {
        /* Raw diagnostic descriptor load. 0x933 adds one to the full
         * 32-bit input, including carry into higher descriptor bits.
         * Bit 1 is visible to the diagnostics but not to normal Wptr. */
        uint32_t desc = op == 0x95e ? T.E : T.diagData + (op == 0x933);
        T.W = desc & ~3u; T.pri = desc & 1u; T.diagWBit = desc & 2u;
        if(op != 0x95e) T.O = 0;
        break;
    }
    case 0x8d2:
        T.O = (uint32_t)T.pri; cond = (unsigned)T.pri; break;
    case 0x906:
        T.diagData = T.W; break;
    case 0x932:
        T.diagTimeout=0;
        cond = 1; break;
    case 0x90e:
        /* Quiescent T805 request branch: no pending request. */
        break;
    case 0x99b:
        /* Physical T805 RSPY timer test expects the timeout branch after
         * the timer wraps. The software reference lacks that transition. */
        cond = 1 | (T.diagTimeout ? 2 : 0); break;
    case 0x808:
        T.D = a & MINT; T.A = a >> 1;
        cond = ((a & 1) ? 2 : 0) | (T.D != 0); break;
    case 0x809:
        T.E = a - b; T.B = c;
        cond = (int32_t)a >= (int32_t)b; break;
    case 0x80e:
        T.diagData = a; T.A = 1; break;
    case 0x83b:
        T.A = b; T.B = a; T.C = 0; T.O = c; break;
    case 0x83c:
        T.diagData = a; T.A = T.W;
        cond = 1 | (T.pri ? 2 : 0); break;
    case 0x841:
        T.E = a; cond = 2 | (a != 0); break;
    case 0x858:
        T.S |= 128u; T.O = 0; break;
    /* Direct status writes: RSPY expects the written S bits, not the
     * extra branch bits returned by the reference interpreter. */
    case 0x85c:
        T.S |= 0x0000ff00u; break;
    case 0x85d:
        T.S |= 0x007f0000u; break;
    case 0x862:
        T.S |= 4; break;
    case 0x865:
        T.diagData = 0x80000003u; break;
    case 0x868:
        T.D = 0u - 4u; break;
    case 0x8c2:
        T.E = a + 1u; cond = 3; break;
    case 0x8c5:
    case 0x99d:
        T.B = (b >> 1) | (c << 31);
        T.C = (c >> 1) | (c & MINT);
        T.D = d + 4;
        cond = (T.D >= 4) | ((b & 2) ? 2 : 0); break;
    case 0x8c7:
        sum = (uint64_t)((int64_t)(int32_t)c + (int64_t)(int32_t)a);
        T.B = (b >> 1) | ((uint32_t)sum << 31);
        T.C = (uint32_t)(sum >> 1);
        T.D = d + 4;
        cond = (T.D >= 4) | ((b & 2) ? 2 : 0); break;
    case 0x8c8:
        T.D = d + 4; cond = T.D >= 4; break;
    case 0x8df:
        T.D = d + 4; cond = 3; break;
    case 0x8e6:
        T.S |= 8; break;
    case 0x8fc:
    case 0x93c:
        /* Branch-target latch clears in the quiescent diagnostic path. */
        break;
    case 0x910:
        T.B = c - 16u; break;
    case 0x913:
        T.S |= 32u; break;
    case 0x91f:
        T.diagData = MINT | 2u; cond = 1; break;
    case 0x925:
        T.B = c; T.diagData = T.W | T.pri | T.diagWBit; cond = 1; break;
    case 0x926:
        T.E = T.diagData; T.diagData = T.W; break;
    case 0x927:
        T.B = c; cond = 1; break;
    case 0x939:
        cond = b - MINT <= 0x20u; break;
    case 0x93a:
        T.B = c; T.O = 0; break;
    case 0x949:
        T.B = b >> 1; T.D = d + 4;
        cond = T.D >= 4; break;
    case 0x94a:
        T.A = b; T.B = 2; T.O = 0; break;
    case 0x94b:
        T.B = (b >> 1) | MINT; T.D = d + 4;
        cond = 2 | (T.D >= 4); break;
    case 0x953:
        T.A = a >> 1; T.B = b << 1; T.D = d + b;
        cond = (a & 1) ? 2 : 0; break;
    case 0x95a:
        T.S |= 2; break;
    case 0x965:
        T.B = b << 1; T.C = (c << 1) | (b >> 31);
        T.O = op + 4;
        cond = 1 | ((c & MINT) ? 2 : 0); break;
    case 0x967:
        T.B = (b >> 1) | (c << 31);
        T.C = (c >> 1) | MINT; cond = 2; break;
    case 0x973:
        T.C = c >> 1; T.O = 0; break;
    case 0x976:
        sum = (uint64_t)a + b; T.A = (uint32_t)sum;
        cond = 2 | ((sum >> 32) == 0); break;
    case 0x9a4:
        T.A = b; T.B = a; T.C = 0x80; cond = 3; break;
    case 0x9ae:
        T.B = c - 16u; cond = 1; break;
    case 0x9af:
        T.S |= 16u; break;
    case 0x9b6:
    case 0x9de:
    case 0x9e0:
        T.A = 0; T.O = 0; break;
    case 0x9ba:
        T.diagData = T.W; T.O = 0; break;
    case 0x9bb:
        T.O = op - 1; cond = 3; break;
    case 0x9bf:
        sum = (uint64_t)c + a;
        T.B = (b >> 1) | ((uint32_t)sum << 31);
        T.C = (uint32_t)(sum >> 1); T.D = d + 4;
        cond = (T.D >= 4) | ((b & 2) ? 2 : 0); break;
    case 0x9c7:
        T.A = 0u - a; cond = (b & MINT) ? 2 : 0; break;
    case 0x9c9:
    case 0x9cb:
        sum = ((uint64_t)c << 1) | (b >> 31);
        sum = op == 0x9c9 ? sum + a : sum - a;
        T.C = (uint32_t)sum;
        T.B = (b << 1) | (op == 0x9cb);
        T.D = d + 4;
        cond = (T.D >= 4) | ((sum & (UINT64_C(1) << 32)) == 0 ? 2 : 0);
        break;
    case 0x9ca:
        T.B = (b << 1) | 1; cond = (T.diagData & MINT) != 0; break;
    case 0x9e7:
        T.A = 0; T.B = a; T.C = b; T.O = 0; break;
    case 0x9e9:
        T.B = 0u - b; break;
    case 0xa38:
        T.D = d - (b & 3u); T.O = op + 4;
        cond = 1 | (((c & 3) <= (b & 3)) ? 2 : 0); break;
    case 0xa3d:
        T.S |= 64u; break;
    case 0xa75:
        T.D = T.diagData - c; T.diagData = T.W; cond = 2; break;
    case 0xa77:
        T.O = a; cond = 1 | ((b & MINT) ? 2 : 0); break;
    case 0xa90:
        cond = 3; break;
    case 0xab0:
        T.diagData = T.W; break;
    case 0xacd:
        T.C = T.diagData + b; T.diagData = T.W; cond = 2; break;
    case 0xad0:
        T.D = 0u - 124u; cond = 1 | ((b & 1) ? 2 : 0); break;
    default:
        T.O = 0;
        return false;
    }
    T.S = (T.S & ~0x60000000u) | (cond << 29);
    return true;
}

#include "t805_fpu.inc"

static void operate(uint32_t op)
{
	uint32_t t, u;
	uint64_t v;
	int64_t s;

	if(T.model805 && op>=0x80 && op<=0xac && op!=0x81 && fp_operate(op)) return;
	if(T.model805 && op>=0x80 && op<=0xac && op!=0x81) { bad(op); return; }

	switch (op)
	{
	case 0x800:	/* REV alias observed on the T425C reference emulator */
	case 0x00:	/* rev */
		t = T.A; T.A = T.B; T.B = t;
		break;
	case 0x01:	/* lb */
		if (T.model805 && T.A - MINT < RamSize)
		{
			T.diagData = rd32(T.A) >> ((T.A & 3) * 8);
			T.A = T.diagData & 0xff;
		}
		else T.A = rd8(T.A);
		T.cyc += 4;
		break;
	case 0x02:	/* bsub */
		T.A += T.B; T.B = T.C;
		break;
	case 0x03:	/* endp */
		t = rd32(T.A + 4);
		wr32(T.A + 4, t - 1);
		T.cyc += 12;
		if (t == 1)
		{
			T.W = T.A & ~3u;
			T.diagWBit = 0;
			T.I = rd32(T.A);
		}
		else
			T.running = 0;
		break;
	case 0x04:	/* diff */
		T.A = T.B - T.A; T.B = T.C;
		break;
	case 0x05:	/* add */
		t = T.B + T.A;
		if (( ~( T.B ^ T.A ) & ( T.B ^ t ) ) >> 31)
			set_error();
		T.A = t; T.B = T.C;
		break;
	case 0x06:	/* gcall */
		t = T.I; T.I = T.A; T.A = t;
		T.cyc += 3;
		break;
	case 0x07:	/* in */
		chan_in(T.A, T.B, T.C);
		break;
	case 0x08:	/* prod */
		T.cyc += 4 + highbit(T.A);
		T.A *= T.B; T.B = T.C;
		break;
	case 0x09:	/* gt */
		T.A = (int32_t)T.B > (int32_t)T.A; T.B = T.C;
		T.cyc += 1;
		break;
	case 0x0A:	/* wsub */
		T.A += T.B * 4; T.B = T.C;
		T.cyc += 1;
		break;
	case 0x0B:	/* out */
		chan_out(T.A, T.B, T.C);
		break;
	case 0x0C:	/* sub */
		t = T.B - T.A;
		if (( ( T.B ^ T.A ) & ( T.B ^ t ) ) >> 31)
			set_error();
		T.A = t; T.B = T.C;
		break;
	case 0x0D:	/* startp */
		t = T.A & ~3u;
		wr32(t + S_IPTR, T.I + T.B);
		schedule(t | T.pri);
		T.cyc += 11;
		break;
	case 0x0E:	/* outbyte */
	case 0x0F:	/* outword */
		wr32(T.W, T.A);
		chan_out(op == 0x0E ? 1 : 4, T.B, T.W);
		break;
	case 0x10:	/* seterr */
		set_error();
		break;
	case 0x12:	/* resetch */
		t = rd32(T.A);
		wr32(T.A, NOTPROCESS);
		if (link_out_of(T.A) >= 0)
			T.link[link_out_of(T.A)].outActive = 0;
		if (link_in_of(T.A) >= 0)
		{
			T.link[link_in_of(T.A)].inActive = 0;
			T.link[link_in_of(T.A)].inBuf = -1;
		}
		T.A = t;
		T.cyc += 2;
		break;
	case 0x13:	/* csub0 */
		if (T.B >= T.A)
			set_error();
		T.A = T.B; T.B = T.C;
		T.cyc += 1;
		break;
	case 0x15:	/* stopp */
		deschedule();
		T.cyc += 10;
		break;
	case 0x16:	/* ladd */
		s = (int64_t)(int32_t)T.B + (int32_t)T.A + ( T.C & 1 );
		if (s != (int32_t)s)
			set_error();
		T.A = (uint32_t)s; T.B = T.C;
		T.cyc += 1;
		break;
	case 0x17:	/* stlb */
		T.Bptr[1] = T.A; pop();
		break;
	case 0x18:	/* sthf */
		/* A raw queue-register write is not a scheduling request.
		 * RSPY reads back arbitrary values using SAVEH before restoring. */
		T.Fptr[0] = T.A; pop();
		if (T.Fptr[0] == NOTPROCESS)
			T.highPreempt = 0;
		break;
	case 0x19:	/* norm */
		v = (uint64_t)T.B << 32 | T.A;
		if (!v)
			t = 64;
		else
			for (t = 0; !( v >> 63 ); t++)
				v <<= 1;
		T.A = (uint32_t)v; T.B = (uint32_t)( v >> 32 ); T.C = t;
		T.cyc += t < 32 ? t + 4 : t < 64 ? t - 27 : 2;
		break;
	case 0x1A:	/* ldiv */
		if (T.C >= T.A)
		{
			set_error();
			T.A = T.B; T.B = T.C;
		}
		else
		{
			v = (uint64_t)T.C << 32 | T.B;
			t = (uint32_t)( v / T.A );
			T.B = (uint32_t)( v % T.A );
			T.A = t;
			T.C = T.B;
		}
		T.cyc += 34;
		break;
	case 0x1B:	/* ldpi */
		T.A += T.I;
		T.cyc += 1;
		break;
	case 0x1C:	/* stlf */
		T.Fptr[1] = T.A; pop();
		break;
	case 0x1D:	/* xdble */
		T.C = T.B; T.B = (int32_t)T.A < 0 ? 0xFFFFFFFFu : 0;
		T.cyc += 1;
		break;
	case 0x1E:	/* ldpri */
		push(T.pri);
		break;
	case 0x1F:	/* rem */
		if (T.A == 0)
		{
			set_error();
			T.A = T.B;
		}
		else if (T.A == 0xFFFFFFFFu)
			T.A = 0;
		else
			T.A = (uint32_t)( (int32_t)T.B % (int32_t)T.A );
		T.B = T.C;
		T.cyc += 36;
		break;
	case 0x20:	/* ret */
		T.I = rd32(T.W);
		T.W += 16;
		T.cyc += 4;
		break;
	case 0x21:	/* lend: B = the loop's control block, A = how far back */
		t = rd32(T.B + 4);
		wr32(T.B + 4, t - 1);
		if ((int32_t)t > 1)
		{
			wr32(T.B, rd32(T.B) + 1);
			T.I -= T.A;
			T.cyc += 9;
			timeslice();
		}
		else
			T.cyc += 4;
		break;
	case 0x22:	/* ldtimer */
		push(T.Clock[T.pri]);
		T.cyc += 1;
		break;
	case 0x23:	/* testlds */
		push((T.S & S_DIAG_MASK) | (T.error ? S_ERROR_FLAG : 0)
		     | (T.haltOnError ? S_HALT_FLAG : 0));
		break;
	case 0x24:	/* testlde */
		push(T.E);
		break;
	case 0x25:	/* testldd */
		push(T.D);
		break;
	case 0x26:	/* teststs */
		T.S = T.A & S_DIAG_MASK;
		T.error = (T.A & S_ERROR_FLAG) != 0;
		T.haltOnError = (T.A & S_HALT_FLAG) != 0;
		T.j0break = (T.A & 0x7f800000u) == 0x7f800000u;
		pop();
		break;
	case 0x27:	/* testste */
		T.E = T.A; pop();
		break;
	case 0x28:	/* teststd */
		T.D = T.A; pop();
		break;
	case 0x29:	/* testerr */
		push(T.error ? 0 : 1);
		T.error = 0;
		T.cyc += 1;
		break;
	case 0x2A:	/* testpranal */
		push(T.analyse);
		T.cyc += 1;
		break;
	case 0x2B:	/* tin */
		if (AFTER(T.Clock[T.pri], T.A))
			T.cyc += 3;
		else
		{
			timer_insert(T.W, T.pri, T.A);
			deschedule();
			T.cyc += 29;
		}
		break;
	case 0x2C:	/* div */
		if (T.A == 0 || ( T.A == 0xFFFFFFFFu && T.B == MINT ))
			set_error();
		else
			T.A = (uint32_t)( (int32_t)T.B / (int32_t)T.A );
		T.B = T.C;
		T.cyc += 38;
		break;
	case 0x2D:	/* testhardchan */
	{
		/* INMOS Instruction Set Appendix (1988), sections 3 and 6.
		 * Eight independent 3-word pushdown stacks. RSPY uses the
		 * low byte offsets; also accept the documented link addresses.
		 * This models diagnostics, not active-transfer/Analyse state. */
		uint32_t selector = T.A & ~MINT;
		uint32_t *regs;
		if (selector >= 8 * T425_LINKS || (selector & 3))
		{
			bad(op);
			break;
		}
		regs = T.hardChan[selector / 4];
		t = regs[2];
		regs[2] = regs[1];
		regs[1] = regs[0];
		regs[0] = T.B;
		T.A = t;
		T.B = T.C;
		T.cyc += 2;
		break;
	}
	case 0x2E:	/* dist: A = offset, B = guard, C = time */
		if (T.B && AFTER(T.Clock[T.pri], T.C) && rd32(T.W) == NONESELECTED)
		{
			wr32(T.W, T.A);
			T.A = 1;
		}
		else
			T.A = 0;
		T.cyc += 22;
		break;
	case 0x2F:	/* disc: A = offset, B = guard, C = channel */
	{
		int l = link_in_of(T.C);
		bool ready;

		t = rd32(T.C);
		if (l >= 0)
			ready = !T.link[l].inActive && T.link[l].inBuf >= 0;
		else
			ready = t != NOTPROCESS && t != ( T.W | T.pri );
		if (t == ( T.W | T.pri ))
			wr32(T.C, NOTPROCESS);
		if (T.B && ready && rd32(T.W) == NONESELECTED)
		{
			wr32(T.W, T.A);
			T.A = 1;
		}
		else
			T.A = 0;
		T.cyc += 7;
		break;
	}
	case 0x30:	/* diss: A = offset, B = guard */
		if (T.B && rd32(T.W) == NONESELECTED)
		{
			wr32(T.W, T.A);
			T.A = 1;
		}
		else
			T.A = 0;
		T.B = T.C;
		T.cyc += 3;
		break;
	case 0x31:	/* lmul */
		v = (uint64_t)T.B * T.A + T.C;
		T.A = (uint32_t)v; T.B = (uint32_t)( v >> 32 ); T.C = T.B;
		T.cyc += 32;
		break;
	case 0x32:	/* not */
		T.A = ~T.A;
		break;
	case 0x33:	/* xor */
		T.A ^= T.B; T.B = T.C;
		break;
	case 0x34:	/* bcnt */
		T.A *= 4;
		T.cyc += 1;
		break;
	case 0x35:	/* lshr */
	case 0x36:	/* lshl */
		v = (uint64_t)T.C << 32 | T.B;
		if (T.A >= 64)
			v = 0;
		else if (op == 0x35)
			v >>= T.A;
		else
			v <<= T.A;
		/* the shifter takes a cycle a place, however far */
		T.cyc += T.A < 32 ? (uint64_t)T.A + 2 : (uint64_t)T.A - 29;
		T.A = (uint32_t)v; T.B = (uint32_t)( v >> 32 );
		break;
	case 0x37:	/* lsum */
		v = (uint64_t)T.B + T.A + ( T.C & 1 );
		T.A = (uint32_t)v; T.B = (uint32_t)( v >> 32 );
		T.cyc += 2;
		break;
	case 0x38:	/* lsub */
		s = (int64_t)(int32_t)T.B - (int32_t)T.A - ( T.C & 1 );
		if (s != (int32_t)s)
			set_error();
		T.A = (uint32_t)s; T.B = T.C;
		T.cyc += 1;
		break;
	case 0x39:	/* runp */
		schedule(T.A);
		T.cyc += 9;
		break;
	case 0x3A:	/* xword: B as a part word whose sign bit is A */
		if (bitcount(T.A) == 1)
			T.A = ( T.B & T.A ) ? ( T.B | ~( T.A - 1 ) ) : T.B;
		T.B = T.C;
		T.cyc += 3;
		break;
	case 0x3B:	/* sb */
		if (T.model805) T.diagData = T.B;
		wr8(T.A, T.B);
		T.A = T.C;
		T.cyc += 3;
		break;
	case 0x3C:	/* gajw */
		t = T.W; T.W = T.A & ~3u; T.diagWBit = 0; T.A = t;
		T.cyc += 1;
		break;
	case 0x3D:	/* savel */
	case 0x3E:	/* saveh */
		t = op == 0x3E ? 0 : 1;
		wr32(T.A, T.Fptr[t]);
		wr32(T.A + 4, T.Bptr[t]);
		pop();
		T.cyc += 3;
		break;
	case 0x3F:	/* wcnt */
		T.C = T.B; T.B = T.A & 3; T.A = (uint32_t)( (int32_t)T.A >> 2 );
		T.cyc += 4;
		break;
	case 0x40:	/* shr */
	case 0x41:	/* shl */
		T.cyc += (uint64_t)T.A + 1;	/* rspy times shl to find the speed */
		if (T.A >= 32)
			T.A = 0;
		else
			T.A = op == 0x40 ? T.B >> T.A : T.B << T.A;
		T.B = T.C;
		break;
	case 0x42:	/* mint */
		push(MINT);
		break;
	case 0x43:	/* alt */
		wr32(T.W + S_STATE, ENABLING);
		T.cyc += 1;
		break;
	case 0x44:	/* altwt */
		wr32(T.W, NONESELECTED);
		if (rd32(T.W + S_STATE) != READY)
		{
			wr32(T.W + S_STATE, WAITING);
			deschedule();
			T.cyc += 16;
		}
		else
			T.cyc += 4;
		break;
	case 0x45:	/* altend */
		T.I += rd32(T.W);
		T.cyc += 3;
		break;
	case 0x46:	/* and */
		T.A &= T.B; T.B = T.C;
		break;
	case 0x47:	/* enbt: A = guard, B = time */
		if (T.A)
		{
			t = rd32(T.W + S_TLINK);
			if (t == TIMENOTSET)
			{
				wr32(T.W + S_TLINK, TIMESET);
				wr32(T.W + S_TIME, T.B);
			}
			else if (t == TIMESET && AFTER(rd32(T.W + S_TIME), T.B))
				wr32(T.W + S_TIME, T.B);
		}
		T.B = T.C;
		T.cyc += 7;
		break;
	case 0x48:	/* enbc: A = guard, B = channel */
		if (T.A)
		{
			int l = link_in_of(T.B);

			t = rd32(T.B);
			if (l >= 0 && !T.link[l].inActive && T.link[l].inBuf >= 0)
				wr32(T.W + S_STATE, READY);
			else if (t == NOTPROCESS)
				wr32(T.B, T.W | T.pri);
			else if (t != ( T.W | T.pri ) && l < 0)
				wr32(T.W + S_STATE, READY);
		}
		T.B = T.C;
		T.cyc += 6;
		break;
	case 0x49:	/* enbs: A = guard */
		if (T.A)
			wr32(T.W + S_STATE, READY);
		T.cyc += 2;
		break;
	case 0x4A:	/* move: A = length, B = to, C = from (no length: nothing) */
		if ((int32_t)T.A > 0)
		{
			copy(T.B, T.C, T.A);
			T.cyc += 7 + ( T.A + 3 ) / 2;
		}
		break;
	case 0x4B:	/* or */
		T.A |= T.B; T.B = T.C;
		break;
	case 0x4C:	/* csngl */
		if ((int32_t)T.A < 0 ? T.B != 0xFFFFFFFFu : T.B != 0)
			set_error();
		T.B = T.C;
		T.cyc += 2;
		break;
	case 0x4D:	/* ccnt1 */
		if (T.B == 0 || T.B > T.A)
			set_error();
		T.A = T.B; T.B = T.C;
		T.cyc += 2;
		break;
	case 0x4E:	/* talt */
		wr32(T.W + S_STATE, ENABLING);
		wr32(T.W + S_TLINK, TIMENOTSET);
		T.cyc += 3;
		break;
	case 0x4F:	/* ldiff */
		v = (uint64_t)T.B - T.A - ( T.C & 1 );
		T.A = (uint32_t)v; T.B = (uint32_t)( v >> 32 ) & 1;
		T.cyc += 2;
		break;
	case 0x50:	/* sthb */
		T.Bptr[0] = T.A; pop();
		break;
	case 0x51:	/* taltwt */
		wr32(T.W, NONESELECTED);
		T.cyc += 14;
		if (rd32(T.W + S_STATE) == READY)
			break;
		if (rd32(T.W + S_TLINK) == TIMESET)
		{
			t = rd32(T.W + S_TIME);
			if (AFTER(T.Clock[T.pri], t))
			{
				wr32(T.W + S_STATE, READY);
				break;
			}
			timer_insert(T.W, T.pri, t);
		}
		wr32(T.W + S_STATE, WAITING);
		deschedule();
		T.cyc += 33;
		break;
	case 0x52:	/* sum */
		T.A += T.B; T.B = T.C;
		break;
	case 0x53:	/* mul */
		s = (int64_t)(int32_t)T.B * (int32_t)T.A;
		if (s != (int32_t)s)
			set_error();
		T.A = (uint32_t)s; T.B = T.C;
		T.cyc += 37;
		break;
	case 0x54:	/* sttimer */
		if ((T.Clock[0] & 512u) && !(T.A & 512u))
			T.diagTimeout = 1;
		T.Clock[0] = T.Clock[1] = T.A;
		T.timersGo = 1;
		pop();
		break;
	case 0x55:	/* stoperr */
		if (T.error)
			deschedule();
		T.cyc += 1;
		break;
	case 0x56:	/* cword: A = the sign bit of a part word, B = value */
		if (bitcount(T.A) == 1 && T.A != MINT
		    && ( (int32_t)T.B >= (int32_t)T.A || (int32_t)T.B < -(int32_t)T.A ))
			set_error();
		T.A = T.B; T.B = T.C;
		T.cyc += 4;
		break;
	case 0x57:	/* clrhalterr */
		T.haltOnError = 0;
		break;
	case 0x58:	/* sethalterr */
		T.haltOnError = 1;
		break;
	case 0x59:	/* testhalterr */
		push(T.haltOnError);
		T.cyc += 1;
		break;
	case 0x5A:	/* dup */
		push(T.A);
		break;
	case 0x5B:	/* move2dinit: A = rows, B = to's stride, C = from's */
		T.m2dRows = T.A;
		T.m2dDstStride = T.B;
		T.m2dSrcStride = T.C;
		T.cyc += 7;
		break;
	case 0x5C:	/* move2dall: A = width, B = to, C = from */
	case 0x5D:	/* move2dnonzero */
	case 0x5E:	/* move2dzero */
		if ((int32_t)T.A >= 0 && (int32_t)T.m2dRows >= 0)
		{
			uint32_t r, x, dst = T.B, src = T.C;

			for (r = 0; r < T.m2dRows; r++)
			{
				if (op == 0x5C)
					copy(dst, src, T.A);
				else
					for (x = 0; x < T.A; x++)
					{
						uint8_t b = rd8(src + x);

						if (( b != 0 ) == ( op == 0x5D ))
							wr8(dst + x, b);
					}
				src += T.m2dSrcStride;
				dst += T.m2dDstStride;
			}
			T.cyc += (uint64_t)( 23 + T.A / 2 ) * T.m2dRows;
		}
		break;
	case 0x63:	/* unpacksn: A = a single, as B = exponent, A = fraction,
			 * C = old B << 2 | 0 zero, 1 number, 2 infinity, 3 NaN */
		t = T.A;
		T.C = T.B << 2;
		T.A = ( t & 0x007FFFFF ) << 8;
		T.B = ( t >> 23 ) & 0xFF;
		if (!( t & 0x7FFFFFFF ))
			u = 0;
		else if (T.B == 0xFF)
			u = T.A ? 3 : 2;
		else
		{
			u = 1;
			if (T.B == 0)
				T.B = 1;	/* denormalised */
			else
				T.A |= MINT;
		}
		T.C |= u;
		T.cyc += 14;
		break;
	case 0x6C:	/* postnormsn */
		s = (int32_t)rd32(T.W) - (int32_t)T.C;
		if (s <= -32)
			T.A = T.B = T.C = 0;
		else if (s > 0xFF)
			T.C = 0xFF;
		else if (s <= 0)
		{
			int n = 1 - (int)s;

			v = (uint64_t)T.B << 32 | T.A;
			t = T.A;
			v >>= n;
			T.A = (uint32_t)v | t;
			T.B = (uint32_t)( v >> 32 );
			T.C = 0;
		}
		else
			T.C = (uint32_t)s;
		T.cyc += 5;
		break;
	case 0x6D:	/* roundsn: C = exponent, B = fraction, A = guard bits */
		if ((int32_t)T.C >= 0xFF)
		{
			T.A = 0x7F800000;
			T.C = T.B << 1;
		}
		else
		{
			t = ( ( T.C & 0x1FF ) << 23 ) | ( ( T.B & 0x7FFFFF00 ) >> 8 );
			if (!( T.B & 0x80 ))
				T.A = t;
			else if (T.A | ( T.B & 0x7F ))
				T.A = t + 1;
			else
				T.A = t + ( t & 1 );
			T.B = T.A;
			T.C >>= 9;
		}
		T.cyc += 12;
		break;
	case 0x71:	/* ldinf */
		push(0x7F800000);
		break;
	case 0x72:	/* fmul: fractions, rounded to nearest even */
		if (T.A == MINT && T.B == MINT)
		{
			set_error();
			T.A = MINT;
		}
		else
		{
			s = (int64_t)(int32_t)T.A * (int32_t)T.B;
			t = (uint32_t)( s >> 31 );
			u = (uint32_t)s & 0x7FFFFFFF;
			if (u > 0x40000000 || ( u == 0x40000000 && ( t & 1 ) ))
				t++;
			T.A = t;
		}
		T.B = T.C;
		T.cyc += 34;
		break;
	case 0x73:	/* cflerr */
		if (( T.A & 0x7F800000 ) == 0x7F800000)
			set_error();
		T.cyc += 2;
		break;
	case 0x74:	/* crcword */
		crc(32);
		T.cyc += 34;
		break;
	case 0x75:	/* crcbyte */
		crc(8);
		T.cyc += 10;
		break;
	case 0x76:	/* bitcnt */
		T.cyc += 2 + highbit(T.A);
		T.A = bitcount(T.A) + T.B; T.B = T.C;
		break;
	case 0x77:	/* bitrevword */
		T.A = bitrev(T.A);
		T.cyc += 35;
		break;
	case 0x78:	/* bitrevnbits: the bottom A bits of B, reversed */
		if (T.A == 0 || T.A >= 64)
			t = 0;
		else if (T.A <= 32)
			t = bitrev(T.B) >> ( 32 - T.A );
		else
			t = bitrev(T.B) << ( T.A - 32 );
		T.cyc += 3 + ( T.A < 64 ? T.A : 64 );
		T.A = t; T.B = T.C;
		break;
	case 0x79:	/* pop */
		pop();
		break;
	case 0x7A:	/* timerdisableh */
	case 0x7B:	/* timerdisablel */
		T.timerOn[op - 0x7A] = 0;
		break;
	case 0x7C:	/* timerenableh */
	case 0x7D:	/* timerenablel */
		T.timerOn[op - 0x7C] = 1;
		T.cyc += 5;
		break;
	case 0x7E:	/* ldmemstartval */
		push(MEMSTART);
		break;
	case 0x81:	/* wsubdb */
		T.A += T.B * 8; T.B = T.C;
		T.cyc += 2;
		break;
	case 0x9C:	/* fptesterr: no FPU, so no FPU error */
		push(1);
		break;
	case 0xB1:	/* break */
		tlog("t425: break at %08x (breakpoints are not emulated)\n", T.I);
		T.cyc += 8;
		break;
	case 0xB2:	/* clrj0break */
		T.j0break = 0;
		T.S &= ~0x7f800000u;
		T.haltOnError = 0;
		break;
	case 0xB3:	/* setj0break */
		T.j0break = 1;
		T.S |= 0x7f800000u & S_DIAG_MASK;
		T.haltOnError = 1;
		break;
	case 0xB4:	/* testj0break */
		push(T.j0break);
		T.cyc += 1;
		break;
	case 0x17C:	/* lddevid */
		push(T.model805 ? 13 : DEVICE_ID);
		break;
	case 0x1E3: /* internal normalize B:C and word-count entry */
	{
		uint32_t a = T.A;
		unsigned n = 0;
		uint64_t pair = ((uint64_t)T.C << 32) | T.B;
		/* The microcode scans until C's most significant bit is set.
		 * An all-zero input has no terminating bit. Do not spin the host. */
		if (!pair)
		{
			tlog("t425: OPR #1e3 cannot normalize a zero pair at %08x\n", T.I);
			T.halted = 1;
			break;
		}
		while (!(pair & (UINT64_C(1) << 63)))
		{
			pair <<= 1;
			n++;
		}
		T.A = (uint32_t)pair;
		T.B = (uint32_t)(pair >> 32);
		T.C = (a + 4u * (n + 1u)) >> 2;
		T.D = 0u - 4u;
		T.cyc += n + 6;
		break;
	}
	case 0x1FF:	/* start: software re-entry to link bootstrap */
		/* INMOS Instruction Set Appendix, section 2: this is not an
		 * external Reset. Do not clear RAM, link logic or the queues. */
		T.running = 0;
		T.boot = BOOT_WAIT;
		T.bootN = 0;
		T.sliceStart = T.cyc;
		tlog("t425: software START: enter link bootstrap\n");
		boot_poll();
		break;
	default:
		if (!(T.model805 ? diagnostic_microstep805(op) : diagnostic_microstep(op)))
			bad(op);
		break;
	}
}

#ifdef T425_HISTORY
/* the last instructions, dumped when the processor halts */

static void history_dump(void)
{
	unsigned i;

	for (i = HistN - 4096; i != HistN; i++)
	{
		unsigned k = i & 4095;

		tlog("t425: %08x %02x  A=%08x B=%08x C=%08x W=%08x\n", Hist[k].I,
		     Hist[k].ins, Hist[k].A, Hist[k].B, Hist[k].C, Hist[k].W);
	}
}
#endif

static void trace(uint8_t ins)
{
	tlog("t425: %08x %02x  A=%08x B=%08x C=%08x O=%08x W=%08x%s\n",
	     T.I, ins, T.A, T.B, T.C, T.O, T.W | T.pri, T.error ? " E" : "");
}

static void step(void)
{
	uint8_t ins = rd8(T.I);
	uint32_t op = T.O | ( ins & 15 );

    if(T.model805) {
        T.lastIP=T.I; T.lastOP=op; T.lastIns=ins; T.lastValid=1;
    }

	if (Trace)
		trace(ins);
#ifdef T425_HISTORY
	if (T.I - MINT >= RamSize)
	{
		tlog("t425: I=%08x is outside the RAM\n", T.I);
		history_dump();
		T.halted = 1;
		return;
	}
	{
		unsigned k = HistN++ & 4095;

		Hist[k].I = T.I; Hist[k].ins = ins; Hist[k].A = T.A;
		Hist[k].B = T.B; Hist[k].C = T.C; Hist[k].W = T.W | T.pri;
	}
#endif
	T.I++;
	T.cyc++;
	switch (ins >> 4)
	{
	case 0x0:	/* j */
		T.O = 0;
		T.I += op;
		T.cyc += 2;
		timeslice();
		return;
	case 0x1:	/* ldlp */
		push(T.W + op * 4);
		break;
	case 0x2:	/* pfix */
		T.O = op << 4;
		return;
	case 0x3:	/* ldnl */
		T.A = rd32(T.A + op * 4);
		if (T.model805) T.diagData = T.A;
		T.cyc++;
		break;
	case 0x4:	/* ldc */
		push(op);
		break;
	case 0x5:	/* ldnlp */
		T.A += op * 4;
		break;
	case 0x6:	/* nfix */
		T.O = ~op << 4;
		return;
	case 0x7:	/* ldl */
		push(rd32(T.W + op * 4));
		if (T.model805) T.diagData = T.A;
		T.cyc++;
		break;
	case 0x8:	/* adc */
	{
		uint32_t t = T.A + op;

		if (( ~( T.A ^ op ) & ( T.A ^ t ) ) >> 31)
			set_error();
		T.A = t;
		break;
	}
	case 0x9:	/* call */
		T.W -= 16;
		wr32(T.W, T.I);
		wr32(T.W + 4, T.A);
		wr32(T.W + 8, T.B);
		wr32(T.W + 12, T.C);
		if (T.model805) T.diagData = T.C;
		T.A = T.I;
		T.I += op;
		T.cyc += 6;
		break;
	case 0xA:	/* cj */
		if (T.A == 0)
		{
			T.I += op;
			T.cyc += 3;
		}
		else
		{
			pop();
			T.cyc++;
		}
		break;
	case 0xB:	/* ajw */
		T.W += op * 4;
		break;
	case 0xC:	/* eqc */
		T.A = T.A == op;
		T.cyc++;
		break;
	case 0xD:	/* stl */
		wr32(T.W + op * 4, T.A);
		if (T.model805) T.diagData = T.A;
		pop();
		break;
	case 0xE:	/* stnl */
		wr32(T.A + op * 4, T.B);
		if (T.model805) T.diagData = T.B;
		T.A = T.C;
		T.cyc++;
		break;
	case 0xF:	/* opr */
		T.O = 0;
		operate(op);
		return;
	}
	T.O = 0;
}


/* ---- reset and boot ---- */

static void reset_state(void)
{
	int l, p;

	T.running = 0;
	T.interrupted = 0;
	T.highPreempt = 0;
	T.halted = 0;
	T.error = 0;
	T.haltOnError = 0;
	T.j0break = 0;
	T.diagTimeout = T.diagLowEnabled = T.diagWBit = 0;
	T.diagData = T.diagNextLow = 0;
	T.lastValid=T.unsupported=0;
	memset(&T.fp,0,sizeof T.fp);
	memset(&T.fp_interrupted,0,sizeof T.fp_interrupted);
	T.timersGo = 0;
	T.timerOn[0] = T.timerOn[1] = 1;
	T.O = 0;
	T.pri = 1;
	for (p = 0; p < 2; p++)
	{
		T.Fptr[p] = T.Bptr[p] = NOTPROCESS;
		wr32(TPTRLOC(p), NOTPROCESS);
	}
	for (l = 0; l < T425_LINKS; l++)
	{
		memset(&T.link[l], 0, sizeof(T.link[l]));
		T.link[l].inBuf = T.link[l].outBuf = -1;
		wr32(LINK_OUT0 + 4 * l, NOTPROCESS);
		wr32(LINK_IN0 + 4 * l, NOTPROCESS);
	}
	wr32(LINK_IN0 + 16, NOTPROCESS);	/* the Event channel */
	T.boot = BOOT_WAIT;
	T.bootN = 0;
}

void T425_SetReset(bool high)
{
	if (high && !T.reset)
	{
		if (!T.halted)
		{
			T.haltI = T.I;
			T.haltW = T.W | T.pri;
		}
		T.reset = 1;
	}
	else if (!high && T.reset)
	{
		T.reset = 0;
		reset_state();
	}
}

void T425_SetAnalyse(bool high)
{
	if (high && !T.analyse && T.boot == BOOT_RUN && !T.halted)
	{
		/* (the real processor stops at its next descheduling point) */
		T.halted = 1;
		T.haltI = T.I;
		T.haltW = T.W | T.pri;
	}
	T.analyse = high;
}

bool T425_Error(void)
{
	return T.error;
}

static void boot_start(void)
{
	T.W = ( T.bootAddr + 3 ) & ~3u;
	T.diagWBit = 0;
	T.I = MEMSTART;
	T.pri = 1;
	T.A = T.haltI;
	T.B = T.haltW;
	T.C = LINK_IN0 + 4 * T.bootLink;
	T.running = 1;
	T.boot = BOOT_RUN;
	T.sliceStart = T.cyc;
	tlog("t425: booted %u bytes from link %d\n", T.bootAddr - MEMSTART, T.bootLink);
}

static void boot_byte(int l, uint8_t b)
{
	switch (T.boot)
	{
	case BOOT_WAIT:
		T.bootLink = l;
		T.bootN = 0;
		if (b == 0)
			T.boot = BOOT_POKE;
		else if (b == 1)
			T.boot = BOOT_PEEK;
		else
		{
			T.boot = BOOT_LOAD;
			T.bootAddr = MEMSTART;
			T.bootLeft = b;
		}
		return;
	case BOOT_POKE:
	case BOOT_PEEK:
		if (l != T.bootLink)
			return;
		T.bootBuf[T.bootN++] = b;
		if (T.boot == BOOT_POKE && T.bootN == 8)
		{
			wr32(T.bootBuf[0] | T.bootBuf[1] << 8 | T.bootBuf[2] << 16 | (uint32_t)T.bootBuf[3] << 24,
			     T.bootBuf[4] | T.bootBuf[5] << 8 | T.bootBuf[6] << 16 | (uint32_t)T.bootBuf[7] << 24);
			T.boot = BOOT_WAIT;
		}
		else if (T.boot == BOOT_PEEK && T.bootN == 4)
		{
			link_t *k = &T.link[l];
			uint32_t v = rd32(T.bootBuf[0] | T.bootBuf[1] << 8 | T.bootBuf[2] << 16 | (uint32_t)T.bootBuf[3] << 24);

			k->reply[0] = v; k->reply[1] = v >> 8;
			k->reply[2] = v >> 16; k->reply[3] = v >> 24;
			k->replyN = 4;
			k->replyPos = 0;
			T.boot = BOOT_WAIT;
		}
		return;
	case BOOT_LOAD:
		if (l != T.bootLink)
			return;
		wr8(T.bootAddr++, b);
		if (!--T.bootLeft)
			boot_start();
		return;
	}
}


/* A byte may already be waiting when software START executes.
 * In BOOT_WAIT poll input links in numerical order; once a protocol
 * is selected, only its link supplies the rest of that transaction.
 * Keep any pending byte on another link until it can be polled. */
static void boot_poll(void)
{
	while (T.boot != BOOT_RUN)
	{
		int l;
		uint8_t b;

		if (T.boot == BOOT_WAIT)
		{
			for (l = 0; l < T425_LINKS; l++)
				if (T.link[l].inBuf >= 0 && !T.link[l].replyN)
					break;
			if (l == T425_LINKS)
				return;
		}
		else
			l = T.bootLink;
		if (T.link[l].inBuf < 0 || T.link[l].replyN)
			return;
		b = T.link[l].inBuf;
		T.link[l].inBuf = -1;
		boot_byte(l, b);
	}
}

/* ---- the far ends of the links ---- */

bool T425_LinkCanWrite(int l)
{
	if (T.reset)
		return false;
	if (T.boot != BOOT_RUN)
		return T.link[l].replyN == 0 && T.link[l].inBuf < 0;
	return T.link[l].inBuf < 0;
}

void T425_LinkWrite(int l, uint8_t b)
{
	if (!T425_LinkCanWrite(l))
		return;
	if (T.boot != BOOT_RUN)
	{
		T.link[l].inBuf = b;
		boot_poll();
		return;
	}
	T.link[l].inBuf = b;
	link_pump_in(l);
}

bool T425_LinkCanRead(int l)
{
	link_t *k = &T.link[l];

	return k->replyN > 0 || k->outBuf >= 0;
}

uint8_t T425_LinkRead(int l)
{
	link_t *k = &T.link[l];
	uint8_t b;

	if (k->replyN)
	{
		b = k->reply[k->replyPos++];
		if (k->replyPos == k->replyN)
		{
			k->replyN = 0;
			if (T.boot != BOOT_RUN)
				boot_poll();
		}
		return b;
	}
	if (k->outBuf < 0)
		return 0;
	b = k->outBuf;
	k->outBuf = -1;
	link_pump_out(l);
	return b;
}


/* ---- running ---- */

uint64_t T425_Run(uint64_t cycles)
{
	uint64_t start = T.cyc, end = T.cyc + cycles;

	while (T.cyc < end)
	{
		if (T.cyc >= T.tickDue)
			tick();
		if (T.reset || T.halted || T.boot != BOOT_RUN
		    || ( !T.running && !pick() ))
		{
			/* nothing to run: on to the next timer, or the end */
			uint32_t us = T.boot == BOOT_RUN && !T.reset && !T.halted
			              ? timers_next() : UINT32_MAX;
			uint64_t to = us == UINT32_MAX ? end
			              : T.tickDue + (uint64_t)( us ? us - 1 : 0 ) * CycPerUs;

			if (to > end)
				to = end;
			if (to <= T.cyc)
				to = T.cyc + 1;
			T.cyc = to;
			continue;
		}
		/* (never between a prefix and its instruction) */
		if (T.pri == 1 && T.highPreempt && T.Fptr[0] != NOTPROCESS && !T.O)
		{
			interrupt_low();
			continue;
		}
		step();
	}
	return T.cyc - start;
}

uint64_t T425_Cycles(void)
{
	return T.cyc;
}

void T425_SetTrace(bool on)
{
	Trace = on;
}


/* ---- set up ---- */

bool T425_Init(uint32_t ram_size, int cycles_per_us, const t425_bus_t *bus)
{
	free(Ram);
	Ram = calloc(1, ram_size);
	if (!Ram)
		return false;
	RamSize = ram_size;
	CycPerUs = cycles_per_us > 0 ? cycles_per_us : 25;
	if (bus)
		Bus = *bus;
	else
		memset(&Bus, 0, sizeof(Bus));
	memset(&T, 0, sizeof(T));
#ifdef T425_HISTORY
	if (getenv("T425_WATCH"))
		Watch = strtoul(getenv("T425_WATCH"), NULL, 16);
#endif
	T.tickDue = CycPerUs;
	T.reset = 0;
	reset_state();
	return true;
}

void T425_UnInit(void)
{
	free(Ram);
	Ram = NULL;
	RamSize = 0;
	Shm = NULL;
}

void T425_SetShared(uint8_t *mem, uint32_t base, uint32_t size)
{
	Shm = mem;
	ShmBase = base;
	ShmSize = mem ? size : 0;
}

uint32_t T425_StateSize(void)
{
	return sizeof(T);
}

void *T425_State(void)
{
	return &T;
}

uint8_t *T425_Ram(uint32_t *size)
{
	*size = RamSize;
	return Ram;
}

void T425_Info(void (*print)(const char *line))
{
	static const char *const boot[] = { "running", "waiting for a boot",
		"poke", "peek", "loading" };
	char buf[160];
	int l, p;

	snprintf(buf, sizeof(buf), "%s: %s%s%s%s, %llu cycles, clocks %08x/%08x%s\n",
	         T.model805 ? "T805" : "T425", T.reset ? "in reset" : boot[T.boot], T.halted ? ", halted" : "",
	         T.analyse ? ", analyse" : "", T.error ? ", error" : "",
	         (unsigned long long)T.cyc, T.Clock[0], T.Clock[1],
	         T.timersGo ? "" : " (stopped)");
	print(buf);
	snprintf(buf, sizeof(buf), "  %s: I=%08x W=%08x A=%08x B=%08x C=%08x%s\n",
	         T.running ? ( T.pri ? "low" : "high" ) : "idle",
	         T.I, T.W, T.A, T.B, T.C, T.interrupted ? " (low interrupted)" : "");
	print(buf);
    if(T.model805 && T.lastValid) {
        snprintf(buf,sizeof buf,"  last: IP=%08x byte=%02x operand=%08x%s\n",T.lastIP,T.lastIns,T.lastOP,T.unsupported?" (unsupported OPR)":"");
        print(buf);
        if(T.unsupported) {
            snprintf(buf,sizeof buf,"  fault A=%08x%s\n",T.faultA,T.lastOP==0xab?" (FPENTRY selector)":"");
            print(buf);
        }
        snprintf(buf,sizeof buf,"  FPU: error=%u rounding=%u FA=%c:%016llx FB=%c:%016llx FC=%c:%016llx\n",
                 T.fp.error,T.fp.round,T.fp.r[0].wide?'D':'S',(unsigned long long)T.fp.r[0].bits,
                 T.fp.r[1].wide?'D':'S',(unsigned long long)T.fp.r[1].bits,
                 T.fp.r[2].wide?'D':'S',(unsigned long long)T.fp.r[2].bits);
        print(buf);
    }
	for (p = 0; p < 2; p++)
	{
		snprintf(buf, sizeof(buf), "  %s: queue %08x-%08x timers %08x\n",
		         p ? "low" : "high", T.Fptr[p], T.Bptr[p], rd32(TPTRLOC(p)));
		print(buf);
	}
	for (l = 0; l < T425_LINKS; l++)
	{
		link_t *k = &T.link[l];

		snprintf(buf, sizeof(buf), "  link %d: out %s %u left%s, in %s %u left%s\n", l,
		         k->outActive ? "busy" : "idle", k->outLen,
		         k->outBuf >= 0 ? " (a byte waits)" : "",
		         k->inActive ? "busy" : "idle", k->inLen,
		         k->inBuf >= 0 ? " (a byte waits)" : "");
		print(buf);
	}
}

/* ---- independent contexts and byte transport ---- */

t425_context_t *T425_SelectContext(t425_context_t *ctx)
{
	t425_context_t *previous = Active;
	Active = ctx ? ctx : &Root;
	return previous;
}

t425_context_t *T425_CreateContext(uint32_t ram_size, int cycles_per_us,
                                  const t425_bus_t *bus)
{
	t425_context_t *ctx, *previous;
	bool ok;

	/* Link bootstrap and scheduler locations must fit in aligned RAM. */
	if (ram_size < 4096 || (ram_size & 3))
		return NULL;
	ctx = calloc(1, sizeof(*ctx));
	if (!ctx)
		return NULL;
	previous = T425_SelectContext(ctx);
	ok = T425_Init(ram_size, cycles_per_us, bus);
	T425_SelectContext(previous);
	if (!ok)
	{
		free(ctx);
		return NULL;
	}
	return ctx;
}

t425_context_t *T425_CreateT805Context(uint32_t ram_size,int cycles_per_us,
                                        const t425_bus_t *bus)
{
    t425_context_t *ctx=T425_CreateContext(ram_size,cycles_per_us,bus);
    if(ctx) ctx->state.model805=1;
    return ctx;
}

void T425_DestroyContext(t425_context_t *ctx)
{
	t425_context_t *previous;
	if (!ctx || ctx == &Root)
		return;
	previous = T425_SelectContext(ctx);
	T425_UnInit();
	T425_SelectContext(previous == ctx ? NULL : previous);
	free(ctx);
}

bool T425_TransferByte(t425_context_t *src, int src_link,
                       t425_context_t *dst, int dst_link)
{
	t425_context_t *previous;
	uint8_t byte;
	bool moved = false;

	if (src_link < 0 || src_link >= T425_LINKS ||
	    dst_link < 0 || dst_link >= T425_LINKS)
		return false;
	previous = T425_SelectContext(dst);
	if (!T425_LinkCanWrite(dst_link))
		goto done;
	T425_SelectContext(src);
	if (!T.reset && T425_LinkCanRead(src_link))
	{
		byte = T425_LinkRead(src_link);
		T425_SelectContext(dst);
		T425_LinkWrite(dst_link, byte);
		moved = true;
	}
done:
	T425_SelectContext(previous);
	return moved;
}
