/*
 * wall2 - write a message to the terminals of everyone logged in.
 *
 * A replacement for wall(1) for systems where utmp is gone (Debian 13 and
 * later) and logind knows no tty for SSH sessions, so that util-linux wall
 * finds nobody.  The logged-in terminals come from liblogins (see
 * liblogins/logins.h): the utmp file if there is one, the login sessions found
 * in /proc, and every terminal that is the controlling tty of some process.
 * No libraries beyond libc.
 *
 * Build:   make wall2       (cc -O2 -Wall -Wextra -o wall2 wall2.c liblogins/liblogins.a)
 * Install setgid tty, like wall, to reach other users' terminals without root:
 *          install -m 2755 -g tty wall2 /usr/local/bin/
 * The extra group is held only while a terminal is opened (lg_open_tty); the
 * message, the file given with -f and everything else is read with the
 * caller's own group.
 *
 * Linux and Cygwin (/proc).  See wall2(1) and `wall2 --help`.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "liblogins/logins.h"

#define PROGRAM     "wall2"
#define VERSION     "0.2"
#define MAX_MESSAGE (64 * 1024)
#define DEF_TIMEOUT 300

#ifdef __CYGWIN__
#define AUTO_TEXT    "utmp,procs"
#define ROOT_TEXT    "root (or an elevated shell)"
#else
#define AUTO_TEXT    "utmp,logind, and procs where there is no utmp file"
#define ROOT_TEXT    "root"
#endif
enum { E_ERR = 1, E_NONE = 2, E_SOME = 3 };	/* exit statuses (0 = all delivered) */
enum { GUI_NONE = 0, GUI_NOTIFY = 1, GUI_MSG = 2 };

struct strlist { char **v; size_t n; };

static struct {
	unsigned sources;
	int timeout, nobanner, nobell, list, verbose, quiet, skip_self, respect_mesg, gui;
	const char *file;
	struct strlist users, xusers, ttys;
	gid_t *groups;
	size_t ngroups;
} opt = { .sources = LG_SRC_AUTO, .timeout = DEF_TIMEOUT };

/* ---------- small helpers ---------- */

static void warnx_(const char *fmt, ...)
{
	va_list ap;
	fprintf(stderr, PROGRAM ": ");
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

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

static void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p)
		die(E_ERR, "out of memory");
	return p;
}

static void list_add(struct strlist *l, const char *csv)
{
	char *copy = strdup(csv), *save = NULL;
	if (!copy)
		die(E_ERR, "out of memory");
	for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
		l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
		l->v[l->n] = strdup(tok);
		if (!l->v[l->n++])
			die(E_ERR, "out of memory");
	}
	free(copy);
}

static int list_has(const struct strlist *l, const char *s)
{
	for (size_t i = 0; i < l->n; i++)
		if (strcmp(l->v[i], s) == 0)
			return 1;
	return 0;
}

/* a buffer that ran out of memory has lost data: stop rather than send half a message */
static void buf_check(const struct lg_buf *b)
{
	if (b->err)
		die(E_ERR, "out of memory");
}

/* ---------- choosing ---------- */

/* does the user pass -u, -x and -g? */
static int user_ok(const char *user, void *unused)
{
	(void)unused;
	if (opt.users.n && !list_has(&opt.users, user))
		return 0;
	if (opt.xusers.n && list_has(&opt.xusers, user))
		return 0;
	if (opt.ngroups) {
		int ok = 0;
		for (size_t i = 0; i < opt.ngroups && !ok; i++)
			ok = lg_user_in_group(user, opt.groups[i]);
		if (!ok)
			return 0;
	}
	return 1;
}

static int selected(const struct lg_term *t, const dev_t *own, size_t nown)
{
	if (!user_ok(t->user, NULL))
		return 0;
	if (opt.ttys.n && !list_has(&opt.ttys, t->path + 5) && !list_has(&opt.ttys, t->path))
		return 0;
	for (size_t i = 0; i < nown; i++)
		if (opt.skip_self && own[i] == t->rdev)
			return 0;
	if (opt.respect_mesg && !lg_term_mesg(t))
		return 0;	/* mesg n */
	return 1;
}

