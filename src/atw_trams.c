/* SPDX-License-Identifier: GPL-2.0-or-later
 * ATW800/2 optional physical-TRAM transport for Hatari.
 * The two CPU contexts use the experimental T805 FPU model.
 * Provisional routing, to be checked against actual board topology:
 * C011 <-> slot 1 link 0; slot 1 link 1 <-> slot 2 link 0.
 * The FPGA link remains independent in this stage.
 */
#include "atw_trams.h"
#include "t425.h"
#include <string.h>
#include <inttypes.h>

#define TRAM_RAM 0x200000u
#define TRAM_RATE 25
#define RUN_SLICE 64u

static t425_context_t *Slots[2];
static uint8_t Data, IntEn[2];
static uint64_t Target, Frac;
static FILE *InfoFile;
static void (*SlotLog)(const char *);
void ATWTRAM_SetLog(void (*log)(const char *)) { SlotLog=log; }
static void slot1log(const char *s) { if(SlotLog) { char line[512]; snprintf(line,sizeof line,"TRAM 1: %s",s); SlotLog(line); } }
static void slot2log(const char *s) { if(SlotLog) { char line[512]; snprintf(line,sizeof line,"TRAM 2: %s",s); SlotLog(line); } }

unsigned ATWTRAM_Count(void) { return Slots[0] ? 2 : 0; }

bool ATWTRAM_SetCount(unsigned count)
{
    if (count == ATWTRAM_Count()) return true;
    if (count != 0 && count != 2) return false;
    if (count == 0) {
        for (unsigned i=0;i<2;i++) {
            T425_DestroyContext(Slots[i]); Slots[i]=NULL;
        }
    } else {
        for (unsigned i=0;i<2;i++) {
            t425_bus_t bus={NULL,NULL,i?slot2log:slot1log};
            Slots[i]=T425_CreateT805Context(TRAM_RAM,TRAM_RATE,&bus);
            if (!Slots[i]) {
                for (unsigned j=0;j<i;j++) {
                    T425_DestroyContext(Slots[j]); Slots[j]=NULL;
                }
                return false;
            }
        }
    }
    Data=0; memset(IntEn,0,sizeof IntEn); Target=Frac=0;
    return true;
}

static void set_pins(bool analyse, bool high)
{
    if (!Slots[0]) return;
    t425_context_t *prev=T425_SelectContext(Slots[0]);
    for (unsigned i=0;i<2;i++) {
        T425_SelectContext(Slots[i]);
        if (analyse) T425_SetAnalyse(high);
        else T425_SetReset(high);
    }
    T425_SelectContext(prev);
}

void ATWTRAM_ColdReset(void)
{
    if (!Slots[0]) return;
    t425_context_t *prev=T425_SelectContext(Slots[0]);
    /* Reset processor state and clear the RAM. Contexts
     * remain allocated, and no root or FPGA state is touched. */
    for (unsigned i=0;i<2;i++) {
        uint32_t n;
        T425_SelectContext(Slots[i]);
        uint8_t *ram=T425_Ram(&n);
        memset(ram,0,n);
        T425_SetAnalyse(false);
        T425_SetReset(true);
        T425_SetReset(false);
    }
    T425_SelectContext(prev);
    /* Hardware reset retains cumulative cycles, so retain Target.
     * The next host interval compensates for independent overshoot. */
    Frac=0; Data=0; memset(IntEn,0,sizeof IntEn);
}

static uint64_t cycles(t425_context_t *ctx)
{
    t425_context_t *prev=T425_SelectContext(ctx);
    uint64_t n=T425_Cycles();
    T425_SelectContext(prev);
    return n;
}

static void move_links(void)
{
    /* Byte-level transfers with backpressure, not cycle-accurate
     * serial-link timing. Bound work between processor slices. */
    for (unsigned i=0;i<16;i++) {
        bool a=T425_TransferByte(Slots[0],1,Slots[1],0);
        bool b=T425_TransferByte(Slots[1],0,Slots[0],1);
        if (!a && !b) break;
    }
}

