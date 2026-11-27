/*
 * The kernel's view of physical memory: the boot page tables that
 * identity-map it (kmapram), each hart's root table (mmu1init), device
 * mappings (vmap) and uncached DMA memory (mmuuncache).  A board
 * directory with a different address map supplies its own addrmap.c.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	Spew = 0,
};

extern u64int *sv57, *sv48, *sv39, *pGiB;

void
mmu1init(void)
{
	m->mmutop = mallocalign(L1TOPSIZE, BY2PG, 0, 0);
	if(m->mmutop == nil)
		panic("mmu1init: no memory for mmutop");
	memset(m->mmutop, 0, L1TOPSIZE);
	memmove(m->mmutop, sv39, L1TOPSIZE);
	mmuswitch(nil, 0);
}

static int
ramslot(uintptr pa)
{
	Confmem *cm;

	for(cm = conf.mem; cm < &conf.mem[nelem(conf.mem)]; cm++)
		if(cm->npage != 0 && cm->base < pa + PGLSZ(2) && cm->limit > pa)
			return 1;
	return 0;
}

/*
 * Identity-map [0, UZERO): GiB slots holding RAM through L2 tables
 * of 2MiB leaves, the first 6 slots (devices) with 1GiB leaves; other
 * slots stay unmapped.
 */
void
kmapram(void)
{
	u64int i, j, pa;
	u64int *l2;

	sv57[0] = ((((u64int)sv48)>>2)) | 1;
	sv48[0] = ((((u64int)sv39)>>2)) | 1;
	for(i = 0; i < UZERO/PGLSZ(2); i++){
		pa = i*PGLSZ(2);
		if(ramslot(pa)){
			/*
			 * Every hart's mmutop is a by-value copy of sv39, so
			 * the shared L2 table means a later mmuuncache() that
			 * edits an L2/L3 entry is seen by all harts with only
			 * a TLB shootdown (see mmuuncache).
			 */
			l2 = bootptpage();
			for(j = 0; j < 512; j++)
				l2[j] = PA2PTE(pa + j*PGLSZ(1)) | 0xcf;
			sv39[i] = PA2PTE((uintptr)l2) | PTEVALID;
		} else if(i < 6)
			sv39[i] = PA2PTE(pa) | 0xcf;
	}

	wsatp(((uintptr)sv39>>12)|(8ULL<<60));
}

void*
vmap(uvlong pa, vlong size)
{
	uvlong a;

	if(size <= 0)
		size = 1;
	if(pa >= UZERO || size > UZERO - pa)
		return nil;
	if(sv39 == nil)
		return (void*)pa;	/* paging still off */
	for(a = pa; a < pa+size; a += PGLSZ(2) - a%PGLSZ(2))
		if(sv39[a/PGLSZ(2)] == 0)
			return nil;
	return (void*)pa;
}
