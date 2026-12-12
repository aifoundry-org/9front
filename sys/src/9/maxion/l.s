/*
 * ../rva23/l.s, assembled from here so that its #include "mem.h"
 * finds this directory's mem.h (MAXMACH): ja searches the
 * directory of the file being assembled first.
 *
 * Its cpumain turns paging on with sv39, but this kernel runs on
 * kmapram's Sv48 root, and its RAM at 0x86_0000_0000 is beyond what
 * Sv39 can map, so a secondary hart would fault at once.  Rename it
 * out of the way and start the secondaries here instead, on the satp
 * the boot hart loaded; the rest is ../rva23/l.s's cpumain.
 */
#define cpumain rva23cpumain
#include "../rva23/l.s"
#undef cpumain

TEXT	cpumain(SB), 1, $-4
	MOV	R10, R12		/* keep hartid across everything */
	MOV	$setSB(SB), R3

	/* paging off, the kernel identity-mapped: VA==PA either side */
	MOV	bootsatp(SB), R8
	MOV	R8, CSR(SATP)
	SFENCE

	/* m (MACH == R7) = MACHP(hartid) = ktzero - (hartid+1)*MACHSIZE */
	MOV	$_start(SB), R7
	ADD	$1, R12, R8
	SLL	$13, R8			/* (hartid+1) * MACHSIZE (8 KiB) */
	SUB	R8, R7, R7

	/* stack at the top of this hart's cpustack[hartid] slot */
	MOV	$cpustack(SB), R2
	ADD	$1, R12, R8
	MOV	$CPUSTACKSIZE, R9
	MUL	R9, R8, R8
	ADD	R8, R2, R2
	AND	$~15, R2, R2		/* 16-byte align the SP */

	MOV	$0, R6			/* up = nil */

	/* permit kernel access to user pages (SSTATUS.SUM), as in _start */
	MOV	CSR(SSTATUS), R8
	OR	$0x40000, R8, R8
	MOV	R8, CSR(SSTATUS)

	MOV	R12, R(ARG)		/* cpustart(hartid) */
	JAL	R1, cpustart(SB)
_mxparkhart:				/* cpustart must not return */
	WFI
	JMP	_mxparkhart
