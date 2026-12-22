#include <u.h>
#include <libc.h>
#include <ctype.h>

#include "git.h"

/*
 * Lazy remote mode of git/fs: objects missing
 * from the repository are fetched on demand with
 * protocol version 2, through the files of a
 * gitwire(4) or webfs(4) mount.
 */

enum {
	Pdata,
	Pflush,
	Pdelim,
	Pend,

	Fdeepen	= 1<<0,
};

typedef struct Wire Wire;
typedef struct Wbuf Wbuf;

struct Wire {
	int	ctl;
	char	dir[Pathmax];
	Biobuf	*body;
};

struct Wbuf {
	char	*p;
	int	n;
	int	sz;
};

char	*remote;
static char	*base;	/* of the requests: remote, or where it redirects */
char	*wiremtpt = "/mnt/gitwire";
int	nfetch;
int	lazyfresh;
int	nwant;
char	lasterr[ERRMAX];

/*
 * One fetch at a time.  While it waits on the
 * remote, lazywait lets the file server go on
 * with other requests; lazyreq and lazypid say
 * which request and process to interrupt when
 * the fetch is flushed.
 */
void	(*lazywait)(int);
void	**lazycur;
void	*lazyreq;
int	lazypid;
int	lazyintr;
static QLock	lazylk;
static int	lazydepth;

static int	probed;
static int	canfilter;
static int	canshallow;
static int	canunborn;
static int	npack;
static char	pkt[Pktmax+1];

static void
lazylock(void)
{
	if(lazypid == getpid()){
		lazydepth++;
		return;
	}
	if(!canqlock(&lazylk)){
		if(lazywait != nil)
			lazywait(1);
		qlock(&lazylk);
		if(lazywait != nil)
			lazywait(0);
	}
	lazypid = getpid();
	lazyreq = lazycur != nil ? *lazycur : nil;
	lazyintr = 0;
	lazydepth = 1;
}

static void
lazyunlock(void)
{
	if(--lazydepth > 0)
		return;
	lazypid = 0;
	lazyreq = nil;
	qunlock(&lazylk);
}

static int
lazynote(void*, char *note)
{
	if(lazypid == getpid() && strcmp(note, "interrupt") == 0){
		lazyintr = 1;
		return 1;
	}
	return 0;
}

/* reads from the remote, letting other requests through meanwhile */
static long
netread(Biobuf *b, void *p, long n)
{
	if(lazyintr){
		werrstr("interrupted");
		return -1;
	}
	if(lazywait != nil)
		lazywait(1);
	n = Bread(b, p, n);
	if(lazywait != nil)
		lazywait(0);
	if(lazyintr){
		werrstr("interrupted");
		return -1;
	}
	return n;
}

static void
wbput(Wbuf *b, char *s, int n)
{
	if(b->n + n > b->sz){
		b->sz = 2*(b->n + n) + 64;
		b->p = erealloc(b->p, b->sz);
	}
	memcpy(b->p + b->n, s, n);
	b->n += n;
}

static void
wbpkt(Wbuf *b, char *fmt, ...)
{
	char len[5], *s;
	va_list ap;
	int n;

	va_start(ap, fmt);
	s = vsmprint(fmt, ap);
	va_end(ap);
	if(s == nil)
		sysfatal("vsmprint: %r");
	n = strlen(s);
	snprint(len, sizeof(len), "%04x", n + 4);
	wbput(b, len, 4);
	wbput(b, s, n);
	free(s);
}

static void
wireclose(Wire *w)
{
	if(w == nil)
		return;
	if(w->body != nil)
		Bterm(w->body);
	if(w->ctl != -1)
		close(w->ctl);
	free(w);
}

/*
 * Adds the server's own words, from
 * errorbody, to the error of a request.
 */
