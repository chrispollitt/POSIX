/*
 * whox - show who is running a graphical (X11 or Wayland) session on this machine.
 *
 * Like who(1), for displays.  No libraries beyond libc, and nothing is asked of the X servers themselves;
 * the traces they leave are enough:
 *
 *   /tmp/.X11-unix/Xn         the socket of display :n (owner, time)
 *   $RUNDIR/UID/wayland-n     the socket of a Wayland compositor
 *   /proc/net/unix            whether anyone is listening on a socket (a stale one is left by a crashed server),
 *                             and the socket's inode
 *   /proc/PID/fd, cmdline     which process holds the socket, and what it is (Xorg, Xvfb, Xvnc, sshd ...)
 *   /proc/net/tcp{,6}         listeners on ports 6000-6063: an ssh -X forward (127.0.0.1) or a server with -listen tcp
 *
 * Build:  cc -O2 -Wall -Wextra -o whox whox.c        Linux and Cygwin (/proc).  See whox(1) and `whox --help`.
 *
 * For tests, WHOX_X11_DIR and WHOX_RUN_DIR replace /tmp/.X11-unix and /run/user.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PROGRAM "whox"
#define VERSION "0.1"

struct row {
	char user[64];
	char display[40];	/* ":0", "wayland-0", ":10" */
	char type[12];
	char what[200];
	time_t since;
	pid_t pid;		/* 0 = not known (the socket belongs to a process we may not look into) */
	unsigned long inode;
	int stale;
	int display_no;		/* n of Xn, -1 for Wayland */
};

static struct row *rows;
static size_t nrows, caprows;

static struct {
	int heading, count, longfmt, all;
	char **users; size_t nusers;
	char **types; size_t ntypes;
} opt;

static void die(int status, const char *fmt, ...)
{
	va_list ap;
	fprintf(stderr, PROGRAM ": ");
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(status);
}

/* copy S into D (SZ bytes), cutting it short if need be */
static void scopy(char *d, size_t sz, const char *s)
{
	size_t n = strlen(s);
	if (n >= sz)
		n = sz - 1;
	memcpy(d, s, n);
	d[n] = '\0';
}

static void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p)
		die(1, "out of memory");
	return p;
}

static void csv_add(char ***v, size_t *n, const char *csv)
{
	char *copy = strdup(csv), *save = NULL;
	if (!copy)
		die(1, "out of memory");
	for (char *t = strtok_r(copy, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
		*v = xrealloc(*v, (*n + 1) * sizeof **v);
		(*v)[(*n)++] = strdup(t);
	}
	free(copy);
}

static int in_list(char **v, size_t n, const char *s)
{
	for (size_t i = 0; i < n; i++)
		if (strcmp(v[i], s) == 0)
			return 1;
	return 0;
}

/* ---------- processes ---------- */

struct proc { pid_t pid; uid_t uid; char argv0[64]; char cmd[200]; };
static struct proc *procs;
static size_t nprocs;

static void load_procs(void)
{
	DIR *d = opendir("/proc");
	struct dirent *de;
	size_t cap = 0;

	while (d && (de = readdir(d))) {
		char *end, path[64], buf[512];
		long pid = strtol(de->d_name, &end, 10);
		struct stat st;
		FILE *f;
		size_t n;
		if (*end || pid <= 0)
			continue;
		snprintf(path, sizeof path, "/proc/%ld/cmdline", pid);
		if (stat(path, &st) != 0 || !(f = fopen(path, "r")))
			continue;
		n = fread(buf, 1, sizeof buf - 1, f);
		fclose(f);
		if (!n)
			continue;		/* kernel thread or unreadable */
		buf[n] = '\0';
		if (nprocs == cap) {
			cap = cap ? cap * 2 : 256;
			procs = xrealloc(procs, cap * sizeof *procs);
		}
		struct proc *p = &procs[nprocs++];
		const char *base = strrchr(buf, '/');
		p->pid = (pid_t)pid;
		p->uid = st.st_uid;
		scopy(p->argv0, sizeof p->argv0, base ? base + 1 : buf);
		for (size_t i = 0; i + 1 < n; i++)	/* arguments are separated by NULs */
			if (buf[i] == '\0')
				buf[i] = ' ';
		scopy(p->cmd, sizeof p->cmd, buf);
	}
	if (d)
		closedir(d);
}

static const struct proc *proc_of(pid_t pid)
{
	for (size_t i = 0; i < nprocs; i++)
		if (procs[i].pid == pid)
			return &procs[i];
	return NULL;
}

/* when the process started: boot time + start ticks */
static time_t proc_start(pid_t pid)
{
	char path[64], buf[2048], *rp;
	FILE *f;
	unsigned long long start = 0;
	long btime = 0, hz = sysconf(_SC_CLK_TCK);
	size_t n;

	snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
	if (!(f = fopen(path, "r")))
		return 0;
	n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = '\0';
	rp = strrchr(buf, ')');
	if (!rp || sscanf(rp + 1, " %*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu", &start) != 1)
		return 0;
	if ((f = fopen("/proc/stat", "r"))) {
		char line[256];
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "btime %ld", &btime) == 1)
				break;
		fclose(f);
	}
	return btime && hz > 0 ? (time_t)(btime + (long)(start / (unsigned long long)hz)) : 0;
}

