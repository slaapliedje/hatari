/* SPDX-License-Identifier: GPL-2.0-or-later
 * T425 START regression test, no Atari ROM or ISPY binary required.
 * By Eric "ZFrenchy" Groslevin, 2026-12-25.
 * Compile against src/t425.c and src/includes/t425.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "t425.h"

#define REQUIRE(x) do { if (!(x)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); \
	T425_Info(logline); exit(1); } } while (0)

static void logline(const char *s) { fputs(s, stderr); }
static char state[2048];
static void info_line(const char *s)
{
	size_t n = strlen(state);
	strncat(state, s, sizeof(state)-n-1);
}
static int waiting(void)
{
	state[0] = 0;
	T425_Info(info_line);
	return strstr(state, "waiting for a boot") && !strstr(state,", halted");
}
static void init(void)
{
	t425_bus_t bus = { NULL, NULL, logline };
	REQUIRE(T425_Init(0x500000, 40, &bus));
	T425_SetReset(true);
	T425_SetReset(false);
}
static void put(int link, uint8_t b)
{
	REQUIRE(T425_LinkCanWrite(link));
	T425_LinkWrite(link, b);
}
static uint8_t get(int link)
{
	unsigned i;
	for (i=0; i<100 && !T425_LinkCanRead(link); i++)
		T425_Run(100);
	REQUIRE(T425_LinkCanRead(link));
	return T425_LinkRead(link);
}
static void word(int link, uint32_t v)
{
	int i;
	for (i=0; i<4; i++) put(link,(uint8_t)(v>>(8*i)));
}
static void poke(int link, uint32_t a, uint32_t v)
{
	put(link,0); word(link,a); word(link,v);
}
static uint32_t peek(int link, uint32_t a)
{
	uint32_t v=0;
	int i;
	put(link,1); word(link,a);
	for (i=0; i<4; i++) v |= (uint32_t)get(link) << (8*i);
	return v;
}
static void bytes(int link, const uint8_t *p, size_t n)
{
	while (n--) put(link,*p++);
}
static void boot(int link, const uint8_t *p, size_t n)
{
	REQUIRE(n>1 && n<=255);
	put(link,(uint8_t)n);
	bytes(link,p,n);
}

/* START alone: pfix 1; pfix F; opr F. */
static const uint8_t start[] = {0x21,0x2f,0xff};
/* ajw 8 (reserve workspace beyond code);
 * ldc 0x80000000 (link 0 output); ldc 0x5a; outbyte; START. */
static const uint8_t reply_start[] = {
	0xb8, 0x28,0x20,0x20,0x20,0x20,0x20,0x20,0x40,
	0x25,0x4a, 0xfe, 0x21,0x2f,0xff
};

int main(int argc, char **argv)
{
	const uint32_t address=0x80001000u, sentinel=0x1234abcd;
	const char *mode = argc>1 ? argv[1] : "start";
	init();
	poke(0,address,sentinel);
	REQUIRE(peek(0,address)==sentinel);
	if (!strcmp(mode,"cold")) {
		puts("PASS: original cold-reset peek/poke");
	} else if (!strcmp(mode,"start")) {
		boot(0,start,sizeof(start));
		T425_Run(1000);
		REQUIRE(waiting());
		REQUIRE(peek(0,address)==sentinel);
		poke(0,address,sentinel+1);
		REQUIRE(peek(0,address)==sentinel+1);
		boot(0,reply_start,sizeof(reply_start));
		REQUIRE(get(0)==0x5a);
		T425_Run(1000);
		REQUIRE(waiting());
		REQUIRE(peek(0,address)==sentinel+1);
		puts("PASS: START, preserved RAM, peek/poke, second bootstrap, repeat START");
	} else if (!strcmp(mode,"pending")) {
		boot(0,start,sizeof(start));
		/* Send next bootstrap length before the processor executes START. */
		put(0,sizeof(reply_start));
		T425_Run(1000);
		REQUIRE(T425_LinkCanWrite(0));
		bytes(0,reply_start,sizeof(reply_start));
		REQUIRE(get(0)==0x5a);
		T425_Run(1000);
		REQUIRE(waiting());
		REQUIRE(peek(0,address)==sentinel);
		puts("PASS: input byte already queued at START is not lost");
	} else if (!strcmp(mode,"links")) {
		/* A second link receives a poke control byte during a link-0 peek. */
		put(0,1);
		put(1,0);
		word(0,address);
		for (int i=0;i<4;i++) REQUIRE(get(0)==(uint8_t)(sentinel>>(8*i)));
		word(1,address); word(1,sentinel+2);
		REQUIRE(peek(0,address)==sentinel+2);
		puts("PASS: single pending byte on another boot link is preserved");
	} else if (!strcmp(mode,"ispy")) {
		/* Optional actual bootstrap from the supplied 55,509-byte
		 * ISPY.TTP archive variant. No proprietary binary is bundled. */
		uint8_t buf[24];
		FILE *f;
		REQUIRE(argc==3);
		f=fopen(argv[2],"rb");
		REQUIRE(f!=NULL);
		REQUIRE(!fseek(f,0,SEEK_END) && ftell(f)==55509);
		REQUIRE(!fseek(f,0x7dd8,SEEK_SET));
		REQUIRE(fread(buf,1,sizeof(buf),f)==sizeof(buf));
		fclose(f);
		REQUIRE(buf[0]==23 && buf[19]==0x21 && buf[20]==0x2f && buf[21]==0xff);
		boot(0,buf+1,buf[0]);
		REQUIRE(get(0)==0xaa); REQUIRE(get(0)==0xaa);
		REQUIRE(get(0)==0x00); REQUIRE(get(0)==0x00);
		puts("ISPY bootstrap reply: AA AA 00 00");
		T425_Run(1000);
		REQUIRE(waiting());
		REQUIRE(peek(0,address)==sentinel);
		puts("PASS: actual 23-byte ISPY bootstrap returns to boot state");
	} else {
		fprintf(stderr,"usage: %s [cold|start|pending|links|ispy PATH]\n",argv[0]);
		return 2;
	}
	T425_UnInit();
	return 0;
}
