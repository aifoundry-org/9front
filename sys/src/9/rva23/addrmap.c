/*
 * The kernel's view of physical memory: the boot page tables that
 * identity-map it (kmapram), each hart's root table (mmu1init) and
 * device mappings (vmap).  A board directory with a different address
 * map supplies its own addrmap.c.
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
 * Verify what kmapram and kmapuc built when *kmapcheck is set: RAM
 * through the PMA memory type, MMIO through Svpbmt IO, and the
 * carve-out through a non-cacheable 2MiB leaf.  A failure is a boot
 * panic, so CI can simply boot with the flag.
 */
static void
kmapcheck(void)
{
	u64int *l2, pte;
	uvlong base, top;
	uintptr pa;
	int i, j, l2x, ucslot;

	ucslot = -1;
	if(ucrange(&base, &top) == 0){
		if((base & (PGLSZ(1)-1)) != 0 || top - base != PGLSZ(1))
			panic("kmapcheck: carve-out not one 2MiB leaf");
		ucslot = base / PGLSZ(2);
	}
	for(i = 0; i < UZERO/PGLSZ(2); i++){
		pte = sv39[i];
		if(pte == 0)
			continue;
		pa = i*PGLSZ(2);
		if(i == ucslot){
			/* kmapuc split this slot into 2MiB leaves */
			if((pte & PTEVALID) == 0 ||
			   (pte & (PTEREAD|PTEWRITE|PTEEXEC)) != 0)
				panic("kmapcheck: carve-out slot %d not a table: %#llux",
					i, pte);
			l2 = (u64int*)PTE2PA(pte);
			l2x = PTLX(base, 1);
			for(j = 0; j < 512; j++){
				pte = l2[j];
				if((pte & PTEVALID) == 0 ||
				   (pte & (PTEREAD|PTEWRITE|PTEEXEC)) == 0)
					panic("kmapcheck: carve-out leaf %d invalid: %#llux",
						j, pte);
				if(j == l2x){
					if((pte & PTEPBMT) != PTEUNCACHED)
						panic("kmapcheck: carve-out not NC: %#llux", pte);
					if(PTE2PA((pte & ~PTEPBMT)) != base)
						panic("kmapcheck: carve-out maps %#llux",
							PTE2PA((pte & ~PTEPBMT)));
				} else if((pte & PTEPBMT) != PTECACHED)
					panic("kmapcheck: carve-out leaf %d not PMA: %#llux",
						j, pte);
			}
			continue;
		}
		if((pte & PTEVALID) == 0 || (pte & (PTEREAD|PTEWRITE|PTEEXEC)) == 0)
			panic("kmapcheck: slot %d not a leaf: %#llux", i, pte);
		if(ramslot(pa)){
			if((pte & PTEPBMT) != PTECACHED)
				panic("kmapcheck: RAM slot %d not PMA: %#llux", i, pte);
		} else if(i < 6){
			if((pte & PTEPBMT) != PTEIO)
				panic("kmapcheck: device slot %d not IO: %#llux", i, pte);
		} else
			panic("kmapcheck: unexpected slot %d", i);
	}
	print("kmapcheck: ok\n");
}

/*
 * Identity-map [0, UZERO) with 1GiB leaves: slots holding RAM with
 * the PMA memory type, the remaining low slots (devices) with Svpbmt
 * IO so MMIO is strongly ordered, everything else unmapped.  Then
 * the uncached RAM (kmapuc).  Nothing edits these tables later, so
 * the harts' copies of sv39 (mmu1init) never go stale.
 */
void
kmapram(void)
{
	u64int i, pa;

	sv57[0] = ((((u64int)sv48)>>2)) | 1;
	sv48[0] = ((((u64int)sv39)>>2)) | 1;
	for(i = 0; i < UZERO/PGLSZ(2); i++){
		pa = i*PGLSZ(2);
		if(ramslot(pa))
			sv39[i] = PA2PTE(pa) | 0xcf;
		else if(i < 6)
			sv39[i] = PA2PTE(pa) | 0xcf | PTEIO;
	}
	kmapuc();
	if(getconf("*kmapcheck") != nil)
		kmapcheck();

	wsatp(((uintptr)sv39>>12)|(8ULL<<60));
}

long
kmapread(Chan*, void *a, long n, vlong off)
{
	char buf[2048], *s, *e;
	Confmem *cm;
	uvlong base, top;
	int i;

	s = buf;
	e = buf + sizeof buf;
	for(i = 0; i < 6 && i < UZERO/PGLSZ(2); i++)
		if(sv39[i] != 0 && !ramslot(i*PGLSZ(2)))
			s = seprint(s, e, "mmio %#llux %#llux IO\n",
				(uvlong)i*PGLSZ(2), (uvlong)(i+1)*PGLSZ(2));
	for(cm = conf.mem; cm < &conf.mem[nelem(conf.mem)]; cm++)
		if(cm->npage != 0)
			s = seprint(s, e, "ram %#llux %#llux PMA\n",
				(uvlong)cm->base, (uvlong)cm->limit);
	if(ucrange(&base, &top) == 0)
		seprint(s, e, "uncached %#llux %#llux NC\n", base, top);
	return readstr(off, a, n, buf);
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
