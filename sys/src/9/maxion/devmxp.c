/*
 * Maxion packet mailbox ("MXP", ABI 1): a raw IP point-to-point
 * link to the PCIe host through one page of mailbox SRAM, the guest
 * end of et-platform's mxpacket transport (protocol.md there is the
 * contract).  The page has no interrupt: a kproc polls it.  All page
 * accesses are aligned 32-bit words; the page and the hart are both
 * little-endian.  Quiesce and faults are terminal until the next cold
 * boot.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

enum {
	Qdir,
	Qdata,
	Qctl,

	Qlimit		= 64*1024,	/* bytes queued each way (~32 packets) */
	Budget		= 8,		/* mailbox operations per poll pass */
	Activems	= 1,		/* poll period while traffic is recent */
	Idlems		= 10,		/* poll period otherwise */
	Activetime	= 2000,		/* ms of recent traffic to stay active */
	Txexpire	= 5000,		/* ms a packet may wait for credit */
	Attachtries	= 1000,
};

/* page layout */
enum {
	Pagemagic	= 0x3150584d,	/* "MXP1" */
	Recmagic	= 0x3152584d,	/* "MXR1" */
	Metabytes	= 512,
	Ringbytes	= 1792,
	Hdrbytes	= 32,
	Maxpayload	= 1500,
	Maxused		= Ringbytes-4,	/* a full ring keeps a gap */
	Maxrecord	= Hdrbytes+Maxpayload,
	H2g		= 0x200,	/* host to guest ring */
	G2h		= 0x900,	/* guest to host ring */

	/* firmware's words */
	Mfwid		= 0x020,	/* four words */
	Mflags		= 0x040,	/* 1: initialized */
	Mhostmap	= 0x044,	/* 1: host mapping ready */
	Mfwfault	= 0x048,

	/* host's words */
	Hstate		= 0x080,
	Hnonce		= 0x084,	/* four words */
	Hack		= 0x094,	/* guest id, four words */
	Hhead		= 0x0a4,
	Htail		= 0x0a8,
	Hfault		= 0x0ac,

	/* guest's words */
	Gstate		= 0x0c0,
	Gid		= 0x0c4,	/* four words */
	Gack		= 0x0d4,	/* host nonce, four words */
	Ghead		= 0x0e4,
	Gtail		= 0x0e8,
	Gfault		= 0x0ec,

	/* record header words: magic, format, sequence, crc, session[4] */
	Recformat	= 1<<24 | 1<<16,	/* version 1, packet; | length */
};

/* endpoint states */
enum {
	Sdown,
	Soffer,		/* host only */
	Saccept,	/* guest only */
	Sup,
	Squiesce,
	Sfault,
};

/* fault reasons */
enum {
	Fnone,
	Fmeta,
	Fstate,
	Fident,
	Foffset,
	Fheader,
	Fcrc,
	Fseq,
	Fpeer,
	Finitial,
	Ffirmware,
};

/* results */
enum {
	Ok,
	Again,
	Notup,
	Failed,
};

/* driver phases */
enum {
	Pabsent,	/* no usable bootstrap: page never touched */
	Pwait,		/* waiting for entropy */
	Pattach,
	Prun,
	Pstopped,	/* quiesced, faulted or rejected: terminal */
};

static char *phases[] = {
[Pabsent]	"absent",
[Pwait]		"entropy",
[Pattach]	"attach",
[Prun]		"run",
[Pstopped]	"stopped",
};

static char *states[] = {
[Sdown]		"down",
[Soffer]	"offer",
[Saccept]	"accept",
[Sup]		"up",
[Squiesce]	"quiescing",
[Sfault]	"fault",
};

static char *faults[] = {
[Fnone]		"none",
[Fmeta]		"metadata",
[Fstate]	"state",
[Fident]	"identity",
[Foffset]	"offset",
[Fheader]	"header",
[Fcrc]		"crc",
[Fseq]		"sequence",
[Fpeer]		"peer",
[Finitial]	"initial",
[Ffirmware]	"firmware",
};

/* the fixed metadata words; 8-11 are the firmware id */
static u32int meta[16] = {
	Pagemagic, 1, BY2PG, Metabytes, Ringbytes, Hdrbytes, Maxpayload, 1,
	0, 0, 0, 0, H2g, G2h, 4, 0,
};

