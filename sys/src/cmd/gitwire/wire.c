/*
 * Smart http (gitprotocol-http(5)) made from the stateful protocol
 * spoken over ssh and git://.  A GET of info/refs starts a session
 * and answers with its advertisement; a POST to the service sends
 * the request down a session and answers with what comes back.
 * Protocol v2 is stateless, so a session that has answered can be
 * kept a little while for the next request; a push ends its session.
 * A v0 or v1 fetch is stateless only as smart http does it: each
 * request is the whole negotiation so far, so each goes down a new
 * session, and the response is what the server says to it.
 */
#include <u.h>
#include <libc.h>
#include <fcall.h>
#include <thread.h>
#include <9p.h>
#include "dat.h"
#include "fns.h"

typedef struct Repo Repo;

struct Repo {
	int	proto;
	char	*user;
	char	*host;
	char	*port;
	char	*path;
	char	*hostport;	/* as written, for git:// requests */
};

static char *svcname[] = {
	[Supload]	"git-upload-pack",
	[Sreceive]	"git-receive-pack",
};

static QLock cachelk;
static Sess *cache;

int
smartwire(char *url)
{
	return cistrncmp(url, "http://", 7) != 0 && cistrncmp(url, "https://", 8) != 0;
}

/* close every descriptor from 3 on but keep */
static void
closefds(int keep)
{
	char buf[8192], *p, *q, *e;
	int fd, n, m, max;

	/* the highest descriptor /fd lists */
	fd = open("/fd", OREAD);
	if(fd < 0)
		return;
	max = fd;
	n = 0;
	while((m = read(fd, buf+n, sizeof(buf)-1-n)) > 0){
		n += m;
		buf[n] = 0;
		/* complete lines; the first is the directory */
		for(p = buf; (e = strchr(p, '\n')) != nil; p = e+1){
			m = strtol(p, &q, 10);
			if(q != p && m > max)
				max = m;
		}
		/* keep a partial line for the next read */
		n = strlen(p);
		memmove(buf, p, n);
	}
	close(fd);
	for(fd = 3; fd <= max; fd++)
		if(fd != keep)
			close(fd);
}

static void
errdecref(Errbuf *e)
{
	int r;

	lock(e);
	r = --e->ref;
	unlock(e);
	if(r == 0)
		free(e);
}

/* keep the tail of what the remote writes to fd */
static Errbuf*
errreader(int fd)
{
	Errbuf *e;
	char buf[512];
	int n, m;

	e = mallocz(sizeof(*e), 1);
	if(e == nil)
		sysfatal("malloc: %r");
	e->ref = 2;
	switch(rfork(RFPROC|RFMEM|RFFDG|RFNOWAIT)){
	case -1:
		close(fd);
		e->ref = 1;
		e->done = 1;
		return e;
	case 0:
		closefds(fd);
		while((n = read(fd, buf, sizeof(buf))) > 0){
			lock(e);
			if(e->n + n > sizeof(e->buf)){
				m = e->n + n - sizeof(e->buf);
				if(m > e->n)
					m = e->n;
				memmove(e->buf, e->buf+m, e->n-m);
				e->n -= m;
			}
			if(n > sizeof(e->buf))
				n = sizeof(e->buf);
			memmove(e->buf+e->n, buf, n);
			e->n += n;
			unlock(e);
		}
		e->done = 1;
		errdecref(e);
		exits(nil);
	}
	close(fd);
	return e;
}

/* the last line the remote wrote to its standard error */
static char*
errtail(Errbuf *e, char *dflt)
{
	char *s, *p;
	int i;

	if(e == nil)
		return estrdup9p(dflt);
	for(i = 0; i < 20 && !e->done; i++)
		sleep(50);
	lock(e);
	while(e->n > 0 && (e->buf[e->n-1] == '\n' || e->buf[e->n-1] == '\r'))
		e->n--;
	s = smprint("%.*s", e->n, e->buf);
	unlock(e);
	if(s == nil || *s == 0){
		free(s);
		return estrdup9p(dflt);
	}
	p = strrchr(s, '\n');
	if(p != nil)
		memmove(s, p+1, strlen(p));
	return s;
}

static void
freesess(Sess *s)
{
	if(s->rfd >= 0)
		close(s->rfd);
	if(s->wfd >= 0)
		close(s->wfd);
	/* the remote runs in a note group of its own */
	if(s->pid > 0)
		postnote(PNGROUP, s->pid, "kill");
	if(s->err != nil)
		errdecref(s->err);
	free(s->key);
	free(s);
}

