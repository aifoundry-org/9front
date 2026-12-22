#include <u.h>
#include <libc.h>
#include <ctype.h>
#include <fcall.h>
#include <thread.h>
#include <9p.h>

#include "git.h"

enum {
	Qroot,
	Qhead,
	Qbranch,
	Qcommit,
		Qmsg,
		Qparent,
		Qtree,
		Qhash,
		Qauthor,
		Qcommitter,
	Qobject,
	Qctl,
	Qmax,
	Internal=1<<7,
};

typedef struct Gitaux Gitaux;
typedef struct Crumb Crumb;
typedef struct Cache Cache;
typedef struct Uqid Uqid;
struct Crumb {
	char	*name;
	Object	*obj;
	Qid	qid;
	int	mode;
	vlong	mtime;
};

struct Gitaux {
	int	ncrumb;
	Crumb	*crumb;
	char	*refpath;
	int	qdir;

	/* For listing object dir */
	Objlist	*ols;
	Object	*olslast;
};

struct Uqid {
	vlong	uqid;

	vlong	ppath;
	vlong	oid;
	int	t;
	int	idx;
};

struct Cache {
	Uqid *cache;
	int n;
	int max;
};

char *qroot[] = {
	"HEAD",
	"branch",
	"object",
	"ctl",
};

#define Eperm	"permission denied"
#define Eexist	"file does not exist"
#define Enotdir	"is not a directory"
#define E2long	"path too long"
#define Enodir	"not a directory"
#define Erepo	"unable to read repo"
#define Eimpl	"not implemented"
#define Egreg	"wat"
#define Ebadobj	"invalid object"
#define Ename	"invalid path element"

char	gitdir[512];
char	*username;
char	*groupname;
char	*mntpt = ".git/fs";
char	**branches = nil;
Cache	uqidcache[512];
vlong	nextqid = Qmax;

static Object*	walklink(Gitaux *, char *, int, int, int*);

static char*
objerr(void)
{
	static char err[ERRMAX];

	if(remote == nil)
		return Ebadobj;
	rerrstr(err, sizeof(err));
	return err;
}

/* follows annotated tags to what they tag */
static Object*
peel(Object *o)
{
	char *p, *e;
	Hash h;

	/* tags cannot loop, as each names the hash of the next */
	while(o != nil && o->type == GTag){
		p = o->data;
		e = o->data + o->size;
		if(e - p < 47 || strncmp(p, "object ", 7) != 0)
			break;
		if(hparse(&h, p + 7) == -1)
			break;
		unref(o);
		o = lazyobject(h, 0);
	}
	return o;
}

vlong
qpath(Crumb *p, int idx, vlong id, vlong t)
{
	int h, i;
	vlong pp;
	Cache *c;
	Uqid *u;

	pp = p ? p->qid.path : 0;
	h = (pp*333 + id*7 + t) & (nelem(uqidcache) - 1);
	c = &uqidcache[h];
	u = c->cache;
	for(i=0; i <c->n ; i++){
		if(u->ppath == pp && u->oid == id && u->t == t && u->idx == idx)
			return (u->uqid << 8) | t;
		u++;
	}
	if(c->n == c->max){
		c->max += c->max/2 + 1;
		c->cache = erealloc(c->cache, c->max*sizeof(Uqid));
	}
	nextqid++;
	c->cache[c->n] = (Uqid){nextqid, pp, id, t, idx};
	c->n++;
	return (nextqid << 8) | t;
}

static Crumb*
crumb(Gitaux *aux, int n)
{
	if(n < aux->ncrumb)
		return &aux->crumb[aux->ncrumb - n - 1];
	return nil;
}

static void
popcrumb(Gitaux *aux)
{
	Crumb *c;

	if(aux->ncrumb > 1){
		c = crumb(aux, 0);
		free(c->name);
		unref(c->obj);
		aux->ncrumb--;
	}
}

static vlong
branchid(Gitaux *aux, char *path)
{
	int i;

	for(i = 0; branches[i]; i++)
		if(strcmp(path, branches[i]) == 0)
			goto found;
	branches = realloc(branches, sizeof(char *)*(i + 2));
	branches[i] = estrdup(path);
	branches[i + 1] = nil;

found:
	if(aux){
		if(aux->refpath)
			free(aux->refpath);
		aux->refpath = estrdup(branches[i]);
	}
	return i;
}