typedef struct Mxid Mxid;
struct Mxid
{
	u32int	w[4];
};

typedef struct Ctlr Ctlr;
struct Ctlr
{
	QLock;			/* the endpoint below */
	uchar	*page;		/* the mailbox, mapped by addrmap.c */
	Mxid	fwid;		/* esperanto,mxpacket-fw-id */
	int	nseed;
	uchar	seed[32];	/* rng-seed (host entropy) */
	int	phase;
	char	why[ERRMAX];	/* why the link stopped */

	/* endpoint */
	int	state;
	int	pstate;		/* host's */
	int	fault;
	Mxid	id;		/* ours */
	Mxid	nonce;		/* host's session */
	u32int	txhead;
	u32int	rxtail;
	u32int	peerhead;
	u32int	peertail;
	u32int	txfree;
	u32int	rxused;
	u32int	txseq;
	u32int	rxseq;
	u32int	rec[Maxrecord/4];
	u32int	sink;		/* drain readback */

	Queue	*rq;		/* received packets for readers */
	Queue	*wq;		/* packets waiting to be sent */
	Block	*pend;		/* head packet waiting for credit */
	ulong	pendms;
	Rendez	r;
	int	kick;
	int	quiesce;
	Rendez	stopr;
	int	dataopen;
	int	activems;
	int	idlems;
	ulong	lastms;		/* last packet moved */

	uvlong	polls;
	uvlong	txpackets;
	uvlong	rxpackets;
	uvlong	txbytes;
	uvlong	rxbytes;
	uvlong	rxbad;		/* framing rejected on receive */
	uvlong	rxdrop;		/* reader queue full */
	uvlong	txbad;		/* framing rejected on send */
	uvlong	txdrop;		/* send queue full or link not up */
	uvlong	txexpired;
};

static Ctlr ctlr;
static u32int crctab[256];

static Dirtab mxpdir[] = {
	".",		{Qdir, 0, QTDIR},	0,	DMDIR|0555,
	"mxp",		{Qdata},		0,	0660,
	"mxpctl",	{Qctl},			0,	0660,
};

static u32int
rd(Ctlr *c, u32int off)
{
	return *(u32int*)(c->page + off);
}

static void
wr(Ctlr *c, u32int off, u32int v)
{
	*(u32int*)(c->page + off) = v;
}

/* complete earlier writes at the SRAM: barrier, readback, barrier */
static void
drain(Ctlr *c)
{
	coherence();
	c->sink = rd(c, 0);
	coherence();
}

static void
idrd(Ctlr *c, u32int off, Mxid *id)
{
	int i;

	for(i = 0; i < 4; i++)
		id->w[i] = rd(c, off + 4*i);
}

static void
idwr(Ctlr *c, u32int off, Mxid *id)
{
	int i;

	for(i = 0; i < 4; i++)
		wr(c, off + 4*i, id->w[i]);
}

static int
ideq(Mxid *a, Mxid *b)
{
	return memcmp(a->w, b->w, sizeof a->w) == 0;
}

static int
idnil(Mxid *a)
{
	return (a->w[0] | a->w[1] | a->w[2] | a->w[3]) == 0;
}

static u32int
dist(u32int head, u32int tail)
{
	return (head + Ringbytes - tail) % Ringbytes;
}

static int
okoff(u32int off)
{
	return off < Ringbytes && (off & 3) == 0;
}

static u32int
recbytes(u32int n)
{
	return Hdrbytes + (n+3 & ~3);
}

static void
ringrd(Ctlr *c, u32int base, u32int start, u32int *d, u32int n)
{
	u32int i;

	for(i = 0; i < n; i += 4)
		*d++ = rd(c, base + (start+i) % Ringbytes);
}

static void
ringwr(Ctlr *c, u32int base, u32int start, u32int *s, u32int n)
{
	u32int i;

	for(i = 0; i < n; i += 4)
		wr(c, base + (start+i) % Ringbytes, *s++);
}

/* CRC32C (Castagnoli), reflected */
static void
crcinit(void)
{
	u32int i, j, x;

	for(i = 0; i < 256; i++){
		x = i;
		for(j = 0; j < 8; j++)
			x = x&1? x>>1 ^ 0x82f63b78: x>>1;
		crctab[i] = x;
	}
}

