/*
 * w2 - show who is logged in and what they are doing.
 *
 * w(1) for systems where utmp is gone (Debian 13 and later): the same columns, but with the terminals w leaves
 * blank or misses (ssh sessions logind knows no tty for, graphical terminals), plus the X11 and Wayland sessions.
 * Everything comes from liblogins (see liblogins/logins.h).  No libraries beyond libc.
 *
 * Build:  make w2    (cc -O2 -Wall -Wextra -o w2 w2.c liblogins/liblogins.a)
 * Linux and Cygwin (/proc).  See w2(1) and `w2 --help`.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <time.h>
#include <unistd.h>

#define PROGRAM "w2"
#define VERSION "0.1"

#include "liblogins/logins.h"
#include "liblogins/lgtool.h"

struct row {
	char user[64];
	char tty[96];
	char from[64];
	time_t login;
	time_t active;
	int display;
	double jcpu, pcpu;
	int have_cpu;
	char what[220];
};

static struct {
	int noheader, shortfmt, nofrom, terms, displays;
	unsigned sources;
	struct tool_list users;
} opt = { .sources = LG_SRC_AUTO };

static int row_cmp(const void *a, const void *b)
{
	const struct row *x = a, *y = b;
	if (x->display != y->display)
		return x->display - y->display;
	if (x->login != y->login)
		return x->login < y->login ? -1 : 1;
	return strcmp(x->tty, y->tty);
}

/* the way w shows an interval: 12.34s, 7:49 (min:sec), 1:30m (hour:min), 2d */
static void ival(double sec, char *out, size_t sz)
{
	unsigned long t = (unsigned long)sec;
	if (sec < 60)
		snprintf(out, sz, "%.2fs", sec);
	else if (t < 3600)
		snprintf(out, sz, "%lu:%02lu", t / 60, t % 60);
	else if (t < 86400)
		snprintf(out, sz, "%lu:%02lum", t / 3600, (t % 3600) / 60);
	else
		snprintf(out, sz, "%lud", t / 86400);
}

/* login time: HH:MM today, Day+hour within the week, DDMonYY older */
static void login_at(time_t t, time_t now, char *out, size_t sz)
{
	struct tm tm, nowtm;
	if (!t) {
		snprintf(out, sz, "-");
		return;
	}
	localtime_r(&t, &tm);
	localtime_r(&now, &nowtm);
	if (tm.tm_year == nowtm.tm_year && tm.tm_yday == nowtm.tm_yday)
		strftime(out, sz, "%H:%M", &tm);
	else if (now - t < 6 * 86400)
		strftime(out, sz, "%a%H", &tm);
	else
		strftime(out, sz, "%d%b%y", &tm);
}

/* " 23:09:33 up  1:35,  4 users,  load average: 0.27, 0.45, 0.27" */
static void print_header(time_t now, size_t users)
{
	struct tm tm;
	double up = 0, l1 = 0, l5 = 0, l15 = 0;
	FILE *f;
	char clock[16], upbuf[64];
	unsigned long s;

	localtime_r(&now, &tm);
	strftime(clock, sizeof clock, "%H:%M:%S", &tm);
	if ((f = fopen("/proc/uptime", "r"))) {
		if (fscanf(f, "%lf", &up) != 1)
			up = 0;
		fclose(f);
	}
	if ((f = fopen("/proc/loadavg", "r"))) {
		if (fscanf(f, "%lf %lf %lf", &l1, &l5, &l15) != 3)
			l1 = l5 = l15 = 0;
		fclose(f);
	}
	s = (unsigned long)up;
	if (s >= 86400)
		snprintf(upbuf, sizeof upbuf, "%lu day%s, %2lu:%02lu", s / 86400, s / 86400 == 1 ? "" : "s",
			 (s % 86400) / 3600, (s % 3600) / 60);
	else if (s >= 3600)
		snprintf(upbuf, sizeof upbuf, "%2lu:%02lu", s / 3600, (s % 3600) / 60);
	else
		snprintf(upbuf, sizeof upbuf, "%lu min", s / 60);
	printf(" %s up %s, %2zu user%s,  load average: %.2f, %.2f, %.2f\n", clock, upbuf, users, users == 1 ? "" : "s", l1, l5, l15);
}