/* ---------- the message ---------- */

static void read_fd(int fd, struct lg_buf *b)
{
	char chunk[4096];
	ssize_t r;
	while ((r = read(fd, chunk, sizeof chunk)) != 0) {
		if (r < 0) {
			if (errno == EINTR)
				continue;
			die(E_ERR, "read error: %s", strerror(errno));
		}
		lg_buf_add(b, chunk, (size_t)r);
		buf_check(b);
		if (b->len > MAX_MESSAGE)
			die(E_ERR, "message too long (more than %d bytes)", MAX_MESSAGE);
	}
}

/* who is sending: the invoking user (SUDO_USER, when root got here by sudo) */
static const char *sender_name(void)
{
	struct passwd *pw;
	if (getuid() == 0 && getenv("SUDO_USER"))
		return getenv("SUDO_USER");
	pw = getpwuid(getuid());
	return pw ? pw->pw_name : "someone";
}

static void build_banner(struct lg_buf *out)
{
	char host[HOST_NAME_MAX + 1] = "", datebuf[64], line[1024];
	const char *from = sender_name(), *tty = ttyname(STDIN_FILENO);
	time_t now = time(NULL);
	struct tm tm;

	gethostname(host, sizeof host - 1);
	if (tty && strncmp(tty, "/dev/", 5) == 0)
		tty += 5;
	else
		tty = "somewhere";
	localtime_r(&now, &tm);
	strftime(datebuf, sizeof datebuf, "%a %b %e %H:%M:%S %Y", &tm);

	if (!opt.nobell)
		lg_buf_puts(out, "\a");
	lg_buf_puts(out, "\r\n");
	snprintf(line, sizeof line, "Broadcast message from %s@%s (%s) (%s):", from, host, tty, datebuf);
	lg_buf_safe(out, line, strlen(line), 0);
	lg_buf_puts(out, "\r\n\r\n");
}

/* ---------- delivery ---------- */

/* runs in a child process: 0 on success, else an errno value (ETIMEDOUT if the terminal stayed blocked) */
static int deliver(const struct lg_term *t, const char *msg, size_t len)
{
	int fd = lg_open_tty(t), rc;

	if (fd < 0)
		return -fd;
	rc = lg_write_tty(fd, msg, len, opt.timeout);
	close(fd);
	return rc;
}

/* ---------- the GUI channel (-G) ---------- */

/*
 * Linux, "notify": a desktop notification on each user's session bus, which X11 and Wayland desktops both
 * implement.  Another user's bus needs root (liblogins switches to that user in a child process).
 * Cygwin, "msg": the Windows msg.exe, which pops a box on the Windows sessions (Windows Home has none).
 */
struct guijob { pid_t pid; char label[64]; };

static void job_add(struct guijob **j, size_t *n, size_t *cap, pid_t pid, const char *label)
{
	if (*n == *cap) {
		*cap = *cap ? *cap * 2 : 8;
		*j = xrealloc(*j, *cap * sizeof **j);
	}
	(*j)[*n].pid = pid;
	snprintf((*j)[*n].label, sizeof (*j)[*n].label, "%s", label);
	(*n)++;
}

/* list who the GUI channel would reach; returns how many */
static size_t gui_list(void)
{
	size_t n = 0;
#ifdef LG_HAVE_NOTIFY
	if (opt.gui == GUI_NOTIFY) {
		struct lg_gui *u;
		int k = lg_gui_users(user_ok, NULL, &u);
		for (int i = 0; i < k; i++)
			printf("%-16s %-10s %-8s %s\n", u[i].name, "(gui)", "-", "notify");
		free(u);
		n = k > 0 ? (size_t)k : 0;
	}
#endif
#ifdef LG_HAVE_MSG
	if (opt.gui == GUI_MSG) {
		n = opt.users.n ? opt.users.n : 1;
		for (size_t i = 0; i < n; i++)
			printf("%-16s %-10s %-8s %s\n", opt.users.n ? opt.users.v[i] : "*", "(gui)", "-", "msg");
	}
#endif
	return n;
}