static u32int
crc32c(uchar *s, u32int n)
{
	u32int x;

	x = ~0;
	while(n-- > 0)
		x = x>>8 ^ crctab[(x ^ *s++) & 255];
	return ~x;
}

/*
 * The fixed header, firmware id, flags, firmware fault and reserved
 * words, twice across a barrier.  Nonzero is a fault reason; then
 * nothing may be written into what may be a new page generation.
 */
static int
metafault(Ctlr *c)
{
	u32int i, v;

	if(rd(c, Mfwfault))
		return Ffirmware;
	if(rd(c, Mflags) != 1)
		return Fmeta;
	coherence();
	for(i = 0; i < 16; i++){
		v = i >= 8 && i < 12? c->fwid.w[i-8]: meta[i];
		if(rd(c, 4*i) != v)
			return Fmeta;
	}
	for(i = 0x04c; i < Metabytes; i += 4)
		if((i < Hstate || i >= 0x0b0 && i < Gstate || i >= 0x0f0) && rd(c, i))
			return Fmeta;
	coherence();
	if(rd(c, Mfwfault))
		return Ffirmware;
	if(rd(c, Mflags) != 1)
		return Fmeta;
	return Fnone;
}

static void
publish(Ctlr *c, int s)
{
	drain(c);
	wr(c, Gstate, s);
	drain(c);
	c->state = s;
}

/* latch a terminal fault; publish it only into a page proven current */
static int
fail(Ctlr *c, int reason, int pub)
{
	if(c->state != Sfault){
		if(pub && metafault(c) == Fnone){
			wr(c, Gfault, reason);
			publish(c, Sfault);
		}
		c->state = Sfault;
		c->fault = reason;
	}
	c->txfree = c->rxused = 0;
	return Failed;
}

/*
 * Read-only checks of a fresh page.  Ok means the endpoint was
 * accepted, not that the session is up; Again, a racing host.
 */
static int
mxpattach(Ctlr *c)
{
	Mxid h, z;
	u32int hs, gs, map;
	int r;

	if((r = metafault(c)) != Fnone)
		return fail(c, r, 0);
	hs = rd(c, Hstate);
	gs = rd(c, Gstate);
	coherence();
	map = rd(c, Mhostmap);
	if(rd(c, Hhead) || rd(c, Htail) || rd(c, Ghead) || rd(c, Gtail)
	|| rd(c, Hfault) || rd(c, Gfault))
		return fail(c, Finitial, 0);
	idrd(c, Gid, &z);
	if(!idnil(&z))
		return fail(c, Finitial, 0);
	idrd(c, Gack, &z);
	if(!idnil(&z))
		return fail(c, Finitial, 0);
	idrd(c, Hack, &z);
	if(!idnil(&z))
		return fail(c, Finitial, 0);
	idrd(c, Hnonce, &h);
	coherence();
	if(hs != rd(c, Hstate) || gs != rd(c, Gstate))
		return Again;
	if(gs != Sdown || map > 1 || hs != Sdown && hs != Soffer
	|| hs == Soffer && (map == 0 || idnil(&h)))
		return fail(c, Finitial, 0);
	if((r = metafault(c)) != Fnone)
		return fail(c, r, 0);
	c->pstate = hs;
	if(hs == Soffer)
		c->nonce = h;
	return Ok;
}

/* one-way stop: publish QUIESCING; the page is never cleared */
static int
mxpquiesce(Ctlr *c)
{
	int r;

	if(c->state == Sfault)
		return Failed;
	if(c->state == Squiesce)
		return Ok;
	if((r = metafault(c)) != Fnone)
		return fail(c, r, 0);
	coherence();
	publish(c, Squiesce);
	c->txfree = c->rxused = 0;
	return Ok;
}

/* check the next record's header; its payload is checked by mxprecv */
static int
mxppeek(Ctlr *c, u32int *n, u32int *bytes)
{
	u32int h[8];

	if(c->rxused == 0)
		return Again;
	if(c->rxused < Hdrbytes)
		return fail(c, Fheader, 1);
	ringrd(c, H2g, c->rxtail, h, Hdrbytes);
	*n = h[1] & 0xffff;
	if(h[0] != Recmagic || (h[1] & ~0xffff) != Recformat
	|| *n < 1 || *n > Maxpayload)
		return fail(c, Fheader, 1);
	*bytes = recbytes(*n);
	if(*bytes > c->rxused)
		return fail(c, Fheader, 1);
	if(memcmp(h+4, c->nonce.w, sizeof c->nonce.w) != 0)
		return fail(c, Fident, 1);
	if(h[2] != c->rxseq)
		return fail(c, Fseq, 1);
	return Ok;
}

