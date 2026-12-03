#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"
#include "ureg.h"
#include "sysreg.h"
#include "riscv64.h"
#include "../port/error.h"

enum {
	PLICSIZE	= 0x04000000,	/* the most the spec decodes */
	Maxsrc		= 1024,		/* source ids 1..1023 */
	Defprio		= 1,
	Ntrips		= 64,		/* claims per plicirq */
	Nstorm		= 1000,		/* plicirqs in a row that use them all */
};

extern uintptr setsie(uintptr);

static Lock vctllock;
static Vctl *vctl[Maxsrc];
static Plic *plic;
static uint nsrc;	/* 1 + riscv,ndev */
static int sctx;	/* the boot hart's S-mode context */
static int storms;	/* plicirqs in a row that ran out of trips */

void
plicinit(void)
{
	uint i;
	uintptr base;
	uvlong size;

	/*
	 * soc.plic was set by socidentify() to the SoC's PLIC physical base.
	 * vmap is currently identity, but call it so the type / API survives a
	 * future MMU rework.
	 */
	base = (uintptr)soc.plic;
	if(base == 0)
		panic("intrinit: soc.plic not set");
	if(soc.nplicsrc == 0 || soc.nplicsrc >= Maxsrc)
		panic("plic: riscv,ndev %ud", soc.nplicsrc);
	if(soc.plicsctx < 0)
		panic("plic: no S-mode context for hart %d", m->hartid);
	nsrc = soc.nplicsrc + 1;
	sctx = soc.plicsctx;
	size = soc.plicsize;
	if(size == 0 || size > PLICSIZE)
		size = PLICSIZE;
	print("plic: %ud sources, context %d\n", soc.nplicsrc, sctx);
	plic = (Plic*)vmap(base, size);
	if(plic == nil)
		panic("intrinit: plic vmap");
	soc.plic = (uchar*)plic;

	/* mask every source */
	for(i = Firstirq; i < nsrc; i++){
		plic->prio[i] = 0;
		plic->enabits[sctx][i/32] &= ~(1u << (i & 31));
	}
	plic->context[sctx].priothresh = 0;
	coherence();

	/* enable S-mode external interrupts in SIE CSR */
	setsie(Seie);
}

/*
 *  called via intr.c to handle external interrupts from the plic.
 *  returns 0; the plic never delivers clock interrupts.
 *
 *  Iteration is bounded so a stuck/spurious source can't pin the cpu
 *  in the claim/complete loop forever (which would also keep sstatus.SIE=0
 *  and silently stop the clock).  Per the PLIC spec the gateway re-forwards
 *  a level-triggered source after each completion as long as the source
 *  line stays high, so a misbehaving device drives this loop indefinitely
 *  unless we break out.  Running out of trips alone is no storm: a busy
 *  device can do that, so a source is only masked when it keeps the
 *  loop full Nstorm times in a row.
 */
int
plicirq(Ureg *ureg)
{
	Vctl *v;
	uint id;
	int trips;

	m->intr++;
	trips = Ntrips;
	while((id = plic->context[sctx].claimcompl) != 0){
		if(id < nsrc){
			v = vctl[id];
			if(v == nil){
				/*
				 * Spurious: a source asserted with no handler.  If
				 * we just complete and loop, the gateway will re-
				 * forward it forever.  Mask the source so the cpu
				 * can keep running and the report below is visible.
				 */
				plic->prio[id] = 0;
				plic->enabits[sctx][id/32] &= ~(1u << (id & 31));
				coherence();
				iprint("plic: spurious irq %ud, masking\n", id);
			} else
				for(; v != nil; v = v->next)
					v->f(ureg, v->a);
		}
		plic->context[sctx].claimcompl = id;
		coherence();
		if(--trips <= 0)
			break;
	}
	if(trips > 0)
		storms = 0;
	else if(++storms >= Nstorm){
		/* a stuck line or a handler that doesn't clear it */
		if(id < nsrc){
			plic->prio[id] = 0;
			plic->enabits[sctx][id/32] &= ~(1u << (id & 31));
			coherence();
		}
		storms = 0;
		iprint("plic: irq %ud storm, masking source\n", id);
	}
	/*
	 * a handler may have readied a proc that another (idle) cpu should
	 * run; poke idle cpus so they don't wait for their next clock tick.
	 */
	idlewake();
	return 0;
}

void
plicintrenable(int irq, void (*f)(Ureg*, void*), void *a, int tbdf, char *name)
{
	Vctl *v;

	if(BUSTYPE(tbdf) == BusPCI){
		pciintrenable(tbdf, f, a);
		return;
	}

	if(tbdf != BUSUNKNOWN)
		return;
	if((uint)irq < Firstirq || (uint)irq >= nsrc)
		return;

	v = mallocz(sizeof(Vctl), 1);
	if(v == nil)
		panic("intrenable: no mem");
	v->isintr = 1;
	v->irq = irq;
	v->vno = irq;
	v->tbdf = tbdf;
	v->f = f;
	v->a = a;
	v->cpu = -1;
	strncpy(v->name, name, KNAMELEN-1);

	lock(&vctllock);
	v->next = vctl[irq];
	vctl[irq] = v;

	plic->prio[irq] = Defprio;
	plic->enabits[sctx][irq/32] |= 1u << (irq & 31);
	coherence();
	unlock(&vctllock);
}

void
plicintrdisable(int, void (*f)(Ureg*, void*), void *a, int tbdf, char*)
{
	if(BUSTYPE(tbdf) == BusPCI){
		pciintrdisable(tbdf, f, a);
		return;
	}
}
