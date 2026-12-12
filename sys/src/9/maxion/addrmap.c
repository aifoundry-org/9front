/*
 * ET-SoC-1 Maxion address map, in place of ../rva23/addrmap.c.
 *
 * OpenSBI starts the hart in a 1GiB aligned RAM window at
 * 0x8600000000, out of Sv39's reach, so this kernel's page tables have
 * four levels (mem.h) and it runs in Sv48; user space starts at the
 * root slot above the window and each Mach's root is a copy of the
 * kernel's.  Only the window, the console UART, the device tree and
 * the packet mailbox page are mapped, and vmap refuses anything else.
 * The PLIC is shared with the service processor's firmware, so it is
 * neither mapped nor used: the console UART is polled.  No PCI
 * scanner is linked either: QEMU's ECAM address is a Maxion mailbox.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

extern u64int *sv48;

uintptr	bootsatp;	/* kmapram's satp, for cpumain (l.s) */

static uintptr ramlo, ramhi;	/* the RAM window */

void
mmu1init(void)
{
	m->mmutop = mallocalign(L1TOPSIZE, BY2PG, 0, 0);
	if(m->mmutop == nil)
		panic("mmu1init: no memory for mmutop");
	memmove(m->mmutop, sv48, L1TOPSIZE);
	mmuswitch(nil, 0);
}

/* map pa with a leaf at level, 0 for a page, 2 for 1GiB */
static void
mapleaf(uintptr pa, int level, uintptr attr)
{
	u64int *table, pte;
	int l;

	if(pa >= uzero)
		panic("mapleaf: %#p in user space", pa);
	table = sv48;
	for(l = PTLEVELS-1; l > level; l--){
		pte = table[PTLX(pa, l)];
		if(pte == 0){
			pte = PA2PTE((uintptr)bootptpage()) | PTEVALID;
			table[PTLX(pa, l)] = pte;
		}
		if(pte & (PTEREAD|PTEWRITE|PTEEXEC))
			panic("mapleaf: %#p already mapped", pa);
		table = (u64int*)PTE2PA(pte);
	}
	table[PTLX(pa, level)] = PA2PTE(pa) | attr;
}

static int
mapped(uintptr pa)
{
	u64int *table, pte;
	int l;

	table = sv48;
	for(l = PTLEVELS-1; l >= 0; l--){
		pte = table[PTLX(pa, l)];
		if((pte & PTEVALID) == 0)
			return 0;
		if(pte & (PTEREAD|PTEWRITE|PTEEXEC))
			return 1;
		table = (u64int*)PTE2PA(pte);
	}
	return 0;
}

/*
 * Fail closed: the window is the 1GiB from VDRAM, which must be
 * aligned and all in the memory map, as one leaf maps it.  RAM
 * outside it is not used.
 */
static void
window(void)
{
	Confmem *cm;
	uvlong a, n;

	ramlo = VDRAM;
	ramhi = ramlo + GiB;
	if((ramlo & (GiB-1)) != 0 || ramhi > uzero)
		panic("maxion: no aligned 1GiB RAM window at %#p", ramlo);
	for(a = ramlo; a < ramhi; a += n)
		if((n = memmapsize(a, 0)) == 0)
			panic("maxion: no memory at %#llux in the RAM window", a);
	for(cm = conf.mem; cm < &conf.mem[nelem(conf.mem)]; cm++){
		if(cm->npage == 0)
			continue;
		if(cm->base < ramlo || cm->limit > ramhi)
			print("maxion: ram %#p-%#p: only the window is used\n",
				cm->base, cm->limit);
		if(cm->base < ramlo)
			cm->base = ramlo;
		if(cm->limit > ramhi)
			cm->limit = ramhi;
		if(cm->limit < cm->base)
			cm->limit = cm->base;
		cm->npage = (cm->limit - cm->base)/BY2PG;
	}
}

/*
 * From meminit, still in Bare mode: map the window, the console UART,
 * the device tree (for #P/dtb and dtbchosen) and, once the host has
 * initialized it, the packet page, then switch to Sv48.
 */
void
kmapram(void)
{
	uintptr pa, attr, satp;
	Dtbuart *du;
	Dtbnode *n;
	uchar *dt;
	long len;
	char *p;
	int i;

	if(!dtbsocmatch("esperanto,et-soc-1")
	&& ((p = getconf("*soc")) == nil || strcmp(p, "maxion") != 0))
		panic("maxion: not an ET-SoC-1 device tree (*soc=maxion overrides)");
	window();
	attr = PTEVALID|PTEREAD|PTEWRITE|PTEACCESSED|PTEDIRTY;
	mapleaf(ramlo, 2, attr|PTEEXEC);
	for(i = 0; i < dtbnuart(); i++){
		du = dtbuart(i);
		if(du != nil && du->ok && du->isconsole){
			mapleaf(du->base & ~(BY2PG-1), 0, attr);
			du->irq = 0;
		}
	}
	soc.plic = nil;
	soc.aplic = nil;
	len = dtbblob(&dt);
	if(len > 0)
		for(pa = (uintptr)dt & ~(BY2PG-1); pa < (uintptr)dt + len; pa += BY2PG)
			if(pa < ramlo || pa >= ramhi)
				mapleaf(pa, 0, attr);
	/*
	 * The packet mailbox is one page of the service processor's SRAM,
	 * uncached by PMA; devmxp checks the rest of the host's bootstrap.
	 */
	n = dtbfind("esperanto,maxion-packet-v1", 0);
	if(n != nil && n->ok && n->size == BY2PG && (n->base & (BY2PG-1)) == 0
	&& dtbchosen("esperanto,mxpacket-page-initialized", nil) != nil){
		if(n->base == 0 || n->base + BY2PG > uzero
		|| n->base < ramhi && n->base + BY2PG > ramlo)
			print("maxion: packet page %#llux in RAM or user space; not used\n", n->base);
		else
			mapleaf(n->base, 0, attr);
	}
	satp = ((uintptr)sv48>>12) | SATPMODE;
	bootsatp = satp;
	coherence();
	wsatp(satp);
	if(rsatp() != satp)
		panic("maxion: Sv48 rejected");
	print("maxion: Sv48 active, satp %#p, RAM %#p..%#p\n", satp, ramlo, ramhi);
}

/* only what kmapram mapped */
void*
vmap(uvlong pa, vlong size)
{
	uvlong a;

	if(size <= 0)
		size = 1;
	if(pa >= uzero || size > uzero - pa)
		return nil;
	for(a = pa & ~(uvlong)(BY2PG-1); a < pa+size; a += BY2PG)
		if(!mapped(a))
			return nil;
	return (void*)pa;
}
