/*
 * gitwire: Git's smart http for repositories reached by any
 * transport, served with webfs(4)'s files.
 */
#include <u.h>
#include <libc.h>
#include <fcall.h>
#include <thread.h>
#include <9p.h>
#include "dat.h"
#include "fns.h"

typedef struct Wfid Wfid;

struct Wfid {
	Conn	*c;
	int	fd;	/* webfs file read through */
	char	*str;	/* contents made up here */
	int	pid;	/* proc blocked on the request */
};

enum {
	Qroot,
	Qclone,
	Qdir,
	Qctl,
	Qbody,
	Qpostbody,
	Qerrorbody,
	Qcontenttype,
	Qparsed,
	Qurl,
	Qwwwauth,
	Qretryafter,
	Qmax,
};

static char *qname[Qmax] = {
	[Qroot]		"/",
	[Qclone]	"clone",
	[Qctl]		"ctl",
	[Qbody]		"body",
	[Qpostbody]	"postbody",
	[Qerrorbody]	"errorbody",
	[Qcontenttype]	"contenttype",
	[Qparsed]	"parsed",
	[Qurl]		"url",
	[Qwwwauth]	"wwwauthenticate",
	[Qretryafter]	"retryafter",
};

static int dirq[] = { Qctl, Qbody, Qpostbody, Qerrorbody, Qcontenttype, Qparsed, Qwwwauth, Qretryafter };

char *webmtpt = "/mnt/web";
char *sshcmd = "/bin/ssh";
int debug;

static char *mtpt = "/mnt/gitwire";
static char *service;
static char *user;
static Conn **conns;
static int nconns;
static Srv fs;

#define QPATH(id, q)	((uvlong)(id)<<8 | (q))
#define QTYPE(p)	((int)((p) & 0xFF))
#define CONNID(p)	((int)((p) >> 8))

static Qid
mkqid(int id, int q)
{
	Qid qid;

	qid.path = QPATH(id, q);
	qid.vers = 0;
	qid.type = (q == Qroot || q == Qdir || q == Qparsed) ? QTDIR : QTFILE;
	return qid;
}

static void
fillstat(Dir *d, int id, int q)
{
	char buf[16];

	memset(d, 0, sizeof(*d));
	d->qid = mkqid(id, q);
	if(q == Qdir){
		snprint(buf, sizeof(buf), "%d", id);
		d->name = estrdup9p(buf);
	}else
		d->name = estrdup9p(qname[q]);
	d->uid = estrdup9p(user);
	d->gid = estrdup9p(user);
	d->muid = estrdup9p(user);
	if(d->qid.type & QTDIR)
		d->mode = DMDIR|0555;
	else if(q == Qclone || q == Qctl)
		d->mode = 0666;
	else if(q == Qpostbody)
		d->mode = 0222;
	else
		d->mode = 0444;
	d->atime = d->mtime = time(0);
}

static Conn*
newconn(void)
{
	Conn *c;
	int i;

	for(i = 0; i < nconns; i++)
		if(conns[i] == nil)
			break;
	if(i == nconns){
		conns = erealloc9p(conns, (nconns+16)*sizeof(Conn*));
		memset(conns+nconns, 0, 16*sizeof(Conn*));
		nconns += 16;
	}
	c = emalloc9p(sizeof(*c));
	memset(c, 0, sizeof(*c));
	c->id = i+1;
	c->wctl = c->wpost = c->wbody = -1;
	conns[i] = c;
	return c;
}

static Conn*
findconn(int id)
{
	if(id < 1 || id > nconns)
		return nil;
	return conns[id-1];
}

static void
connincref(Conn *c)
{
	if(c != nil)
		c->ref++;
}

static void
conndecref(Conn *c)
{
	if(c == nil || --c->ref > 0)
		return;
	wireend(c);
	if(c->wpost >= 0)
		close(c->wpost);
	if(c->wbody >= 0)
		close(c->wbody);
	if(c->wctl >= 0)
		close(c->wctl);
	conns[c->id-1] = nil;
	free(c->url);
	free(c->agent);
	free(c->sshcmd);
	free(c->vhost);
	free(c->servpath);
	free(c->hdr);
	free(c->key);
	free(c->ctype);
	free(c->rbuf);
	free(c->err);
	free(c);
}

/* the error string, without the name of the webfs file it was for */
static char*
syserr(void)
{
	char buf[ERRMAX], pfx[64], *p;

	rerrstr(buf, sizeof(buf));
	snprint(pfx, sizeof(pfx), ": '%s/", webmtpt);
	if((p = strstr(buf, pfx)) != nil)
		*p = 0;
	return estrdup9p(buf);
}

