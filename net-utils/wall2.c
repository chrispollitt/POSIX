/*
 * wall2 - write a message to the terminals of everyone logged in.
 *
 * A replacement for wall(1) for systems where utmp is gone (Debian 13 and
 * later) and logind knows no tty for SSH sessions, so that util-linux wall
 * finds nobody.  No libraries beyond libc; the logged-in terminals come from:
 *
 *   utmp    the utmp file, if the system still has one (getutxent)
 *   logind  login sessions: processes whose cgroup is session-N.scope, taken
 *           from /proc.  The terminal is the controlling tty of the processes
 *           that descend from the session's leader (the first process of the
 *           scope), so a tmux server left behind by an old login is not hit.
 *           (logind's own session files say "private data, do not parse".)
 *   procs   every terminal that is the controlling tty of some process
 *           (also graphical terminals and tmux panes); off by default on
 *           Linux.  On Cygwin, which has no logind, it is the one that finds
 *           the sessions (the tty comes from /proc/PID/ctty), so "auto" there
 *           is utmp + procs.
 *
 * Build:   cc -O2 -Wall -Wextra -o wall2 wall2.c
 * Install setgid tty, like wall, to reach other users' terminals without root:
 *          install -m 2755 -g tty wall2 /usr/local/bin/
 * The extra group is held only while a terminal is opened; the message, the
 * file given with -f and everything else is read with the caller's own group.
 *
 * Linux and Cygwin (/proc).  See wall2(1) and `wall2 --help`.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

#define PROGRAM     "wall2"
#define VERSION     "0.1"
#define MAX_MESSAGE (64 * 1024)
#define DEF_TIMEOUT 300

enum { SRC_UTMP = 1, SRC_LOGIND = 2, SRC_PROCS = 4 };
#ifdef __CYGWIN__
#define AUTO_SOURCES (SRC_UTMP | SRC_PROCS)	/* Cygwin has no logind */
#define AUTO_TEXT    "utmp,procs"
#define ROOT_TEXT    "root (or an elevated shell)"
#else
#define AUTO_SOURCES (SRC_UTMP | SRC_LOGIND)
#define AUTO_TEXT    "utmp,logind"
#define ROOT_TEXT    "root"
#endif
enum { E_ERR = 1, E_NONE = 2, E_SOME = 3 };	/* exit statuses (0 = all delivered) */

struct term {
	char path[96];		/* /dev/pts/1 */
	char user[64];		/* who the terminal belongs to */
	char session[24];	/* logind session id, if known */
	dev_t rdev;
	unsigned src;		/* SRC_* bits that found it */
};

struct strlist { char **v; size_t n; };

static struct {
	unsigned sources;
	int timeout, nobanner, nobell, list, verbose, quiet, skip_self, respect_mesg;
	const char *file;
	struct strlist users, xusers, ttys;
	gid_t *groups;
	size_t ngroups;
} opt = { .sources = AUTO_SOURCES, .timeout = DEF_TIMEOUT };

static struct term *terms;
static size_t nterms, capterms;

static gid_t priv_gid = (gid_t)-1;	/* the setgid group, held back until a tty is opened */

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

struct buf { char *p; size_t len, cap; };

static void buf_add(struct buf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		b->cap = (b->len + n + 1) * 2;
		b->p = xrealloc(b->p, b->cap);
	}
	memcpy(b->p + b->len, s, n);
	b->len += n;
	b->p[b->len] = '\0';
}

static void buf_puts(struct buf *b, const char *s) { buf_add(b, s, strlen(s)); }

/*
 * Add S to B so a terminal can do nothing with it but show it: control
 * characters become ^X, DEL becomes ^?, C1 controls (and bytes that are not
 * UTF-8) become '?'.  Tabs pass; with CRLF a newline becomes CR LF.
 */