static void
obj2dir(Dir *d, Crumb *c, Object *o, char *name)
{
	d->qid = c->qid;
	d->atime = c->mtime;
	d->mtime = c->mtime;
	d->mode = c->mode;
	d->name = estrdup9p(name);
	d->uid = estrdup9p(username);
	d->gid = estrdup9p(groupname);
	d->muid = estrdup9p(username);
	if(o->type == GBlob || o->type == GTag){
		d->qid.type = 0;
		d->mode &= 0777;
		d->length = o->size;
	}

}

static int
rootgen(int i, Dir *d, void *p)
{
	Crumb *c;

	c = crumb(p, 0);
	if (i >= nelem(qroot))
		return -1;
	d->mode = 0555 | DMDIR;
	d->name = estrdup9p(qroot[i]);
	d->qid.vers = 0;
	d->qid.type = strcmp(qroot[i], "ctl") == 0 ? 0 : QTDIR;
	d->qid.path = qpath(nil, i, i, Qroot);
	d->uid = estrdup9p(username);
	d->gid = estrdup9p(groupname);
	d->muid = estrdup9p(username);
	d->mtime = c->mtime;
	return 0;
}

static int
branchgen(int i, Dir *d, void *p)
{
	Gitaux *aux;
	Dir *refs;
	Crumb *c;
	int n;

	aux = p;
	c = crumb(aux, 0);
	refs = nil;
	d->qid.vers = 0;
	d->qid.type = QTDIR;
	d->qid.path = qpath(c, i, branchid(aux, aux->refpath), Qbranch | Internal);
	d->mode = 0555 | DMDIR;
	d->uid = estrdup9p(username);
	d->gid = estrdup9p(groupname);
	d->muid = estrdup9p(username);
	d->mtime = c->mtime;
	d->atime = c->mtime;
	if((n = slurpdir(aux->refpath, &refs)) < 0)
		return -1;
	if(i < n){
		d->name = estrdup9p(refs[i].name);
		free(refs);
		return 0;
	}else{
		free(refs);
		return -1;
	}
}

static int
gtreegen(int i, Dir *d, void *p)
{
	Object *o, *l, *e;
	Gitaux *aux;
	Crumb *c;
	int j, m;

	aux = p;
	c = crumb(aux, 0);
	e = c->obj;
	/* a .git in a tree cannot be walked to, so it is not listed */
	if(QDIR(&c->qid) == Qtree)
		for(j = 0; j <= i && j < e->tree->nent; j++)
			if(strcmp(e->tree->ent[j].name, ".git") == 0)
				i++;
	if(i >= e->tree->nent)
		return -1;
	m = e->tree->ent[i].mode;
	if(e->tree->ent[i].ismod)
		o = emptydir();
	else if((o = lazyobject(e->tree->ent[i].h, enttype(&e->tree->ent[i]))) == nil){
		/* list what cannot be read, empty */
		d->qid.vers = 0;
		d->qid.type = enttype(&e->tree->ent[i]) == GTree ? QTDIR : 0;
		d->qid.path = qpath(c, i, -1-i, aux->qdir);
		d->mode = m;
		d->atime = c->mtime;
		d->mtime = c->mtime;
		d->uid = estrdup9p(username);
		d->gid = estrdup9p(groupname);
		d->muid = estrdup9p(username);
		d->name = estrdup9p(e->tree->ent[i].name);
		d->length = 0;
		return 0;
	}
	if(e->tree->ent[i].islink)
		if((l = walklink(aux, o->data, o->size, 0, &m)) != nil)
			o = l;
	d->qid.vers = 0;
	d->qid.type = o->type == GTree ? QTDIR : 0;
	d->qid.path = qpath(c, i, o->id, aux->qdir);
	d->mode = m;
	d->atime = c->mtime;
	d->mtime = c->mtime;
	d->uid = estrdup9p(username);
	d->gid = estrdup9p(groupname);
	d->muid = estrdup9p(username);
	d->name = estrdup9p(e->tree->ent[i].name);
	d->length = o->size;
	return 0;
}

