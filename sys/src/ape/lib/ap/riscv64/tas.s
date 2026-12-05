/*
 *	risc-v test-and-set
 *	assumes the standard A extension
 */

#include "/riscv64/include/atom.h"

#define ARG	8

#define MASK(w)	((1<<(w))-1)

/* atomically set *keyp non-zero and return previous contents */
TEXT tas(SB), $-4			/* int _tas(ulong *keyp) */
	MOV	$1, R10
	FENCE_RW
	AMOW(Amoswap, AQ|RL, 10, ARG, ARG) /* R10->(R(ARG)), old (R(ARG))->ARG */
	FENCE_RW
	RET

/*
 * full fence; returns its argument.  unlock stores the result, so the
 * lock is released only after the accesses it protected.
 */
TEXT _barrier(SB), $-4		/* unsigned long long _barrier(unsigned long long) */
	FENCE_RW
	RET
