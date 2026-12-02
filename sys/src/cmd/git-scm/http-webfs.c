/*
 * HTTP for git-remote-http on Plan 9's webfs(4).
 *
 * A request is a webfs client: open /mnt/web/clone, write the url,
 * method and headers to its ctl file, then write the request body to
 * postbody and read the response from body.  A failed request shows
 * as an error opening or reading body, with the status line ("404 Not
 * Found") or, for an authentication webfs could not answer from
 * factotum, factotum's "no key matches" as the error string.
 */
#define USE_THE_REPOSITORY_VARIABLE

#include "git-compat-util.h"
#include "http-webfs.h"
#include "config.h"
#include "credential.h"
#include "date.h"
#include "gettext.h"
#include "hex.h"
#include "object-file.h"
#include "pkt-line.h"
#include "refs.h"
#include "remote.h"
#include "string-list.h"
#include "transport.h"
#include "strbuf.h"
#include "path.h"
#include "url.h"
#include "urlmatch.h"
#include "version.h"

/* APE's raw system call: swaps buf with the process error string */
extern int _ERRSTR(char *buf, unsigned int n);

#define WEBFS "/mnt/web"
#define GITWIRE "/mnt/gitwire"
#define ERRSIZE 256

enum http_follow_config http_follow_config = HTTP_FOLLOW_INITIAL;
int http_is_verbose;
ssize_t http_post_buffer = 16 * LARGE_PACKET_MAX;
struct credential http_auth = CREDENTIAL_INIT;

/* where requests go: webfs(4), or gitwire(4) for other transports */
static const char *webfs = WEBFS;
char http_errorstr[ERRSIZE];

static char *user_agent;
static struct string_list extra_http_headers = STRING_LIST_INIT_DUP;
static char *cached_accept_language;
/* http.proactiveAuth: send a credential before being asked */
enum { PROACTIVE_NONE, PROACTIVE_AUTO, PROACTIVE_BASIC };
static int proactive_auth;
static long retry_after_default;
static long max_retries;
static long max_retry_time = 300;
static long retry_after = -1;	/* of the last 429, -1 without one */

struct webfs {
	int ctl;
	char dir[64];
};

struct http_post {
	struct webfs w;
	int post;
	int body;
};

static int http_options(const char *var, const char *value,
			const struct config_context *ctx, void *data)
{
	if (!strcmp("http.postbuffer", var)) {
		http_post_buffer = git_config_ssize_t(var, value, ctx->kvi);
		if (http_post_buffer < LARGE_PACKET_MAX)
			http_post_buffer = LARGE_PACKET_MAX;
		return 0;
	}
	if (!strcmp("http.useragent", var))
		return git_config_string(&user_agent, var, value);
	if (!strcmp("http.extraheader", var)) {
		if (!value)
			return config_error_nonbool(var);
		if (!*value)
			string_list_clear(&extra_http_headers, 0);
		else
			string_list_append(&extra_http_headers, value);
		return 0;
	}
	if (!strcmp("http.followredirects", var)) {
		if (value && !strcmp(value, "initial"))
			http_follow_config = HTTP_FOLLOW_INITIAL;
		else if (git_config_bool(var, value))
			http_follow_config = HTTP_FOLLOW_ALWAYS;
		else
			http_follow_config = HTTP_FOLLOW_NONE;
		return 0;
	}
	if (!strcmp("http.retryafter", var)) {
		retry_after_default = git_config_int(var, value, ctx->kvi);
		return 0;
	}
	if (!strcmp("http.maxretries", var)) {
		max_retries = git_config_int(var, value, ctx->kvi);
		return 0;
	}
	if (!strcmp("http.maxretrytime", var)) {
		max_retry_time = git_config_int(var, value, ctx->kvi);
		return 0;
	}
	if (!strcmp("http.proactiveauth", var)) {
		if (!value)
			return config_error_nonbool(var);
		if (!strcmp(value, "auto"))
			proactive_auth = PROACTIVE_AUTO;
		else if (!strcmp(value, "basic"))
			proactive_auth = PROACTIVE_BASIC;
		else if (!strcmp(value, "none"))
			proactive_auth = PROACTIVE_NONE;
		else
			warning(_("Unknown value for http.proactiveauth"));
		return 0;
	}
	return git_default_config(var, value, ctx, data);
}