static int
gcommitgen(int i, Dir *d, void *p)
{
	Object *o;
	Crumb *c;

	c = crumb(p, 0);
	o = c->obj;
	d->uid = estrdup9p(username);
	d->gid = estrdup9p(groupname);
	d->muid = estrdup9p(username);
	d->mode = 0444;
	d->atime = o->commit->ctime;
	d->mtime = o->commit->ctime;
	d->qid.type = 0;
	d->qid.vers = 0;

	switch(i){
	case 0:
		d->mode = DMDIR | gitdirmode;
		d->name = estrdup9p("tree");
		d->qid.type = QTDIR;
		d->qid.path = qpath(c, i, o->id, Qtree);
		break;
	case 1:
		d->name = estrdup9p("parent");
		d->qid.path = qpath(c, i, o->id, Qparent);
		break;
	case 2:
		d->name = estrdup9p("msg");
		d->qid.path = qpath(c, i, o->id, Qmsg);
		break;
	case 3:
		d->name = estrdup9p("hash");
		d->qid.path = qpath(c, i, o->id, Qhash);
		break;
	case 4:
		d->name = estrdup9p("author");
		d->qid.path = qpath(c, i, o->id, Qauthor);
		break;
	case 5:
		d->name = estrdup9p("committer");
		d->qid.path = qpath(c, i, o->id, Qcommitter);
		break;
	default:
		free(d->uid);
		free(d->gid);
		free(d->muid);
		return -1;
	}
	return 0;
}


static int
objgen(int i, Dir *d, void *p)
{
	Gitaux *aux;
	Object *o;
	Crumb *c;
	char name[64];
	Objlist *ols;
	Hash h;

	aux = p;
	c = crumb(aux, 0);
	if(!aux->ols)
		aux->ols = mkols();
	ols = aux->ols;
	o = nil;
	/* We tried to sent it, but it didn't fit */
	if(aux->olslast && ols->idx == i + 1){
		snprint(name, sizeof(name), "%H", aux->olslast->hash);
		obj2dir(d, c, aux->olslast, name);
		return 0;
	}
	while(ols->idx <= i){
		if(olsnext(ols, &h) == -1)
			return -1;
		if((o = readobject(h)) == nil){
			fprint(2, "corrupt object %H\n", h);
			return -1;
		}
	}
	if(o != nil){
		snprint(name, sizeof(name), "%H", o->hash);
		obj2dir(d, c, o, name);
		unref(aux->olslast);
		aux->olslast = ref(o);
		return 0;
	}
	return -1;
}

static char*
objread(Req *r, Gitaux *aux)
{
	Object *o;

	o = crumb(aux, 0)->obj;
	switch(o->type){
	case GBlob:
		readbuf(r, o->data, o->size);
		break;
	case GTag:
		readbuf(r, o->data, o->size);
		break;
	case GTree:
		/*
		 * Fetch the missing files of a directory at once;
		 * if that fails, gtreegen asks for them one by one.
		 */
		if(r->ifcall.offset == 0)
			lazytree(o, 0);
		dirread9p(r, gtreegen, aux);
		break;
	case GCommit:
		dirread9p(r, gcommitgen, aux);
		break;
	default:
		sysfatal("invalid object type %d", o->type);
	}
	return nil;
}

static void
readcommitparent(Req *r, Object *o)
{
	char *buf, *p, *e;
	int i, n;

	/* 40 bytes per hash, 1 per nl, 1 for terminator */
	n = o->commit->nparent * (40 + 1) + 1;
	buf = emalloc(n);
	p = buf;
	e = buf + n;
	for (i = 0; i < o->commit->nparent; i++)
		p = seprint(p, e, "%H\n", o->commit->parent[i]);
	readbuf(r, buf, p - buf);
	free(buf);
}

static void
gitattach(Req *r)
{
	Gitaux *aux;
	Dir *d;

	if((d = dirstat(".git")) == nil)
		sysfatal("git/fs: %r");
	if(getwd(gitdir, sizeof(gitdir)) == nil)
		sysfatal("getwd: %r");
	aux = emalloc(sizeof(Gitaux));
	aux->crumb = emalloc(sizeof(Crumb));
	aux->crumb[0].qid = (Qid){Qroot, 0, QTDIR};
	aux->crumb[0].obj = nil;
	aux->crumb[0].mode = DMDIR | 0555;
	aux->crumb[0].mtime = d->mtime;
	aux->crumb[0].name = estrdup("/");
	aux->ncrumb = 1;
	r->ofcall.qid = (Qid){Qroot, 0, QTDIR};
	r->fid->qid = r->ofcall.qid;
	r->fid->aux = aux;
	respond(r, nil);
}

