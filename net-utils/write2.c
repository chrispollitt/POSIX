/*
 * write2 - send a message to another user's terminal.
 *
 * write(1) for systems where utmp is gone (Debian 13 and later): it finds the user's terminals itself (the ssh and
 * desktop terminals that write does not know), picks the one used most recently, and writes your lines to it as
 * you type them, like write.  Everything comes from liblogins (see liblogins/logins.h).  No libraries beyond libc.
 *
 * Build:   make write2    (cc -O2 -Wall -Wextra -o write2 write2.c liblogins/liblogins.a)
 * Install setgid tty, like write, to reach other users' terminals without root (make install-write2 does).  The
 * extra group is held only while the terminal is opened (lg_open_tty).
 *
 * Linux and Cygwin (/proc).  See write2(1) and `write2 --help`.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <pwd.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PROGRAM "write2"
#define VERSION "0.1"
#define DEF_TIMEOUT 300

#include "liblogins/logins.h"
#include "liblogins/lgtool.h"

static int by_recent(const void *a, const void *b)
{
	const struct lg_term *x = *(const struct lg_term *const *)a, *y = *(const struct lg_term *const *)b;
	if (x->active != y->active)
		return x->active > y->active ? -1 : 1;	/* most recently used first */
	return strcmp(x->path, y->path);
}

static const char *sender_name(void)
{
	struct passwd *pw;
	if (getuid() == 0 && getenv("SUDO_USER"))
		return getenv("SUDO_USER");
	pw = getpwuid(getuid());
	return pw ? pw->pw_name : "someone";
}

