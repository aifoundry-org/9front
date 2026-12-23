#ifndef HTTP_WEBFS_H
#define HTTP_WEBFS_H

/*
 * The part of the http.h interface that git-remote-http needs,
 * implemented on Plan 9's webfs(4) instead of libcurl.  webfs does
 * TLS, redirects, proxies and HTTP authentication (through
 * factotum) itself; this layer adds git's configuration,
 * credentials and error reporting.
 */

struct remote;
struct ref;
struct strbuf;
struct string_list;

enum http_follow_config {
	HTTP_FOLLOW_NONE,
	HTTP_FOLLOW_ALWAYS,
	HTTP_FOLLOW_INITIAL
};
extern enum http_follow_config http_follow_config;

extern int http_is_verbose;
extern ssize_t http_post_buffer;
extern struct credential http_auth;

/* Error text of the last failed request. */
extern char http_errorstr[];

struct http_get_options {
	unsigned no_cache:1,
		 initial_request:1;
	struct strbuf *content_type;
	struct strbuf *charset;
	struct strbuf *effective_url;
	struct strbuf *base_url;
	struct string_list *extra_headers;
	long retry_after;
};

#define HTTP_OK			0
#define HTTP_MISSING_TARGET	1
#define HTTP_ERROR		2
#define HTTP_START_FAILED	3
#define HTTP_REAUTH	4
#define HTTP_NOAUTH	5
#define HTTP_NOMATCHPUBLICKEY	6
#define HTTP_RATE_LIMITED	7

void http_init(struct remote *remote, const char *url, int proactive_auth);
void http_cleanup(void);
void http_reauth_prepare(int all_capabilities);

int http_get_strbuf(const char *url, struct strbuf *result,
		    struct http_get_options *options);
/* Get url into the open file f, as http_get_file does into a new one. */
int http_get_fp(const char *url, FILE *f);
int http_get_file(const char *url, const char *filename,
		  struct http_get_options *options);
int http_fetch_ref(const char *base, struct ref *ref);

const char *http_get_accept_language_header(void);

/*
 * Whether url is http or https.  Other urls (ssh, git) go through
 * gitwire(4), which offers them as smart http.
 */
int http_url(const char *url);

/* the program ssh and git urls run for service */
void http_set_service_path(const char *service, const char *path);

/*
 * A POST whose body is written in pieces and whose response is then
 * read back:
 *
 *	p = http_post_start(url, headers);
 *	http_post_write(p, buf, len); ...
 *	ret = http_post_response(p);	-- HTTP_OK or an error code
 *	while ((n = http_post_read(p, buf, sizeof(buf))) > 0) ...
 *	http_post_end(p);
 *
 * Authentication headers from http_auth are added by http_post_start.
 */
struct http_post;
struct http_post *http_post_start(const char *url,
				  const struct string_list *headers);
int http_post_write(struct http_post *p, const char *buf, size_t len);
int http_post_response(struct http_post *p);
ssize_t http_post_read(struct http_post *p, char *buf, size_t len);
void http_post_end(struct http_post *p);

#endif /* HTTP_WEBFS_H */