static Object*
walklink(Gitaux *aux, char *link, int nlink, int ndotdot, int *mode)
{
	char *path, *p, *e, *t;
	Object *o, **dir;
	Dirent *d;
	int i, n, ndir, nlinks;

	/* the trees the link is under, innermost last */
	ndir = 0;
	for(i = ndotdot; i < aux->ncrumb && crumb(aux, i)->obj->type == GTree; i++)
		ndir++;
	if(ndir == 0)
		return nil;
	dir = emalloc(ndir * sizeof(Object*));
	for(i = 0; i < ndir; i++)
		dir[ndir-1-i] = crumb(aux, ndotdot+i)->obj;
	n = ndir;

	/*
	 * As git does, each link on the way is
	 * followed in turn; what leaves the tree,
	 * or goes on for too long, is no file.
	 */
	path = emalloc(nlink + 1);
	memcpy(path, link, nlink);
	nlinks = 0;
	p = path;
	while(1){
		o = nil;
		while(*p == '/')
			p++;
		if(*p == 0){
			o = dir[n-1];
			break;
		}
		e = p + strcspn(p, "/");
		if(*e == '/')
			*e++ = 0;
		if(strcmp(p, ".") == 0){
			p = e;
			continue;
		}
		if(strcmp(p, "..") == 0){
			if(--n == 0)
				break;
			p = e;
			continue;
		}
		if(dir[n-1]->type != GTree)
			break;
		d = nil;
		for(i = 0; i < dir[n-1]->tree->nent; i++)
			if(strcmp(dir[n-1]->tree->ent[i].name, p) == 0){
				d = &dir[n-1]->tree->ent[i];
				break;
			}
		if(d == nil || d->ismod)
			break;
		if((o = lazyobject(d->h, enttype(d))) == nil)
			break;
		if(d->islink){
			if(++nlinks > 40 || o->size == 0 || o->data[0] == '/'){
				o = nil;
				break;
			}
			t = emalloc(o->size + 1 + strlen(e) + 1);
			memcpy(t, o->data, o->size);
			t[o->size] = '/';
			strcpy(t + o->size + 1, e);
			free(path);
			path = p = t;
			continue;
		}
		*mode = d->mode;
		dir = erealloc(dir, (n+1) * sizeof(Object*));
		dir[n++] = o;
		if(*e != 0 && o->type != GTree){
			o = nil;
			break;
		}
		p = e;
	}
	free(path);
	free(dir);
	/* a link to where it is cannot be walked */
	for(i = 0; o != nil && i < aux->ncrumb; i++)
		if(crumb(aux, i)->obj == o)
			return nil;
	return o;
}

static char *
objwalk1(Qid *q, Object *o, Crumb *p, Crumb *c, char *name, vlong qdir, Gitaux *aux)
{
	Object *w, *l;
	char *e;
	int i, m;

	w = nil;
	e = nil;
	if(!o)
		return Eexist;
	switch(o->type){
	case GBlob:
		e = Enotdir;
		break;
	case GTree:
		q->type = 0;
		for(i = 0; i < o->tree->nent; i++){
			if(strcmp(o->tree->ent[i].name, name) != 0)
				continue;
			m = o->tree->ent[i].mode;
			/* a submodule is served empty */
			if(o->tree->ent[i].ismod)
				w = emptydir();
			else
				w = lazyobject(o->tree->ent[i].h, enttype(&o->tree->ent[i]));
			if(w && o->tree->ent[i].islink)
				if((l = walklink(aux, w->data, w->size, 1, &m)) != nil)
					w = l;
			if(!w)
				return objerr();
			q->type = (w->type == GTree) ? QTDIR : 0;
			q->path = qpath(p, i, w->id, qdir);
			c->mode = m;
			c->mode |= (w->type == GTree) ? (DMDIR|0755) : 0644;
			c->obj = w;
			break;
		}
		if(!w)
			e = Eexist;
		break;
	case  GCommit:
		q->type = 0;
		c->mtime = o->commit->ctime;
		c->mode = 0644;
		assert(qdir == Qcommit || qdir == Qobject || qdir == Qtree || qdir == Qhead || qdir == Qcommitter);
		if(strcmp(name, "msg") == 0)
			q->path = qpath(p, 0, o->id, Qmsg);
		else if(strcmp(name, "parent") == 0)
			q->path = qpath(p, 1, o->id, Qparent);
		else if(strcmp(name, "hash") == 0)
			q->path = qpath(p, 2, o->id, Qhash);
		else if(strcmp(name, "author") == 0)
			q->path = qpath(p, 3, o->id, Qauthor);
		else if(strcmp(name, "committer") == 0)
			q->path = qpath(p, 3, o->id, Qcommitter);
		else if(strcmp(name, "tree") == 0){
			q->type = QTDIR;
			q->path = qpath(p, 4, o->id, Qtree);
			unref(c->obj);
			c->mode = DMDIR | gitdirmode;
			c->obj = lazyobject(o->commit->tree, GTree);
			if(c->obj == nil)
				e = objerr();
		}
		else
			e = Eexist;
		break;
	case GTag:
		e = Eimpl;
		break;
	}
	return e;
}