static void
wireerr(Wire *w)
{
	char err[ERRMAX], path[Pathmax], buf[256], *p;
	int fd, n;

	rerrstr(err, sizeof(err));
	snprint(path, sizeof(path), "%s/errorbody", w->dir);
	n = 0;
	if((fd = open(path, OREAD)) != -1){
		n = readn(fd, buf, sizeof(buf)-1);
		close(fd);
	}
	if(n > 0){
		buf[n] = 0;
		if((p = strchr(buf, '\n')) != nil)
			*p = 0;
		werrstr("%s: %s", err, buf);
	}else
		werrstr("%s", err);
}

static char*
wirefile(Wire *w, char *name)
{
	char path[Pathmax], buf[1024];
	int fd, n;

	snprint(path, sizeof(path), "%s/%s", w->dir, name);
	if((fd = open(path, OREAD)) == -1)
		return nil;
	n = readn(fd, buf, sizeof(buf)-1);
	close(fd);
	if(n < 0)
		return nil;
	buf[n] = 0;
	return estrdup(strip(buf));
}

/* the answer of a smart server, not some web page */
static int
wiretype(Wire *w, char *kind)
{
	char want[64], *t;
	int ok;

	snprint(want, sizeof(want), "application/x-git-upload-pack-%s", kind);
	if((t = wirefile(w, "contenttype")) == nil)
		return 1;
	ok = cistrncmp(t, want, strlen(want)) == 0;
	if(!ok)
		werrstr("not a git repository: content type %s", t);
	free(t);
	return ok;
}

/*
 * Where the advertisement came from after
 * redirects is where the requests go, as
 * git does.
 */
static void
wirebase(Wire *w)
{
	char *u, *e;

	if((u = wirefile(w, "parsed/url")) == nil)
		return;
	if((e = strstr(u, "/info/refs")) != nil && e > u){
		*e = 0;
		if(strcmp(u, remote) != 0)
			base = estrdup(u);
	}
	free(u);
}

static Wire*
wireopen1(char *path, char *req, int nreq)
{
	char buf[Pathmax];
	Wire *w;
	int n, fd;

	w = emalloc(sizeof(Wire));
	w->ctl = -1;
	snprint(buf, sizeof(buf), "%s/clone", wiremtpt);
	if((w->ctl = open(buf, ORDWR)) == -1)
		goto error;
	if((n = read(w->ctl, buf, sizeof(buf)-1)) <= 0)
		goto error;
	buf[n] = 0;
	snprint(w->dir, sizeof(w->dir), "%s/%s", wiremtpt, strip(buf));
	if(fprint(w->ctl, "url %s/%s", base != nil ? base : remote, path) == -1)
		goto error;
	if(fprint(w->ctl, "headers Git-Protocol: version=2") == -1)
		goto error;
	if(req != nil){
		if(fprint(w->ctl, "request POST") == -1)
			goto error;
		if(fprint(w->ctl, "headers Content-Type: application/x-git-upload-pack-request") == -1)
			goto error;
		if(fprint(w->ctl, "headers Accept: application/x-git-upload-pack-result") == -1)
			goto error;
		snprint(buf, sizeof(buf), "%s/postbody", w->dir);
		if((fd = open(buf, OWRITE)) == -1)
			goto error;
		if(write(fd, req, nreq) != nreq){
			close(fd);
			goto error;
		}
		close(fd);
	}
	snprint(buf, sizeof(buf), "%s/body", w->dir);
	if((fd = open(buf, OREAD)) == -1){
		wireerr(w);
		goto error;
	}
	if((w->body = Bfdopen(fd, OREAD)) == nil){
		close(fd);
		goto error;
	}
	if(!wiretype(w, req != nil ? "result" : "advertisement"))
		goto error;
	return w;
error:
	wireclose(w);
	return nil;
}

static Wire*
wireopen(char *path, char *req, int nreq)
{
	Wire *w;

	if(lazyintr){
		werrstr("interrupted");
		return nil;
	}
	if(lazywait != nil)
		lazywait(1);
	w = wireopen1(path, req, nreq);
	if(lazywait != nil)
		lazywait(0);
	if(w != nil && lazyintr){
		wireclose(w);
		werrstr("interrupted");
		return nil;
	}
	return w;
}