/* drop sessions that waited too long; cachelk held */
static void
reap(void)
{
	Sess **l, *s;
	long now;

	now = time(0);
	for(l = &cache; (s = *l) != nil;){
		if(now - s->used > Idle){
			*l = s->next;
			freesess(s);
		}else
			l = &s->next;
	}
}

void
reapsess(int all)
{
	Sess *s;

	qlock(&cachelk);
	if(all)
		while((s = cache) != nil){
			cache = s->next;
			freesess(s);
		}
	else
		reap();
	qunlock(&cachelk);
}

/*
 * A session reads the refs once, so a new
 * advertisement starts afresh: the sessions
 * for key are dropped.
 */
static void
dropsess(char *key)
{
	Sess **l, *s;

	qlock(&cachelk);
	for(l = &cache; (s = *l) != nil;){
		if(strcmp(s->key, key) == 0){
			*l = s->next;
			freesess(s);
		}else
			l = &s->next;
	}
	qunlock(&cachelk);
}

static Sess*
takesess(char *key)
{
	Sess **l, *s;

	qlock(&cachelk);
	reap();
	for(l = &cache; (s = *l) != nil; l = &s->next)
		if(strcmp(s->key, key) == 0){
			*l = s->next;
			break;
		}
	qunlock(&cachelk);
	return s;
}

static void
putsess(Sess *s)
{
	Sess **l;
	int n;

	qlock(&cachelk);
	s->used = time(0);
	s->next = cache;
	cache = s;
	reap();
	/* the newest Ncache only */
	n = 0;
	for(l = &cache; (s = *l) != nil;)
		if(++n > Ncache){
			*l = s->next;
			freesess(s);
		}else
			l = &s->next;
	qunlock(&cachelk);
}