/* ---------- sockets ---------- */

struct usock { unsigned long inode; unsigned flags; char path[PATH_MAX]; };
static struct usock *usocks;
static size_t nusocks;
static int have_unix_table;

static void load_unix(void)
{
	FILE *f = fopen("/proc/net/unix", "r");
	char line[PATH_MAX + 128];
	size_t cap = 0;

	if (!f)
		return;
	have_unix_table = 1;
	if (!fgets(line, sizeof line, f)) {	/* header */
		fclose(f);
		return;
	}
	while (fgets(line, sizeof line, f)) {
		unsigned flags;
		unsigned long inode;
		char path[PATH_MAX] = "";
		/* Num RefCount Protocol Flags Type St Inode Path */
		if (sscanf(line, "%*s %*x %*x %x %*x %*x %lu %4095s", &flags, &inode, path) < 2 || !path[0])
			continue;
		if (nusocks == cap) {
			cap = cap ? cap * 2 : 256;
			usocks = xrealloc(usocks, cap * sizeof *usocks);
		}
		usocks[nusocks].inode = inode;
		usocks[nusocks].flags = flags;
		snprintf(usocks[nusocks].path, sizeof usocks[nusocks].path, "%s", path);
		nusocks++;
	}
	fclose(f);
}

static struct row *new_row(void)
{
	if (nrows == caprows) {
		caprows = caprows ? caprows * 2 : 16;
		rows = xrealloc(rows, caprows * sizeof *rows);
	}
	memset(&rows[nrows], 0, sizeof rows[nrows]);
	rows[nrows].display_no = -1;
	return &rows[nrows++];
}

static void set_user(struct row *r, uid_t uid)
{
	struct passwd *pw = getpwuid(uid);
	if (pw)
		snprintf(r->user, sizeof r->user, "%s", pw->pw_name);
	else
		snprintf(r->user, sizeof r->user, "%u", (unsigned)uid);
}

/* a socket file: add it unless nobody listens on it (then only with -a, marked stale) */
static void add_socket(const char *path, const char *display, int display_no, const char *type)
{
	struct stat st;
	struct row *r;
	unsigned long inode = 0;
	int listening = !have_unix_table;	/* no /proc/net/unix (Cygwin): believe the file */

	if (lstat(path, &st) != 0 || !S_ISSOCK(st.st_mode))
		return;
	for (size_t i = 0; i < nusocks; i++) {
		if (!strcmp(usocks[i].path, path) || (usocks[i].path[0] == '@' && !strcmp(usocks[i].path + 1, path))) {
			if (usocks[i].flags & 0x10000) {	/* SO_ACCEPTCON: listening */
				listening = 1;
				inode = usocks[i].inode;
			}
		}
	}
	if (!listening && !opt.all)
		return;
	r = new_row();
	set_user(r, st.st_uid);
	snprintf(r->display, sizeof r->display, "%s", display);
	snprintf(r->type, sizeof r->type, "%s", type);
	r->since = st.st_mtime;
	r->inode = inode;
	r->stale = !listening;
	r->display_no = display_no;
}