static int
rdpkt(Biobuf *b, int *np)
{
	char len[5], *e;
	int n;

	*np = 0;
	if(netread(b, len, 4) != 4){
		if(!lazyintr)
			werrstr("short read from remote");
		return -1;
	}
	len[4] = 0;
	n = strtol(len, &e, 16);
	if(e != len + 4){
		werrstr("bad pkt-line length '%s'", len);
		return -1;
	}
	switch(n){
	case 0:	return Pflush;
	case 1:	return Pdelim;
	case 2:	return Pend;
	case 3:
		werrstr("bad pkt-line length '%s'", len);
		return -1;
	}
	n -= 4;
	if(n > Pktmax){
		werrstr("pkt-line too long");
		return -1;
	}
	if(netread(b, pkt, n) != n){
		if(!lazyintr)
			werrstr("short read from remote");
		return -1;
	}
	pkt[n] = 0;
	*np = n;
	if(strncmp(pkt, "ERR ", 4) == 0){
		werrstr("remote: %s", strip(pkt + 4));
		return -1;
	}
	return Pdata;
}

/* reads a data line, without its newline */
static int
rdline(Biobuf *b)
{
	int t, n;

	if((t = rdpkt(b, &n)) == Pdata && n > 0 && pkt[n-1] == '\n')
		pkt[n-1] = 0;
	return t;
}

static int
hasword(char *s, char *w)
{
	char *f[32], buf[256];
	int i, n;

	snprint(buf, sizeof(buf), "%s", s);
	n = getfields(buf, f, nelem(f), 1, " ");
	for(i = 0; i < n; i++)
		if(strcmp(f[i], w) == 0)
			return 1;
	return 0;
}

/*
 * Reads the capabilities of the remote,
 * which must speak protocol version 2.
 */
static int
probe(void)
{
	int t, v2;
	Wire *w;

	if(probed)
		return 0;
	free(base);
	base = nil;
	if((w = wireopen("info/refs?service=git-upload-pack", nil, 0)) == nil)
		return -1;
	wirebase(w);
	v2 = 0;
	while((t = rdline(w->body)) != -1){
		if(t == Pflush){
			if(v2)
				break;
			continue;
		}
		if(t != Pdata)
			continue;
		if(!v2){
			if(strcmp(pkt, "version 2") == 0)
				v2 = 1;
			else if(strncmp(pkt, "# service=", 10) != 0)
				break;
			continue;
		}
		if(strncmp(pkt, "fetch=", 6) == 0){
			canfilter = hasword(pkt+6, "filter");
			canshallow = hasword(pkt+6, "shallow");
		}else if(strncmp(pkt, "ls-refs=", 8) == 0)
			canunborn = hasword(pkt+8, "unborn");
		else if(strncmp(pkt, "object-format=", 14) == 0 && strcmp(pkt+14, "sha1") != 0){
			werrstr("unsupported object format %s", pkt+14);
			t = -1;
			break;
		}
	}
	wireclose(w);
	if(t == -1)
		return -1;
	if(!v2){
		werrstr("remote does not speak protocol version 2");
		return -1;
	}
	probed = 1;
	return 0;
}

static int
mkdirs(char *path)
{
	char *buf, *p;
	int fd;

	buf = estrdup(path);
	for(p = strchr(buf+1, '/'); p != nil; p = strchr(p+1, '/')){
		*p = 0;
		if(access(buf, AEXIST) != 0){
			if((fd = create(buf, OREAD, DMDIR|0775)) == -1){
				free(buf);
				return -1;
			}
			close(fd);
		}
		*p = '/';
	}
	free(buf);
	return 0;
}

static int
writefile(char *path, char *fmt, ...)
{
	va_list ap;
	int fd, r;

	if(mkdirs(path) == -1)
		return -1;
	if((fd = create(path, OWRITE, 0664)) == -1)
		return -1;
	va_start(ap, fmt);
	r = vfprint(fd, fmt, ap);
	va_end(ap);
	close(fd);
	return r < 0 ? -1 : 0;
}