static int
hexval(int c)
{
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if(c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* the path of a url, %xx escapes undone */
static char*
urldecode(char *s)
{
	char *d, *p;
	int h, l;

	d = emalloc9p(strlen(s)+1);
	for(p = d; *s; s++){
		if(*s == '%' && (h = hexval(s[1])) >= 0 && (l = hexval(s[2])) >= 0){
			*p++ = h<<4 | l;
			s += 2;
		}else
			*p++ = *s;
	}
	*p = 0;
	return d;
}

/* where host ends: past [host] or user@[host] */
static char*
hostend(char *s)
{
	char *p, *e;

	p = strstr(s, "@[");
	if(p != nil)
		p++;
	else
		p = s;
	if(*p == '[' && (e = strchr(p+1, ']')) != nil)
		return e+1;
	return s;
}

static int
isport(char *s)
{
	char *e;
	long n;

	n = strtol(s, &e, 10);
	return e != s && *e == 0 && n >= 0 && n < 65536;
}

/* split [user@]host[:port], removing the brackets */
static void
hostport(char *s, Repo *r)
{
	char *p, *e;

	p = strstr(s, "@[");
	if(p != nil)
		p++;
	else
		p = s;
	if(*p == '[' && (e = strchr(p+1, ']')) != nil){
		*e = 0;
		memmove(p, p+1, e-p);
		e++;
	}else
		e = s;
	if((p = strchr(e, ':')) != nil){
		if(isport(p+1)){
			*p = 0;
			r->port = p+1;
		}else if(p[1] == 0)
			*p = 0;
	}
	/* ssh also takes [host:port] */
	if(r->port == nil && r->proto == Pssh && (p = strchr(s, ':')) != nil && isport(p+1)){
		*p = 0;
		r->port = p+1;
	}
	if((p = strrchr(s, '@')) != nil){
		*p = 0;
		r->user = s;
		s = p+1;
	}
	r->host = s;
}

static int
parserepo(char *s, Repo *r)
{
	char *p;

	memset(r, 0, sizeof(*r));
	if((p = strstr(s, "://")) != nil){
		*p = 0;
		if(cistrcmp(s, "ssh") == 0 || cistrcmp(s, "git+ssh") == 0 ||
		    cistrcmp(s, "ssh+git") == 0)
			r->proto = Pssh;
		else if(cistrcmp(s, "git") == 0)
			r->proto = Pgit;
		else{
			werrstr("bad url scheme: %s", s);
			return -1;
		}
		s = p+3;
		/* the requests drop the slash of ssh://host/ */
		if((p = strchr(hostend(s), '/')) == nil)
			r->path = estrdup9p("/");
		else{
			r->path = urldecode(p);
			*p = 0;
		}
	}else{
		/* scp-like [user@]host:path */
		r->proto = Pssh;
		if((p = strchr(hostend(s), ':')) == nil){
			werrstr("not a repository url");
			return -1;
		}
		r->path = estrdup9p(p+1);
		*p = 0;
	}
	/* /~user/repo is relative to a home */
	if(strncmp(r->path, "/~", 2) == 0)
		memmove(r->path, r->path+1, strlen(r->path));
	r->hostport = estrdup9p(s);
	hostport(s, r);
	if(*r->host == 0){
		werrstr("no host in url");
		return -1;
	}
	/* a newline would end a field of the git:// request */
	if(r->proto == Pgit && (strchr(r->host, '\n') != nil || strchr(r->path, '\n') != nil)){
		werrstr("newline is forbidden in git:// hosts and repo paths");
		return -1;
	}
	if(*r->host == '-' || (r->user != nil && *r->user == '-')){
		werrstr("strange hostname '%s' blocked", r->host);
		return -1;
	}
	return 0;
}

/* run argv with fd 0 and 1 on a pipe to s */
static int
spawn(Sess *s, char **argv, char *proto)
{
	int p[2], e[2], pid;

	if(pipe(p) < 0)
		return -1;
	if(pipe(e) < 0){
		close(p[0]);
		close(p[1]);
		return -1;
	}
	switch(pid = rfork(RFPROC|RFFDG|RFENVG|RFNOTEG|RFNOWAIT)){
	case -1:
		close(p[0]);
		close(p[1]);
		close(e[0]);
		close(e[1]);
		return -1;
	case 0:
		dup(p[0], 0);
		dup(p[0], 1);
		dup(e[0], 2);
		closefds(-1);
		if(proto != nil)
			putenv("GIT_PROTOCOL", proto);
		exec(argv[0], argv);
		fprint(2, "exec %s: %r\n", argv[0]);
		exits("exec");
	}
	close(p[0]);
	close(e[0]);
	s->pid = pid;
	s->rfd = p[1];
	s->wfd = dup(p[1], -1);
	s->err = errreader(e[1]);
	return 0;
}

/* quote s for the remote shell */
static char*
shquote(char *s)
{
	char *q, *p;

	q = emalloc9p(3*strlen(s) + 3);
	p = q;
	*p++ = '\'';
	for(; *s; s++){
		if(*s == '\''){
			strcpy(p, "'\\''");
			p += 4;
		}else
			*p++ = *s;
	}
	*p++ = '\'';
	*p = 0;
	return q;
}

/* put the length of a packet of n bytes in front of it */
static void
pktlen(char *pkt, int n)
{
	char h[5];

	snprint(h, sizeof(h), "%04x", n);
	memmove(pkt, h, 4);
}

/* append s and its NUL to buf at n */
static int
addnul(char *buf, int n, int max, char *s)
{
	int l;

	l = strlen(s) + 1;
	if(n + l > max)
		return n;
	memmove(buf+n, s, l);
	return n + l;
}

static Sess*
dialsess(Conn *c, char **err)
{
	char *argv[12], *cmd, *sh, *target, *proto, *u, *addr, *q, *t, *prog;
	char req[1024];
	Repo r;
	Sess *s;
	int fd, n, i;

	u = estrdup9p(c->key);
	if(parserepo(u, &r) < 0){
		*err = smprint("%r");
		free(r.path);
		free(r.hostport);
		free(u);
		return nil;
	}
	s = emalloc9p(sizeof(*s));
	memset(s, 0, sizeof(*s));
	s->rfd = s->wfd = -1;
	prog = c->servpath != nil ? c->servpath : svcname[c->service];
	proto = nil;
	if(c->version > 0)
		proto = smprint("version=%d", c->version);
	if(r.proto == Pgit){
		addr = netmkaddr(r.host, "tcp", r.port != nil ? r.port : "9418");
		if((fd = dial(addr, nil, nil, nil)) < 0){
			*err = smprint("%r");
			goto fail;
		}
		s->rfd = fd;
		s->wfd = dup(fd, -1);
		/* service path NUL host=host NUL [NUL version=n NUL] */
		t = smprint("%s %s", prog, r.path);
		n = addnul(req, 4, sizeof(req), t);
		free(t);
		if(c->vhost != nil)
			t = smprint("host=%s", c->vhost);
		else
			t = smprint("host=%s", r.hostport);
		n = addnul(req, n, sizeof(req), t);
		free(t);
		if(proto != nil){
			n = addnul(req, n, sizeof(req), "");
			n = addnul(req, n, sizeof(req), proto);
		}
		pktlen(req, n);
		if(write(s->wfd, req, n) != n){
			*err = smprint("%r");
			goto fail;
		}
	}else{
		q = shquote(r.path);
		cmd = smprint("%s %s", prog, q);
		free(q);
		/* ssh(1) takes the port in the address, others as -p */
		if(r.port != nil && c->sshcmd == nil)
			addr = netmkaddr(r.host, "tcp", r.port);
		else
			addr = r.host;
		target = smprint("%s%s%s", r.user != nil ? r.user : "",
			r.user != nil ? "@" : "", addr);
		i = 0;
		sh = nil;
		if(c->sshcmd != nil && c->sshshell){
			/* as git runs GIT_SSH_COMMAND */
			sh = smprint("%s \"$@\"", c->sshcmd);
			argv[i++] = "/bin/ape/sh";
			argv[i++] = "-c";
			argv[i++] = sh;
		}
		argv[i++] = c->sshcmd != nil ? c->sshcmd : sshcmd;
		/* another ssh gets GIT_PROTOCOL only in its environment */
		if(proto != nil && c->sshcmd == nil){
			argv[i++] = "-e";
			argv[i++] = "GIT_PROTOCOL";
		}
		if(r.port != nil && c->sshcmd != nil){
			argv[i++] = "-p";
			argv[i++] = r.port;
		}
		argv[i++] = target;
		argv[i++] = cmd;
		argv[i] = nil;
		if(debug)
			fprint(2, "gitwire: %s %s %s\n", argv[0], target, cmd);
		n = spawn(s, argv, proto);
		free(sh);
		free(cmd);
		free(target);
		if(n < 0){
			*err = smprint("%r");
			goto fail;
		}
	}
	free(proto);
	free(r.path);
	free(r.hostport);
	free(u);
	return s;
fail:
	free(proto);
	free(r.path);
	free(r.hostport);
	free(u);
	freesess(s);
	return nil;
}

/*
 * Read a packet into buf, header and all; the length of the
 * packet, 0 at the end of the stream, or -1.
 */
static int
readpkt(int fd, char *buf, int *flush)
{
	char h[5];
	int n;

	*flush = 0;
	if((n = readn(fd, buf, 4)) != 4)
		return n == 0 ? 0 : -1;
	memmove(h, buf, 4);
	h[4] = 0;
	n = strtol(h, nil, 16);
	if(n < 4){
		*flush = n == 0;
		return 4;
	}
	if(n > Pktmax+4){
		werrstr("bad packet length %d", n);
		return -1;
	}
	if(readn(fd, buf+4, n-4) != n-4)
		return -1;
	return n;
}

/* the advertisement a session starts with, up to its flush */
static int
readadv(Conn *c, Sess *s, int keep, char **err)
{
	char *buf;
	int n, flush, nb;

	buf = emalloc9p(Pktmax+4);
	nb = 0;
	for(;;){
		n = readpkt(s->rfd, buf, &flush);
		if(n <= 0)
			break;
		if(keep){
			c->rbuf = erealloc9p(c->rbuf, c->nrbuf + n);
			memmove(c->rbuf + c->nrbuf, buf, n);
			c->nrbuf += n;
		}
		nb += n;
		if(flush)
			break;
		if(n > 8 && memcmp(buf+4, "ERR ", 4) == 0)
			break;
	}
	free(buf);
	if(nb == 0){
		*err = errtail(s->err, "the remote end hung up unexpectedly");
		return -1;
	}
	return 0;
}

static char*
splitreq(Conn *c, int post)
{
	char *p, *q;
	int i;

	if(!post){
		p = strstr(c->url, "/info/refs?service=");
		if(p == nil)
			return "gitwire: only the smart protocol goes over ssh and git";
		q = p + strlen("/info/refs?service=");
	}else{
		p = strrchr(c->url, '/');
		if(p == nil)
			return "gitwire: bad url";
		q = p+1;
	}
	for(i = 0; i < nelem(svcname); i++)
		if(strcmp(q, svcname[i]) == 0)
			break;
	if(i == nelem(svcname))
		return "gitwire: unknown service";
	c->service = i;
	free(c->key);
	c->key = smprint("%.*s", (int)(p - c->url), c->url);
	return nil;
}

/* the advertisement of smart http v0 and v1 names the service first */
static void
addpreamble(Conn *c)
{
	char hdr[64], *b;
	int n;

	if(c->nrbuf >= 4+10 && memcmp(c->rbuf+4, "version 2", 9) == 0)
		return;
	n = 4 + snprint(hdr+4, sizeof(hdr)-4-4, "# service=%s\n", svcname[c->service]);
	pktlen(hdr, n);
	memmove(hdr+n, "0000", 4);
	n += 4;
	b = emalloc9p(c->nrbuf + n);
	memmove(b, hdr, n);
	memmove(b+n, c->rbuf, c->nrbuf);
	free(c->rbuf);
	c->rbuf = b;
	c->nrbuf += n;
}

/* start the request on a session: post is a POST, else a GET */
char*
wirestart(Conn *c, int post)
{
	char *e, *key, *err;
	Sess *s;

	if((e = splitreq(c, post)) != nil)
		return estrdup9p(e);
	/* receive-pack speaks one version */
	key = smprint("%s %d %d %s %s", c->key, c->service,
		c->service == Sreceive ? 0 : c->version,
		c->vhost != nil ? c->vhost : "",
		c->servpath != nil ? c->servpath : "");
	s = nil;
	if(!post)
		dropsess(key);
	else if(c->service != Supload || c->version >= 2)
		s = takesess(key);
	err = nil;
	if(s == nil){
		s = dialsess(c, &err);
		if(s == nil){
			free(key);
			return err;
		}
		s->key = key;
		if(readadv(c, s, !post, &err) < 0){
			freesess(s);
			return err;
		}
	}else
		free(key);
	c->s = s;
	c->ctype = smprint("application/x-%s-%s", svcname[c->service],
		post ? "result" : "advertisement");
	if(!post){
		addpreamble(c);
		c->last = 1;
		/* a v0 upload-pack waits for wants that will not come */
		c->clean = c->service == Sreceive || c->version >= 2;
	}else{
		c->toeof = c->service == Sreceive;
		c->round = c->service == Supload && c->version < 2;
	}
	return nil;
}

long
wirewrite(Conn *c, char *buf, long n)
{
	int i;

	if(c->round)
		for(i = 0; i < n; i++){
			if(c->ntail == sizeof(c->tail)){
				memmove(c->tail, c->tail+1, sizeof(c->tail)-1);
				c->ntail--;
			}
			c->tail[c->ntail++] = buf[i];
		}
	return write(c->s->wfd, buf, n);
}

/*
 * A v0 request ending in done is answered with the pack, after
 * which the server goes; otherwise its answer ends with NAK.
 */
static void
endround(Conn *c)
{
	c->round = 0;
	if(c->ntail == sizeof(c->tail) && memcmp(c->tail, "0009done\n", 9) == 0)
		c->toeof = 1;
	else
		c->nak = 1;
}

long
wireread(Conn *c, char *buf, long n)
{
	int m, flush;

	if(c->roff >= c->nrbuf){
		if(c->last)
			return 0;
		if(c->round)
			endround(c);
		c->roff = c->nrbuf = 0;
		if(c->toeof){
			m = read(c->s->rfd, buf, n);
			if(m <= 0)
				c->last = 1;
			return m < 0 ? 0 : m;
		}
		if(c->rbuf == nil)
			c->rbuf = emalloc9p(Pktmax+4);
		m = readpkt(c->s->rfd, c->rbuf, &flush);
		if(m <= 0){
			c->last = 1;
			free(c->err);
			c->err = errtail(c->s->err, "the remote end hung up unexpectedly");
			return m;
		}
		c->nrbuf = m;
		if(c->nak){
			if(m == 8 && memcmp(c->rbuf+4, "NAK\n", 4) == 0)
				c->last = 1;
		}else if(flush){
			c->last = 1;
			c->clean = 1;
		}
	}
	m = c->nrbuf - c->roff;
	if(m > n)
		m = n;
	memmove(buf, c->rbuf + c->roff, m);
	c->roff += m;
	return m;
}

void
wireend(Conn *c)
{
	if(c->s == nil)
		return;
	if(c->clean && c->last)
		putsess(c->s);
	else
		freesess(c->s);
	c->s = nil;
}
