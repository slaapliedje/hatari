/*
 * vblasm.s - waiting for VBLs, for the VME tester's screen test
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.
 */

        .globl  _wait_vbls

        .equ vec_vbl, 0x70

        .text

/*
 * void wait_vbls(long n)
 * Wait for n VBL interrupts. Supervisor mode only.
 */
_wait_vbls:
        move.l  4(sp),d0
        move.l  vec_vbl,a1
        move.l  #vbl,vec_vbl
        move.w  sr,-(sp)
        clr.l   vbls
        move.w  #0x2300,sr
1:      cmp.l   vbls,d0
        bhi.s   1b
        move.w  (sp)+,sr
        move.l  a1,vec_vbl
        rts

vbl:
        addq.l  #1,vbls
        rte

        .bss
vbls:
        .ds.l   1