static void
rmtree(char *path)
{
	char *buf;
	Dir *d;
	int i, n;

	if((n = slurpdir(path, &d)) > 0){
		for(i = 0; i < n; i++){
			buf = smprint("%s/%s", path, d[i].name);
			if(d[i].qid.type & QTDIR)
				rmtree(buf);
			else
				remove(buf);
			free(buf);
		}
		free(d);
	}
	remove(path);
}

static int
okrefname(char *name)
{
	char *p, *c;
	int n;

	if(strncmp(name, "refs/", 5) != 0)
		return 0;
	/* the rules of git check-ref-format */
	if(strstr(name, "..") != nil || strstr(name, "@{") != nil)
		return 0;
	for(p = name; *p != 0; p++)
		if((uchar)*p < 040 || *p == 0177 || strchr(" ~^:?*[\\", *p) != nil)
			return 0;
	for(c = name; c != nil; c = p){
		if((p = strchr(c, '/')) != nil)
			n = p++ - c;
		else
			n = strlen(c);
		if(n == 0 || c[0] == '.' || c[n-1] == '.')
			return 0;
		if(n >= 5 && memcmp(c + n - 5, ".lock", 5) == 0)
			return 0;
	}
	return 1;
}

static int
mirrored(char *name)
{
	return strncmp(name, "refs/heads/", 11) == 0
		|| strncmp(name, "refs/tags/", 10) == 0;
}

/*
 * Sets up a repository to cache the remote
 * in the current directory, unless there is
 * already one for it.
 */
/*
 * The urls gitwire(4) and webfs(4) take:
 * scheme://host/path, or [user@]host:path.
 */
static int
okurl(char *url)
{
	static char *schemes[] = {"http", "https", "git", "ssh", "git+ssh", "ssh+git"};
	char *p, *h;
	int i, n;

	if((p = strstr(url, "://")) != nil){
		n = p - url;
		for(i = 0; i < nelem(schemes); i++)
			if(strlen(schemes[i]) == n && strncmp(url, schemes[i], n) == 0)
				break;
		if(i == nelem(schemes))
			return 0;
		h = p + 3;
		p = strchr(h, '/');
		return p != nil && p > h && p[1] != 0;
	}
	if((p = strchr(url, ':')) == nil || p == url || p[1] == 0)
		return 0;
	if(memchr(url, '/', p - url) != nil)
		return 0;
	return 1;
}

int
lazyinit(char *url)
{
	char buf[8192], want[1024];
	int fd, n;

	if(!okurl(url)){
		werrstr("not a repository url: %s", url);
		return -1;
	}
	remote = estrdup(url);
	atnotify(lazynote, 1);
	n = strlen(remote);
	while(n > 0 && remote[n-1] == '/')
		remote[--n] = 0;
	snprint(want, sizeof(want), "\turl = %s\n", remote);
	if(access(".git", AEXIST) == 0){
		if((fd = open(".git/config", OREAD)) == -1)
			return -1;
		n = readn(fd, buf, sizeof(buf)-1);
		close(fd);
		if(n < 0)
			return -1;
		buf[n] = 0;
		if(strstr(buf, "\tpartialclone = origin\n") == nil || strstr(buf, want) == nil){
			werrstr("not a cache of %s", remote);
			return -1;
		}
		return 0;
	}
	lazyfresh = 1;
	if(mkdirs(".git/objects/pack/") == -1
	|| mkdirs(".git/refs/heads/") == -1
	|| mkdirs(".git/refs/tags/") == -1)
		return -1;
	if(writefile(".git/HEAD", "ref: refs/heads/master\n") == -1)
		return -1;
	return writefile(".git/config",
		"[core]\n"
		"\trepositoryformatversion = 1\n"
		"\tbare = true\n"
		"[remote \"origin\"]\n"
		"%s"
		"\tfetch = +refs/heads/*:refs/heads/*\n"
		"\tpromisor = true\n"
		"\tpartialclonefilter = blob:none\n"
		"[gc]\n"
		"\tpackRefs = false\n"
		"[extensions]\n"
		"\tpartialclone = origin\n", want);
}