static void buf_add_safe(struct buf *b, const char *s, size_t n, int crlf)
{
	int cont = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (cont) {
			if ((c & 0xC0) == 0x80) {
				buf_add(b, (const char *)&c, 1);
				cont--;
				continue;
			}
			cont = 0;	/* broken sequence: treat C as a fresh byte */
		}
		if (c == '\n') {
			buf_puts(b, crlf ? "\r\n" : " ");
		} else if (c == '\t') {
			buf_puts(b, "\t");
		} else if (c < 0x20) {
			char t[2] = { '^', (char)(c + 0x40) };
			buf_add(b, t, 2);
		} else if (c == 0x7f) {
			buf_puts(b, "^?");
		} else if (c < 0x80) {
			buf_add(b, (const char *)&c, 1);
		} else if (c >= 0xC2 && c <= 0xF4) {
			if (c == 0xC2 && i + 1 < n && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] <= 0x9f) {
				buf_puts(b, "?");	/* C1 control in UTF-8 */
				i++;
				continue;
			}
			buf_add(b, (const char *)&c, 1);
			cont = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
		} else {
			buf_puts(b, "?");
		}
	}
}

/*
 * Root, or on Cygwin, which has none, an elevated shell: a member of Administrators (gid 544) whose token has a
 * High (or higher) mandatory level.  Cygwin numbers the levels 0x60000 + the level's RID: High is 0x63000
 * (S-1-16-12288), System 0x64000.  A plain user, or an administrator in a shell that has not been elevated, is not.
 */
static int privileged(void)
{
	if (geteuid() == 0)
		return 1;
#ifdef __CYGWIN__
	int n = getgroups(0, NULL), admin = 0, high = 0;
	if (n > 0) {
		gid_t *g = xrealloc(NULL, (size_t)n * sizeof *g);
		n = getgroups(n, g);
		for (int i = 0; i < n; i++) {
			if (g[i] == 544)
				admin = 1;
			if (g[i] >= 0x63000 && g[i] <= 0x65000)
				high = 1;
		}
		free(g);
	}
	return admin && high;
#else
	return 0;
#endif
}

/* ---------- finding terminals ---------- */

static void add_term(const char *path, const char *user, unsigned src, const char *session)
{
	char real[PATH_MAX];
	struct stat st;

	if (strncmp(path, "/dev/", 5) != 0 || !realpath(path, real) || strncmp(real, "/dev/", 5) != 0)
		return;		/* utmp is not trustworthy: only real device nodes under /dev */
	if (strlen(real) >= sizeof terms->path || stat(real, &st) != 0 || !S_ISCHR(st.st_mode))
		return;

	for (size_t i = 0; i < nterms; i++) {
		if (terms[i].rdev == st.st_rdev) {
			terms[i].src |= src;
			if (!terms[i].session[0] && session)
				snprintf(terms[i].session, sizeof terms[i].session, "%s", session);
			return;
		}
	}
	if (nterms == capterms) {
		capterms = capterms ? capterms * 2 : 16;
		terms = xrealloc(terms, capterms * sizeof *terms);
	}
	struct term *t = &terms[nterms++];
	memset(t, 0, sizeof *t);
	snprintf(t->path, sizeof t->path, "%s", real);
	if (user && *user) {
		snprintf(t->user, sizeof t->user, "%s", user);
	} else {
		struct passwd *pw = getpwuid(st.st_uid);	/* the owner of a tty is who logged in on it */
		if (pw)
			snprintf(t->user, sizeof t->user, "%s", pw->pw_name);
		else
			snprintf(t->user, sizeof t->user, "%u", (unsigned)st.st_uid);
	}
	if (session)
		snprintf(t->session, sizeof t->session, "%s", session);
	t->rdev = st.st_rdev;
	t->src = src;
}

static void collect_utmp(void)
{
	struct utmpx *u;
	setutxent();
	while ((u = getutxent()) != NULL) {
		char line[sizeof u->ut_line + 1], user[sizeof u->ut_user + 1], path[sizeof line + 8];
		if (u->ut_type != USER_PROCESS)
			continue;
		snprintf(line, sizeof line, "%.*s", (int)sizeof u->ut_line, u->ut_line);
		snprintf(user, sizeof user, "%.*s", (int)sizeof u->ut_user, u->ut_user);
		if (!line[0] || !user[0] || line[0] == ':')	/* ":0" is an X display */
			continue;
		if (line[0] == '/')
			snprintf(path, sizeof path, "%s", line);
		else
			snprintf(path, sizeof path, "/dev/%s", line);
		add_term(path, user, SRC_UTMP, NULL);
	}
	endutxent();
}