static Object *
readref(char *pathstr)
{
	char buf[Pathmax], path[Pathmax], *p, *e;
	Hash h;
	int n, f, depth;

	snprint(path, sizeof(path), "%s", pathstr);
	for(depth = 0;; depth++){
		if(depth == 10)
			return nil;
		if((f = open(path, OREAD)) == -1)
			return nil;
		n = readn(f, buf, sizeof(buf) - 1);
		close(f);
		if(n == -1)
			return nil;
		buf[n] = 0;
		if(strncmp(buf, "ref:", 4) !=  0)
			break;

		p = buf + 4;
		while(isspace(*p))
			p++;
		if((e = strchr(p, '\n')) != nil)
			*e = 0;
		snprint(path, sizeof(path), ".git/%s", p);
	}

	if(hparse(&h, buf) == -1)
		return nil;

	return peel(lazyobject(h, 0));
}

static char*
gitwalk1(Fid *fid, char *name, Qid *q)
{
	char path[Pathmax];
	Gitaux *aux;
	Crumb *c, *o;
	char *e;
	Dir *d;
	Hash h;

	e = nil;
	aux = fid->aux;
	
	q->vers = 0;
	if(strcmp(name, "..") == 0){
		popcrumb(aux);
		c = crumb(aux, 0);
		*q = c->qid;
		fid->qid = *q;
		return nil;
	}
	
	aux->crumb = realloc(aux->crumb, (aux->ncrumb + 1) * sizeof(Crumb));
	aux->ncrumb++;
	c = crumb(aux, 0);
	o = crumb(aux, 1);
	memset(c, 0, sizeof(Crumb));
	c->mode = o->mode;
	c->mtime = o->mtime;
		c->obj = o->obj ? ref(o->obj) : nil;
	
	switch(QDIR(&fid->qid)){
	case Qroot:
		if(strcmp(name, "HEAD") == 0){
			*q = (Qid){Qhead, 0, QTDIR};
			c->mode = DMDIR | 0555;
			c->obj = readref(".git/HEAD");
		}else if(strcmp(name, "object") == 0){
			*q = (Qid){Qobject, 0, QTDIR};
			c->mode = DMDIR | 0555;
		}else if(strcmp(name, "branch") == 0){
			*q = (Qid){Qbranch, 0, QTDIR};
			aux->refpath = estrdup(".git/refs/");
			c->mode = DMDIR | 0555;
		}else if(strcmp(name, "ctl") == 0){
			*q = (Qid){Qctl, 0, 0};
			c->mode = 0644;
		}else{
			e = Eexist;
		}
		break;
	case Qbranch:
		snprint(path, sizeof(path), "%s/%s", aux->refpath, name);
		/* heads/HEAD is HEAD, unless there is a branch so named */
		if(strcmp(aux->refpath, ".git/refs/heads") == 0 && strcmp(name, "HEAD") == 0
		&& access(path, AEXIST) == -1)
			snprint(path, sizeof(path), ".git/HEAD");
		q->type = QTDIR;
		d = dirstat(path);
		if(d && d->qid.type == QTDIR)
			q->path = qpath(o, Qbranch, branchid(aux, path), Qbranch);
		else if(d && (c->obj = readref(path)) != nil){
			/* a tag may name a blob */
			if(c->obj->type == GBlob){
				q->type = 0;
				q->path = qpath(o, Qbranch, c->obj->id, Qobject);
			}else
				q->path = qpath(o, Qbranch, c->obj->id, Qcommit);
		}else
			e = Eexist;
		if(d != nil){
			c->mode = d->mode & ~0222;
			if(q->type == QTDIR)
				c->mode |= DMDIR|0111;
		}
		free(d);
		break;
	case Qobject:
		if(c->obj){
			e = objwalk1(q, o->obj, o, c, name, Qobject, aux);
		}else{
			if(strlen(name) != 2*sizeof(h.h) || hparse(&h, name) == -1)
				return Ebadobj;
			if((c->obj = lazyobject(h, 0)) == nil)
				return objerr();
			if(c->obj->type == GBlob || c->obj->type == GTag){
				c->mode = 0644;
				q->type = 0;
			}else{
				c->mode = DMDIR | 0755;
				q->type = QTDIR;
			}
			q->path = qpath(o, Qobject, c->obj->id, Qobject);
			q->vers = 0;
		}
		break;
	case Qhead:
		e = objwalk1(q, o->obj, o, c, name, Qhead, aux);
		break;
	case Qcommit:
		e = objwalk1(q, o->obj, o, c, name, Qcommit, aux);
		break;
	case Qtree:
		if(strcmp(name, ".git") == 0)
			e = Ename;
		else
			e = objwalk1(q, o->obj, o, c, name, Qtree, aux);
		break;
	case Qparent:
	case Qmsg:
	case Qhash:
	case Qauthor:
	case Qcommitter:
	case Qctl:
		return Enodir;
	default:
		return Egreg;
	}

	c->name = estrdup(name);
	c->qid = *q;
	fid->qid = *q;
	return e;
}