/*
 * One handshake and validation step: Ok when both ends are up,
 * Notup while negotiating or after quiesce, Again for a snapshot
 * the host changed under us, Failed once a fault has latched.
 */
static int
mxpservice(Ctlr *c)
{
	Mxid id, ack, z;
	u32int ps, pf, map, ph, pt, used, n, bytes;
	int r;

	if(c->state == Sfault)
		return Failed;
	if(c->state == Squiesce)
		return Notup;
	if((r = metafault(c)) != Fnone)
		return fail(c, r, 0);

	/* our own words are as we left them */
	if(rd(c, Gstate) != c->state || rd(c, Gfault) || rd(c, Mhostmap) > 1)
		return fail(c, Fstate, 1);
	memset(&z, 0, sizeof z);
	idrd(c, Gid, &id);
	idrd(c, Gack, &ack);
	if(!ideq(&id, c->state == Sdown? &z: &c->id)
	|| !ideq(&ack, c->state == Sdown? &z: &c->nonce))
		return fail(c, Fident, 1);
	if(rd(c, Ghead) != c->txhead || rd(c, Gtail) != c->rxtail)
		return fail(c, Foffset, 1);

	/* a snapshot of the host's, bracketed by its state */
	ps = rd(c, Hstate);
	coherence();
	idrd(c, Hnonce, &id);
	idrd(c, Hack, &ack);
	pf = rd(c, Hfault);
	coherence();
	if(ps != rd(c, Hstate))
		return Again;
	ph = rd(c, Hhead);
	coherence();
	pt = rd(c, Htail);
	coherence();
	if(ps != rd(c, Hstate))
		return Again;

	if(ps > Sfault || ps < c->pstate || ps == Saccept)
		return fail(c, Fstate, 1);
	c->pstate = ps;
	if(ps == Sfault || pf)
		return fail(c, Fpeer, 1);
	if(ps == Squiesce)
		return mxpquiesce(c) == Failed? Failed: Notup;
	if(c->state != Sdown && ps == Sdown || c->state == Sdown && ps == Sup)
		return fail(c, Fstate, 1);
	/* the map flag may have been sampled before the host's offer */
	map = rd(c, Mhostmap);
	if(ps == Soffer || ps == Sup){
		if(map != 1 || idnil(&id) || !idnil(&c->nonce) && !ideq(&id, &c->nonce)
		|| ps == Sup && !ideq(&ack, &c->id))
			return fail(c, Fident, 1);
		c->nonce = id;
	}

	/* cursors cannot move further than the host was entitled to */
	if(!okoff(ph) || !okoff(pt) || ps != Sup && (ph || pt))
		return fail(c, Foffset, 1);
	used = dist(c->peerhead, c->rxtail);
	if(used > Maxused || dist(ph, c->peerhead) > Maxused - used
	|| dist(pt, c->peertail) > dist(c->txhead, c->peertail))
		return fail(c, Foffset, 1);
	used = dist(c->txhead, pt);
	c->rxused = dist(ph, c->rxtail);
	if(used > Maxused || c->rxused > Maxused)
		return fail(c, Foffset, 1);
	c->peerhead = ph;
	c->peertail = pt;
	c->txfree = Maxused - used;
	if((r = metafault(c)) != Fnone)
		return fail(c, r, 0);

	if(c->state == Sdown && ps == Soffer){
		idwr(c, Gid, &c->id);
		idwr(c, Gack, &c->nonce);
		publish(c, Saccept);
	}else if(c->state == Saccept && ps == Sup)
		publish(c, Sup);
	if(c->state != Sup || ps != Sup)
		return Notup;
	if(c->rxused != 0 && mxppeek(c, &n, &bytes) != Ok)
		return Failed;
	return Ok;
}