struct proc {
	pid_t pid, ppid;
	unsigned long tty;	/* tty_nr of /proc/PID/stat; 0 = none */
	char ctty[64];		/* Cygwin: the path in /proc/PID/ctty ("" = none) */
	unsigned long long start;
	char scope[24];		/* logind session id from the cgroup name */
};

static int proc_cmp(const void *a, const void *b)
{
	pid_t x = ((const struct proc *)a)->pid, y = ((const struct proc *)b)->pid;
	return x < y ? -1 : x > y;
}

/* "0::/user.slice/user-1000.slice/session-82513.scope" -> "82513" ("c1" for a session without audit id) */
static void scope_of(pid_t pid, char *out, size_t sz)
{
	char path[64], line[1024];
	FILE *f;

	out[0] = '\0';
	snprintf(path, sizeof path, "/proc/%d/cgroup", (int)pid);
	if (!(f = fopen(path, "r")))
		return;
	while (fgets(line, sizeof line, f)) {
		char *p = strstr(line, "/session-");
		if (!p)
			continue;
		p += strlen("/session-");
		size_t n = strspn(p, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
		if (n && n < sz && strncmp(p + n, ".scope", 6) == 0) {
			memcpy(out, p, n);
			out[n] = '\0';
			break;
		}
	}
	fclose(f);
}

static int read_proc(pid_t pid, struct proc *p)
{
	char path[64], buf[2048], *rp;
	FILE *f;
	size_t n;
	char state;
	int ppid, pgrp, sess;
	long tty;

	snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
	if (!(f = fopen(path, "r")))
		return -1;
	n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = '\0';
	rp = strrchr(buf, ')');	/* the command name may hold spaces and parentheses */
	if (!rp)
		return -1;
	/* fields after the name: state ppid pgrp session tty_nr, then 14 more, then starttime */
	if (sscanf(rp + 1, " %c %d %d %d %ld"
		   " %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu",
		   &state, &ppid, &pgrp, &sess, &tty, &p->start) != 6)
		return -1;
	p->pid = pid;
	p->ppid = ppid;
	p->tty = (unsigned long)tty;
	scope_of(pid, p->scope, sizeof p->scope);
	p->ctty[0] = '\0';
#ifdef __CYGWIN__
	/* Cygwin numbers its ttys like Linux's (pty = 136) but names them /dev/ptyN, so ask for the name */
	snprintf(path, sizeof path, "/proc/%d/ctty", (int)pid);
	if ((f = fopen(path, "r"))) {
		if (fgets(p->ctty, sizeof p->ctty, f))
			p->ctty[strcspn(p->ctty, "\n")] = '\0';
		fclose(f);
	}
#endif
	return 0;
}

#ifndef __CYGWIN__
/* tty_nr -> device path.  pts and the ttyN / ttySN consoles directly, anything else by looking in /dev. */
static int tty_path(unsigned long nr, char *out, size_t sz)
{
	unsigned major = (nr >> 8) & 0xfff;
	unsigned minor = (nr & 0xff) | ((nr >> 12) & 0xfff00);

	if (major >= 136 && major <= 143) {
		snprintf(out, sz, "/dev/pts/%u", minor + 256 * (major - 136));
		return 0;
	}
	if (major == 4) {
		if (minor < 64)
			snprintf(out, sz, "/dev/tty%u", minor);
		else
			snprintf(out, sz, "/dev/ttyS%u", minor - 64);
		return 0;
	}
	if (major == 5 && minor <= 1)
		return -1;	/* /dev/tty and /dev/console are not somebody's terminal */

	DIR *d = opendir("/dev");
	if (!d)
		return -1;
	struct dirent *de;
	int found = -1;
	while ((de = readdir(d))) {
		char p[PATH_MAX];
		struct stat st;
		snprintf(p, sizeof p, "/dev/%s", de->d_name);
		if (lstat(p, &st) == 0 && S_ISCHR(st.st_mode) && st.st_rdev == makedev(major, minor)) {
			if (strlen(p) < sz) {
				memcpy(out, p, strlen(p) + 1);
				found = 0;
			}
			break;
		}
	}
	closedir(d);
	return found;
}
#endif

static const struct proc *find_proc(const struct proc *all, size_t n, pid_t pid)
{
	struct proc key = { .pid = pid };
	return bsearch(&key, all, n, sizeof *all, proc_cmp);
}

/* the leader of a session scope: its earliest process (smallest start time) */
static pid_t scope_leader(const struct proc *all, size_t n, const char *scope)
{
	const struct proc *best = NULL;
	for (size_t i = 0; i < n; i++)
		if (strcmp(all[i].scope, scope) == 0 && (!best || all[i].start < best->start))
			best = &all[i];
	return best ? best->pid : 0;
}

static void collect_procs(void)
{
	DIR *d = opendir("/proc");
	struct proc *all = NULL;
	size_t n = 0, cap = 0;
	struct dirent *de;

	if (!d)
		die(E_ERR, "cannot read /proc: %s", strerror(errno));
	while ((de = readdir(d))) {
		char *end;
		long pid = strtol(de->d_name, &end, 10);
		if (*end || pid <= 0)
			continue;
		if (n == cap) {
			cap = cap ? cap * 2 : 256;
			all = xrealloc(all, cap * sizeof *all);
		}
		if (read_proc((pid_t)pid, &all[n]) == 0)
			n++;
	}
	closedir(d);
	qsort(all, n, sizeof *all, proc_cmp);

	for (size_t i = 0; i < n; i++) {
		char path[96];
#ifdef __CYGWIN__
		if (!all[i].ctty[0] || strlen(all[i].ctty) >= sizeof path)
			continue;
		memcpy(path, all[i].ctty, strlen(all[i].ctty) + 1);
#else
		if (!all[i].tty || tty_path(all[i].tty, path, sizeof path) != 0)
			continue;
#endif
		if (opt.sources & SRC_PROCS)
			add_term(path, NULL, SRC_PROCS, all[i].scope[0] ? all[i].scope : NULL);
		if ((opt.sources & SRC_LOGIND) && all[i].scope[0]) {
			/* keep it only if it descends from the leader of its own session scope */
			pid_t leader = scope_leader(all, n, all[i].scope);
			const struct proc *cur = &all[i];
			for (int hops = 0; hops < 512 && cur; hops++) {
				if (cur->pid == leader) {
					add_term(path, NULL, SRC_LOGIND, all[i].scope);
					break;
				}
				const struct proc *par = find_proc(all, n, cur->ppid);
				if (!par || strcmp(par->scope, cur->scope) != 0)
					break;
				cur = par;
			}
		}
	}
	free(all);
}

/* ---------- choosing ---------- */

static int user_in_group(const char *user, gid_t gid)
{
	struct passwd *pw = getpwnam(user);
	if (pw && pw->pw_gid == gid)
		return 1;
	struct group *gr = getgrgid(gid);
	if (gr)
		for (char **m = gr->gr_mem; m && *m; m++)
			if (strcmp(*m, user) == 0)
				return 1;
	return 0;
}

static int selected(const struct term *t, const dev_t *own, size_t nown)
{
	struct stat st;

	if (opt.users.n && !list_has(&opt.users, t->user))
		return 0;
	if (opt.xusers.n && list_has(&opt.xusers, t->user))
		return 0;
	if (opt.ttys.n && !list_has(&opt.ttys, t->path + 5) && !list_has(&opt.ttys, t->path))
		return 0;
	if (opt.ngroups) {
		int ok = 0;
		for (size_t i = 0; i < opt.ngroups && !ok; i++)
			ok = user_in_group(t->user, opt.groups[i]);
		if (!ok)
			return 0;
	}
	for (size_t i = 0; i < nown; i++)
		if (opt.skip_self && own[i] == t->rdev)
			return 0;
	if (opt.respect_mesg && (stat(t->path, &st) != 0 || !(st.st_mode & S_IWGRP)))
		return 0;	/* mesg n */
	return 1;
}

static const char *src_names(unsigned s, char *out, size_t sz)
{
	out[0] = '\0';
	if (s & SRC_UTMP)
		strncat(out, "utmp", sz - strlen(out) - 1);
	if (s & SRC_LOGIND)
		strncat(out, out[0] ? "+logind" : "logind", sz - strlen(out) - 1);
	if (s & SRC_PROCS)
		strncat(out, out[0] ? "+procs" : "procs", sz - strlen(out) - 1);
	return out;
}

/* ---------- the message ---------- */

static void read_fd(int fd, struct buf *b)
{
	char chunk[4096];
	ssize_t r;
	while ((r = read(fd, chunk, sizeof chunk)) != 0) {
		if (r < 0) {
			if (errno == EINTR)
				continue;
			die(E_ERR, "read error: %s", strerror(errno));
		}
		buf_add(b, chunk, (size_t)r);
		if (b->len > MAX_MESSAGE)
			die(E_ERR, "message too long (more than %d bytes)", MAX_MESSAGE);
	}
}

static void build_banner(struct buf *out)
{
	char host[HOST_NAME_MAX + 1] = "", datebuf[64], line[1024];
	const char *from = NULL, *tty = ttyname(STDIN_FILENO);
	time_t now = time(NULL);
	struct tm tm;

	gethostname(host, sizeof host - 1);
	if (getuid() == 0 && getenv("SUDO_USER"))
		from = getenv("SUDO_USER");
	if (!from) {
		struct passwd *pw = getpwuid(getuid());
		from = pw ? pw->pw_name : "someone";
	}
	if (tty && strncmp(tty, "/dev/", 5) == 0)
		tty += 5;
	else
		tty = "somewhere";
	localtime_r(&now, &tm);
	strftime(datebuf, sizeof datebuf, "%a %b %e %H:%M:%S %Y", &tm);

	if (!opt.nobell)
		buf_puts(out, "\a");
	buf_puts(out, "\r\n");
	snprintf(line, sizeof line, "Broadcast message from %s@%s (%s) (%s):", from, host, tty, datebuf);
	buf_add_safe(out, line, strlen(line), 0);
	buf_puts(out, "\r\n\r\n");
}

/* ---------- delivery ---------- */

static int ms_left(const struct timespec *deadline)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	long ms = (deadline->tv_sec - now.tv_sec) * 1000 + (deadline->tv_nsec - now.tv_nsec) / 1000000;
	return ms < 0 ? 0 : (int)(ms > INT_MAX ? INT_MAX : ms);
}