/* start one child per GUI recipient; returns how many were started */
static size_t gui_start(struct guijob **jobs, const char *body, size_t blen)
{
	size_t n = 0, cap = 0;

	*jobs = NULL;
	fflush(NULL);
#ifdef LG_HAVE_NOTIFY
	if (opt.gui == GUI_NOTIFY) {
		struct lg_gui *u;
		char summary[192], host[HOST_NAME_MAX + 1] = "";
		int nu;

		gethostname(host, sizeof host - 1);
		snprintf(summary, sizeof summary, "Broadcast message from %s@%s", sender_name(), host);
		nu = lg_gui_users(user_ok, NULL, &u);
		if (nu < 0)
			die(E_ERR, "out of memory");
		for (int i = 0; i < nu; i++) {
			pid_t pid = fork();
			if (pid == 0)
				_exit(lg_notify(&u[i], PROGRAM, summary, body, blen));
			if (pid > 0)
				job_add(jobs, &n, &cap, pid, u[i].name);
		}
		free(u);
	}
#endif
#ifdef LG_HAVE_MSG
	if (opt.gui == GUI_MSG) {
		size_t nt = opt.users.n ? opt.users.n : 1;
		char *text = strndup(body, blen);
		if (!text)
			die(E_ERR, "out of memory");
		for (size_t i = 0; i < nt; i++) {
			const char *who = opt.users.n ? opt.users.v[i] : "*";
			pid_t pid = fork();
			if (pid == 0) {
				lg_msg_exec(who, text, opt.timeout);
				_exit(127);
			}
			if (pid > 0)
				job_add(jobs, &n, &cap, pid, who);
		}
		free(text);
	}
#endif
	(void)body;
	(void)blen;
	return n;
}

/* wait for the GUI children and say how each went; GUI delivery is best effort and does not change the exit status */
static size_t gui_reap(struct guijob *jobs, size_t n)
{
	size_t ok = 0, nopriv = 0, other = 0;
	for (size_t i = 0; i < n; i++) {
		int status, err;
		while (waitpid(jobs[i].pid, &status, 0) < 0 && errno == EINTR)
			;
		err = WIFEXITED(status) ? WEXITSTATUS(status) : EIO;
		if (opt.gui == GUI_MSG && err == 127)
			err = ENOENT;
		if (err == 0) {
			ok++;
			if (opt.verbose)
				printf(PROGRAM ": gui %s: delivered\n", jobs[i].label);
		} else if (err == EPERM) {
			nopriv++;
		} else if (err == ENODEV || err == ENOENT || err == ECONNREFUSED) {
			if (opt.verbose)
				printf(PROGRAM ": gui %s: %s\n", jobs[i].label,
				       err == ENODEV ? "no notification service on the session bus" :
				       opt.gui == GUI_MSG ? "msg.exe not found (Windows Home has none: make msg install-msg builds a stand-in)" : "no session bus");
		} else {
			other++;
			if (!opt.quiet)
				warnx_("gui %s: %s", jobs[i].label, err == ETIMEDOUT ? "timed out" : strerror(err));
		}
	}
	if (nopriv && !opt.quiet)
		warnx_("gui: %zu user(s) not reached: a notification for another user needs root", nopriv);
	if (opt.verbose)
		printf(PROGRAM ": gui: %zu delivered, %zu not reached, %zu failed\n", ok, nopriv, other);
	return ok;
}

/* ---------- command line ---------- */