/* removes a cache made by lazyinit */
void
lazyforget(void)
{
	if(lazyfresh)
		rmtree(".git");
}

/*
 * Mirrors the branches, tags and HEAD
 * of the remote into the repository.
 */
static int	lsrefs(void);
static int	fetch(Hash*, int, int);

int
lazyrefs(void)
{
	int r;

	lazylock();
	/* as git does, ask anew for what the remote has */
	probed = 0;
	r = 0;
	switch(lsrefs()){
	case -1:
		rerrstr(lasterr, sizeof(lasterr));
		r = -1;
		break;
	case 0:
		lasterr[0] = 0;
	}
	lazyunlock();
	return r;
}

static int
lsrefs(void)
{
	char **name, **target, *path, *sp[4], err[ERRMAX];
	int i, n, t, nref, nmiss, ok, bad;
	Hash *h, *peeled, *miss;
	Wbuf b;
	Wire *w;

	if(probe() == -1)
		return -1;
	memset(&b, 0, sizeof(b));
	wbpkt(&b, "command=ls-refs\n");
	wbput(&b, "0001", 4);
	wbpkt(&b, "symrefs\n");
	wbpkt(&b, "peel\n");
	if(canunborn)
		wbpkt(&b, "unborn\n");
	wbpkt(&b, "ref-prefix HEAD\n");
	wbpkt(&b, "ref-prefix refs/heads/\n");
	wbpkt(&b, "ref-prefix refs/tags/\n");
	wbput(&b, "0000", 4);
	w = wireopen("git-upload-pack", b.p, b.n);
	free(b.p);
	if(w == nil)
		return -1;
	name = nil;
	target = nil;
	h = nil;
	peeled = nil;
	nref = 0;
	ok = 0;
	bad = 0;
	while((t = rdline(w->body)) == Pdata){
		n = getfields(pkt, sp, nelem(sp), 1, " ");
		if(n < 2)
			continue;
		if(strcmp(sp[1], "HEAD") != 0 && !okrefname(sp[1]))
			continue;
		name = earealloc(name, nref+1, sizeof(char*));
		target = earealloc(target, nref+1, sizeof(char*));
		h = earealloc(h, nref+1, sizeof(Hash));
		peeled = earealloc(peeled, nref+1, sizeof(Hash));
		memset(&h[nref], 0, sizeof(Hash));
		if(strcmp(sp[0], "unborn") != 0 && hparse(&h[nref], sp[0]) == -1)
			continue;
		peeled[nref] = h[nref];
		name[nref] = estrdup(sp[1]);
		target[nref] = nil;
		for(i = 2; i < n; i++){
			if(strncmp(sp[i], "symref-target:", 14) == 0)
				target[nref] = estrdup(sp[i] + 14);
			if(strncmp(sp[i], "peeled:", 7) == 0)
				hparse(&peeled[nref], sp[i] + 7);
		}
		nref++;
	}
	if(t == Pflush)
		ok = 1;
	wireclose(w);
	/*
	 * Like a clone, the cache has the commits
	 * and trees the refs point to; as git does,
	 * it asks for what tags point to, and the
	 * tags come with it.
	 */
	if(ok){
		miss = eamalloc(nref+1, sizeof(Hash));
		nmiss = 0;
		for(i = 0; i < nref; i++){
			if(hasheq(&h[i], &Zhash) || hasobject(h[i]))
				continue;
			for(n = 0; n < nmiss; n++)
				if(hasheq(&miss[n], &peeled[i]))
					break;
			if(n == nmiss)
				miss[nmiss++] = peeled[i];
		}
		/* one bad ref must not keep the others out */
		if(nmiss > 0 && fetch(miss, nmiss, Fdeepen) == -1){
			rerrstr(err, sizeof(err));
			bad = 1;
			if(nmiss > 1)
				for(i = 0; i < nmiss; i++)
					fetch(&miss[i], 1, Fdeepen);
		}
		free(miss);
	}
	if(ok){
		rmtree(".git/refs/heads");
		rmtree(".git/refs/tags");
		mkdirs(".git/refs/heads/");
		mkdirs(".git/refs/tags/");
		for(i = 0; i < nref; i++){
			if(strcmp(name[i], "HEAD") == 0){
				/* a HEAD at what is not mirrored is detached */
				if(target[i] != nil && okrefname(target[i])
				&& (hasheq(&h[i], &Zhash) || mirrored(target[i])))
					writefile(".git/HEAD", "ref: %s\n", target[i]);
				else
					writefile(".git/HEAD", "%H\n", h[i]);
				continue;
			}
			if(hasheq(&h[i], &Zhash))
				continue;
			path = smprint(".git/%s", name[i]);
			if(path == nil || writefile(path, "%H\n", h[i]) == -1)
				fprint(2, "git/fs: .git/%s: %r\n", name[i]);
			free(path);
		}
	}
	for(i = 0; i < nref; i++){
		free(name[i]);
		free(target[i]);
	}
	free(name);
	free(target);
	free(h);
	free(peeled);
	if(!ok){
		if(t == Pdata || t == Pdelim || t == Pend)
			werrstr("bad ls-refs response");
		return -1;
	}
	/* the refs that could be had are there */
	if(bad){
		snprint(lasterr, sizeof(lasterr), "%s", err);
		return 1;
	}
	return 0;
}