/* enqueue one packet, or Again, with nothing written, when full */
static int
mxpsend(Ctlr *c, Block *b)
{
	u32int n, bytes, head;
	int r;

	n = BLEN(b);
	if((r = mxpservice(c)) != Ok)
		return r;
	bytes = recbytes(n);
	if(c->txfree < bytes)
		return Again;
	memset(c->rec, 0, bytes);
	c->rec[0] = Recmagic;
	c->rec[1] = Recformat | n;
	c->rec[2] = c->txseq;
	memmove(c->rec+4, c->nonce.w, sizeof c->nonce.w);
	memmove(c->rec+Hdrbytes/4, b->rp, n);
	c->rec[3] = crc32c((uchar*)c->rec, bytes);
	ringwr(c, G2h, c->txhead, c->rec, bytes);
	drain(c);
	/* a failure here leaves only unpublished data in free space */
	if((r = mxpservice(c)) != Ok)
		return r;
	head = (c->txhead + bytes) % Ringbytes;
	wr(c, Ghead, head);
	drain(c);
	c->txhead = head;
	c->txfree -= bytes;
	c->txseq++;
	c->txpackets++;
	c->txbytes += n;
	return Ok;
}

/* copy and check one record into b before returning its credit */
static int
mxprecv(Ctlr *c, Block *b)
{
	u32int n, bytes, tail, crc;
	uchar *p;
	int r;

	if((r = mxpservice(c)) != Ok)
		return r;
	if((r = mxppeek(c, &n, &bytes)) != Ok)
		return r;
	ringrd(c, H2g, c->rxtail, c->rec, bytes);
	if(c->rec[0] != Recmagic || c->rec[1] != (Recformat | n))
		return fail(c, Fheader, 1);
	if(c->rec[2] != c->rxseq)
		return fail(c, Fseq, 1);
	if(memcmp(c->rec+4, c->nonce.w, sizeof c->nonce.w) != 0)
		return fail(c, Fident, 1);
	/* the crc covers the record with its own word zero */
	crc = c->rec[3];
	c->rec[3] = 0;
	if(crc32c((uchar*)c->rec, bytes) != crc)
		return fail(c, Fcrc, 1);
	for(p = (uchar*)c->rec + Hdrbytes + n; p < (uchar*)c->rec + bytes; p++)
		if(*p != 0)
			return fail(c, Fheader, 1);
	if((r = mxpservice(c)) != Ok)
		return r;
	memmove(b->wp, c->rec+Hdrbytes/4, n);
	b->wp += n;
	coherence();
	tail = (c->rxtail + bytes) % Ringbytes;
	wr(c, Gtail, tail);
	drain(c);
	c->rxtail = tail;
	c->rxused -= bytes;
	c->rxseq++;
	c->rxpackets++;
	c->rxbytes += n;
	return Ok;
}

/*
 * The Linux frontend's framing rule: one whole IPv4 or IPv6 packet
 * whose header length agrees exactly with the record length.
 */
static int
ipframe(uchar *p, int n)
{
	int hl;

	if(n < 1)
		return 0;
	switch(p[0]>>4){
	case 4:
		if(n < 20)
			return 0;
		hl = (p[0] & 15)*4;
		return hl >= 20 && hl <= n && (p[2]<<8 | p[3]) == n;
	case 6:
		return n >= 40 && (p[4]<<8 | p[5]) + 40 == n;
	}
	return 0;
}

static void
mxpstop(Ctlr *c, char *why)
{
	if(c->phase != Pstopped){
		c->phase = Pstopped;
		strecpy(c->why, c->why+sizeof c->why, why);
		print("mxp: link stopped: %s\n", why);
	}
	if(c->pend != nil){
		freeb(c->pend);
		c->pend = nil;
	}
	qhangup(c->wq, c->why);
	qhangup(c->rq, c->why);
	wakeup(&c->stopr);
}

static void
mxpfailed(Ctlr *c, char *op, int r)
{
	char buf[ERRMAX];

	if(c->state == Sfault)
		snprint(buf, sizeof buf, "%s: fault %s", op, faults[c->fault]);
	else if(c->state == Squiesce)
		snprint(buf, sizeof buf, "%s: quiesced (peer %s)", op, states[c->pstate]);
	else
		snprint(buf, sizeof buf, "%s: result %d", op, r);
	mxpstop(c, buf);
}

static int
mxpkicked(void *a)
{
	Ctlr *c;

	c = a;
	return c->kick || c->quiesce;
}

/* the poller has packets to send */
static void
mxpwake(void *a)
{
	Ctlr *c;

	c = a;
	c->kick = 1;
	wakeup(&c->r);
}