static void scan_x11(void)
{
	const char *dir = getenv("WHOX_X11_DIR");
	DIR *d = opendir(dir ? dir : "/tmp/.X11-unix");
	struct dirent *de;

	while (d && (de = readdir(d))) {
		char *end, path[PATH_MAX], disp[40];
		long n;
		if (de->d_name[0] != 'X')
			continue;
		n = strtol(de->d_name + 1, &end, 10);
		if (*end || end == de->d_name + 1 || n < 0)
			continue;
		snprintf(path, sizeof path, "%s/%s", dir ? dir : "/tmp/.X11-unix", de->d_name);
		snprintf(disp, sizeof disp, ":%ld", n);
		add_socket(path, disp, (int)n, "x11");
	}
	if (d)
		closedir(d);
}

static void scan_wayland(void)
{
	const char *base = getenv("WHOX_RUN_DIR");
	DIR *d = opendir(base ? base : "/run/user");
	struct dirent *de;

	while (d && (de = readdir(d))) {
		char *end, dirpath[PATH_MAX];
		DIR *sub;
		struct dirent *se;
		long uid = strtol(de->d_name, &end, 10);
		if (*end || uid < 0 || !de->d_name[0])
			continue;
		snprintf(dirpath, sizeof dirpath, "%s/%s", base ? base : "/run/user", de->d_name);
		if (!(sub = opendir(dirpath)))
			continue;
		while ((se = readdir(sub))) {
			char path[PATH_MAX + 300];
			if (strncmp(se->d_name, "wayland-", 8) != 0 || !isdigit((unsigned char)se->d_name[8]) || strchr(se->d_name, '.'))
				continue;
			snprintf(path, sizeof path, "%s/%s", dirpath, se->d_name);
			add_socket(path, se->d_name, -1, "wayland");
		}
		closedir(sub);
	}
	if (d)
		closedir(d);
}

/* listeners on TCP 6000-6063: ssh -X forwards and servers started with -listen tcp */
static void scan_tcp(const char *file)
{
	FILE *f = fopen(file, "r");
	char line[512];

	if (!f)
		return;
	if (!fgets(line, sizeof line, f)) {
		fclose(f);
		return;
	}
	while (fgets(line, sizeof line, f)) {
		char local[80];
		unsigned st, uid, port;
		unsigned long inode;
		int n = sscanf(line, "%*s %79s %*s %x %*s %*s %*s %u %*s %lu", local, &st, &uid, &inode);
		char *colon = strrchr(local, ':');
		int dup = 0;
		struct row *r;
		if (n != 4 || st != 0x0A || !colon)
			continue;
		port = (unsigned)strtoul(colon + 1, NULL, 16);
		if (port < 6000 || port > 6063)
			continue;
		for (size_t i = 0; i < nrows; i++)
			if (rows[i].display_no == (int)(port - 6000))
				dup = 1;		/* the same display, already seen by its unix socket */
		if (dup)
			continue;
		r = new_row();
		set_user(r, (uid_t)uid);
		snprintf(r->display, sizeof r->display, ":%u", port - 6000);
		/* loopback (127.0.0.1 = 0100007F, ::1) means a forward; anything else a server that listens */
		*colon = '\0';
		snprintf(r->type, sizeof r->type, "%s",
			 (!strcmp(local, "0100007F") || !strcmp(local, "00000000000000000000000001000000")) ? "forward" : "tcp");
		r->inode = inode;
		r->display_no = (int)(port - 6000);
		r->since = 0;
	}
	fclose(f);
}

/* ---------- who holds each socket ---------- */

static void find_holders(void)
{
	DIR *d = opendir("/proc");
	struct dirent *de;

	while (d && (de = readdir(d))) {
		char *end, fddir[64];
		DIR *fds;
		struct dirent *fe;
		long pid = strtol(de->d_name, &end, 10);
		if (*end || pid <= 0)
			continue;
		snprintf(fddir, sizeof fddir, "/proc/%ld/fd", pid);
		if (!(fds = opendir(fddir)))
			continue;		/* not ours to look into, unless we are root */
		while ((fe = readdir(fds))) {
			char link[320], target[64], want[48];
			ssize_t n;
			snprintf(link, sizeof link, "%s/%s", fddir, fe->d_name);
			if ((n = readlink(link, target, sizeof target - 1)) <= 0)
				continue;
			target[n] = '\0';
			if (strncmp(target, "socket:[", 8) != 0)
				continue;
			for (size_t i = 0; i < nrows; i++) {
				if (rows[i].pid || !rows[i].inode)
					continue;
				snprintf(want, sizeof want, "socket:[%lu]", rows[i].inode);
				if (!strcmp(target, want))
					rows[i].pid = (pid_t)pid;
			}
		}
		closedir(fds);
	}
	if (d)
		closedir(d);
}