static void usage(FILE *to)
{
	fprintf(to,
"Usage: " PROGRAM " [OPTION]... [USER]...\n"
"Show who is logged in and what they are doing: terminals (including the ssh and desktop terminals that w\n"
"leaves blank or misses) and the X11 and Wayland sessions.\n"
"\n"
"  -h, --no-header          leave out the heading (the time, uptime, users and load)\n"
"  -s, --short              leave out LOGIN@, JCPU and PCPU\n"
"  -f, --no-from            leave out the FROM column\n"
"      --terminals          only terminals\n"
"      --displays           only graphical sessions\n"
"  -S, --source=LIST        where to look for terminals: utmp, logind, procs, auto (default), all\n"
"      --help               show this help and exit\n"
"  -V, --version            show the version and exit\n"
"\n"
"A USER argument shows only that user's logins.  Columns: USER, TTY (for a graphical session, its display),\n"
"FROM (the host an ssh login came from; for a graphical session, its kind), LOGIN@, IDLE (time since the\n"
"terminal was last used), JCPU (CPU time used by everything on the terminal), PCPU (by the foreground process\n"
"alone) and WHAT (its command line).  The login time of a terminal not in utmp is the start of its first\n"
"process.  Exit status: 0 something was listed; 1 error; 2 nothing found.\n");
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "no-header", no_argument, 0, 'h' }, { "short", no_argument, 0, 's' }, { "no-from", no_argument, 0, 'f' },
		{ "terminals", no_argument, 0, 1000 }, { "displays", no_argument, 0, 1001 }, { "source", required_argument, 0, 'S' },
		{ "help", no_argument, 0, 1002 }, { "version", no_argument, 0, 'V' }, { 0, 0, 0, 0 }
	};
	struct lg_list l;
	struct row *rows = NULL;
	size_t nrows = 0, caprows = 0;
	time_t now = time(NULL);
	int c, rc;

	while ((c = getopt_long(argc, argv, "hsfS:V", longopts, NULL)) != -1) {
		switch (c) {
		case 'h': opt.noheader = 1; break;
		case 's': opt.shortfmt = 1; break;
		case 'f': opt.nofrom = 1; break;
		case 1000: opt.terms = 1; break;
		case 1001: opt.displays = 1; break;
		case 'S':
			if (lg_parse_sources(optarg, &opt.sources) != 0)
				tool_die(1, "unknown source in '%s' (utmp, logind, procs, auto, all)", optarg);
			break;
		case 1002: usage(stdout); return 0;
		case 'V': printf(PROGRAM " (net-utils) " VERSION "\n"); return 0;
		default:
			fprintf(stderr, "Try '" PROGRAM " --help' for more information.\n");
			return 1;
		}
	}
	for (int i = optind; i < argc; i++)
		tool_list_add(&opt.users, argv[i]);
	if (opt.terms && opt.displays)
		tool_die(1, "--terminals and --displays together show nothing");

	struct lg_opts so = { .sources = opt.sources, .kinds = 0, .flags = LG_DETAIL };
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
		if (!tool_list_match(&opt.users, t->user))
			continue;
		caprows = caprows < nrows + 1 ? (nrows + 1) * 2 : caprows;
		rows = tool_xrealloc(rows, caprows * sizeof *rows);
		r = &rows[nrows++];
		memset(r, 0, sizeof *r);
		snprintf(r->user, sizeof r->user, "%s", t->user);
		snprintf(r->tty, sizeof r->tty, "%s", t->path + 5);
		snprintf(r->from, sizeof r->from, "%s", t->host);
		r->login = t->login;
		r->active = t->active;
		r->jcpu = t->jcpu;
		r->pcpu = t->pcpu;
		r->have_cpu = 1;
		snprintf(r->what, sizeof r->what, "%s", t->what[0] ? t->what : "-");
	}
	for (size_t i = 0; i < l.ndisplays; i++) {
		const struct lg_display *d = &l.displays[i];
		struct row *r;
		if (!tool_list_match(&opt.users, d->user))
			continue;
		caprows = caprows < nrows + 1 ? (nrows + 1) * 2 : caprows;
		rows = tool_xrealloc(rows, caprows * sizeof *rows);
		r = &rows[nrows++];
		memset(r, 0, sizeof *r);
		snprintf(r->user, sizeof r->user, "%s", d->user);
		snprintf(r->tty, sizeof r->tty, "%s", d->display);
		snprintf(r->from, sizeof r->from, "%s", d->type);
		r->login = d->since;
		r->display = 1;
		snprintf(r->what, sizeof r->what, "%s", d->what[0] ? d->what : "-");
	}
	qsort(rows, nrows, sizeof *rows, row_cmp);

	if (!opt.noheader)
		print_header(now, nrows);
	/* the heading of the columns is printed even when nobody is there, like w */
	printf("%-8s %-8s", "USER", "TTY");
	if (!opt.nofrom)
		printf(" %-16s", "FROM");
	if (!opt.shortfmt)
		printf(" %-7s", "LOGIN@");
	printf(" %6s", "IDLE");
	if (!opt.shortfmt)
		printf(" %6s %6s", "JCPU", "PCPU");
	printf(" WHAT\n");
	for (size_t i = 0; i < nrows; i++) {
		const struct row *r = &rows[i];
		char at[32], idle[32], jcpu[32] = "-", pcpu[32] = "-";
		if (r->display) {
			snprintf(idle, sizeof idle, "?");
		} else if (r->active) {
			double s = difftime(now, r->active);
			ival(s < 0 ? 0 : s, idle, sizeof idle);
		} else {
			snprintf(idle, sizeof idle, "?");
		}
		if (r->have_cpu) {
			ival(r->jcpu, jcpu, sizeof jcpu);
			ival(r->pcpu, pcpu, sizeof pcpu);
		}
		login_at(r->login, now, at, sizeof at);
		printf("%-8.8s %-8.8s", r->user, r->tty);
		if (!opt.nofrom)
			printf(" %-16.16s", r->from[0] ? r->from : "-");
		if (!opt.shortfmt)
			printf(" %-7s", at);
		printf(" %6s", idle);
		if (!opt.shortfmt)
			printf(" %6s %6s", jcpu, pcpu);
		printf(" %s\n", r->what);
	}
	lg_free(&l);
	free(rows);
	return nrows ? 0 : 2;
}
