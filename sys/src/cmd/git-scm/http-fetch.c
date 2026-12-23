#define USE_THE_REPOSITORY_VARIABLE

#include "git-compat-util.h"
#include "config.h"
#include "environment.h"
#include "gettext.h"
#include "hex.h"
#include "http-webfs.h"
#include "packfile.h"
#include "run-command.h"
#include "setup.h"
#include "strvec.h"
#include "url.h"
#include "urlmatch.h"
#include "trace2.h"

static const char http_fetch_usage[] = "git http-fetch "
"[-c] [-t] [-a] [-v] [--recover] [-w ref] [--stdin | --packfile=hash | commit-id] url";

/* Only packfile URIs: webfs(4) gets the pack, index-pack takes it in. */
static void fetch_single_packfile(struct object_id *packfile_hash,
				  const char *url,
				  const char **index_pack_args)
{
	struct child_process ip = CHILD_PROCESS_INIT;
	struct strbuf tmpfile = STRBUF_INIT;
	struct url_info ui;
	FILE *f;
	char *nurl;
	int fd, ret;

	http_init(NULL, url, 0);

	odb_pack_name(the_repository, &tmpfile, packfile_hash->hash, "pack");
	strbuf_addstr(&tmpfile, ".temp");
	f = fopen(tmpfile.buf, "w+");
	if (!f)
		die_errno("unable to open local file %s for pack", tmpfile.buf);
	if (http_get_fp(url, f) != HTTP_OK) {
		fclose(f);
		unlink(tmpfile.buf);
		nurl = url_normalize(url, &ui);
		if (!nurl || !git_env_bool("GIT_TRACE_REDACT", 1))
			die("unable to get pack file '%s'\n%s", url,
			    http_errorstr);
		die("failed to get '%.*s' url from '%.*s' "
		    "(full URL redacted due to GIT_TRACE_REDACT setting)\n%s",
		    (int)ui.scheme_len, ui.url,
		    (int)ui.host_len, &ui.url[ui.host_off], http_errorstr);
	}

	fd = xdup(fileno(f));
	fclose(f);
	if (lseek(fd, 0, SEEK_SET) < 0)
		die_errno("unable to seek local file %s for pack", tmpfile.buf);
	ip.git_cmd = 1;
	ip.in = fd;
	ip.out = 0;
	strvec_pushv(&ip.args, index_pack_args);
	ret = run_command(&ip);
	unlink(tmpfile.buf);
	if (ret)
		die("index-pack of the pack from %s failed", url);
	strbuf_release(&tmpfile);
	http_cleanup();
}

int cmd_main(int argc, const char **argv)
{
	int commits_on_stdin = 0;
	int commits;
	const char **write_ref = NULL;
	char **commit_id;
	int arg = 1;
	int get_verbosely = 0;
	int get_recover = 0;
	int packfile = 0;
	int nongit;
	struct object_id packfile_hash;
	struct strvec index_pack_args = STRVEC_INIT;
	int ret;

	setup_git_directory_gently(the_repository, &nongit);

	while (arg < argc && argv[arg][0] == '-') {
		const char *p;

		if (argv[arg][1] == 't') {
		} else if (argv[arg][1] == 'c') {
		} else if (argv[arg][1] == 'a') {
		} else if (argv[arg][1] == 'v') {
			get_verbosely = 1;
		} else if (argv[arg][1] == 'w') {
			write_ref = &argv[arg + 1];
			arg++;
		} else if (argv[arg][1] == 'h') {
			usage(http_fetch_usage);
		} else if (!strcmp(argv[arg], "--recover")) {
			get_recover = 1;
		} else if (!strcmp(argv[arg], "--stdin")) {
			commits_on_stdin = 1;
		} else if (skip_prefix(argv[arg], "--packfile=", &p)) {
			const char *end;

			if (nongit)
				die(_("not a git repository"));

			packfile = 1;
			if (parse_oid_hex_algop(p, &packfile_hash, &end,
						the_repository->hash_algo) || *end)
				die(_("argument to --packfile must be a valid hash (got '%s')"), p);
		} else if (skip_prefix(argv[arg], "--index-pack-arg=", &p)) {
			strvec_push(&index_pack_args, p);
		}
		arg++;
	}
	if (argc != arg + 2 - (commits_on_stdin || packfile))
		usage(http_fetch_usage);

	if (nongit)
		die(_("not a git repository"));

	trace2_cmd_name("http-fetch");

	repo_config(the_repository, git_default_config, NULL);

	if (packfile) {
		if (!index_pack_args.nr)
			die(_("the option '%s' requires '%s'"), "--packfile", "--index-pack-arg");

		fetch_single_packfile(&packfile_hash, argv[arg],
				      index_pack_args.v);
		ret = 0;
		goto out;
	}

	if (index_pack_args.nr)
		die(_("the option '%s' requires '%s'"), "--index-pack-arg", "--packfile");
	die(_("dumb http transport is not supported"));

out:
	strvec_clear(&index_pack_args);
	return ret;
}