static int is_x_server_name(const char *a)
{
	return !strcasecmp(a, "X") || !strcasecmp(a, "Xorg") || !strncasecmp(a, "Xwayland", 8) || !strncasecmp(a, "Xvfb", 4) ||
	       !strncasecmp(a, "Xvnc", 4) || !strncasecmp(a, "Xtigervnc", 9) || !strncasecmp(a, "Xtightvnc", 9) ||
	       !strncasecmp(a, "Xephyr", 6) || !strncasecmp(a, "Xnest", 5) || !strncasecmp(a, "Xdmx", 4) ||
	       !strncasecmp(a, "XWin", 4) || !strncasecmp(a, "Xming", 5) || !strncasecmp(a, "Xquartz", 7) || !strncasecmp(a, "Xrdp", 4);
}

/* an X server we could not match by its socket: look for one started with ":N" */
static pid_t find_server_by_display(int n)
{
	char tag[24];
	snprintf(tag, sizeof tag, " :%d", n);
	for (size_t i = 0; i < nprocs; i++) {
		const char *at;
		if (!is_x_server_name(procs[i].argv0))
			continue;
		at = strstr(procs[i].cmd, tag);
		if (at && !isdigit((unsigned char)at[strlen(tag)]))
			return procs[i].pid;
	}
	return 0;
}

static const char *type_of(const char *argv0, const char *fallback)
{
	if (!strncasecmp(argv0, "sshd", 4) || !strcmp(argv0, "ssh"))
		return "forward";
	if (!strncasecmp(argv0, "Xwayland", 8))
		return "xwayland";
	if (!strncasecmp(argv0, "Xvfb", 4))
		return "xvfb";
	if (!strncasecmp(argv0, "Xvnc", 4) || !strncasecmp(argv0, "Xtigervnc", 9) || !strncasecmp(argv0, "Xtightvnc", 9))
		return "vnc";
	if (!strncasecmp(argv0, "Xephyr", 6) || !strncasecmp(argv0, "Xnest", 5) || !strncasecmp(argv0, "Xdmx", 4))
		return "nested";
	if (!strncasecmp(argv0, "XWin", 4) || !strncasecmp(argv0, "Xming", 5) || !strncasecmp(argv0, "Xquartz", 7))
		return "xwin";
	if (!strcasecmp(argv0, "X") || !strcasecmp(argv0, "Xorg"))
		return "xorg";
	if (!strncasecmp(argv0, "Xrdp", 4))
		return "xrdp";
	return fallback;
}

static void identify(void)
{
	for (size_t i = 0; i < nrows; i++) {
		struct row *r = &rows[i];
		const struct proc *p;
		if (!r->pid && r->display_no >= 0 && strcmp(r->type, "forward") && strcmp(r->type, "tcp"))
			r->pid = find_server_by_display(r->display_no);
		p = r->pid ? proc_of(r->pid) : NULL;
		if (p) {
			const char *t = type_of(p->argv0, r->type);
			/* a Wayland socket belongs to the compositor, whatever it is called */
			if (strcmp(r->type, "wayland") != 0)
				snprintf(r->type, sizeof r->type, "%s", t);
			if (r->display_no >= 0 && strcmp(r->type, "forward") && strcmp(r->type, "tcp"))
				set_user(r, p->uid);
			snprintf(r->what, sizeof r->what, "%s", opt.longfmt ? p->cmd : p->argv0);
			if (!r->since)
				r->since = proc_start(r->pid);
		} else if (!strcmp(r->type, "forward")) {
			snprintf(r->what, sizeof r->what, "ssh X11 forwarding (localhost)");
		} else if (!strcmp(r->type, "tcp")) {
			snprintf(r->what, sizeof r->what, "tcp listener");
		}
		if (r->stale)
			strncat(r->what, r->what[0] ? " (stale)" : "(stale)", sizeof r->what - strlen(r->what) - 1);
	}
}

/* ---------- output ---------- */

static int row_cmp(const void *a, const void *b)
{
	const struct row *x = a, *y = b;
	int c = strcmp(x->user, y->user);
	if (c)
		return c;
	return strcmp(x->display, y->display);
}

