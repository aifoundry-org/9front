typedef struct Conn Conn;
typedef struct Errbuf Errbuf;
typedef struct Sess Sess;

enum {
	Phttp,
	Pssh,
	Pgit,
};

enum {
	Supload,
	Sreceive,
};

enum {
	Pktmax	= 65520,
	Idle	= 10,	/* seconds a session may wait for reuse */
	Ncache	= 8,	/* sessions waiting at most */
};

/* the last of what a remote wrote to its standard error */
struct Errbuf {
	Lock;
	int	ref;
	int	done;
	int	n;
	char	buf[512];
};

/* a connection to a remote git-upload-pack or git-receive-pack */
struct Sess {
	char	*key;
	int	rfd;
	int	wfd;
	int	pid;
	Errbuf	*err;
	long	used;
	Sess	*next;
};

struct Conn {
	int	id;
	int	ref;

	/* the request, as written to ctl */
	char	*url;
	char	*agent;
	char	*hdr;
	char	*sshcmd;	/* the ssh to run instead of /bin/ssh */
	int	sshshell;	/* sshcmd is a command for the shell */
	char	*vhost;	/* host to name in a git:// request */
	char	*servpath;	/* program to run for the service */
	int	version;
	int	post;
	int	started;

	/* http and https: the request goes to webfs */
	int	wctl;
	char	wdir[40];
	int	wpost;
	int	wbody;

	/* ssh and git: smart http made from a session */
	int	proto;
	int	service;
	char	*key;
	Sess	*s;
	char	*ctype;
	char	*rbuf;	/* response not yet read */
	int	nrbuf;
	int	roff;
	int	last;	/* the response ends with rbuf */
	int	toeof;	/* the response ends when the remote hangs up */
	int	clean;	/* the session may serve another request */
	int	round;	/* a v0 fetch request: see endround */
	int	nak;	/* the response ends with NAK */
	char	tail[9];	/* the end of the request */
	int	ntail;
	char	*err;
};

extern char	*webmtpt;
extern char	*sshcmd;
extern int	debug;
