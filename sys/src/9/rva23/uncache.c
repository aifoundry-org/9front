/*
 * Uncached memory for DMA descriptors on SoCs whose devices do not
 * snoop the caches: Ucsize of RAM kept from the allocator (meminit)
 * and mapped non-cacheable with Svpbmt before the other harts start
 * (kmapram).  The mapping never changes and ucalloc never takes
 * memory back.  A kernel directory for harts without Svpbmt supplies
 * its own uncache.c.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	Ucsize	= 2*MiB,	/* one 2MiB leaf */
};

extern u64int *sv39;

static uvlong ucbase = -1;
static uintptr ucnext, uctop;
static Lock uclock;

/* from meminit, before the RAM goes to conf.mem */
void
ucreserve(void)
{
	ucbase = memmapalloc(-1, Ucsize, Ucsize, MemRAM);
}

/*
 * From kmapram, paging still off: flush the uncached RAM's lines
 * from the caches, then map its GiB slot with 2MiB leaves, the one
 * covering it non-cacheable.
 */
void
kmapuc(void)
{
	u64int *l2;
	uvlong gib, pa;
	int i;

	if(ucbase == -1)
		return;
	coherence();
	for(pa = ucbase; pa < ucbase+Ucsize; pa += Cachelinesz)
		cboflush((void*)pa);
	coherence();

	gib = ucbase & ~(PGLSZ(2)-1);
	l2 = bootptpage();
	for(i = 0; i < 512; i++){
		pa = gib + i*PGLSZ(1);
		l2[i] = PA2PTE(pa) | 0xcf;
		if(pa >= ucbase && pa < ucbase+Ucsize)
			l2[i] |= PTEUNCACHED;
	}
	sv39[PTLX(gib, 2)] = PA2PTE((uintptr)l2) | PTEVALID;
	ucnext = ucbase;
	uctop = ucbase+Ucsize;
	print("meminit: uncached %#p-%#p\n", ucnext, uctop);
}

/*
 * size bytes of zeroed uncached memory aligned to align, not
 * crossing a multiple of span unless it is 0; nil when there are
 * no more.
 */
void*
ucallocalign(usize size, int align, usize span)
{
	uintptr p;

	lock(&uclock);
	p = ROUND(ucnext, align);
	if(span != 0 && p/span != (p+size-1)/span)
		p = ROUND(p, span);
	if(p+size > uctop){
		unlock(&uclock);
		return nil;
	}
	ucnext = p+size;
	unlock(&uclock);
	memset((void*)p, 0, size);
	return (void*)p;
}

void*
ucalloc(usize size)
{
	return ucallocalign(size, 32, 0);
}

int
ucrange(uvlong *base, uvlong *top)
{
	if(ucbase == -1)
		return -1;
	*base = ucbase;
	*top = uctop;
	return 0;
}

/*
 * The carve-out is a bump allocator and never takes memory back.
 * Drivers keep their usual free paths; freeing here would need a
 * real allocator for no benefit, as the carve-out is only used for
 * a few small, long-lived descriptor rings.
 */
void
ucfree(void *v)
{
	USED(v);
}
