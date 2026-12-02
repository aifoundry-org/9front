/*
 * Uncached DMA memory: RAM mapped a second time, non-cacheable with
 * Svpbmt, at UCZERO+pa.  The tables are built at boot and never
 * change, so no hart's TLB can go stale.  A kernel directory for harts
 * without Svpbmt supplies its own uncache.c.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

extern u64int *sv39;

/* the table *pte points to, made if missing */
static u64int*
uctable(u64int *pte)
{
	if(*pte == 0)
		*pte = PA2PTE((uintptr)bootptpage()) | PTEVALID;
	return (u64int*)PTE2PA(*pte);
}

/*
 * Map [pa, e) non-cacheable at UCZERO+pa: 2MiB leaves where they fit,
 * 4KiB ones at the ends, so that nothing outside gets an alias.  NC
 * would make device registers there idempotent, open to speculation.
 */
static void
ucalias(uvlong pa, uvlong e)
{
	u64int *pte;
	uvlong n;

	for(pa &= ~(BY2PG-1); pa < e; pa += n){
		pte = &uctable(&sv39[PTLX(UCZERO+pa, 2)])[PTLX(pa, 1)];
		n = PGLSZ(1);
		if((pa & (n-1)) != 0 || e - pa < n){
			pte = &uctable(pte)[PTLX(pa, 0)];
			n = BY2PG;
		}
		*pte = PA2PTE(pa) | PTEUNCACHED |
			PTEVALID | PTEREAD | PTEWRITE | PTEACCESSED | PTEDIRTY;
	}
}

/* bytes of alias from pa to the end of its leaf, 0 if none */
static uvlong
ucmapped(uvlong pa)
{
	u64int pte;

	pte = sv39[PTLX(UCZERO+pa, 2)];
	if(pte == 0)
		return 0;
	pte = ((u64int*)PTE2PA(pte))[PTLX(pa, 1)];
	if(pte == 0)
		return 0;
	if(pte & PTEREAD)
		return PGLSZ(1) - (pa & (PGLSZ(1)-1));
	if(((u64int*)PTE2PA(pte))[PTLX(pa, 0)] == 0)
		return 0;
	return BY2PG - (pa & (BY2PG-1));
}

/*
 * Alias the RAM drivers may want uncached: the banks and the
 * firmware's framebuffer.  From kmapram, before the other harts start.
 */
void
kmapuc(void)
{
	Confmem *cm;
	uvlong fb, fbsize;

	for(cm = conf.mem; cm < &conf.mem[nelem(conf.mem)]; cm++)
		if(cm->npage != 0)
			ucalias(cm->base, cm->limit);
	if(dtbframebuffer(&fb, &fbsize) == 0 && fb < UZERO && fbsize <= UZERO - fb)
		ucalias(fb, fb + fbsize);
}

/*
 * The non-cacheable alias of [v, v+size), to hold DMA buffers on
 * this non-coherent SoC; nil unless v is page aligned and the range
 * has an alias.  The caller must use the range only through the
 * alias from now on: mixing cacheable and non-cacheable accesses to
 * a location needs a cache flush between them, which is done here
 * once.
 */
void*
mmuuncache(void *v, usize size)
{
	uintptr va, e, a, n;

	va = (uintptr)v;
	if((va & (BY2PG-1)) != 0 || size == 0 || va >= UZERO || size > UZERO - va)
		return nil;
	e = va + size;
	for(a = va; a < e; a += n)
		if((n = ucmapped(a)) == 0)
			return nil;
	coherence();
	for(a = va; a < e; a += Cachelinesz)
		cboflush((void*)a);
	coherence();
	return (void*)(UCZERO + va);
}