static void usage(FILE *to)
{
	fprintf(to,
"Usage: " PROGRAM " [OPTION]...\n"
"Show who is running a graphical session (X11 or Wayland) on this machine.\n"
"\n"
"  -u, --user=USER[,USER]   only these users (may be repeated)\n"
"  -t, --type=TYPE[,TYPE]   only these kinds: xorg, xwayland, xvfb, vnc, nested, xwin, xrdp, x11,\n"
"                           forward (ssh -X), tcp (a server listening on 60nn), wayland\n"
"  -l, --long               show the whole command line\n"
"  -a, --all                also sockets nobody listens on any more (a server that crashed)\n"
"  -H, --heading            print a line of column headings\n"
"  -q, --count              only count them: the users and the displays\n"
"  -h, --help               show this help and exit\n"
"  -V, --version            show the version and exit\n"
"\n"
"Columns: USER (who runs the server), DISPLAY (:0 or wayland-0), TYPE, SINCE, PID, WHAT.  PID is - when the\n"
"holder of the socket is another user's process (run as root to see it).\n"
"Exit status: 0 something was listed; 1 error; 2 no graphical session found.\n");
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "user", required_argument, 0, 'u' }, { "type", required_argument, 0, 't' }, { "long", no_argument, 0, 'l' },
		{ "all", no_argument, 0, 'a' }, { "heading", no_argument, 0, 'H' }, { "count", no_argument, 0, 'q' },
		{ "help", no_argument, 0, 'h' }, { "version", no_argument, 0, 'V' }, { 0, 0, 0, 0 }
	};
	int c;
	size_t shown = 0;

	while ((c = getopt_long(argc, argv, "u:t:laHqhV", longopts, NULL)) != -1) {
		switch (c) {
		case 'u': csv_add(&opt.users, &opt.nusers, optarg); break;
		case 't': csv_add(&opt.types, &opt.ntypes, optarg); break;
		case 'l': opt.longfmt = 1; break;
		case 'a': opt.all = 1; break;
		case 'H': opt.heading = 1; break;
		case 'q': opt.count = 1; break;
		case 'h': usage(stdout); return 0;
		case 'V': printf(PROGRAM " (net-utils) " VERSION "\n"); return 0;
		default:
			fprintf(stderr, "Try '" PROGRAM " --help' for more information.\n");
			return 1;
		}
	}
	if (optind < argc)
		die(1, "unexpected argument '%s'", argv[optind]);

	load_unix();
	scan_x11();
	scan_wayland();
	scan_tcp("/proc/net/tcp");
	scan_tcp("/proc/net/tcp6");
	load_procs();
	find_holders();
	identify();
	qsort(rows, nrows, sizeof *rows, row_cmp);

	if (opt.heading && !opt.count)
		printf("%-12s %-12s %-9s %-16s %7s %s\n", "USER", "DISPLAY", "TYPE", "SINCE", "PID", "WHAT");
	for (size_t i = 0; i < nrows; i++) {
		struct row *r = &rows[i];
		char since[32] = "-", pid[16] = "-";
		if ((opt.nusers && !in_list(opt.users, opt.nusers, r->user)) || (opt.ntypes && !in_list(opt.types, opt.ntypes, r->type)))
			continue;
		shown++;
		if (opt.count)
			continue;
		if (r->since) {
			struct tm tm;
			localtime_r(&r->since, &tm);
			strftime(since, sizeof since, "%Y-%m-%d %H:%M", &tm);
		}
		if (r->pid)
			snprintf(pid, sizeof pid, "%d", (int)r->pid);
		printf("%-12s %-12s %-9s %-16s %7s %s\n", r->user, r->display, r->type, since, pid, r->what);
	}
	if (opt.count) {
		/* users: distinct names among those shown (rows are sorted by user) */
		size_t users = 0;
		const char *last = NULL;
		for (size_t i = 0; i < nrows; i++) {
			struct row *r = &rows[i];
			if ((opt.nusers && !in_list(opt.users, opt.nusers, r->user)) || (opt.ntypes && !in_list(opt.types, opt.ntypes, r->type)))
				continue;
			if (!last || strcmp(last, r->user) != 0)
				users++;
			last = r->user;
		}
		printf("# users=%zu displays=%zu\n", users, shown);
	}
	return shown ? 0 : 2;
}