static int
dirwstatname(char *path, char *name)
{
	Dir d;

	nulldir(&d);
	d.name = name;
	return dirwstat(path, &d);
}

static int
readshallow(Hash **hp)
{
	char *f[2], *l;
	Biobuf *b;
	Hash *h;
	int n;

	h = nil;
	n = 0;
	if((b = Bopen(".git/shallow", OREAD)) != nil){
		while((l = Brdstr(b, '\n', 1)) != nil){
			if(getfields(l, f, nelem(f), 1, " \t") >= 1){
				h = earealloc(h, n+1, sizeof(Hash));
				if(hparse(&h[n], f[0]) == 0)
					n++;
			}
			free(l);
		}
		Bterm(b);
	}
	*hp = h;
	return n;
}

/*
 * Keeps in .git/shallow the commits whose
 * parents are not all in the repository.
 */
static void
updateshallow(Hash *add, int nadd, Hash *del, int ndel)
{
	Hash *h;
	Object *o;
	int i, j, n, nkeep, keep, fd;

	nkeep = 0;
	n = readshallow(&h);
	h = earealloc(h, n + nadd + 1, sizeof(Hash));
	for(i = 0; i < nadd; i++)
		h[n++] = add[i];
	if((fd = create(".git/shallow.tmp", OWRITE, 0664)) == -1)
		goto out;
	for(i = 0; i < n; i++){
		keep = 1;
		for(j = 0; j < i; j++)
			if(hasheq(&h[i], &h[j]))
				keep = 0;
		for(j = 0; j < ndel; j++)
			if(hasheq(&h[i], &del[j]))
				keep = 0;
		if(keep && (o = readobject(h[i])) != nil){
			if(o->type == GCommit){
				keep = 0;
				for(j = 0; j < o->commit->nparent; j++)
					if(!hasobject(o->commit->parent[j]))
						keep = 1;
			}
			unref(o);
		}
		if(keep){
			fprint(fd, "%H\n", h[i]);
			nkeep++;
		}
	}
	close(fd);
	remove(".git/shallow");
	/* with all the history, the cache is not shallow */
	if(nkeep == 0)
		remove(".git/shallow.tmp");
	else if(dirwstatname(".git/shallow.tmp", "shallow") == -1)
		fprint(2, "git/fs: shallow: %r\n");
out:
	free(h);
}

/*
 * Checks the trailing hash of a pack, which
 * names it.
 */