/* one bounded pass with the endpoint held; returns packets moved */
static int
mxppass(Ctlr *c)
{
	Block *b;
	int r, moved, progress;

	r = mxpservice(c);
	if(r == Again)
		return 0;
	if(r == Notup && c->state != Squiesce){
		/* still negotiating: nothing is queued for a link not up */
		if(c->pend != nil){
			freeb(c->pend);
			c->pend = nil;
			c->txdrop++;
		}
		while((b = qget(c->wq)) != nil){
			freeb(b);
			c->txdrop++;
		}
		return 0;
	}
	if(r != Ok){
		mxpfailed(c, "service", r);
		return 0;
	}
	for(moved = 0; moved < Budget; moved++){
		progress = 0;
		/* a full reader queue leaves records in the ring: the host waits for credit */
		if(c->rxused != 0 && !qfull(c->rq)){
			if((b = iallocb(Maxpayload)) == nil)
				break;
			r = mxprecv(c, b);
			if(r == Ok){
				if(!ipframe(b->rp, BLEN(b))){
					c->rxbad++;
					freeb(b);
				}else if(qpass(c->rq, b) < 0)
					c->rxdrop++;
				progress = 1;
			}else{
				freeb(b);
				if(r != Again){
					mxpfailed(c, "recv", r);
					break;
				}
			}
		}
		if(c->pend == nil && (c->pend = qget(c->wq)) != nil)
			c->pendms = TK2MS(MACHP(bootmachno)->ticks);
		if(c->pend != nil){
			if(c->txfree >= recbytes(BLEN(c->pend))){
				r = mxpsend(c, c->pend);
				if(r == Ok){
					freeb(c->pend);
					c->pend = nil;
					progress = 1;
				}else if(r != Again){
					mxpfailed(c, "send", r);
					break;
				}
			}else if(TK2MS(MACHP(bootmachno)->ticks) - c->pendms > Txexpire){
				freeb(c->pend);
				c->pend = nil;
				c->txexpired++;
			}
		}
		if(!progress)
			break;
	}
	return moved;
}

/* a fresh nonzero boot identity: kernel entropy mixed with the host seed */
static void
mxpbootid(Ctlr *c)
{
	uchar b[16];
	int i;

	do{
		randomread(b, sizeof b);
		for(i = 0; i < c->nseed; i++)
			b[i%16] ^= c->seed[i];
		for(i = 0; i < 4; i++)
			c->id.w[i] = b[4*i] | b[4*i+1]<<8 | b[4*i+2]<<16 | (u32int)b[4*i+3]<<24;
	}while(idnil(&c->id));
	memset(b, 0, sizeof b);
	memset(c->seed, 0, sizeof c->seed);
}

static void
mxpproc(void *a)
{
	Ctlr *c;
	int i, r, ms;

	c = a;
	if(waserror()){
		print("mxp: %s\n", up->errstr);
		pexit(up->errstr, 1);
	}
	mxpbootid(c);

	qlock(c);
	c->phase = Pattach;
	for(i = 0; ; i++){
		r = mxpattach(c);
		if(r != Again || i >= Attachtries || c->quiesce)
			break;
		qunlock(c);
		tsleep(&up->sleep, return0, 0, 1);
		qlock(c);
	}
	if(r != Ok){
		mxpfailed(c, "attach", r);
		qunlock(c);
		pexit("", 1);
	}
	c->phase = Prun;
	print("mxp: attached guest endpoint, page %#p\n", c->page);
	qunlock(c);

	for(;;){
		qlock(c);
		c->kick = 0;
		if(c->quiesce)
			mxpfailed(c, "quiesce", mxpquiesce(c));
		else if(mxppass(c) > 0)
			c->lastms = TK2MS(MACHP(bootmachno)->ticks);
		c->polls++;
		if(c->phase == Pstopped){
			qunlock(c);
			pexit("", 1);
		}
		ms = c->idlems;
		if(c->pend != nil || qlen(c->wq) > 0
		|| TK2MS(MACHP(bootmachno)->ticks) - c->lastms < Activetime)
			ms = c->activems;
		qunlock(c);
		tsleep(&c->r, mxpkicked, c, ms);
	}
}

/*
 * The host's one-boot bootstrap (et-platform PacketDriver.md): an
 * enabled esperanto,maxion-packet-v1 node with a one-page reg and the
 * complete ABI 1 /chosen properties; the page's metadata must then
 * carry the same firmware id.  The rng-seed is taken, and wiped from
 * the tree, either way.
 */