void ATWTRAM_Run(uint64_t d,uint32_t hz)
{
    uint64_t ticks, a,b;
    if (!Slots[0] || !hz) return;
    if (d>hz) d=hz;
    ticks=d*(TRAM_RATE*1000000ULL)+Frac;
    Target+=ticks/hz; Frac=ticks%hz;
    /* Account for a completed instruction crossing a time slice:
     * compare against a cumulative cycle target, not per-call budgets. */
    a=cycles(Slots[0]); b=cycles(Slots[1]);
    move_links();
    while (a<Target || b<Target) {
        for (unsigned i=0;i<2;i++) {
            uint64_t *now=i?&b:&a;
            if (*now<Target) {
                uint64_t n=Target-*now;
                t425_context_t *prev=T425_SelectContext(Slots[i]);
                *now+=T425_Run(n>RUN_SLICE?RUN_SLICE:n);
                T425_SelectContext(prev);
            }
        }
        move_links();
    }
}

uint8_t ATWTRAM_Read(unsigned reg)
{
    uint8_t v=0;
    if (!Slots[0]) return 0;
    t425_context_t *prev=T425_SelectContext(Slots[0]);
    switch(reg) {
    case 0x01:
        if (T425_LinkCanRead(0)) Data=T425_LinkRead(0);
        v=Data; break;
    case 0x05: v=(T425_LinkCanRead(0)?1:0)|(IntEn[0]<<1); break;
    case 0x07: v=(T425_LinkCanWrite(0)?1:0)|(IntEn[1]<<1); break;
    case 0x11:
        v=T425_Error()?1:0;
        T425_SelectContext(Slots[1]); if (T425_Error()) v=1;
        break;
    }
    T425_SelectContext(prev);
    return v;
}

void ATWTRAM_Write(unsigned reg,uint8_t value)
{
    if (!Slots[0]) return;
    t425_context_t *prev=T425_SelectContext(Slots[0]);
    switch(reg) {
    case 0x03: T425_LinkWrite(0,value); break;
    case 0x05: case 0x07: IntEn[(reg-5)/2]=(value>>1)&1; break;
    case 0x11: set_pins(false,(value&1)!=0); break;
    case 0x17: set_pins(true,(value&1)!=0); break;
    }
    T425_SelectContext(prev);
}

static void info_line(const char *line) { fputs(line,InfoFile); }
void ATWTRAM_Info(FILE *fp)
{
    fprintf(fp,"  C011 physical TRAM slots: %u (experimental T805 transport)\n",ATWTRAM_Count());
    if (!Slots[0]) return;
    fprintf(fp,"  C011 -> slot 1 L0; slot 1 L1 <-> slot 2 L0 (provisional topology)\n");
    fprintf(fp,"  TRAM clock target: %" PRIu64 " cycles per slot\n",Target);
    InfoFile=fp;
    t425_context_t *prev=T425_SelectContext(Slots[0]);
    for (unsigned i=0;i<2;i++) {
        T425_SelectContext(Slots[i]);
        fprintf(fp,"  TRAM %u: 25 MHz, 2 MiB dedicated RAM; T805 (experimental functional FPU)\n",i+1);
        T425_Info(info_line);
    }
    T425_SelectContext(prev);
    InfoFile=NULL;
}

bool ATWTRAM_Snapshot(bool save,void (*store)(void*,int))
{
    uint8_t count=(uint8_t)ATWTRAM_Count();
    store(&count,sizeof count);
    if (!save && !ATWTRAM_SetCount(count)) return false;
    store(&Data,sizeof Data); store(IntEn,sizeof IntEn);
    store(&Target,sizeof Target); store(&Frac,sizeof Frac);
    for (unsigned i=0;i<count;i++) {
        uint32_t size;
        t425_context_t *prev=T425_SelectContext(Slots[i]);
        uint8_t *ram=T425_Ram(&size);
        store(T425_State(),(int)T425_StateSize());
        store(ram,(int)size);
        T425_SelectContext(prev);
    }
    return true;
}
