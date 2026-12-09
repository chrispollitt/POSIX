/*
 * who2 - show who is logged in: terminals and graphical sessions.
 *
 * who(1) for systems where utmp is gone (Debian 13 and later): it finds the terminals that who and w miss
 * (ssh sessions logind knows no tty for, graphical terminals) and adds the X11 and Wayland sessions, which who has
 * no line for.  Everything comes from liblogins (see liblogins/logins.h).  No libraries beyond libc.
 *
 * Build:  make who2    (cc -O2 -Wall -Wextra -o who2 who2.c liblogins/liblogins.a)
 * Linux and Cygwin (/proc).  See who2(1) and `who2 --help`.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PROGRAM "who2"
#define VERSION "0.1"

#include "liblogins/logins.h"
#include "liblogins/lgtool.h"

struct row {
	char user[64];
	char line[96];		/* pts/1, or :0 / wayland-0 for a display */
	char type[12];		/* displays only */
	char comment[260];
	time_t when, active;
	pid_t pid;
	char mesg;		/* + - ? */
	int display;
};

static struct {
	int heading, count, idle, mesg, mine, terms, displays, stale, longfmt;
	unsigned sources;
	struct tool_list users, types;
} opt = { .sources = LG_SRC_AUTO };

static int row_cmp(const void *a, const void *b)
{
	const struct row *x = a, *y = b;
	if (x->display != y->display)
		return x->display - y->display;		/* terminals first */
	if (x->when != y->when)
		return x->when < y->when ? -1 : 1;
	return strcmp(x->line, y->line);
}