static int
packhash(int fd, vlong sz, Hash *h)
{
	DigestState *st;
	char buf[8192];
	Hash want;
	vlong n;
	int r;

	if(sz < 32){
		werrstr("short pack");
		return -1;
	}
	if(seek(fd, 0, 0) == -1)
		return -1;
	st = nil;
	for(n = 0; n < sz - 20; n += r){
		r = sz - 20 - n;
		if(r > sizeof(buf))
			r = sizeof(buf);
		if(readn(fd, buf, r) != r)
			return -1;
		st = sha1((uchar*)buf, r, nil, st);
	}
	sha1(nil, 0, h->h, st);
	if(readn(fd, want.h, sizeof(want.h)) != sizeof(want.h))
		return -1;
	if(!hasheq(h, &want)){
		werrstr("pack checksum mismatch");
		return -1;
	}
	return 0;
}

/*
 * Receives the packfile section of a
 * fetch response into the repository.
 */
static int
recvpack(Biobuf *b)
{
	char tmp[Pathmax], idx[Pathmax], name[Pathmax], err[ERRMAX];
	int fd, t, n, r;
	vlong sz;
	Hash h;

	snprint(tmp, sizeof(tmp), ".git/objects/pack/fs.%d.%d.pack", getpid(), npack);
	snprint(idx, sizeof(idx), ".git/objects/pack/fs.%d.%d.idx", getpid(), npack);
	npack++;
	if((fd = create(tmp, ORDWR, 0444)) == -1)
		return -1;
	r = -1;
	sz = 0;
	while((t = rdpkt(b, &n)) == Pdata){
		if(n == 0)
			continue;
		switch(pkt[0]){
		case 1:
			if(write(fd, pkt+1, n-1) != n-1)
				goto out;
			sz += n-1;
			break;
		case 2:
			break;
		case 3:
			werrstr("remote: %s", strip(pkt+1));
			goto out;
		default:
			werrstr("bad sideband %d", pkt[0]);
			goto out;
		}
	}
	if(t != Pflush){
		if(t != -1)
			werrstr("truncated pack");
		goto out;
	}
	if(packhash(fd, sz, &h) == -1)
		goto out;
	close(fd);
	fd = -1;
	if(indexpack(tmp, idx, h) == -1)
		goto out;
	snprint(name, sizeof(name), ".git/objects/pack/pack-%H.promisor", h);
	if(writefile(name, "") == -1)
		goto out;
	snprint(name, sizeof(name), ".git/objects/pack/pack-%H.pack", h);
	if(access(name, AEXIST) == 0){
		r = 0;
		goto out;
	}
	snprint(name, sizeof(name), "pack-%H.pack", h);
	if(dirwstatname(tmp, name) == -1)
		goto out;
	snprint(name, sizeof(name), "pack-%H.idx", h);
	if(dirwstatname(idx, name) == -1)
		goto out;
	return 0;
out:
	rerrstr(err, sizeof(err));
	if(fd != -1)
		close(fd);
	remove(tmp);
	remove(idx);
	werrstr("%s", err);
	return r;
}

/*
 * Fetches objects: wanted blobs alone,
 * wanted commits and trees with all trees
 * under them, and commits without their
 * parents when deepening.
 */
