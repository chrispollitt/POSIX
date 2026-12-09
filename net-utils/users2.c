/*
 * users2 - print the names of the users logged in, on one line.
 *
 * users(1) for systems where utmp is gone (Debian 13 and later): it counts the ssh and desktop terminals that
 * users misses, and the X11 and Wayland sessions.  Everything comes from liblogins (see liblogins/logins.h).
 *
 * Build:  make users2    (cc -O2 -Wall -Wextra -o users2 users2.c liblogins/liblogins.a)
 * Linux and Cygwin (/proc).  See users2(1) and `users2 --help`.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>

#define PROGRAM "users2"
#define VERSION "0.1"

#include "liblogins/logins.h"
#include "liblogins/lgtool.h"

static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void usage(FILE *to)
{
	fprintf(to,
"Usage: " PROGRAM " [OPTION]...\n"
"Print the names of the users logged in, sorted, one per login, on one line.\n"
"\n"
"  -u, --unique         each user once\n"
"  -c, --count          print the number of logins (or of users, with -u) instead of the names\n"
"      --terminals      count terminals only\n"
"      --displays       count graphical sessions (X11, Wayland) only\n"
"  -S, --source=LIST    where to look for terminals: utmp, logind, procs, auto (default), all\n"
"  -h, --help           show this help and exit\n"
"  -V, --version        show the version and exit\n"
"\n"
"Exit status: 0 someone is logged in; 1 error; 2 nobody is.\n");
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "unique", no_argument, 0, 'u' }, { "count", no_argument, 0, 'c' },
		{ "terminals", no_argument, 0, 1000 }, { "displays", no_argument, 0, 1001 },
		{ "source", required_argument, 0, 'S' }, { "help", no_argument, 0, 'h' }, { "version", no_argument, 0, 'V' },
		{ 0, 0, 0, 0 }
	};
	struct lg_list l;
	const char **names = NULL;
	size_t n = 0, cap = 0, out = 0;
	int unique = 0, count = 0, terms = 0, displays = 0, c, rc;
	unsigned sources = LG_SRC_AUTO;

	while ((c = getopt_long(argc, argv, "ucS:hV", longopts, NULL)) != -1) {
		switch (c) {
		case 'u': unique = 1; break;
		case 'c': count = 1; break;
		case 1000: terms = 1; break;
		case 1001: displays = 1; break;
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
	if (optind < argc)
		tool_die(1, "unexpected argument '%s'", argv[optind]);
	if (terms && displays)
		tool_die(1, "--terminals and --displays together show nothing");

	struct lg_opts so = { .sources = sources };
	if (!displays)
		so.kinds |= LG_TERMS;
	if (!terms)
		so.kinds |= LG_DISPLAYS;
	rc = lg_scan(&so, &l);
	if (rc == -ENOENT)
		tool_die(1, "cannot read /proc");
	if (rc != 0)
		tool_die(1, "%s", strerror(-rc));

	names = tool_xrealloc(NULL, (l.nterms + l.ndisplays + 1) * sizeof *names);
	cap = l.nterms + l.ndisplays;
	for (size_t i = 0; i < l.nterms && n < cap; i++)
		names[n++] = l.terms[i].user;
	for (size_t i = 0; i < l.ndisplays && n < cap; i++)
		names[n++] = l.displays[i].user;
	qsort(names, n, sizeof *names, cmp);
	for (size_t i = 0; i < n; i++) {
		if (unique && i && strcmp(names[i], names[i - 1]) == 0)
			continue;
		if (!count)
			printf("%s%s", out ? " " : "", names[i]);
		out++;
	}
	if (count)
		printf("%zu\n", out);
	else if (out)
		putchar('\n');
	free(names);
	lg_free(&l);
	return out ? 0 : 2;
}