static void usage(FILE *to)
{
	fprintf(to,
"Usage: " PROGRAM " [OPTION]... [ am i ]\n"
"Show who is logged in: terminals (including the ssh and desktop terminals that who and w miss) and the\n"
"X11 and Wayland sessions.\n"
"\n"
"  -H, --heading            print a line of column headings\n"
"  -q, --count              all names, and the count of logins\n"
"  -u, --idle               add the idle time (HH:MM, . = under a minute, old = over a day) and the process id\n"
"  -T, -w, --mesg           add a mesg state after the name: + others may write to the terminal, - they may not\n"
"  -m                       only the terminal this program runs on (as does `" PROGRAM " am i`)\n"
"  -a, --all                -T and -u, and also graphical sockets nobody listens on (stale)\n"
"  -s                       accepted and ignored (who's short format is the only one)\n"
"  -U, --user=USER[,USER]   only these users (may be repeated)\n"
"      --terminals          only terminals\n"
"  -X, --displays           only graphical sessions\n"
"      --type=TYPE[,TYPE]   only these kinds of graphical session: xorg, xwayland, xvfb, vnc, nested, xwin, xrdp,\n"
"                           x11, forward (ssh -X), tcp (a server listening on 60nn), wayland\n"
"      --long               show the whole command line of a graphical session's server\n"
"  -S, --source=LIST        where to look for terminals: utmp, logind, procs, auto (default), all\n"
"  -h, --help               show this help and exit\n"
"  -V, --version            show the version and exit\n"
"\n"
"Columns: NAME, LINE (pts/1, :0, wayland-0), TIME, COMMENT: (host) for a terminal, (type program) for a\n"
"graphical session.  The pid of a graphical session is its server's, which is not shown for another user's server\n"
"unless you are root.  Exit status: 0 something was listed; 1 error; 2 nothing found.\n");
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "heading", no_argument, 0, 'H' }, { "count", no_argument, 0, 'q' }, { "idle", no_argument, 0, 'u' },
		{ "mesg", no_argument, 0, 'T' }, { "message", no_argument, 0, 'T' }, { "writable", no_argument, 0, 'T' },
		{ "all", no_argument, 0, 'a' }, { "user", required_argument, 0, 'U' },
		{ "terminals", no_argument, 0, 1000 }, { "displays", no_argument, 0, 'X' },
		{ "type", required_argument, 0, 1001 }, { "long", no_argument, 0, 1002 },
		{ "source", required_argument, 0, 'S' }, { "help", no_argument, 0, 'h' }, { "version", no_argument, 0, 'V' },
		{ 0, 0, 0, 0 }
	};
	struct lg_list l;
	struct row *rows = NULL;
	size_t nrows = 0, caprows = 0;
	time_t now = time(NULL);
	dev_t own = 0;
	int have_own = 0, c, rc;

	while ((c = getopt_long(argc, argv, "HqumTwaXsU:S:hV", longopts, NULL)) != -1) {
		switch (c) {
		case 'H': opt.heading = 1; break;
		case 'q': opt.count = 1; break;
		case 'u': opt.idle = 1; break;
		case 'm': opt.mine = 1; break;
		case 'T': case 'w': opt.mesg = 1; break;
		case 'a': opt.mesg = opt.idle = opt.stale = 1; break;
		case 's': break;
		case 'U': tool_list_add(&opt.users, optarg); break;
		case 1000: opt.terms = 1; break;
		case 'X': opt.displays = 1; break;
		case 1001: tool_list_add(&opt.types, optarg); break;
		case 1002: opt.longfmt = 1; break;
		case 'S':
			if (lg_parse_sources(optarg, &opt.sources) != 0)
				tool_die(1, "unknown source in '%s' (utmp, logind, procs, auto, all)", optarg);
			break;
		case 'h': usage(stdout); return 0;
		case 'V': printf(PROGRAM " (net-utils) " VERSION "\n"); return 0;
		default:
			fprintf(stderr, "Try '" PROGRAM " --help' for more information.\n");
			return 1;
		}
	}
	if (optind < argc) {
		if (argc - optind == 2 && !strcasecmp(argv[optind], "am") && !strcasecmp(argv[optind + 1], "i"))
			opt.mine = 1;
		else
			tool_die(1, "unexpected argument '%s'", argv[optind]);
	}
	if (opt.types.n)		/* a kind of graphical session: terminals have none */
		opt.displays = 1;
	if (opt.terms && opt.displays)
		tool_die(1, "--terminals and --displays (or --type) together show nothing");
	if (opt.mine) {		/* the terminal of this program: the first of stdin, stdout, stderr that is one */
		for (int fd = 0; fd < 3 && !have_own; fd++) {
			struct stat st;
			if (isatty(fd) && fstat(fd, &st) == 0) {
				own = st.st_rdev;
				have_own = 1;
			}
		}
		if (!have_own)
			return 2;
		opt.terms = 1;
	}

	struct lg_opts so = { .sources = opt.sources, .kinds = 0,
			      .flags = LG_DETAIL | (opt.stale ? LG_STALE : 0) | (opt.longfmt ? LG_LONG : 0) };
	if (!opt.displays)
		so.kinds |= LG_TERMS;
	if (!opt.terms)
		so.kinds |= LG_DISPLAYS;
	rc = lg_scan(&so, &l);
	if (rc == -ENOENT)
		tool_die(1, "cannot read /proc");
	if (rc != 0)
		tool_die(1, "%s", strerror(-rc));

	for (size_t i = 0; i < l.nterms; i++) {
		const struct lg_term *t = &l.terms[i];
		struct row *r;
		if (!tool_list_match(&opt.users, t->user) || (opt.mine && t->rdev != own))
			continue;
		caprows = caprows < nrows + 1 ? (nrows + 1) * 2 : caprows;
		rows = tool_xrealloc(rows, caprows * sizeof *rows);
		r = &rows[nrows++];
		memset(r, 0, sizeof *r);
		snprintf(r->user, sizeof r->user, "%s", t->user);
		snprintf(r->line, sizeof r->line, "%s", t->path + 5);
		r->when = t->login;
		r->active = t->active;
		r->pid = t->pid;
		r->mesg = lg_term_mesg(t) ? '+' : '-';
		if (t->host[0])
			snprintf(r->comment, sizeof r->comment, "(%s)", t->host);
	}
	for (size_t i = 0; i < l.ndisplays; i++) {
		const struct lg_display *d = &l.displays[i];
		struct row *r;
		if (!tool_list_match(&opt.users, d->user) || !tool_list_match(&opt.types, d->type))
			continue;
		caprows = caprows < nrows + 1 ? (nrows + 1) * 2 : caprows;
		rows = tool_xrealloc(rows, caprows * sizeof *rows);
		r = &rows[nrows++];
		memset(r, 0, sizeof *r);
		snprintf(r->user, sizeof r->user, "%s", d->user);
		snprintf(r->line, sizeof r->line, "%s", d->display);
		snprintf(r->type, sizeof r->type, "%s", d->type);
		r->when = d->since;
		r->pid = d->pid;
		r->mesg = '?';
		r->display = 1;
		snprintf(r->comment, sizeof r->comment, "(%s%s%s)", d->type, d->what[0] ? " " : "", d->what);
	}
	qsort(rows, nrows, sizeof *rows, row_cmp);

	if (opt.count) {
		for (size_t i = 0; i < nrows; i++)
			printf("%s%s", i ? " " : "", rows[i].user);
		printf("%s# users=%zu\n", nrows ? "\n" : "", nrows);
	} else {
		if (opt.heading) {
			printf("%-8s %s%-12s %-16s", "NAME", opt.mesg ? "  " : "", "LINE", "TIME");
			if (opt.idle)
				printf(" %-6s %10s", "IDLE", "PID");
			printf(" COMMENT\n");
		}
		for (size_t i = 0; i < nrows; i++) {
			const struct row *r = &rows[i];
			char when[32], idle[16], pid[16] = "-";
			tool_when(r->when, when, sizeof when);
			printf("%-8s", r->user);
			if (opt.mesg)
				printf(" %c", r->mesg);
			printf(" %-12s %-16s", r->line, when);
			if (opt.idle) {
				if (r->display)
					snprintf(idle, sizeof idle, "?");
				else
					tool_idle(r->active, now, idle, sizeof idle);
				if (r->pid)
					snprintf(pid, sizeof pid, "%d", (int)r->pid);
				printf(" %-6s %10s", idle, pid);
			}
			if (r->comment[0])
				printf(" %s", r->comment);
			putchar('\n');
		}
	}
	lg_free(&l);
	free(rows);
	return nrows ? 0 : 2;
}