static int
fetch1(Hash *want, int nwant1, int flags)
{
	Hash *sh, *unsh;
	int i, n, t, nsh, nunsh, gotpack;
	char *sp[2];
	Wbuf b;
	Wire *w;

	if(probe() == -1)
		return -1;
	memset(&b, 0, sizeof(b));
	wbpkt(&b, "command=fetch\n");
	wbput(&b, "0001", 4);
	wbpkt(&b, "ofs-delta\n");
	wbpkt(&b, "no-progress\n");
	wbpkt(&b, "include-tag\n");
	for(i = 0; i < nwant1; i++)
		wbpkt(&b, "want %H\n", want[i]);
	if(canfilter)
		wbpkt(&b, "filter blob:none\n");
	if(canshallow && (flags & Fdeepen))
		wbpkt(&b, "deepen 1\n");
	wbpkt(&b, "done\n");
	wbput(&b, "0000", 4);
	nfetch++;
	nwant += nwant1;
	w = wireopen("git-upload-pack", b.p, b.n);
	free(b.p);
	if(w == nil)
		return -1;
	sh = nil;
	unsh = nil;
	nsh = 0;
	nunsh = 0;
	gotpack = 0;
	t = -1;
	while(!gotpack && (t = rdline(w->body)) == Pdata){
		if(strcmp(pkt, "packfile") == 0){
			if(recvpack(w->body) == -1)
				goto error;
			gotpack = 1;
			break;
		}
		/* other sections: shallow-info, acknowledgments, ... */
		while((t = rdline(w->body)) == Pdata){
			n = getfields(pkt, sp, nelem(sp), 1, " ");
			if(n != 2)
				continue;
			if(strcmp(sp[0], "shallow") == 0){
				sh = earealloc(sh, nsh+1, sizeof(Hash));
				if(hparse(&sh[nsh], sp[1]) == 0)
					nsh++;
			}else if(strcmp(sp[0], "unshallow") == 0){
				unsh = earealloc(unsh, nunsh+1, sizeof(Hash));
				if(hparse(&unsh[nunsh], sp[1]) == 0)
					nunsh++;
			}
		}
		if(t != Pdelim)
			break;
	}
	if(!gotpack){
		if(t != -1)
			werrstr("no pack in fetch response");
		goto error;
	}
	wireclose(w);
	if(nsh > 0 || nunsh > 0 || access(".git/shallow", AEXIST) == 0)
		updateshallow(sh, nsh, unsh, nunsh);
	free(sh);
	free(unsh);
	return 0;
error:
	wireclose(w);
	free(sh);
	free(unsh);
	return -1;
}

static int
fetch(Hash *want, int nwant1, int flags)
{
	if(fetch1(want, nwant1, flags) == -1){
		rerrstr(lasterr, sizeof(lasterr));
		return -1;
	}
	lasterr[0] = 0;
	return 0;
}

/*
 * Reads an object, fetching it from the
 * remote if it is missing.  The type, if
 * known, tells how much to fetch with it.
 */
Object*
lazyobject(Hash h, int type)
{
	Object *o;

	if((o = readobject(h)) != nil || remote == nil || type < 0)
		return o;
	lazylock();
	/* another request may have fetched it meanwhile */
	if((o = readobject(h)) == nil
	&& fetch(&h, 1, (type == GBlob || type == GTree) ? 0 : Fdeepen) == 0
	&& (o = readobject(h)) == nil){
		werrstr("object %H not on the remote", h);
		rerrstr(lasterr, sizeof(lasterr));
	}
	lazyunlock();
	return o;
}

int
enttype(Dirent *e)
{
	if(e->ismod)
		return -1;
	if(e->mode & DMDIR)
		return GTree;
	return GBlob;
}

/*
 * Fetches the missing entries of a tree in
 * one request, and with all set, those of
 * the trees below.
 */
static int
missing(Object *t, int all, Hash **h, int *nh)
{
	Object *o;
	Dirent *e;
	int i, j;

	for(i = 0; i < t->tree->nent; i++){
		e = &t->tree->ent[i];
		switch(enttype(e)){
		case GTree:
			if(!all)
				break;
			if((o = lazyobject(e->h, GTree)) == nil)
				return -1;
			if(missing(o, all, h, nh) == -1){
				unref(o);
				return -1;
			}
			unref(o);
			break;
		case GBlob:
			if(hasobject(e->h))
				break;
			for(j = 0; j < *nh; j++)
				if(hasheq(&(*h)[j], &e->h))
					break;
			if(j < *nh)
				break;
			*h = earealloc(*h, *nh+1, sizeof(Hash));
			(*h)[(*nh)++] = e->h;
			break;
		}
	}
	return 0;
}

int
lazytree(Object *t, int all)
{
	Hash *h;
	int nh, r;

	if(remote == nil)
		return 0;
	lazylock();
	h = nil;
	nh = 0;
	r = missing(t, all, &h, &nh);
	if(r == 0 && nh > 0)
		r = fetch(h, nh, 0);
	free(h);
	lazyunlock();
	return r;
}