static char*
webstart(Conn *c, int post)
{
	char buf[32], path[64], *l, *e;
	int n;

	c->wctl = open(smprint("%s/clone", webmtpt), ORDWR);
	if(c->wctl < 0)
		return syserr();
	if((n = read(c->wctl, buf, sizeof(buf)-1)) <= 0)
		return syserr();
	buf[n] = 0;
	snprint(c->wdir, sizeof(c->wdir), "%s/%d", webmtpt, atoi(buf));
	if(fprint(c->wctl, "url %s", c->url) < 0)
		return syserr();
	if(c->agent != nil && fprint(c->wctl, "useragent %s", c->agent) < 0)
		return syserr();
	if(post && fprint(c->wctl, "request POST") < 0)
		return syserr();
	for(l = c->hdr; l != nil && *l; l = e+1){
		if((e = strchr(l, '\n')) == nil)
			break;
		if(fprint(c->wctl, "headers %.*s", (int)(e-l), l) < 0)
			return syserr();
	}
	if(post){
		snprint(path, sizeof(path), "%s/postbody", c->wdir);
		if((c->wpost = open(path, OWRITE)) < 0)
			return syserr();
	}
	return nil;
}

static char*
start(Conn *c, int post)
{
	c->started = 1;
	c->post = post;
	if(c->url == nil)
		return estrdup9p("no url set");
	c->proto = smartwire(c->url) ? Pssh : Phttp;
	if(c->proto == Phttp)
		return webstart(c, post);
	return wirestart(c, post);
}

static void
fsattach(Req *r)
{
	Wfid *f;

	f = emalloc9p(sizeof(*f));
	memset(f, 0, sizeof(*f));
	f->fd = -1;
	r->fid->aux = f;
	r->fid->qid = mkqid(0, Qroot);
	r->ofcall.qid = r->fid->qid;
	respond(r, nil);
}

static char*
fsclone(Fid *old, Fid *new)
{
	Wfid *f, *o;

	o = old->aux;
	f = emalloc9p(sizeof(*f));
	memset(f, 0, sizeof(*f));
	f->fd = -1;
	if(o != nil){
		f->c = o->c;
		connincref(f->c);
	}
	new->aux = f;
	return nil;
}

static void
setconn(Wfid *f, Conn *c)
{
	if(f->c == c)
		return;
	connincref(c);
	conndecref(f->c);
	f->c = c;
}

static char*
fswalk1(Fid *fid, char *name, Qid *qid)
{
	Wfid *f;
	Conn *c;
	int q, id, i;
	char *e;

	f = fid->aux;
	q = QTYPE(fid->qid.path);
	id = CONNID(fid->qid.path);
	switch(q){
	case Qroot:
		if(strcmp(name, "..") == 0){
			*qid = mkqid(0, Qroot);
			break;
		}
		if(strcmp(name, "clone") == 0){
			*qid = mkqid(0, Qclone);
			break;
		}
		id = strtol(name, &e, 10);
		if(*e != 0 || (c = findconn(id)) == nil)
			return "file does not exist";
		setconn(f, c);
		*qid = mkqid(id, Qdir);
		break;
	case Qdir:
		if(strcmp(name, "..") == 0){
			setconn(f, nil);
			*qid = mkqid(0, Qroot);
			break;
		}
		for(i = 0; i < nelem(dirq); i++)
			if(strcmp(name, qname[dirq[i]]) == 0)
				break;
		if(i == nelem(dirq))
			return "file does not exist";
		*qid = mkqid(id, dirq[i]);
		break;
	case Qparsed:
		if(strcmp(name, "..") == 0){
			*qid = mkqid(id, Qdir);
			break;
		}
		if(strcmp(name, "url") != 0)
			return "file does not exist";
		*qid = mkqid(id, Qurl);
		break;
	default:
		return "walk in non-directory";
	}
	fid->qid = *qid;
	return nil;
}

static void
fsstat(Req *r)
{
	fillstat(&r->d, CONNID(r->fid->qid.path), QTYPE(r->fid->qid.path));
	respond(r, nil);
}

static int
rootgen(int i, Dir *d, void*)
{
	int n;

	if(i == 0){
		fillstat(d, 0, Qclone);
		return 0;
	}
	i--;
	for(n = 0; n < nconns; n++)
		if(conns[n] != nil && i-- == 0){
			fillstat(d, n+1, Qdir);
			return 0;
		}
	return -1;
}

static int
dirgen(int i, Dir *d, void *aux)
{
	Conn *c;

	c = aux;
	if(i >= nelem(dirq))
		return -1;
	fillstat(d, c->id, dirq[i]);
	return 0;
}

static int
parsedgen(int i, Dir *d, void *aux)
{
	Conn *c;

	c = aux;
	if(i > 0)
		return -1;
	fillstat(d, c->id, Qurl);
	return 0;
}

