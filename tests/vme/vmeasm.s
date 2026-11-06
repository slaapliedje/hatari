/*
 * vmeasm.s - start up code and bus cycles for the VME tester
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.
 */

        .globl  _vme_read
        .globl  _vme_write
        .globl  _cpu_has_movec
        .globl  ___main

        .equ vec_buserr, 0x08
        .equ vec_illegal, 0x10

        .text

/* give back the memory after the program, run main() and exit with its code */
start:
        movea.l 4(sp),a5        /* basepage */
        move.l  0x0c(a5),d0     /* text */
        add.l   0x14(a5),d0     /* data */
        add.l   0x1c(a5),d0     /* bss */
        add.l   #0x2000,d0      /* stack */
        move.l  d0,d1
        add.l   a5,d1
        and.l   #-2,d1
        movea.l d1,sp
        move.l  d0,-(sp)
        move.l  a5,-(sp)
        clr.w   -(sp)
        move.w  #0x4a,-(sp)
        trap    #1              /* Mshrink */
        lea     12(sp),sp
        jsr     _main
        move.w  d0,-(sp)
        move.w  #0x4c,-(sp)
        trap    #1              /* Pterm */

/* GCC calls this from main(), for the constructors there are none of */
___main:
        rts

/*
 * long vme_read(unsigned long addr, long size, unsigned long *val)
 * One read of 1, 2 or 4 bytes: 0, or -1 after a bus error.
 * Supervisor mode only.
 */
_vme_read:
        movem.l d2/a2,-(sp)
        movea.l 12(sp),a0
        move.l  16(sp),d1
        movea.l 20(sp),a2
        move.l  vec_buserr,a1
        move.l  sp,save_sp
        move.l  #bus_error,vec_buserr
        moveq   #0,d2
        cmp.l   #1,d1
        bne.s   1f
        move.b  (a0),d2
        bra.s   3f
1:      cmp.l   #2,d1
        bne.s   2f
        move.w  (a0),d2
        bra.s   3f
2:      move.l  (a0),d2
3:      move.l  d2,(a2)
        moveq   #0,d0
        bra.s   done

/*
 * long vme_write(unsigned long addr, long size, unsigned long val)
 * One write of 1, 2 or 4 bytes: 0, or -1 after a bus error.
 * Supervisor mode only.
 */
_vme_write:
        movem.l d2/a2,-(sp)
        movea.l 12(sp),a0
        move.l  16(sp),d1
        move.l  20(sp),d2
        move.l  vec_buserr,a1
        move.l  sp,save_sp
        move.l  #bus_error,vec_buserr
        cmp.l   #1,d1
        bne.s   1f
        move.b  d2,(a0)
        bra.s   3f
1:      cmp.l   #2,d1
        bne.s   2f
        move.w  d2,(a0)
        bra.s   3f
2:      move.l  d2,(a0)
3:      moveq   #0,d0
        bra.s   done

/* the bus error: drop the exception frame and return -1 */
bus_error:
        movea.l save_sp,sp
        moveq   #-1,d0
done:
        move.l  a1,vec_buserr
        movem.l (sp)+,d2/a2
        rts

/*
 * long cpu_has_movec(void)
 * 1 on a 68010 or later, 0 on a 68000. Supervisor mode only.
 */
_cpu_has_movec:
        move.l  vec_illegal,a1
        move.l  sp,save_sp
        move.l  #no_movec,vec_illegal
        moveq   #1,d0
        .dc.w   0x4e7a,0x1801   /* movec vbr,d1 */
        bra.s   4f
no_movec:
        movea.l save_sp,sp
        moveq   #0,d0
4:      move.l  a1,vec_illegal
        rts

        .bss
save_sp:
        .ds.l   1
