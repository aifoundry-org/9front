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
 * through the PMA memory type, MMIO through Svpbmt IO, and every RAM
 * and framebuffer page aliased non-cacheable.  A failure is a boot
 * panic, so the CI can simply boot with the flag.
 */
static void
kmapcheck(void)
{
	Confmem *cm;
	u64int pte;
	uvlong pa, n, fb, fbsize;
	int i;

	for(i = 0; i < UZERO/PGLSZ(2); i++){
		pte = sv39[i];
		if(pte == 0)
			continue;
		pa = i*PGLSZ(2);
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
	for(cm = conf.mem; cm < &conf.mem[nelem(conf.mem)]; cm++){
		if(cm->npage == 0)
			continue;
		if(paddr((void*)(UCZERO + cm->base)) != cm->base)
			panic("kmapcheck: paddr(%#llux)", UCZERO + cm->base);
		for(pa = cm->base; pa < cm->limit; pa += n){
			if(!ucprobe(pa, &n, &pte) || n == 0 || (pte & PTEPBMT) != PTEUNCACHED)
				panic("kmapcheck: no NC alias at %#llux", pa);
		}
	}
	if(dtbframebuffer(&fb, &fbsize) == 0 && fb < UZERO && fbsize <= UZERO - fb)
		for(pa = fb; pa < fb + fbsize; pa += n){
			if(!ucprobe(pa, &n, &pte) || n == 0 || (pte & PTEPBMT) != PTEUNCACHED)
				panic("kmapcheck: no NC fb alias at %#llux", pa);
		}
	print("kmapcheck: ok\n");
}

/*
 * Identity-map [0, UZERO) with 1GiB leaves: slots holding RAM with
 * the PMA memory type, the first 6 slots (devices) with Svpbmt IO so
 * that MMIO is strongly ordered, the rest unmapped.  Then the
 * uncached alias of RAM (kmapuc).  Nothing edits these tables later,
 * so the harts' copies of sv39 (mmu1init) never go stale.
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
	uvlong fb, fbsize;
	int i;

	s = buf;
	e = buf + sizeof buf;
	for(i = 0; i < 6 && i < UZERO/PGLSZ(2); i++)
		if(sv39[i] != 0 && !ramslot(i*PGLSZ(2)))
			s = seprint(s, e, "mmio %#llux %#llux IO\n",
				i*PGLSZ(2), (i+1)*PGLSZ(2));
	for(cm = conf.mem; cm < &conf.mem[nelem(conf.mem)]; cm++)
		if(cm->npage != 0)
			s = seprint(s, e, "ram %#llux %#llux PMA alias %#llux %#llux NC\n",
				cm->base, cm->limit, UCZERO + cm->base, UCZERO + cm->limit);
	if(dtbframebuffer(&fb, &fbsize) == 0 && fb < UZERO && fbsize <= UZERO - fb)
		seprint(s, e, "fb %#llux %#llux alias %#llux %#llux NC\n",
			fb, fb + fbsize, UCZERO + fb, UCZERO + fb + fbsize);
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
