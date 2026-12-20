#include <u.h>
#include <libc.h>
#include "git.h"

typedef struct Pfilt Pfilt;
struct Pfilt {
	char	*elt;
	int	show;
	Pfilt	*sub;
	int	nsub;
};

typedef struct Refdec Refdec;
struct Refdec {
	Hash	h;
	char	*name;
	int	prio;
};

Biobuf	*out;
char	*queryexpr;
char	*commitid;
int	shortlog;
int	human;
int	msgcount = -1;
int	ndec;
Refdec	*dec;

Objset	done;
Objq	objq;
Pfilt	*pathfilt;
char	wdirpath[1024];
char	repopath[1024];

void
filteradd(Pfilt *pf, char *path)
{
	char *p, *e;
	int i;

	if((e = strchr(path, '/')) != nil)
		p = smprint("%.*s", (int)(e - path), path);
	else
		p = strdup(path);

	while(e != nil && *e == '/')
		e++;
	for(i = 0; i < pf->nsub; i++){
		if(strcmp(pf->sub[i].elt, p) == 0){
			pf->sub[i].show = pf->sub[i].show || (e == nil);
			if(e != nil)
				filteradd(&pf->sub[i], e);
			free(p);
			return;
		}
	}
	pf->sub = earealloc(pf->sub, pf->nsub+1, sizeof(Pfilt));
	pf->sub[pf->nsub].elt = p;
	pf->sub[pf->nsub].show = (e == nil);
	pf->sub[pf->nsub].nsub = 0;
	pf->sub[pf->nsub].sub = nil;
	if(e != nil)
		filteradd(&pf->sub[pf->nsub], e);
	pf->nsub++;
}

Hash
lookup(Pfilt *pf, Object *o)
{
	int i;

	if(o == nil)
		return Zhash;
	for(i = 0; i < o->tree->nent; i++)
		if(strcmp(o->tree->ent[i].name, pf->elt) == 0)
			return o->tree->ent[i].h;
	return Zhash;
}

int
matchesfilter1(Pfilt *pf, Object *t, Object *pt)
{
	Object *a, *b;
	Hash ha, hb;
	int i, r;

	if(pf->show)
		return 1;
	if(t != nil){
		if(pt != nil && t->type != pt->type)
			return 1;
		if(t->type != GTree)
			return 0;
	}

	for(i = 0; i < pf->nsub; i++){
		ha = lookup(&pf->sub[i], t);
		hb = lookup(&pf->sub[i], pt);
		if(hasheq(&ha, &hb))
			continue;
		a = readobject(ha);
		b = readobject(hb);
		r = matchesfilter1(&pf->sub[i], a, b);
		unref(a);
		unref(b);
		if(r)
			return 1;
	}
	return 0;
}

int
matchesfilter(Object *o)
{
	Object *t, *p, *pt;
	int i, r;

	assert(o->type == GCommit);
	if(pathfilt == nil)
		return 1;
	if((t = readobject(o->commit->tree)) == nil)
		sysfatal("read %H: %r", o->commit->tree);
	for(i = 0; i < o->commit->nparent; i++){
		if((p = readobject(o->commit->parent[i])) == nil)
			sysfatal("read %H: %r", o->commit->parent[i]);
		if((pt = readobject(p->commit->tree)) == nil)
			sysfatal("read %H: %r", o->commit->tree);
		r = matchesfilter1(pathfilt, t, pt);
		unref(p);
		unref(pt);
		if(r){
			unref(t);
			return 1;
		}
	}
	r = 0;
	if(o->commit->nparent == 0)
		r = matchesfilter1(pathfilt, t, nil);
	unref(t);
	return r;
}


static char*
nextline(char *p, char *e)
{
	for(; p != e; p++)
		if(*p == '\n')
			break;
	return p;
}

static int
printelide(char *s, int len, int rmax, char stop)
{
	int c, o = 0;
	char *next = s;
	Rune r;
	if(!s)
		return 0;
	++rmax;
	for(; o < rmax && next - s < len; ++o){
		if(!*next || *next == stop || !fullrune(next, len - (next - s)))
			break;
		c = chartorune(&r, next);
		if(!c)
			break;
		if(o < rmax - 1)
			Bputrune(out, r);
		next += c;
	}
	if(o == rmax)
		Bputrune(out, 0x2026); /* … */
	return o;
}

static int
printauthor(char *s, int rmax)
{
	if(!s)
		return 0;
	char *next = strchr(s, '<');
	return printelide(next ? next + 1 : s, rmax * 4, rmax, '>');
}