/* open a file of the webfs client, as in parsed/url */
static char*
webfile(Wfid *f, char *name)
{
	char path[128];

	snprint(path, sizeof(path), "%s/%s", f->c->wdir, name);
	srvrelease(&fs);
	f->fd = open(path, OREAD);
	srvacquire(&fs);
	if(f->fd < 0)
		return syserr();
	return nil;
}

static void
fsopen(Req *r)
{
	Wfid *f;
	Conn *c;
	char *e, path[64];
	int q;

	f = r->fid->aux;
	q = QTYPE(r->fid->qid.path);
	if(q == Qclone){
		c = newconn();
		setconn(f, c);
		r->fid->qid = mkqid(c->id, Qctl);
		r->ofcall.qid = r->fid->qid;
		respond(r, nil);
		return;
	}
	c = f->c;
	e = nil;
	switch(q){
	case Qpostbody:
		if(c->started){
			e = estrdup9p("request already sent");
			break;
		}
		f->pid = getpid();
		srvrelease(&fs);
		e = start(c, 1);
		srvacquire(&fs);
		f->pid = 0;
		break;
	case Qbody:
		f->pid = getpid();
		srvrelease(&fs);
		if(!c->started)
			e = start(c, 0);
		if(e == nil && c->proto == Phttp){
			snprint(path, sizeof(path), "%s/body", c->wdir);
			if((c->wbody = open(path, OREAD)) < 0)
				e = syserr();
		}
		srvacquire(&fs);
		f->pid = 0;
		break;
	case Qerrorbody:
	case Qcontenttype:
	case Qurl:
	case Qwwwauth:
	case Qretryafter:
		if(!c->started){
			e = estrdup9p("no request sent");
			break;
		}
		if(c->proto == Phttp){
			e = webfile(f, q == Qurl ? "parsed/url" : qname[q]);
			break;
		}
		switch(q){
		case Qerrorbody:
			f->str = estrdup9p(c->err != nil ? c->err : "");
			break;
		case Qcontenttype:
			f->str = estrdup9p(c->ctype != nil ? c->ctype : "");
			break;
		case Qurl:
			f->str = estrdup9p(c->url);
			break;
		default:
			e = estrdup9p("file does not exist");
		}
		break;
	}
	respond(r, e);
	free(e);
}

static void
fsread(Req *r)
{
	Wfid *f;
	Conn *c;
	char buf[16];
	long n;
	int q;

	f = r->fid->aux;
	c = f->c;
	q = QTYPE(r->fid->qid.path);
	switch(q){
	case Qroot:
		dirread9p(r, rootgen, nil);
		respond(r, nil);
		return;
	case Qdir:
		dirread9p(r, dirgen, c);
		respond(r, nil);
		return;
	case Qparsed:
		dirread9p(r, parsedgen, c);
		respond(r, nil);
		return;
	case Qctl:
		snprint(buf, sizeof(buf), "%d\n", c->id);
		readstr(r, buf);
		respond(r, nil);
		return;
	case Qbody:
		f->pid = getpid();
		srvrelease(&fs);
		if(c->proto == Phttp)
			n = read(c->wbody, r->ofcall.data, r->ifcall.count);
		else
			n = wireread(c, r->ofcall.data, r->ifcall.count);
		srvacquire(&fs);
		f->pid = 0;
		break;
	default:
		if(f->str != nil){
			readstr(r, f->str);
			respond(r, nil);
			return;
		}
		srvrelease(&fs);
		n = pread(f->fd, r->ofcall.data, r->ifcall.count, r->ifcall.offset);
		srvacquire(&fs);
		break;
	}
	if(n < 0){
		responderror(r);
		return;
	}
	r->ofcall.count = n;
	respond(r, nil);
}

static char*
ctl(Conn *c, char *verb, char *arg)
{
	char *p;
	int n;

	if(c->started)
		return "request already sent";
	if(strcmp(verb, "url") == 0){
		free(c->url);
		c->url = estrdup9p(arg);
	}else if(strcmp(verb, "useragent") == 0){
		free(c->agent);
		c->agent = estrdup9p(arg);
	}else if(strcmp(verb, "ssh") == 0 || strcmp(verb, "sshcommand") == 0){
		free(c->sshcmd);
		c->sshcmd = estrdup9p(arg);
		c->sshshell = verb[3] != 0;
	}else if(strcmp(verb, "virtualhost") == 0){
		free(c->vhost);
		c->vhost = estrdup9p(arg);
	}else if(strcmp(verb, "servpath") == 0){
		free(c->servpath);
		c->servpath = estrdup9p(arg);
	}else if(strcmp(verb, "request") == 0){
		/* a POST is a request that writes postbody */
	}else if(strcmp(verb, "headers") == 0){
		n = c->hdr != nil ? strlen(c->hdr) : 0;
		c->hdr = erealloc9p(c->hdr, n + strlen(arg) + 2);
		strcpy(c->hdr+n, arg);
		strcat(c->hdr+n, "\n");
		if(cistrncmp(arg, "Git-Protocol:", 13) == 0 &&
		    (p = strstr(arg, "version=")) != nil)
			c->version = atoi(p+8);
	}else
		return "bad ctl message";
	return nil;
}