static void set_long_from_env(long *var, const char *envname)
{
	const char *val = getenv(envname);
	char *endp;
	long tmp;

	if (!val)
		return;
	errno = 0;
	tmp = strtol(val, &endp, 10);
	if (errno)
		warning_errno(_("failed to parse %s"), envname);
	else if (*endp || endp == val)
		warning(_("failed to parse %s"), envname);
	else
		*var = tmp;
}

void http_init(struct remote *remote UNUSED, const char *url,
	       int proactive UNUSED)
{
	struct urlmatch_config config = URLMATCH_CONFIG_INIT;
	char *normalized_url, *env;

	config.section = "http";
	config.key = NULL;
	config.collect_fn = http_options;
	config.cascade_fn = git_default_config;
	config.cb = NULL;

	http_is_verbose = 0;
	/* http.<url>.* matches only http urls */
	if (http_url(url)) {
		normalized_url = url_normalize(url, &config.url);
		repo_config(the_repository, urlmatch_config_entry, &config);
		free(normalized_url);
	} else
		repo_config(the_repository, http_options, NULL);
	string_list_clear(&config.vars, 1);

	set_long_from_env(&retry_after_default, "GIT_HTTP_RETRY_AFTER");
	set_long_from_env(&max_retries, "GIT_HTTP_MAX_RETRIES");
	set_long_from_env(&max_retry_time, "GIT_HTTP_MAX_RETRY_TIME");

	env = getenv("GIT_HTTP_USER_AGENT");
	if (env) {
		free(user_agent);
		user_agent = xstrdup(env);
	}
	/* ssh and git have no credentials of ours */
	if (http_url(url))
		credential_from_url(&http_auth, url);

	if (!http_url(url) || git_env_bool("GIT_TEST_GITWIRE", 0))
		webfs = GITWIRE;
	if (access(mkpath("%s/clone", webfs), F_OK))
		die(_("%s is not mounted on %s"),
		    webfs == WEBFS ? "webfs" : "gitwire", webfs);
}

void http_cleanup(void)
{
	string_list_clear(&extra_http_headers, 0);
	FREE_AND_NULL(cached_accept_language);
	FREE_AND_NULL(user_agent);
}

void http_reauth_prepare(int all_capabilities)
{
	credential_fill(the_repository, &http_auth, all_capabilities);
}