static char*
gitclone(Fid *o, Fid *n)
{
	Gitaux *aux, *oaux;
	int i;

	oaux = o->aux;
	aux = emalloc(sizeof(Gitaux));
	aux->ncrumb = oaux->ncrumb;
	aux->crumb = eamalloc(oaux->ncrumb, sizeof(Crumb));
	for(i = 0; i < aux->ncrumb; i++){
		aux->crumb[i] = oaux->crumb[i];
		aux->crumb[i].name = estrdup(oaux->crumb[i].name);
		if(aux->crumb[i].obj)
			aux->crumb[i].obj = ref(oaux->crumb[i].obj);
	}
	if(oaux->refpath)
		aux->refpath = strdup(oaux->refpath);
	aux->qdir = oaux->qdir;
	n->aux = aux;
	return nil;
}

static void
gitdestroyfid(Fid *f)
{
	Gitaux *aux;
	int i;

	if((aux = f->aux) == nil)
		return;
	for(i = 0; i < aux->ncrumb; i++){
		if(aux->crumb[i].obj)
			unref(aux->crumb[i].obj);
		free(aux->crumb[i].name);
	}
	olsfree(aux->ols);
	free(aux->refpath);
	free(aux->crumb);
	free(aux);
}

static char *
readctl(Req *r)
{
	char data[1024], ref[512], *s, *e;
	int fd, n;

	if((fd = open(".git/HEAD", OREAD)) == -1)
		return Erepo;
	/* empty HEAD is invalid */
	if((n = readn(fd, ref, sizeof(ref) - 1)) <= 0)
		return Erepo;
	close(fd);

	s = ref;
	ref[n] = 0;
	if(strncmp(s, "ref:", 4) == 0)
		s += 4;
	while(*s == ' ' || *s == '\t')
		s++;
	if((e = strchr(s, '\n')) != nil)
		*e = 0;
	if(strstr(s, "refs/") == s)
		s += strlen("refs/");

	e = seprint(data, data + sizeof(data), "branch %s\nrepo %s\n", s, gitdir);
	if(remote != nil){
		e = seprint(e, data + sizeof(data), "remote %s\nfetches %d\nwants %d\n", remote, nfetch, nwant);
		if(lasterr[0] != 0)
			seprint(e, data + sizeof(data), "error %s\n", lasterr);
	}
	readstr(r, data);
	return nil;
}

/* the bytes of an identity, which need not be UTF-8 */
static void
readident(Req *r, char *id, char *buf, int nbuf)
{
	int n;

	n = id != nil ? strlen(id) : 0;
	if(n > nbuf - 1)
		n = nbuf - 1;
	memmove(buf, id, n);
	buf[n++] = '\n';
	readbuf(r, buf, n);
}

static void
gitread(Req *r)
{
	char buf[256], *e;
	Gitaux *aux;
	Object *o;
	Qid *q;

	aux = r->fid->aux;
	q = &r->fid->qid;
	o = crumb(aux, 0)->obj;
	e = nil;

	switch(QDIR(q)){
	case Qroot:
		dirread9p(r, rootgen, aux);
		break;
	case Qbranch:
		if(o)
			e = objread(r, aux);
		else
			dirread9p(r, branchgen, aux);
		break;
	case Qobject:
		if(o)
			e = objread(r, aux);
		else
			dirread9p(r, objgen, aux);
		break;
	case Qmsg:
		readbuf(r, o->commit->msg, o->commit->nmsg);
		break;
	case Qparent:
		readcommitparent(r, o);
		break;
	case Qhash:
		snprint(buf, sizeof(buf), "%H\n", o->hash);
		readstr(r, buf);
		break;
	case Qauthor:
		readident(r, o->commit->author, buf, sizeof(buf));
		break;
	case Qcommitter:
		readident(r, o->commit->committer, buf, sizeof(buf));
		break;
	case Qctl:
		e = readctl(r);
		break;
	case Qhead:
		/* Empty repositories have no HEAD */
		if(o == nil)
			r->ofcall.count = 0;
		else
			e = objread(r, aux);
		break;
	case Qcommit:
	case Qtree:
		e = objread(r, aux);
		break;
	default:
		e = Egreg;
	}
	respond(r, e);
}

