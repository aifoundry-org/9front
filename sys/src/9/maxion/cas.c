/*
 * In place of ../rva23/cas.s: cmpswap without LR.  ET-SoC-1 erratum
 * RTLMAX-635 (3.33): only LR leaves a line in E state, and a later
 * store to it can be lost when another hart's probe hits the same
 * set, so LR must not run while more than one hart does.
 *
 * Instead take a spin lock hashed on the address, at splhi.  That is
 * atomic only against other cmpswaps, which suffices because every
 * kernel writer of a word cmpswap is used on (Ref, Pid, sysproc.c's
 * semaphores) uses cmpswap too.  A user word (a semaphore) is first
 * written with an AMO adding 0, so any fault is taken outside the
 * lock, then checked to be still writable once at splhi.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	Ncaslock	= 64,
};

static struct {
	long	key;
	uchar	pad[Cachelinesz-sizeof(long)];
} caslock[Ncaslock];

/*
 * Is va mapped user-writable, without allocating a table?  At splhi
 * the tables are this process's own, and only it changes them.
 */
static int
userwritable(uintptr va)
{
	uintptr *table, pte;
	int i;

	table = m->mmutop;
	for(i = PTLEVELS-1; i > 0; i--){
		pte = table[PTLX(va, i)];
		if((pte & PTEVALID) == 0 || (pte & (PTEREAD|PTEWRITE|PTEEXEC)) != 0)
			return 0;
		table = KADDR(PTE2PA(pte));
	}
	pte = table[PTLX(va, 0)];
	pte &= PTEVALID|PTEWRITE|PTEUSER|PTEACCESSED|PTEDIRTY;
	return pte == (PTEVALID|PTEWRITE|PTEUSER|PTEACCESSED|PTEDIRTY);
}

int
cmpswap(long *addr, long old, long new)
{
	uintptr a;
	long *key;
	int ok, user;
	Mpl pl;

	a = (uintptr)addr;
	user = a >= UZERO && a < USTKTOP;
	for(;;){
		if(user)
			aadd((int*)addr, 0);
		pl = splhi();
		if(!user || userwritable(a))
			break;
		splx(pl);
	}
	key = &caslock[(a>>2 ^ a>>8) & (Ncaslock-1)].key;
	while(tas(key) != 0)
		while(*(volatile long*)key != 0)
			;
	ok = *(volatile long*)addr == old;
	if(ok)
		*(volatile long*)addr = new;
	coherence();
	*(volatile long*)key = 0;
	coherence();
	splx(pl);
	return ok;
}