static void usage(FILE *to)
{
	fprintf(to,
"Usage: " PROGRAM " [OPTION]... USER [TTY]\n"
"Send what you type (or the standard input) to the terminal of USER, a line at a time, like write(1).\n"
"\n"
"  USER                 who to write to\n"
"  TTY                  which of the user's terminals (pts/3 or /dev/pts/3); without it, the one used most\n"
"                       recently that accepts messages\n"
"  -a, --all            write to every terminal of the user that accepts messages\n"
"  -t, --timeout=SECS   give up on a blocked terminal after SECS (default %d)\n"
"  -S, --source=LIST    where to look for terminals: utmp, logind, procs, auto (default), all\n"
"  -h, --help           show this help and exit\n"
"  -V, --version        show the version and exit\n"
"\n"
"End with end-of-file (Ctrl-D); the user sees EOF.  A terminal with `mesg n` is refused, except for root.\n"
"Control characters you type are shown to the user as ^X, so a message cannot drive their terminal.\n"
"Exit status: 0 sent; 1 error (not logged in, no terminal accepts messages, ...).\n", DEF_TIMEOUT);
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "all", no_argument, 0, 'a' }, { "timeout", required_argument, 0, 't' },
		{ "source", required_argument, 0, 'S' }, { "help", no_argument, 0, 'h' }, { "version", no_argument, 0, 'V' },
		{ 0, 0, 0, 0 }
	};
	struct lg_list l;
	const struct lg_term **cand;
	size_t nc = 0;
	int all = 0, timeout = DEF_TIMEOUT, c, rc, *fds;
	unsigned sources = LG_SRC_AUTO;
	const char *user, *want = NULL;

	/* setgid tty: use our own group until we have to open a terminal */
	if (lg_drop_group() != 0)
		tool_die(1, "cannot drop group privileges: %s", strerror(errno));

	while ((c = getopt_long(argc, argv, "+at:S:hV", longopts, NULL)) != -1) {
		switch (c) {
		case 'a': all = 1; break;
		case 't': {
			char *end;
			long v = strtol(optarg, &end, 10);
			if (!*optarg || *end || v < 0 || v > 86400)
				tool_die(1, "invalid timeout '%s' (0 to 86400 seconds)", optarg);
			timeout = (int)v;
			break;
		}
		case 'S':
			if (lg_parse_sources(optarg, &sources) != 0)
				tool_die(1, "unknown source in '%s' (utmp, logind, procs, auto, all)", optarg);
			break;
		case 'h': usage(stdout); return 0;
		case 'V': printf(PROGRAM " (net-utils) " VERSION "\n"); return 0;
		default:
			fprintf(stderr, "Try '" PROGRAM " --help' for more information.\n");
			return 1;
		}
	}
	if (argc - optind < 1 || argc - optind > 2) {
		usage(stderr);
		return 1;
	}
	user = argv[optind];
	if (argc - optind == 2) {
		want = argv[optind + 1];
		if (!strncmp(want, "/dev/", 5))
			want += 5;
		if (all)
			tool_die(1, "give a terminal or --all, not both");
	}

	struct lg_opts so = { .sources = sources, .kinds = LG_TERMS };
	rc = lg_scan(&so, &l);
	if (rc == -ENOENT)
		tool_die(1, "cannot read /proc");
	if (rc != 0)
		tool_die(1, "%s", strerror(-rc));

	cand = tool_xrealloc(NULL, (l.nterms + 1) * sizeof *cand);
	size_t nuser = 0, nrefused = 0;
	for (size_t i = 0; i < l.nterms; i++) {
		const struct lg_term *t = &l.terms[i];
		if (strcmp(t->user, user) != 0)
			continue;
		nuser++;
		if (want && strcmp(t->path + 5, want) != 0)
			continue;
		if (!lg_privileged() && !lg_term_mesg(t)) {
			nrefused++;
			continue;
		}
		cand[nc++] = t;
	}
	if (nuser == 0)
		tool_die(1, "%s is not logged in", user);
	if (want && nuser && nc == 0 && nrefused == 0)
		tool_die(1, "%s is not a terminal of %s", want, user);
	if (nc == 0)
		tool_die(1, "%s has messages disabled", user);
	qsort(cand, nc, sizeof *cand, by_recent);
	if (!all && nc > 1 && !want) {
		fprintf(stderr, PROGRAM ": %s is logged in more than one place; you are connecting to %s.  Other locations are:",
			user, cand[0]->path + 5);
		for (size_t i = 1; i < nc; i++)
			fprintf(stderr, " %s", cand[i]->path + 5);
		fputc('\n', stderr);
	}
	if (!all)
		nc = 1;

	/* open the terminals (the extra group is held only for each open) */
	fds = tool_xrealloc(NULL, nc * sizeof *fds);
	size_t nopen = 0;
	for (size_t i = 0; i < nc; i++) {
		int fd = lg_open_tty(cand[i]);
		if (fd < 0) {
			fprintf(stderr, PROGRAM ": %s: %s\n", cand[i]->path + 5, strerror(-fd));
			continue;
		}
		fds[nopen++] = fd;
	}
	if (nopen == 0)
		return 1;

	/* the header, then each line as it comes */
	{
		char host[HOST_NAME_MAX + 1] = "", tmbuf[16];
		const char *tty = ttyname(STDIN_FILENO);
		time_t now = time(NULL);
		struct tm tm;
		struct lg_buf h = { 0 };
		char line[512];

		gethostname(host, sizeof host - 1);
		localtime_r(&now, &tm);
		strftime(tmbuf, sizeof tmbuf, "%H:%M", &tm);
		snprintf(line, sizeof line, "Message from %s@%s on %s at %s ...", sender_name(), host,
			 tty && !strncmp(tty, "/dev/", 5) ? tty + 5 : "somewhere", tmbuf);
		lg_buf_puts(&h, "\a\r\n");
		lg_buf_safe(&h, line, strlen(line), 0);
		lg_buf_puts(&h, "\r\n");
		if (h.err)
			tool_die(1, "out of memory");
		for (size_t i = 0; i < nopen; i++)
			lg_write_tty(fds[i], h.p, h.len, timeout);
		lg_buf_free(&h);
	}
	char *text = NULL;
	size_t cap = 0;
	ssize_t len;
	int status = 0;
	while ((len = getline(&text, &cap, stdin)) > 0) {
		struct lg_buf b = { 0 };
		if (text[len - 1] == '\n')
			len--;
		lg_buf_safe(&b, text, (size_t)len, 0);
		lg_buf_puts(&b, "\r\n");
		if (b.err)
			tool_die(1, "out of memory");
		for (size_t i = 0; i < nopen; i++) {
			int e = lg_write_tty(fds[i], b.p, b.len, timeout);
			if (e && !status) {
				fprintf(stderr, PROGRAM ": write failed: %s\n", e == ETIMEDOUT ? "timed out" : strerror(e));
				status = 1;
			}
		}
		lg_buf_free(&b);
	}
	for (size_t i = 0; i < nopen; i++)
		lg_write_tty(fds[i], "EOF\r\n", 5, timeout);
	free(text);
	lg_free(&l);
	return status;
}