static void base64(struct strbuf *out, const char *s, size_t n)
{
	static const char tab[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const unsigned char *p = (const unsigned char *)s;
	unsigned long v;

	for (; n >= 3; n -= 3, p += 3) {
		v = p[0] << 16 | p[1] << 8 | p[2];
		strbuf_addch(out, tab[v >> 18 & 63]);
		strbuf_addch(out, tab[v >> 12 & 63]);
		strbuf_addch(out, tab[v >> 6 & 63]);
		strbuf_addch(out, tab[v & 63]);
	}
	if (n) {
		v = p[0] << 16;
		if (n == 2)
			v |= p[1] << 8;
		strbuf_addch(out, tab[v >> 18 & 63]);
		strbuf_addch(out, tab[v >> 12 & 63]);
		strbuf_addch(out, n == 2 ? tab[v >> 6 & 63] : '=');
		strbuf_addch(out, '=');
	}
}

/*
 * The Authorization header for the credential we hold, if any.
 * Without one webfs answers a 401 from factotum.
 */
static int auth_header(struct strbuf *h)
{
	struct strbuf up = STRBUF_INIT;

	if (http_auth.authtype && http_auth.credential) {
		strbuf_addf(h, "Authorization: %s %s",
			    http_auth.authtype, http_auth.credential);
		return 1;
	}
	if (!http_auth.username || !http_auth.password)
		return 0;
	strbuf_addf(&up, "%s:%s", http_auth.username, http_auth.password);
	strbuf_addstr(h, "Authorization: Basic ");
	base64(h, up.buf, up.len);
	strbuf_release(&up);
	return 1;
}

/* The url without any user:password@, which we send as a header. */
int http_url(const char *url)
{
	return url && (istarts_with(url, "http://") || istarts_with(url, "https://"));
}

static char *strip_userinfo(const char *url)
{
	const char *host, *at, *end;
	struct strbuf b = STRBUF_INIT;

	host = strstr(url, "://");
	if (!host)
		return xstrdup(url);
	host += 3;
	end = host + strcspn(host, "/?#");
	at = memchr(host, '@', end - host);
	if (!at)
		return xstrdup(url);
	while (at + 1 < end && memchr(at + 1, '@', end - at - 1))
		at = memchr(at + 1, '@', end - at - 1);
	strbuf_add(&b, url, host - url);
	strbuf_addstr(&b, at + 1);
	return strbuf_detach(&b, NULL);
}

static int ctlmsg(struct webfs *w, const char *fmt, const char *arg)
{
	struct strbuf b = STRBUF_INIT;
	int ret;

	strbuf_addf(&b, fmt, arg);
	ret = write_in_full(w->ctl, b.buf, b.len) < 0 ? -1 : 0;
	if (ret)
		error_errno(_("webfs: %s"), b.buf);
	strbuf_release(&b);
	return ret;
}

static int addheaders(struct webfs *w, const struct string_list *l)
{
	const struct string_list_item *item;

	if (!l)
		return 0;
	for_each_string_list_item(item, l)
		if (ctlmsg(w, "headers %s", item->string) < 0)
			return -1;
	return 0;
}

/* Set up a request on a new webfs client. */
/* the ssh gitwire(4) is to run, chosen as connect.c chooses it */
static char *upload_pack, *receive_pack;

void http_set_service_path(const char *service, const char *path)
{
	char **p = !strcmp(service, "git-receive-pack") ? &receive_pack :
		&upload_pack;

	free(*p);
	*p = xstrdup(path);
}

/* the program for the service of url, if not the usual */
static const char *service_path(const char *url)
{
	if (ends_with(url, "/git-receive-pack") ||
	    ends_with(url, "?service=git-receive-pack"))
		return receive_pack;
	if (ends_with(url, "/git-upload-pack") ||
	    ends_with(url, "?service=git-upload-pack"))
		return upload_pack;
	return NULL;
}

static int ssh_command(struct webfs *w)
{
	const char *ssh;

	if ((ssh = getenv("GIT_SSH_COMMAND")) ||
	    !repo_config_get_string_tmp(the_repository, "core.sshcommand", &ssh))
		return ctlmsg(w, "sshcommand %s", ssh);
	if ((ssh = getenv("GIT_SSH")))
		return ctlmsg(w, "ssh %s", ssh);
	return 0;
}

static int webfs_open(struct webfs *w, const char *method, const char *url,
		      const struct string_list *headers)
{
	struct strbuf h = STRBUF_INIT;
	char buf[32], *u;
	const char *vhost, *path;
	ssize_t n;
	int ret = -1;

	w->ctl = open(mkpath("%s/clone", webfs), O_RDWR);
	if (w->ctl < 0)
		return error_errno(_("cannot open %s/clone"), webfs);
	n = read(w->ctl, buf, sizeof(buf) - 1);
	if (n <= 0) {
		error_errno(_("cannot read %s/clone"), webfs);
		goto out;
	}
	buf[n] = 0;
	xsnprintf(w->dir, sizeof(w->dir), "%s/%d", webfs, atoi(buf));

	/* ssh takes the user from the url; http from the credential */
	if (http_url(url))
		u = strip_userinfo(url);
	else
		u = xstrdup(url);
	ret = ctlmsg(w, "url %s", u);
	free(u);
	if (ret < 0)
		goto out;
	ret = -1;
	if (ctlmsg(w, "useragent %s", user_agent ? user_agent : git_user_agent()) < 0)
		goto out;
	if (method && ctlmsg(w, "request %s", method) < 0)
		goto out;
	if (!http_url(url) && ssh_command(w) < 0)
		goto out;
	if (!http_url(url) && (path = service_path(url)) &&
	    ctlmsg(w, "servpath %s", path) < 0)
		goto out;
	if (starts_with(url, "git://") &&
	    (vhost = getenv("GIT_OVERRIDE_VIRTUAL_HOST")) &&
	    ctlmsg(w, "virtualhost %s", vhost) < 0)
		goto out;
	if (addheaders(w, &extra_http_headers) < 0 || addheaders(w, headers) < 0)
		goto out;
	if (auth_header(&h) && ctlmsg(w, "headers %s", h.buf) < 0)
		goto out;
	ret = 0;
out:
	if (ret < 0) {
		close(w->ctl);
		w->ctl = -1;
	}
	strbuf_release(&h);
	return ret;
}

static void webfs_close(struct webfs *w)
{
	if (w->ctl >= 0)
		close(w->ctl);
	w->ctl = -1;
}

static int webfs_file(struct webfs *w, const char *name, int mode)
{
	char path[128];

	xsnprintf(path, sizeof(path), "%s/%s", w->dir, name);
	return open(path, mode);
}

/* Read a small webfs file such as contenttype into b. */
static int webfs_read(struct webfs *w, const char *name, struct strbuf *b)
{
	int fd, ret;

	strbuf_reset(b);
	fd = webfs_file(w, name, O_RDONLY);
	if (fd < 0)
		return -1;
	ret = strbuf_read(b, fd, 0) < 0 ? -1 : 0;
	close(fd);
	strbuf_trim_trailing_newline(b);
	return ret;
}

/*
 * The WWW-Authenticate headers of a 401, for the credential helpers;
 * webfs gives a repeated header a line each.
 */
static void challenges(struct webfs *w)
{
	struct strbuf b = STRBUF_INIT;
	struct strbuf **l, **p;

	strvec_clear(&http_auth.wwwauth_headers);
	if (webfs_read(w, "wwwauthenticate", &b) < 0) {
		strbuf_release(&b);
		return;
	}
	l = strbuf_split(&b, '\n');
	for (p = l; *p; p++) {
		strbuf_trim(*p);
		if ((*p)->len)
			strvec_push(&http_auth.wwwauth_headers, (*p)->buf);
	}
	strbuf_list_free(l);
	strbuf_release(&b);
}

/* Retry-After of a 429, in seconds or as a date; -1 without one */
static long retry_delay(struct webfs *w)
{
	struct strbuf b = STRBUF_INIT;
	timestamp_t t;
	char *end;
	long d = -1;
	int off;

	if (webfs_read(w, "retryafter", &b) < 0 || !b.len)
		goto out;
	strbuf_trim(&b);
	d = strtol(b.buf, &end, 10);
	if (end != b.buf && !*end) {
		if (d < 0)
			d = -1;
	} else if (!parse_date_basic(b.buf, &t, &off))
		d = (time_t)t > time(NULL) ? (long)((time_t)t - time(NULL)) : 0;
	else
		d = -1;
out:
	strbuf_release(&b);
	return d;
}

/*
 * Turn the error of the request that just failed into an http status
 * and one of the HTTP_* results, settling the credential as curl's
 * http.c does.
 */
static int webfs_failed(struct webfs *w, long *code)
{
	char err[ERRSIZE];
	long c = 0;

	char *p, *q;

	err[0] = 0;
	_ERRSTR(err, sizeof(err));
	err[sizeof(err) - 1] = 0;
	/* the kernel appends the name of the file: drop it */
	p = strstr(err, ": '");
	if (p && starts_with(p + 3, webfs) && p[3 + strlen(webfs)] == '/')
		*p = 0;
	if (isdigit(err[0]))
		c = strtol(err, &p, 10);
	/* webfs reports a failure to connect as "0 No status <reason>" */
	if (!c && skip_prefix(err, "0 No status ", (const char **)&q))
		memmove(err, q, strlen(q) + 1);
	else if ((strstr(err, "no key matches") && strstr(err, "proto=pass")) ||
		 !strcmp(err, "authentification failed"))
		c = 401;	/* webfs could not answer the challenges */
	if (code)
		*code = c;

	if (c)
		xsnprintf(http_errorstr, sizeof(http_errorstr),
			  "The requested URL returned error: %ld", c);
	else if (skip_prefix(err, "bad url scheme: ", (const char **)&q))
		xsnprintf(http_errorstr, sizeof(http_errorstr),
			  "Protocol \"%s\" not supported or disabled", q);
	else
		strlcpy(http_errorstr, err, sizeof(http_errorstr));

	switch (c) {
	case 0:
		return HTTP_START_FAILED;
	case 401:
		challenges(w);
		if ((http_auth.username && http_auth.password) ||
		    (http_auth.authtype && http_auth.credential)) {
			if (http_auth.multistage) {
				credential_clear_secrets(&http_auth);
				return HTTP_REAUTH;
			}
			credential_reject(the_repository, &http_auth);
			return HTTP_NOAUTH;
		}
		return HTTP_REAUTH;
	case 404:
	case 410:
		return HTTP_MISSING_TARGET;
	case 429:
		retry_after = retry_delay(w);
		return HTTP_RATE_LIMITED;
	}
	return HTTP_ERROR;
}

static void approve(void)
{
	if ((http_auth.username && http_auth.password) ||
	    (http_auth.authtype && http_auth.credential))
		credential_approve(the_repository, &http_auth);
}

/*
 * Extract a normalized version of the content type, with any
 * spaces suppressed, all letters lowercased, and no trailing ";"
 * or parameters; store any charset parameter in charset.
 */
static void extract_content_type(struct strbuf *raw, struct strbuf *type,
				 struct strbuf *charset)
{
	const char *p, *v;

	strbuf_reset(type);
	for (p = raw->buf; *p; p++) {
		if (isspace(*p))
			continue;
		if (*p == ';') {
			p++;
			break;
		}
		strbuf_addch(type, tolower(*p));
	}
	if (!charset)
		return;
	strbuf_reset(charset);
	while (*p) {
		while (isspace(*p) || *p == ';')
			p++;
		if (!strncasecmp(p, "charset=", 8)) {
			for (v = p + 8; *v && !isspace(*v) && *v != ';'; v++)
				strbuf_addch(charset, *v);
			return;
		}
		while (*p && !isspace(*p))
			p++;
	}
	if (!charset->len && starts_with(type->buf, "text/"))
		strbuf_addstr(charset, "ISO-8859-1");
}

/* http_request() targets */
#define HTTP_REQUEST_STRBUF	0
#define HTTP_REQUEST_FILE	1

static int copy_body(int fd, void *result, int target)
{
	char buf[8192];
	ssize_t n;

	while ((n = xread(fd, buf, sizeof(buf))) > 0) {
		if (target == HTTP_REQUEST_STRBUF)
			strbuf_add(result, buf, n);
		else if (fwrite(buf, 1, n, result) != n)
			return error_errno(_("unable to write to a file"));
	}
	return n < 0 ? -1 : 0;
}

/*
 * webfs follows redirects itself; refuse the result of one to a
 * protocol that may only be used at the user's request.
 */
static int redirect_allowed(struct webfs *w, const char *url)
{
	struct strbuf u = STRBUF_INIT;
	char *a = NULL, *b = NULL, *s;
	const char *p;
	int ok = 1;

	if (webfs_read(w, "parsed/url", &u) < 0 || !u.len ||
	    !(p = strstr(u.buf, "://")))
		goto out;
	/* compare the urls as webfs would have them */
	s = strip_userinfo(url);
	a = url_normalize(s, NULL);
	free(s);
	b = url_normalize(u.buf, NULL);
	if (a && b && !strcmp(a, b))
		goto out;
	strbuf_setlen(&u, p - u.buf);
	if (!is_transport_allowed(u.buf, 0)) {
		xsnprintf(http_errorstr, sizeof(http_errorstr),
			  "Protocol \"%s\" not supported or disabled", u.buf);
		ok = 0;
	}
out:
	free(a);
	free(b);
	strbuf_release(&u);
	return ok;
}

static int http_request(const char *url, void *result, int target,
			struct http_get_options *options)
{
	struct string_list headers = STRING_LIST_INIT_DUP;
	struct strbuf raw = STRBUF_INIT;
	const char *lang;
	struct webfs w;
	int fd, ret;
	long code;

	lang = http_get_accept_language_header();
	if (lang)
		string_list_append(&headers, lang);
	if (options->no_cache)
		string_list_append(&headers, "Pragma: no-cache");
	if (options->extra_headers) {
		const struct string_list_item *item;
		for_each_string_list_item(item, options->extra_headers)
			string_list_append(&headers, item->string);
	}
	ret = webfs_open(&w, NULL, url, &headers);
	string_list_clear(&headers, 0);
	if (ret < 0)
		return HTTP_START_FAILED;

	fd = webfs_file(&w, "body", O_RDONLY);
	if (fd < 0) {
		ret = webfs_failed(&w, &code);
		/* the error page, for the caller to show */
		fd = webfs_file(&w, "errorbody", O_RDONLY);
		if (fd >= 0 && result)
			copy_body(fd, result, target);
	} else if (!redirect_allowed(&w, url)) {
		ret = HTTP_ERROR;
	} else {
		if (options->content_type) {
			if (webfs_read(&w, "contenttype", &raw) < 0)
				strbuf_reset(&raw);
			extract_content_type(&raw, options->content_type,
					     options->charset);
		}
		/* after a redirect webfs has the url it ended up at */
		if (options->effective_url &&
		    (webfs_read(&w, "parsed/url", options->effective_url) < 0 ||
		     !options->effective_url->len)) {
			strbuf_reset(options->effective_url);
			strbuf_addstr(options->effective_url, url);
		}
		ret = HTTP_OK;
		if (result && copy_body(fd, result, target) < 0) {
			ret = webfs_failed(&w, &code);
			if (ret == HTTP_START_FAILED)
				ret = HTTP_ERROR;
		} else
			approve();
	}
	if (fd >= 0)
		close(fd);

	if (options->effective_url && ret != HTTP_OK &&
	    (webfs_read(&w, "parsed/url", options->effective_url) < 0 ||
	     !options->effective_url->len)) {
		strbuf_reset(options->effective_url);
		strbuf_addstr(options->effective_url, url);
	}

	strbuf_release(&raw);
	webfs_close(&w);
	return ret;
}

/*
 * Update the "base" url to a more appropriate value, as deduced by
 * redirects seen when requesting a URL starting with "url"; see
 * http.c.
 */
static int update_url_from_redirect(struct strbuf *base, const char *asked,
				    const struct strbuf *got)
{
	const char *tail;
	size_t new_len;
	char *stripped;
	int same;

	stripped = strip_userinfo(asked);
	same = !strcmp(stripped, got->buf) || !strcmp(asked, got->buf);
	free(stripped);
	if (same)
		return 0;

	if (!skip_prefix(asked, base->buf, &tail))
		BUG("update_url_from_redirect: %s is not a superset of %s",
		    asked, base->buf);

	new_len = got->len;
	if (!strip_suffix_mem(got->buf, &new_len, tail))
		die(_("unable to update url base from redirection:\n"
		      "  asked for: %s\n"
		      "   redirect: %s"),
		    asked, got->buf);

	strbuf_reset(base);
	strbuf_add(base, got->buf, new_len);
	return 1;
}

static int reset_result(void *result, int target)
{
	if (target == HTTP_REQUEST_STRBUF) {
		strbuf_reset(result);
		return 0;
	}
	if (fflush(result))
		return error_errno("unable to flush a file");
	rewind(result);
	if (ftruncate(fileno((FILE *)result), 0) < 0)
		return error_errno("unable to truncate a file");
	return 0;
}

static int http_request_recoverable(const char *url, void *result, int target,
				    struct http_get_options *options)
{
	static struct http_get_options empty_opts;
	int i = 3, ret, retries = max_retries;
	long delay;

	if (!options)
		options = &empty_opts;

	if (proactive_auth != PROACTIVE_NONE &&
	    (!http_auth.username || !*http_auth.username) &&
	    (!http_auth.credential || !*http_auth.credential)) {
		if (proactive_auth == PROACTIVE_BASIC)
			strvec_push(&http_auth.wwwauth_headers, "Basic");
		credential_fill(the_repository, &http_auth, 1);
	}

	retry_after = -1;
	ret = http_request(url, result, target, options);
	options->retry_after = retry_after;
	if (ret != HTTP_OK && ret != HTTP_REAUTH && ret != HTTP_RATE_LIMITED)
		return ret;
	if (ret == HTTP_RATE_LIMITED && !max_retries)
		return HTTP_ERROR;

	if (options->effective_url && options->base_url) {
		if (update_url_from_redirect(options->base_url,
					     url, options->effective_url)) {
			credential_from_url(&http_auth, options->base_url->buf);
			url = options->effective_url->buf;
		}
	}

	while ((ret == HTTP_REAUTH && --i) ||
	       (ret == HTTP_RATE_LIMITED && --retries)) {
		if (reset_result(result, target) < 0)
			return HTTP_START_FAILED;
		if (ret == HTTP_RATE_LIMITED) {
			delay = options->retry_after;
			if (delay > max_retry_time) {
				error(_("response requested a delay greater than http.maxRetryTime (%ld > %ld seconds)"),
				      delay, max_retry_time);
				return HTTP_ERROR;
			}
			if (delay < 0 && retry_after_default > max_retry_time) {
				error(_("configured http.retryAfter exceeds http.maxRetryTime (%ld > %ld seconds)"),
				      retry_after_default, max_retry_time);
				return HTTP_ERROR;
			}
			if (delay < 0)
				delay = retry_after_default;
			if (delay > 0) {
				warning(_("rate limited, waiting %ld seconds before retry"), delay);
				sleep(delay);
			}
		} else
			http_reauth_prepare(1);
		retry_after = -1;
		ret = http_request(url, result, target, options);
		options->retry_after = retry_after;
	}
	return ret;
}

int http_get_strbuf(const char *url, struct strbuf *result,
		    struct http_get_options *options)
{
	return http_request_recoverable(url, result, HTTP_REQUEST_STRBUF, options);
}

int http_get_fp(const char *url, FILE *f)
{
	int ret;

	ret = http_request_recoverable(url, f, HTTP_REQUEST_FILE, NULL);
	if (fflush(f))
		ret = HTTP_ERROR;
	return ret;
}

int http_get_file(const char *url, const char *filename,
		  struct http_get_options *options)
{
	struct strbuf tmpfile = STRBUF_INIT;
	FILE *result;
	int ret;

	strbuf_addf(&tmpfile, "%s.temp", filename);
	result = fopen(tmpfile.buf, "w");
	if (!result) {
		error("Unable to open local file %s", tmpfile.buf);
		ret = HTTP_ERROR;
		goto cleanup;
	}
	ret = http_request_recoverable(url, result, HTTP_REQUEST_FILE, options);
	fclose(result);
	if (ret == HTTP_OK &&
	    finalize_object_file(the_repository, tmpfile.buf, filename))
		ret = HTTP_ERROR;
cleanup:
	strbuf_release(&tmpfile);
	return ret;
}

static char *quote_ref_url(const char *base, const char *ref)
{
	struct strbuf buf = STRBUF_INIT;
	const char *cp;

	end_url_with_slash(&buf, base);
	for (cp = ref; *cp; cp++)
		if (isalnum(*cp) || *cp == '/' || *cp == '-' || *cp == '.')
			strbuf_addch(&buf, *cp);
		else
			strbuf_addf(&buf, "%%%02x", (unsigned char)*cp);
	return strbuf_detach(&buf, NULL);
}

int http_fetch_ref(const char *base, struct ref *ref)
{
	struct http_get_options options = { 0 };
	struct strbuf buffer = STRBUF_INIT;
	char *url;
	int ret = -1;

	options.no_cache = 1;
	url = quote_ref_url(base, ref->name);
	if (http_get_strbuf(url, &buffer, &options) == HTTP_OK) {
		strbuf_rtrim(&buffer);
		if (buffer.len == the_hash_algo->hexsz)
			ret = get_oid_hex(buffer.buf, &ref->old_oid);
		else if (starts_with(buffer.buf, "ref: ")) {
			ref->symref = xstrdup(buffer.buf + 5);
			ret = 0;
		}
	}
	strbuf_release(&buffer);
	free(url);
	return ret;
}

struct http_post *http_post_start(const char *url,
				  const struct string_list *headers)
{
	struct http_post *p = xcalloc(1, sizeof(*p));

	p->post = p->body = -1;
	if (webfs_open(&p->w, "POST", url, headers) < 0)
		goto fail;
	p->post = webfs_file(&p->w, "postbody", O_WRONLY);
	if (p->post < 0) {
		webfs_failed(&p->w, NULL);
		error(_("cannot post to '%s': %s"), url, http_errorstr);
		goto fail;
	}
	return p;
fail:
	http_post_end(p);
	return NULL;
}

int http_post_write(struct http_post *p, const char *buf, size_t len)
{
	if (write_in_full(p->post, buf, len) < 0) {
		webfs_failed(&p->w, NULL);
		return error(_("RPC failed; %s"), http_errorstr);
	}
	return 0;
}

int http_post_response(struct http_post *p)
{
	int ret;

	ret = close(p->post);
	p->post = -1;
	if (ret < 0)
		return webfs_failed(&p->w, NULL);
	p->body = webfs_file(&p->w, "body", O_RDONLY);
	if (p->body < 0)
		return webfs_failed(&p->w, NULL);
	approve();
	return HTTP_OK;
}

ssize_t http_post_read(struct http_post *p, char *buf, size_t len)
{
	ssize_t n;

	n = xread(p->body, buf, len);
	if (n < 0) {
		webfs_failed(&p->w, NULL);
		error(_("RPC failed; %s"), http_errorstr);
	}
	return n;
}

void http_post_end(struct http_post *p)
{
	if (!p)
		return;
	if (p->post >= 0)
		close(p->post);
	if (p->body >= 0)
		close(p->body);
	webfs_close(&p->w);
	free(p);
}

static void write_accept_language(struct strbuf *buf)
{
	/*
	 * At most 1000 tags, q-values with up to three decimal places
	 * and a header no longer than 4000 bytes, as in http.c.
	 */
	const int MAX_DECIMAL_PLACES = 3;
	const int MAX_LANGUAGE_TAGS = 1000;
	const int MAX_ACCEPT_LANGUAGE_HEADER_SIZE = 4000;
	char **language_tags = NULL;
	int num_langs = 0;
	const char *s = get_preferred_languages();
	int i;
	struct strbuf tag = STRBUF_INIT;

	if (!s)
		return;

	do {
		for (; *s && (isalnum(*s) || *s == '_'); s++)
			strbuf_addch(&tag, *s == '_' ? '-' : *s);
		while (*s && *s != ':')
			s++;
		if (tag.len) {
			num_langs++;
			REALLOC_ARRAY(language_tags, num_langs);
			language_tags[num_langs - 1] = strbuf_detach(&tag, NULL);
			if (num_langs >= MAX_LANGUAGE_TAGS - 1)
				break;
		}
	} while (*s++);

	if (num_langs) {
		int last_buf_len = 0;
		int max_q;
		int decimal_places;
		char q_format[32];

		REALLOC_ARRAY(language_tags, num_langs + 1);
		language_tags[num_langs++] = xstrdup("*");

		for (max_q = 1, decimal_places = 0;
		     max_q < num_langs && decimal_places <= MAX_DECIMAL_PLACES;
		     decimal_places++, max_q *= 10)
			;

		xsnprintf(q_format, sizeof(q_format), ";q=0.%%0%dd", decimal_places);

		strbuf_addstr(buf, "Accept-Language: ");
		for (i = 0; i < num_langs; i++) {
			if (i > 0)
				strbuf_addstr(buf, ", ");
			strbuf_addstr(buf, language_tags[i]);
			if (i > 0)
				strbuf_addf(buf, q_format, max_q - i);
			if (buf->len > MAX_ACCEPT_LANGUAGE_HEADER_SIZE) {
				strbuf_remove(buf, last_buf_len, buf->len - last_buf_len);
				break;
			}
			last_buf_len = buf->len;
		}
	}

	for (i = 0; i < num_langs; i++)
		free(language_tags[i]);
	free(language_tags);
}

const char *http_get_accept_language_header(void)
{
	if (!cached_accept_language) {
		struct strbuf buf = STRBUF_INIT;
		write_accept_language(&buf);
		if (buf.len > 0)
			cached_accept_language = strbuf_detach(&buf, NULL);
	}
	return cached_accept_language;
}