static uchar*
mxpdt(Ctlr *c)
{
	Dtbnode *n;
	uchar *p;
	int i, len;

	if((p = dtbchosen("rng-seed", &len)) != nil){
		c->nseed = len < sizeof c->seed? len: sizeof c->seed;
		memmove(c->seed, p, c->nseed);
		memset(p, 0, len);
	}
	n = dtbfind("esperanto,maxion-packet-v1", 0);
	if(n == nil || !n->ok || n->size != BY2PG
	|| n->base == 0 || (n->base & (BY2PG-1)) != 0)
		return nil;
	if(dtbchosen("esperanto,mxpacket-page-initialized", &len) == nil || len != 0)
		return nil;
	if((p = dtbchosen("esperanto,mxpacket-abi", &len)) == nil || len != 4
	|| nhgetl(p) != 1)
		return nil;
	if((p = dtbchosen("esperanto,mxpacket-fw-id", &len)) == nil || len != 16)
		return nil;
	for(i = 0; i < 4; i++)
		c->fwid.w[i] = nhgetl(p + 4*i);
	if(idnil(&c->fwid))
		return nil;
	return vmap(n->base, BY2PG);
}

static void
mxpinit(void)
{
	Ctlr *c;

	c = &ctlr;
	c->phase = Pabsent;
	c->page = mxpdt(c);
	if(c->page == nil)
		return;
	crcinit();
	c->activems = Activems;
	c->idlems = Idlems;
	c->rq = qopen(Qlimit, Qmsg, 0, 0);
	c->wq = qopen(Qlimit, Qmsg|Qkick, mxpwake, c);
	if(c->rq == nil || c->wq == nil)
		panic("mxpinit: no queues");
	c->phase = Pwait;
	kproc("mxp", mxpproc, c);
}

static int
mxpgen(Chan *c, char *name, Dirtab *tab, int ntab, int i, Dir *dp)
{
	/* an absent link has an empty directory */
	if(ctlr.phase == Pabsent && i != DEVDOTDOT)
		ntab = 1;
	return devgen(c, name, tab, ntab, i, dp);
}

static Chan*
mxpdevattach(char *spec)
{
	return devattach(L'E', spec);
}

static Walkqid*
mxpwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, mxpdir, nelem(mxpdir), mxpgen);
}

static int
mxpstat(Chan *c, uchar *dp, int n)
{
	return devstat(c, dp, n, mxpdir, nelem(mxpdir), mxpgen);
}

static Chan*
mxpopen(Chan *c, int omode)
{
	c = devopen(c, omode, mxpdir, nelem(mxpdir), mxpgen);
	if((ulong)c->qid.path == Qdata){
		/* one IP binding or test client at a time */
		qlock(&ctlr);
		if(ctlr.dataopen){
			qunlock(&ctlr);
			c->flag &= ~COPEN;
			error(Einuse);
		}
		ctlr.dataopen = 1;
		qunlock(&ctlr);
	}
	return c;
}

static void
mxpclose(Chan *c)
{
	if((c->flag & COPEN) == 0 || (ulong)c->qid.path != Qdata)
		return;
	qlock(&ctlr);
	ctlr.dataopen = 0;
	qunlock(&ctlr);
}

static char*
idfmt(char *p, char *e, char *name, Mxid *id)
{
	return seprint(p, e, "%s %.8ux%.8ux%.8ux%.8ux\n", name,
		id->w[0], id->w[1], id->w[2], id->w[3]);
}