static void usage(FILE *to)
{
	fprintf(to,
"Usage: " PROGRAM " [OPTION]... [MESSAGE]...\n"
"Write MESSAGE (or a file, or standard input) to the terminals of everyone logged in.\n"
"\n"
"Who gets it:\n"
"  -u, --user=USER[,USER]      only these users (may be repeated)\n"
"  -x, --exclude-user=USER[,USER]   not these users\n"
"  -g, --group=GROUP[,GROUP]   only members of these groups (name or gid)\n"
"  -T, --tty=TTY[,TTY]         only these terminals (pts/3 or /dev/pts/3)\n"
"  -s, --skip-self             not the terminal " PROGRAM " is running in\n"
"  -m, --respect-mesg          leave out terminals with `mesg n`, even for root\n"
"  -S, --source=LIST           where to look for terminals, comma separated:\n"
"                                utmp, logind, procs, or auto (" AUTO_TEXT "; default), all\n"
"What is sent:\n"
"  -f, --file=FILE             read the message from FILE (- is standard input)\n"
"  -n, --nobanner              leave out the 'Broadcast message' banner (" ROOT_TEXT " only)\n"
"  -B, --no-bell               do not ring the bell\n"
"  -t, --timeout=SECONDS       give up on a blocked terminal after SECONDS (default %d)\n"
"  -G, --gui[=MODE]            also show it on the desktop of every chosen user: notify (a desktop\n"
"                                notification over D-Bus; X11 and Wayland; root for other users),\n"
"                                msg (Windows msg.exe, Cygwin), or auto (notify on Linux, msg on Cygwin)\n"
"What is shown:\n"
"  -l, --list                  list the terminals that would get the message; send nothing\n"
"  -v, --verbose               say what happened on each terminal (with -l: a header line)\n"
"  -q, --quiet                 no warnings\n"
"  -h, --help                  show this help and exit\n"
"  -V, --version               show the version and exit\n"
"\n"
"With no MESSAGE and no --file the message is read from standard input.  Control\n"
"characters in the message are shown as ^X, so it cannot drive a terminal.\n"
"Exit status: 0 delivered to every terminal; 1 error; 2 no terminal matched;\n"
"3 some terminals could not be written to (a terminal with `mesg n` is not a failure).\n",
	DEF_TIMEOUT);
}

static void parse_sources(const char *s)
{
	unsigned mask;
	if (lg_parse_sources(s, &mask) != 0)
		die(E_ERR, "unknown source in '%s' (utmp, logind, procs, auto, all)", s);
	opt.sources = mask;
}

static void parse_gui(const char *mode)
{
	if (!mode || !*mode || !strcmp(mode, "auto")) {
#ifdef __CYGWIN__
		opt.gui = GUI_MSG;
#else
		opt.gui = GUI_NOTIFY;
#endif
	} else if (!strcmp(mode, "notify")) {
		opt.gui = GUI_NOTIFY;
	} else if (!strcmp(mode, "msg")) {
		opt.gui = GUI_MSG;
	} else {
		die(E_ERR, "unknown --gui mode '%s' (notify, msg, auto)", mode);
	}
#ifndef LG_HAVE_NOTIFY
	if (opt.gui == GUI_NOTIFY)
		die(E_ERR, "--gui=notify is not available on this system");
#endif
#ifndef LG_HAVE_MSG
	if (opt.gui == GUI_MSG)
		die(E_ERR, "--gui=msg needs Cygwin (Windows msg.exe)");
#endif
}