static int
peeltag(Hash *h)
{
	Object *o;
	char buf[128];
	int i;

	for(i = 0; i < 32; i++){
		if((o = readobject(*h)) == nil)
			return -1;
		if(o->type != GTag){
			if(o->type != GCommit){
				unref(o);
				return -1;
			}
			unref(o);
			return 0;
		}
		if(o->size < 7 + hashsz*2 || strncmp(o->data, "object ", 7) != 0){
			unref(o);
			return -1;
		}
		memcpy(buf, o->data + 7, hashsz*2);
		buf[hashsz*2] = 0;
		unref(o);
		if(hparse(h, buf) == -1)
			return -1;
	}
	werrstr("tag chain too deep");
	return -1;
}

static void
adddec(Hash h, char *name, int prio)
{
	dec = erealloc(dec, (ndec + 1)*sizeof(Refdec));
	dec[ndec].h = h;
	dec[ndec].name = name;
	dec[ndec].prio = prio;
	ndec++;
}

static int
deccmp(void *pa, void *pb)
{
	Refdec *a, *b;
	int c;

	a = pa;
	b = pb;
	if((c = memcmp(a->h.h, b->h.h, hashsz)) != 0)
		return c;
	if(a->prio != b->prio)
		return a->prio - b->prio;
	return strcmp(a->name, b->name);
}

static void
loaddecorations(void)
{
	Hash *refs, h, headhash;
	char **names, buf[256], *p, *headref, *s, *disp;
	int fd, i, n, nrefs, kind, detached;

	headref = nil;
	detached = 0;
	if((fd = open(".git/HEAD", OREAD)) != -1){
		n = readn(fd, buf, sizeof(buf) - 1);
		close(fd);
		if(n > 0){
			buf[n] = 0;
			p = strip(buf);
			if(strncmp(p, "ref:", 4) == 0){
				p += 4;
				while(*p == ' ' || *p == '\t')
					p++;
				headref = estrdup(p);
			}else if(hparse(&headhash, p) == 0)
				detached = 1;
		}
	}
	if((nrefs = listrefs(&refs, &names)) == -1){
		free(headref);
		return;
	}
	for(i = 0; i < nrefs; i++){
		s = names[i];
		if(strncmp(s, "heads/", 6) == 0){
			s += 6;
			kind = 1;
			h = refs[i];
		}else if(strncmp(s, "remotes/", 8) == 0){
			s += 8;
			kind = 2;
			h = refs[i];
		}else if(strncmp(s, "tags/", 5) == 0){
			s += 5;
			kind = 3;
			h = refs[i];
			if(peeltag(&h) == -1)
				continue;
		}else
			continue;
		if(headref != nil
		&& strncmp(headref, "refs/", 5) == 0
		&& strcmp(headref + 5, names[i]) == 0){
			disp = smprint("HEAD -> %s", s);
			adddec(h, disp, 0);
		}else if(kind == 3){
			disp = smprint("tag: %s", s);
			adddec(h, disp, kind);
		}else
			adddec(h, estrdup(s), kind);
	}
	for(i = 0; i < nrefs; i++)
		free(names[i]);
	free(names);
	free(refs);
	free(headref);
	if(detached)
		adddec(headhash, estrdup("HEAD"), 0);
	if(ndec > 1)
		qsort(dec, ndec, sizeof(Refdec), deccmp);
}