static void
gitopen(Req *r)
{
	Gitaux *aux;
	Crumb *c;

	aux = r->fid->aux;
	c = crumb(aux, 0);
	switch(r->ifcall.mode&3){
	default:
		respond(r, "botched mode");
		break;
	case OWRITE:
	case ORDWR:
		if(QDIR(&r->fid->qid) != Qctl || remote == nil)
			respond(r, Eperm);
		else
			respond(r, nil);
		break;
	case OREAD:
		respond(r, nil);
		break;
	case OEXEC:
		if((c->mode & 0111) == 0)
			respond(r, Eperm);
		else
			respond(r, nil);
		break;
	}
}

/*
 * Finds the object at a path in the
 * file system, as walks do.
 */
static Object*
pathobject(char *path)
{
	char *f[64], buf[512], ref[Pathmax];
	Object *o, *n;
	int i, j, nf;
	Hash h;

	snprint(buf, sizeof(buf), "%s", path);
	nf = getfields(buf, f, nelem(f), 1, "/");
	o = nil;
	i = 0;
	if(nf > 0 && strcmp(f[0], "HEAD") == 0){
		o = readref(".git/HEAD");
		i = 1;
	}else if(nf > 1 && strcmp(f[0], "object") == 0){
		if(hparse(&h, f[1]) == -1){
			werrstr(Ebadobj);
			return nil;
		}
		o = lazyobject(h, 0);
		i = 2;
	}else if(nf > 0 && strcmp(f[0], "branch") == 0){
		snprint(ref, sizeof(ref), ".git/refs");
		for(i = 1; i < nf; i++){
			seprint(ref + strlen(ref), ref + sizeof(ref), "/%s", f[i]);
			if(access(ref, AEXIST) != 0)
				break;
			if((o = readref(ref)) != nil){
				i++;
				break;
			}
		}
	}
	if(o == nil){
		werrstr("%s: %s", path, Eexist);
		return nil;
	}
	for(; i < nf; i++){
		n = nil;
		if(o->type == GCommit && strcmp(f[i], "tree") == 0)
			n = lazyobject(o->commit->tree, GTree);
		else if(o->type == GTree){
			for(j = 0; j < o->tree->nent; j++)
				if(strcmp(o->tree->ent[j].name, f[i]) == 0){
					n = lazyobject(o->tree->ent[j].h, enttype(&o->tree->ent[j]));
					break;
				}
		}
		unref(o);
		if(n == nil){
			werrstr("%s: %s", path, Eexist);
			return nil;
		}
		o = n;
	}
	return o;
}

static char*
prefetch(char *path)
{
	Object *o;
	Hash h;
	int r;

	if((o = pathobject(path)) == nil)
		return objerr();
	if(o->type == GCommit){
		h = o->commit->tree;
		unref(o);
		if((o = lazyobject(h, GTree)) == nil)
			return objerr();
	}
	r = 0;
	if(o->type == GTree)
		r = lazytree(o, 1);
	unref(o);
	if(r == -1)
		return objerr();
	return nil;
}

static void
gitwrite(Req *r)
{
	char buf[512], *f[2], *e;
	int n;

	if(QDIR(&r->fid->qid) != Qctl || remote == nil){
		respond(r, Eperm);
		return;
	}
	n = r->ifcall.count;
	if(n >= sizeof(buf))
		n = sizeof(buf)-1;
	memcpy(buf, r->ifcall.data, n);
	buf[n] = 0;
	e = nil;
	n = tokenize(buf, f, nelem(f));
	if(n == 1 && strcmp(f[0], "fetch") == 0){
		if(lazyrefs() == -1)
			e = objerr();
	}else if(n == 2 && strcmp(f[0], "prefetch") == 0)
		e = prefetch(f[1]);
	else
		e = "unknown ctl message";
	if(e == nil)
		r->ofcall.count = r->ifcall.count;
	respond(r, e);
}

