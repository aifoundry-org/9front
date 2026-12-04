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

/*
 * The table *pte points to, made if missing.  A 2MiB leaf already
 * there is split into 4KiB leaves, so that aliasing a subrange (the
 * firmware framebuffer inside a bank, say) cannot mistake the leaf
 * for a table and overwrite RAM with page tables.
 */
static u64int*
uctable(u64int *pte)
{
	u64int e, *t;
	int i;

	e = *pte;
	if(e == 0){
		*pte = PA2PTE((uintptr)bootptpage()) | PTEVALID;
		return (u64int*)PTE2PA(*pte);
	}
	if(e & (PTEREAD|PTEWRITE|PTEEXEC)){
		t = bootptpage();
		for(i = 0; i < 512; i++)
			t[i] = PA2PTE(PTE2PA(e) + i*BY2PG) |
				(e & (PTEATTR|PTEUSER|PTEGLOBAL|PTEACCESSED|PTEDIRTY|PTEPBMT));
		coherence();
		*pte = PA2PTE((uintptr)t) | PTEVALID;
		return t;
	}
	return (u64int*)PTE2PA(e);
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

	pa &= ~(BY2PG-1);
	if(pa >= UZERO || e > UZERO || e <= pa)
		panic("ucalias: %#llux+%#llux outside [0, %#llux)",
			pa, e - pa, UZERO);
	for(; pa < e; pa += n){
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

/*
 * Whether pa is identity-mapped with the cacheable memory type.  The
 * old cacheable mapping is what mmuuncache flushes before the range
 * is used through the alias; flushing through the NC alias itself is
 * not guaranteed to write back its dirty lines.
 */
static int
uccached(uvlong pa)
{
	u64int pte;

	pte = sv39[PTLX(pa, 2)];
	if((pte & PTEVALID) == 0 || (pte & (PTEREAD|PTEWRITE|PTEEXEC)) == 0)
		return 0;
	return (pte & PTEPBMT) == PTECACHED;
}

/*
 * The alias mapping for pa: *sizep gets the bytes to the end of its
 * leaf, *ptep its PTE.  Zero if there is no alias.
 */
int
ucprobe(uvlong pa, uvlong *sizep, u64int *ptep)
{
	u64int pte;

	pte = sv39[PTLX(UCZERO+pa, 2)];
	if(pte == 0)
		return 0;
	if(pte & (PTEREAD|PTEWRITE|PTEEXEC)){
		*sizep = PGLSZ(2) - (pa & (PGLSZ(2)-1));
		*ptep = pte;
		return 1;
	}
	pte = ((u64int*)PTE2PA(pte))[PTLX(pa, 1)];
	if(pte == 0)
		return 0;
	if(pte & (PTEREAD|PTEWRITE|PTEEXEC)){
		*sizep = PGLSZ(1) - (pa & (PGLSZ(1)-1));
		*ptep = pte;
		return 1;
	}
	pte = ((u64int*)PTE2PA(pte))[PTLX(pa, 0)];
	if(pte == 0)
		return 0;
	*sizep = BY2PG - (pa & (BY2PG-1));
	*ptep = pte;
	return 1;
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
		if(cm->npage != 0){
			if(cm->base >= UZERO || cm->limit > UZERO)
				panic("kmapuc: bank %#llux+%#llux beyond UZERO",
					cm->base, cm->limit - cm->base);
			ucalias(cm->base, cm->limit);
		}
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
	u64int pte;

	va = (uintptr)v;
	if((va & (BY2PG-1)) != 0 || size == 0 || va >= UZERO || size > UZERO - va)
		return nil;
	e = va + size;
	for(a = va; a < e; a += n)
		if(!ucprobe(a, &n, &pte) || !uccached(a))
			return nil;
	coherence();
	for(a = va; a < e; a += Cachelinesz)
		cboflush((void*)a);
	coherence();
	return (void*)(UCZERO + va);
}