static void
fswrite(Req *r)
{
	Wfid *f;
	Conn *c;
	char *s, *l, *e, *arg, *err;
	long n;

	f = r->fid->aux;
	c = f->c;
	switch(QTYPE(r->fid->qid.path)){
	case Qctl:
		s = emalloc9p(r->ifcall.count+1);
		memmove(s, r->ifcall.data, r->ifcall.count);
		s[r->ifcall.count] = 0;
		err = nil;
		for(l = s; err == nil && *l; l = e){
			if((e = strchr(l, '\n')) != nil)
				*e++ = 0;
			else
				e = l + strlen(l);
			if(*l == 0)
				continue;
			if((arg = strchr(l, ' ')) != nil)
				*arg++ = 0;
			else
				arg = "";
			err = ctl(c, l, arg);
		}
		free(s);
		if(err != nil){
			respond(r, err);
			return;
		}
		r->ofcall.count = r->ifcall.count;
		respond(r, nil);
		return;
	case Qpostbody:
		f->pid = getpid();
		srvrelease(&fs);
		if(c->proto == Phttp)
			n = write(c->wpost, r->ifcall.data, r->ifcall.count);
		else
			n = wirewrite(c, r->ifcall.data, r->ifcall.count);
		srvacquire(&fs);
		f->pid = 0;
		if(n < 0){
			responderror(r);
			return;
		}
		r->ofcall.count = n;
		respond(r, nil);
		return;
	}
	respond(r, "permission denied");
}

static void
fsflush(Req *r)
{
	Wfid *f;

	if(r->oldreq != nil && (f = r->oldreq->fid->aux) != nil && f->pid != 0)
		postnote(PNPROC, f->pid, "interrupt");
	respond(r, nil);
}

static void
fsdestroyfid(Fid *fid)
{
	Wfid *f;
	Conn *c;

	if((f = fid->aux) == nil)
		return;
	fid->aux = nil;
	c = f->c;
	/* closing postbody ends the request */
	if(c != nil && QTYPE(fid->qid.path) == Qpostbody && (fid->omode & 3) != OREAD &&
	    c->wpost >= 0){
		close(c->wpost);
		c->wpost = -1;
	}
	if(f->fd >= 0)
		close(f->fd);
	free(f->str);
	conndecref(c);
	free(f);
}

static void
fsstart(Srv*)
{
	if(mtpt != nil)
		unmount(nil, mtpt);

	/* end sessions left idle; in the note group fsend ends */
	switch(rfork(RFPROC|RFMEM|RFNOWAIT)){
	case -1:
		sysfatal("rfork: %r");
	case 0:
		for(;;){
			sleep(Idle*1000);
			reapsess(0);
		}
	}
}

static void
fsend(Srv*)
{
	reapsess(1);
	postnote(PNGROUP, getpid(), "shutdown");
	exits(nil);
}

static Srv fs = {
	.start=		fsstart,
	.attach=	fsattach,
	.clone=		fsclone,
	.walk1=		fswalk1,
	.stat=		fsstat,
	.open=		fsopen,
	.read=		fsread,
	.write=		fswrite,
	.flush=		fsflush,
	.destroyfid=	fsdestroyfid,
	.end=		fsend,
};

static int
interrupted(void*, char *note)
{
	return strcmp(note, "interrupt") == 0;
}

static void
usage(void)
{
	fprint(2, "usage: %s [-Dd] [-m mtpt] [-s service] [-w webmtpt] [-S ssh]\n", argv0);
	exits("usage");
}

void
main(int argc, char *argv[])
{
	ARGBEGIN{
	case 'D':
		chatty9p++;
		break;
	case 'd':
		debug++;
		break;
	case 'm':
		mtpt = EARGF(usage());
		break;
	case 's':
		service = EARGF(usage());
		break;
	case 'w':
		webmtpt = EARGF(usage());
		break;
	case 'S':
		sshcmd = EARGF(usage());
		break;
	default:
		usage();
	}ARGEND
	if(argc != 0)
		usage();

	user = getuser();
	/*
	 * Qlocks rendezvous on addresses, the same in every gitwire:
	 * keep ours from meeting those of another.
	 */
	rfork(RFNOTEG|RFREND);
	atnotify(interrupted, 1);

	postmountsrv(&fs, service, mtpt, MREPL);
	exits(nil);
}