/* runs in a child process: 0 on success, else an errno value (ETIMEDOUT if the terminal stayed blocked) */
static int deliver(const struct term *t, const char *msg, size_t len)
{
	struct stat st;
	struct timespec deadline;
	size_t off = 0;
	int fd;

	if (priv_gid != (gid_t)-1 && setegid(priv_gid) != 0)
		priv_gid = (gid_t)-1;	/* carry on with our own group; the open decides */
	fd = open(t->path, O_WRONLY | O_NONBLOCK | O_NOCTTY);
	if (priv_gid != (gid_t)-1)
		setegid(getgid());
	if (fd < 0)
		return errno;
	if (fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode) || st.st_rdev != t->rdev || !isatty(fd))
		return ENOTTY;

	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec += opt.timeout;
	while (off < len) {
		ssize_t w = write(fd, msg + off, len - off);
		if (w > 0) {
			off += (size_t)w;
		} else if (w < 0 && errno == EINTR) {
			continue;
		} else if (w < 0 && errno == EAGAIN) {
			int ms = ms_left(&deadline);
			if (ms == 0)
				return ETIMEDOUT;
			struct pollfd p = { .fd = fd, .events = POLLOUT };
			poll(&p, 1, ms);
		} else {
			return w < 0 ? errno : EIO;
		}
	}
	close(fd);
	return 0;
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
	char *copy = strdup(s), *save = NULL;
	unsigned mask = 0;
	if (!copy)
		die(E_ERR, "out of memory");
	for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
		if (!strcmp(tok, "auto"))
			mask |= AUTO_SOURCES;
		else if (!strcmp(tok, "all"))
			mask |= SRC_UTMP | SRC_LOGIND | SRC_PROCS;
		else if (!strcmp(tok, "utmp"))
			mask |= SRC_UTMP;
		else if (!strcmp(tok, "logind"))
			mask |= SRC_LOGIND;
		else if (!strcmp(tok, "procs"))
			mask |= SRC_PROCS;
		else
			die(E_ERR, "unknown source '%s' (utmp, logind, procs, auto, all)", tok);
	}
	free(copy);
	if (!mask)
		die(E_ERR, "empty --source list");
	opt.sources = mask;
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
		{ "list", no_argument, 0, 'l' },
		{ "verbose", no_argument, 0, 'v' },
		{ "quiet", no_argument, 0, 'q' },
		{ "help", no_argument, 0, 'h' },
		{ "version", no_argument, 0, 'V' },
		{ 0, 0, 0, 0 }
	};
	int c;

	/* setgid tty: use our own group until we have to open a terminal */
	if (getegid() != getgid()) {
		priv_gid = getegid();
		if (setegid(getgid()) != 0)
			die(E_ERR, "cannot drop group privileges: %s", strerror(errno));
	}

	while ((c = getopt_long(argc, argv, "+u:x:g:T:smS:f:nBt:lvqhV", longopts, NULL)) != -1) {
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
	if (opt.nobanner && !privileged())
		die(E_ERR, "--nobanner is for " ROOT_TEXT " only");

	/* the terminals */
	if (opt.sources & SRC_UTMP)
		collect_utmp();
	if (opt.sources & (SRC_LOGIND | SRC_PROCS))
		collect_procs();

	dev_t own[3];
	size_t nown = 0;
	for (int fd = 0; fd < 3; fd++) {
		struct stat st;
		if (isatty(fd) && fstat(fd, &st) == 0)
			own[nown++] = st.st_rdev;
	}

	size_t ntarget = 0;
	struct term **target = xrealloc(NULL, (nterms + 1) * sizeof *target);
	for (size_t i = 0; i < nterms; i++)
		if (selected(&terms[i], own, nown))
			target[ntarget++] = &terms[i];

	if (opt.list) {
		if (opt.verbose)
			printf("%-16s %-10s %-8s %s\n", "USER", "TTY", "SESSION", "SOURCE");
		for (size_t i = 0; i < ntarget; i++) {
			char s[32];
			printf("%-16s %-10s %-8s %s\n", target[i]->user, target[i]->path + 5,
			       target[i]->session[0] ? target[i]->session : "-", src_names(target[i]->src, s, sizeof s));
		}
		return ntarget ? 0 : E_NONE;
	}

	/* the message */
	struct buf body = { 0 };
	if (optind < argc) {
		if (opt.file)
			die(E_ERR, "give a message or --file, not both");
		for (int i = optind; i < argc; i++) {
			if (i > optind)
				buf_puts(&body, " ");
			buf_puts(&body, argv[i]);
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
	while (body.len && (body.p[body.len - 1] == '\n' || body.p[body.len - 1] == '\r'))
		body.len--;
	if (body.len == 0)
		die(E_ERR, "no message");

	struct buf msg = { 0 };
	if (!opt.nobanner)
		build_banner(&msg);
	buf_add_safe(&msg, body.p, body.len, 1);
	buf_puts(&msg, "\r\n");

	if (ntarget == 0) {
		if (!opt.quiet)
			warnx_("no terminals to write to");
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
	if (opt.verbose)
		printf(PROGRAM ": %zu delivered, %zu not writable, %zu failed\n", ok, denied, failed);
	return failed ? E_SOME : 0;
}