static void
gitstat(Req *r)
{
	Gitaux *aux;
	Crumb *c;

	aux = r->fid->aux;
	c = crumb(aux, 0);
	r->d.uid = estrdup9p(username);
	r->d.gid = estrdup9p(groupname);
	r->d.muid = estrdup9p(username);
	r->d.qid = r->fid->qid;
	r->d.mtime = c->mtime;
	r->d.atime = c->mtime;
	r->d.mode = c->mode;
	if(c->obj)
		obj2dir(&r->d, c, c->obj, c->name);
	else
		r->d.name = estrdup9p(c->name);
	respond(r, nil);
}

static char*
walk1(Fid *f, char *name, void*)
{
	char *e;
	Qid q;

	if((e = gitwalk1(f, name, &q)) != nil)
		return e;
	f->qid = q;
	return nil;
}

static char*
clone1(Fid *o, Fid *n, void*)
{
	return gitclone(o, n);
}

/*
 * Each request notes itself, so that a flush
 * can interrupt the fetch it waits on.
 */
static void
serve(Req *r)
{
	*lazycur = r;
	switch(r->ifcall.type){
	case Tattach:	gitattach(r);	break;
	case Twalk:	walkandclone(r, walk1, clone1, nil);	break;
	case Topen:	gitopen(r);	break;
	case Tread:	gitread(r);	break;
	case Twrite:	gitwrite(r);	break;
	case Tstat:	gitstat(r);	break;
	}
	*lazycur = nil;
}

static void
gitflush(Req *r)
{
	if(lazypid != 0 && lazyreq == r->oldreq){
		lazyintr = 1;
		postnote(PNPROC, lazypid, "interrupt");
	}
	respond(r, nil);
}

Srv gitsrv = {
	.attach=serve,
	.walk=serve,
	.open=serve,
	.read=serve,
	.write=serve,
	.stat=serve,
	.flush=gitflush,
	.destroyfid=gitdestroyfid,
};

/*
 * Serving a remote, requests run in several
 * processes; one that dies would leave the
 * others waiting for it, so all go.
 */
extern void	(*_sysfatal)(char*, va_list);

static void
fatal(char *fmt, va_list arg)
{
	char buf[ERRMAX];

	vseprint(buf, buf+sizeof(buf), fmt, arg);
	fprint(2, "%s: %s\n", argv0, buf);
	postnote(PNGROUP, getpid(), "kill");
	exits(buf);
}

static void
lazywait1(int on)
{
	if(on)
		srvrelease(&gitsrv);
	else
		srvacquire(&gitsrv);
}

void
usage(void)
{
	fprint(2, "usage: %s [-d] [-m mtpt] [-r url [-w wiremtpt]]\n", argv0);
	fprint(2, "\t-d:	debug\n");
	exits("usage");
}

void
main(int argc, char **argv)
{
	char repo[512], *url;
	int nelt;
	Dir *d;

	url = nil;
	ARGBEGIN{
	case 'd':
		chatty9p++;
		break;
	case 'm':
		mntpt = EARGF(usage());
		break;
	case 'r':
		url = EARGF(usage());
		break;
	case 'w':
		wiremtpt = EARGF(usage());
		break;
	default:
		usage();
		break;
	}ARGEND;
	if(argc != 0)
		usage();

	if(url == nil){
		gitinit(repo, sizeof(repo), &nelt);
		if(chdir(repo) == -1)
			sysfatal("chdir: %r");
	}else{
		/* the repository in the current directory caches the remote */
		interactive = 0;
		if(lazyinit(url) == -1)
			sysfatal("%r");
		gitinit(nil, 0, nil);
		/* a new cache needs the remote; an old one does not */
		if(lazyrefs() == -1){
			if(lazyfresh){
				lazyforget();
				sysfatal("%s: %r", url);
			}
			fprint(2, "git/fs: %s: %r\n", url);
		}
	}

	if((d = dirstat(".git")) == nil)
		sysfatal("dirstat .git: %r");
	username = strdup(d->uid);
	groupname = strdup(d->gid);
	free(d);

	branches = emalloc(sizeof(char*));
	branches[0] = nil;
	lazycur = privalloc();
	*lazycur = nil;
	if(url != nil){
		lazywait = lazywait1;
		rfork(RFNOTEG);
		_sysfatal = fatal;
	}
	postmountsrv(&gitsrv, nil, mntpt, MCREATE);
	exits(nil);
}