static int
showdecorations(Hash *h)
{
	int lo, hi, mid, i;

	if(ndec == 0)
		return 0;
	lo = 0;
	hi = ndec;
	while(lo < hi){
		mid = (lo + hi)/2;
		if(memcmp(dec[mid].h.h, h->h, hashsz) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	if(lo == ndec || memcmp(dec[lo].h.h, h->h, hashsz) != 0)
		return 0;
	Bputc(out, '(');
	for(i = lo; i < ndec && memcmp(dec[i].h.h, h->h, hashsz) == 0; i++){
		if(i > lo)
			Bprint(out, ", ");
		Bprint(out, "%s", dec[i].name);
	}
	Bprint(out, ") ");
	return 1;
}

static int
show(Object *o)
{
	Tm tm;
	char *p, *q, *e;

	assert(o->type == GCommit);
	tmtime(&tm, o->commit->mtime, tzload("local"));
	if(shortlog){
		p = o->commit->msg;
		e = p + o->commit->nmsg;
		q = nextline(p, e);
		Bprint(out, human ? "%.8H " : "%H ", o->hash);
		if (human){
			if (!showdecorations(&o->hash))
				Bputc(out, ' ');
			printelide(p, q - p, 72, 0);
			Bprint(out, "\t%τ", tmfmt(&tm, "YYYYMMDD hh:mm "));
			printauthor(o->commit->author, 20);
		}else{
			Bwrite(out, p, q - p);
		}
		Bputc(out, '\n');
	}else{
		Bprint(out, "Hash:\t%H\n", o->hash);
		Bprint(out, "Author:\t%s\n", o->commit->author);
		if(o->commit->committer != nil
		&& strcmp(o->commit->author, o->commit->committer) != 0)
			Bprint(out, "Committer:\t%s\n", o->commit->committer);
		Bprint(out, "Date:\t%τ\n", tmfmt(&tm, "WW MMM D hh:mm:ss z YYYY"));
		Bprint(out, "\n");
		p = o->commit->msg;
		e = p + o->commit->nmsg;
		for(; p != e; p = q){
			q = nextline(p, e);
			Bputc(out, '\t');
			Bwrite(out, p, q - p);
			Bputc(out, '\n');
			if(q != e)
				q++;
		}
		Bprint(out, "\n");
	}
	Bflush(out);
	return 1;
}

static void
showquery(char *q)
{
	Object *o;
	Hash *h;
	int n, i;

	if((n = resolverefs(&h, q)) == -1)
		sysfatal("resolve: %r");
	for(i = 0; i < n && (msgcount == -1 || msgcount > 0); i++){
		if((o = readobject(h[i])) == nil)
			sysfatal("read %H: %r", h[i]);
		if(matchesfilter(o)){
			show(o);
			if(msgcount != -1)
				msgcount--;
		}
		unref(o);
	}
	exits(nil);
}

static void
showcommits(char *c)
{
	Object *o, *p;
	Qelt e;
	int i;
	Hash h;

	if(c == nil)
		c = "HEAD";
	if(resolveref(&h, c) == -1)
		sysfatal("resolve %s: %r", c);
	if((o = readobject(h)) == nil)
		sysfatal("load %H: %r", h);
	if(o->type != GCommit)
		sysfatal("%s: not a commit", c);
	qinit(&objq);
	osinit(&done);
	qput(&objq, o, 0);
	while(qpop(&objq, &e) && (msgcount == -1 || msgcount > 0)){
		if(matchesfilter(e.o)){
			show(e.o);
			if(msgcount != -1)
				msgcount--;
		}
		for(i = 0; i < e.o->commit->nparent; i++){
			if(oshas(&done, e.o->commit->parent[i]))
				continue;
			if((p = readobject(e.o->commit->parent[i])) == nil)
				sysfatal("load %H: %r", o->commit->parent[i]);
			osadd(&done, p);
			qput(&objq, p, 0);
		}
		unref(e.o);
	}
}

char*
reporel(char *s)
{
	char *p;
	int n;

	if(*s == '/')
		s = estrdup(s);
	else if((s = smprint("%s/%s", wdirpath, s)) == nil)
		sysfatal("smprint: %r");

	p = cleanname(s);
	n = strlen(repopath);
	if(strncmp(s, repopath, n) != 0)
		sysfatal("path outside repo: %s", s);
	p += n;
	if(*p == '/')
		p++;
	memmove(s, p, strlen(p)+1);
	return s;
}

static void
usage(void)
{
	fprint(2, "usage: %s [-s [-h]] [-e expr | -c commit] files..\n", argv0);
	exits("usage");
}

void
main(int argc, char **argv)
{
	char *r;
	int i, nrel, nrepo;

	ARGBEGIN{
	case 'e':
		queryexpr = EARGF(usage());
		break;
	case 'c':
		commitid = EARGF(usage());
		break;
	case 's':
		shortlog++;
		break;
	case 'h':
		human++;
		break;
	case 'n':
		msgcount = atoi(EARGF(usage()));
		break;
	default:
		usage();
		break;
	}ARGEND;

	gitinit(repopath, sizeof(repopath), &nrel);
	nrepo = strlen(repopath);
	if(argc != 0){
		if(getwd(wdirpath, sizeof(wdirpath)) == nil)
			sysfatal("getwd: %r");
		if(strncmp(wdirpath, repopath, nrepo) != 0)
			sysfatal("path shifted??");
		pathfilt = emalloc(sizeof(Pfilt));
		for(i = 0; i < argc; i++){
			r = reporel(argv[i]);
			if(*r == '\0'){
				pathfilt = nil;
				free(r);
				break;
			}
			filteradd(pathfilt, r);
			free(r);
		}
	}
	if(chdir(repopath) == -1)
		sysfatal("chdir: %r");

	tmfmtinstall();
	if(human && shortlog)
		loaddecorations();
	out = Bfdopen(1, OWRITE);
	if(queryexpr != nil)
		showquery(queryexpr);
	else
		showcommits(commitid);
	Bterm(out);
	exits(nil);
}