static void add_groups(const char *csv)
{
	struct strlist l = { 0 };
	list_add(&l, csv);
	for (size_t i = 0; i < l.n; i++) {
		struct group *gr = getgrnam(l.v[i]);
		gid_t gid;
		if (gr) {
			gid = gr->gr_gid;
		} else {
			char *end;
			long v = strtol(l.v[i], &end, 10);
			if (*end || v < 0 || !getgrgid((gid_t)v))
				die(E_ERR, "unknown group '%s'", l.v[i]);
			gid = (gid_t)v;
		}
		opt.groups = xrealloc(opt.groups, (opt.ngroups + 1) * sizeof *opt.groups);
		opt.groups[opt.ngroups++] = gid;
	}
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "user", required_argument, 0, 'u' },
		{ "exclude-user", required_argument, 0, 'x' },
		{ "group", required_argument, 0, 'g' },
		{ "tty", required_argument, 0, 'T' },
		{ "skip-self", no_argument, 0, 's' },
		{ "respect-mesg", no_argument, 0, 'm' },
		{ "source", required_argument, 0, 'S' },
		{ "file", required_argument, 0, 'f' },
		{ "nobanner", no_argument, 0, 'n' },
		{ "no-bell", no_argument, 0, 'B' },
		{ "timeout", required_argument, 0, 't' },
		{ "gui", optional_argument, 0, 'G' },
		{ "list", no_argument, 0, 'l' },
		{ "verbose", no_argument, 0, 'v' },
		{ "quiet", no_argument, 0, 'q' },
		{ "help", no_argument, 0, 'h' },
		{ "version", no_argument, 0, 'V' },
		{ 0, 0, 0, 0 }
	};
	int c;

	/* setgid tty: use our own group until we have to open a terminal */
	if (lg_drop_group() != 0)
		die(E_ERR, "cannot drop group privileges: %s", strerror(errno));

	while ((c = getopt_long(argc, argv, "+u:x:g:T:smS:f:nBt:G::lvqhV", longopts, NULL)) != -1) {
		switch (c) {
		case 'u': list_add(&opt.users, optarg); break;
		case 'x': list_add(&opt.xusers, optarg); break;
		case 'g': add_groups(optarg); break;
		case 'T': list_add(&opt.ttys, optarg); break;
		case 's': opt.skip_self = 1; break;
		case 'm': opt.respect_mesg = 1; break;
		case 'S': parse_sources(optarg); break;
		case 'f': opt.file = optarg; break;
		case 'n': opt.nobanner = 1; break;
		case 'B': opt.nobell = 1; break;
		case 't': {
			char *end;
			long v = strtol(optarg, &end, 10);
			if (!*optarg || *end || v < 0 || v > 86400)
				die(E_ERR, "invalid timeout '%s' (0 to 86400 seconds)", optarg);
			opt.timeout = (int)v;
			break;
		}
		case 'G': parse_gui(optarg); break;
		case 'l': opt.list = 1; break;
		case 'v': opt.verbose = 1; break;
		case 'q': opt.quiet = 1; break;
		case 'h': usage(stdout); return 0;
		case 'V': printf(PROGRAM " (net-utils) " VERSION "\n"); return 0;
		default:
			fprintf(stderr, "Try '" PROGRAM " --help' for more information.\n");
			return E_ERR;
		}
	}
	if (opt.nobanner && !lg_privileged())
		die(E_ERR, "--nobanner is for " ROOT_TEXT " only");

	/* the terminals */
	struct lg_list found;
	struct lg_opts so = { .sources = opt.sources, .kinds = LG_TERMS };
	int rc = lg_scan(&so, &found);
	if (rc == -ENOENT)
		die(E_ERR, "cannot read /proc");
	if (rc != 0)
		die(E_ERR, "cannot look for terminals: %s", strerror(-rc));

	dev_t own[3];
	size_t nown = 0;
	for (int fd = 0; fd < 3; fd++) {
		struct stat st;
		if (isatty(fd) && fstat(fd, &st) == 0)
			own[nown++] = st.st_rdev;
	}

	size_t ntarget = 0;
	const struct lg_term **target = xrealloc(NULL, (found.nterms + 1) * sizeof *target);
	for (size_t i = 0; i < found.nterms; i++)
		if (selected(&found.terms[i], own, nown))
			target[ntarget++] = &found.terms[i];

	if (opt.list) {
		if (opt.verbose)
			printf("%-16s %-10s %-8s %s\n", "USER", "TTY", "SESSION", "SOURCE");
		for (size_t i = 0; i < ntarget; i++) {
			char s[32];
			printf("%-16s %-10s %-8s %s\n", target[i]->user, target[i]->path + 5,
			       target[i]->session[0] ? target[i]->session : "-", lg_source_names(target[i]->src, s, sizeof s));
		}
		size_t ngui = opt.gui ? gui_list() : 0;
		return ntarget || ngui ? 0 : E_NONE;
	}

	/* the message */
	struct lg_buf body = { 0 };
	if (optind < argc) {
		if (opt.file)
			die(E_ERR, "give a message or --file, not both");
		for (int i = optind; i < argc; i++) {
			if (i > optind)
				lg_buf_puts(&body, " ");
			lg_buf_puts(&body, argv[i]);
		}
	} else if (opt.file && strcmp(opt.file, "-") != 0) {
		int fd = open(opt.file, O_RDONLY);	/* with our own group, not tty's */
		if (fd < 0)
			die(E_ERR, "%s: %s", opt.file, strerror(errno));
		read_fd(fd, &body);
		close(fd);
	} else {
		if (isatty(STDIN_FILENO) && isatty(STDERR_FILENO))
			fprintf(stderr, "Enter your message, end with Ctrl-D:\n");
		read_fd(STDIN_FILENO, &body);
	}
	buf_check(&body);
	while (body.len && (body.p[body.len - 1] == '\n' || body.p[body.len - 1] == '\r'))
		body.len--;
	if (body.len == 0)
		die(E_ERR, "no message");

	struct lg_buf msg = { 0 };
	if (!opt.nobanner)
		build_banner(&msg);
	lg_buf_safe(&msg, body.p, body.len, 1);
	lg_buf_puts(&msg, "\r\n");
	buf_check(&msg);

	/* the desktop channel first: its children run alongside the terminal writes */
	struct guijob *gjobs = NULL;
	size_t ngj = opt.gui ? gui_start(&gjobs, body.p, body.len) : 0;

	if (ntarget == 0 && ngj == 0) {
		if (!opt.quiet)
			warnx_(opt.gui ? "no terminals or desktops to write to" : "no terminals to write to");
		return E_NONE;
	}

	/* one child per terminal, so a stuck terminal holds up only itself */
	pid_t *pids = xrealloc(NULL, ntarget * sizeof *pids);
	fflush(NULL);
	for (size_t i = 0; i < ntarget; i++) {
		pids[i] = fork();
		if (pids[i] == 0)
			_exit(deliver(target[i], msg.p, msg.len));
		if (pids[i] < 0)
			warnx_("fork: %s", strerror(errno));
	}

	size_t ok = 0, denied = 0, failed = 0;
	for (size_t i = 0; i < ntarget; i++) {
		int status, err;
		const char *name = target[i]->path + 5;
		if (pids[i] < 0) {
			failed++;
			continue;
		}
		while (waitpid(pids[i], &status, 0) < 0 && errno == EINTR)
			;
		err = WIFEXITED(status) ? WEXITSTATUS(status) : EIO;
		if (err == 0) {
			ok++;
			if (opt.verbose)
				printf(PROGRAM ": %s (%s): delivered\n", name, target[i]->user);
		} else if (err == EACCES || err == EPERM) {
			denied++;
			if (opt.verbose)
				printf(PROGRAM ": %s (%s): not writable (mesg n?)\n", name, target[i]->user);
		} else {
			failed++;
			if (!opt.quiet)
				warnx_("%s (%s): %s", name, target[i]->user,
				       err == ETIMEDOUT ? "timed out" : strerror(err));
		}
	}
	if (opt.verbose && ntarget)
		printf(PROGRAM ": %zu delivered, %zu not writable, %zu failed\n", ok, denied, failed);
	size_t gok = gui_reap(gjobs, ngj);
	if (ntarget == 0 && gok == 0) {		/* only the desktop channel was asked for, and it reached nobody */
		if (!opt.quiet)
			warnx_("nothing was delivered");
		return E_NONE;
	}
	return failed ? E_SOME : 0;
}