static long
mxpctlread(void *a, long n, vlong off)
{
	Ctlr *c;
	char *buf, *p, *e;

	c = &ctlr;
	buf = smalloc(READSTR);
	if(waserror()){
		free(buf);
		nexterror();
	}
	p = buf;
	e = buf + READSTR;
	qlock(c);
	p = seprint(p, e, "phase %s\n", phases[c->phase]);
	if(c->phase == Pstopped)
		p = seprint(p, e, "stopped %s\n", c->why);
	if(c->phase >= Pattach){
		p = seprint(p, e, "page %#p\nlocal %s\npeer %s\nfault %s\n",
			c->page, states[c->state], states[c->pstate], faults[c->fault]);
		p = seprint(p, e, "txfree %ud\nrxused %ud\ntxseq %ud\nrxseq %ud\n",
			c->txfree, c->rxused, c->txseq, c->rxseq);
		p = idfmt(p, e, "fwid", &c->fwid);
		p = idfmt(p, e, "hostnonce", &c->nonce);
		p = idfmt(p, e, "guestid", &c->id);
	}
	p = seprint(p, e, "txpackets %llud\nrxpackets %llud\ntxbytes %llud\nrxbytes %llud\n",
		c->txpackets, c->rxpackets, c->txbytes, c->rxbytes);
	p = seprint(p, e, "polls %llud\nrxbad %llud\nrxdrop %llud\ntxbad %llud\ntxdrop %llud\ntxexpired %llud\n",
		c->polls, c->rxbad, c->rxdrop, c->txbad, c->txdrop, c->txexpired);
	seprint(p, e, "poll %d %d\n", c->activems, c->idlems);
	qunlock(c);
	n = readstr(off, a, n, buf);
	poperror();
	free(buf);
	return n;
}

static long
mxpread(Chan *c, void *a, long n, vlong off)
{
	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, mxpdir, nelem(mxpdir), mxpgen);
	case Qctl:
		return mxpctlread(a, n, off);
	case Qdata:
		return qread(ctlr.rq, a, n);
	}
	error(Egreg);
}

static Block*
mxpbread(Chan *c, long n, ulong off)
{
	if((ulong)c->qid.path == Qdata)
		return qbread(ctlr.rq, n);
	return devbread(c, n, off);
}

/*
 * Queue one outgoing packet.  Like etheroq, a full queue holds the
 * writer until the poller drains it; IP never sees an error.
 */
static void
mxpqueue(Block *b)
{
	Ctlr *c;

	c = &ctlr;
	if(b->next != nil)
		b = concatblock(b);
	if(BLEN(b) > Maxpayload || !ipframe(b->rp, BLEN(b))){
		c->txbad++;
		freeb(b);
		return;
	}
	if(c->phase != Prun){
		c->txdrop++;
		freeb(b);
		return;
	}
	if(waserror()){
		/* queue hung up (block freed) or interrupted after queueing */
		c->txdrop++;
		return;
	}
	qbwrite(c->wq, b);
	poperror();
}

static long
mxpbwrite(Chan *c, Block *b, ulong off)
{
	long n;

	if((ulong)c->qid.path != Qdata)
		return devbwrite(c, b, off);
	n = BLEN(b);
	mxpqueue(b);
	return n;
}

static long
mxpwrite(Chan *c, void *a, long n, vlong)
{
	Cmdbuf *cb;
	Block *b;

	switch((ulong)c->qid.path){
	case Qdata:
		if(n < 1 || n > Maxpayload)
			error(Etoobig);
		b = allocb(n);
		if(waserror()){
			freeb(b);
			nexterror();
		}
		memmove(b->wp, a, n);
		poperror();
		b->wp += n;
		mxpqueue(b);
		return n;
	case Qctl:
		cb = parsecmd(a, n);
		if(waserror()){
			free(cb);
			nexterror();
		}
		if(cb->nf == 1 && strcmp(cb->f[0], "quiesce") == 0){
			if(ctlr.phase == Pabsent)
				error("no packet mailbox");
			ctlr.quiesce = 1;
			wakeup(&ctlr.r);
			while(ctlr.phase != Pstopped)
				tsleep(&ctlr.stopr, return0, 0, 10);
		}else if(cb->nf == 3 && strcmp(cb->f[0], "poll") == 0){
			ctlr.activems = atoi(cb->f[1]);
			ctlr.idlems = atoi(cb->f[2]);
			if(ctlr.activems < 1)
				ctlr.activems = 1;
			if(ctlr.idlems < ctlr.activems)
				ctlr.idlems = ctlr.activems;
			if(ctlr.idlems > 1000)
				ctlr.idlems = 1000;
		}else
			error(Ebadctl);
		poperror();
		free(cb);
		return n;
	}
	error(Egreg);
}

Dev mxpdevtab = {
	L'E',
	"mxp",

	devreset,
	mxpinit,
	devshutdown,
	mxpdevattach,
	mxpwalk,
	mxpstat,
	mxpopen,
	devcreate,
	mxpclose,
	mxpread,
	mxpbread,
	mxpwrite,
	mxpbwrite,
	devremove,
	devwstat,
};
