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
 *           (also graphical terminals and tmux panes); on by default where
 *           there is no utmp file.  On Cygwin, which has no logind, it is the one that finds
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
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

#define PROGRAM     "wall2"
#define VERSION     "0.1"
#define MAX_MESSAGE (64 * 1024)
#define DEF_TIMEOUT 300

/* the notify channel speaks little-endian D-Bus and needs a Linux-style /run/user */
#if !defined(__CYGWIN__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define GUI_NOTIFY_OK 1
#endif

enum { SRC_UTMP = 1, SRC_LOGIND = 2, SRC_PROCS = 4, SRC_AUTO = 8 /* resolved after the options are read */ };
#ifdef __CYGWIN__
#define AUTO_TEXT    "utmp,procs"
#define ROOT_TEXT    "root (or an elevated shell)"
#else
#define AUTO_TEXT    "utmp,logind, and procs where there is no utmp file"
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
	int timeout, nobanner, nobell, list, verbose, quiet, skip_self, respect_mesg, gui;
	const char *file;
	struct strlist users, xusers, ttys;
	gid_t *groups;
	size_t ngroups;
} opt = { .sources = SRC_AUTO, .timeout = DEF_TIMEOUT };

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
 * UTF-8) become '?'.  Tabs pass.  NL says what a newline becomes: 0 a space,
 * 1 CR LF, 2 stays a newline.
 */
static void buf_add_safe(struct buf *b, const char *s, size_t n, int nl)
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
			buf_puts(b, nl == 1 ? "\r\n" : nl == 2 ? "\n" : " ");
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

/*
 * What "auto" means.  Cygwin has no logind and a utmp that holds nothing live: utmp + procs.  On Linux it is
 * utmp + logind, plus procs where there is no utmp file (Debian 13, WSL, a container, a minimal init): there
 * `who` and `w` see only what logind knows, which leaves out graphical terminals (GNOME Terminal runs its
 * shells as user services, outside any login session) and, without systemd, everything.
 */
static unsigned auto_sources(void)
{
#ifdef __CYGWIN__
	return SRC_UTMP | SRC_PROCS;
#else
	unsigned s = SRC_UTMP | SRC_LOGIND;
	if (access("/var/run/utmp", F_OK) != 0 && access("/run/utmp", F_OK) != 0)
		s |= SRC_PROCS;
	return s;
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
	memcpy(t->path, real, strlen(real) + 1);	/* the length was checked above */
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

/* does the user pass -u, -x and -g? */
static int user_ok(const char *user)
{
	if (opt.users.n && !list_has(&opt.users, user))
		return 0;
	if (opt.xusers.n && list_has(&opt.xusers, user))
		return 0;
	if (opt.ngroups) {
		int ok = 0;
		for (size_t i = 0; i < opt.ngroups && !ok; i++)
			ok = user_in_group(user, opt.groups[i]);
		if (!ok)
			return 0;
	}
	return 1;
}

static int selected(const struct term *t, const dev_t *own, size_t nown)
{
	struct stat st;

	if (!user_ok(t->user))
		return 0;
	if (opt.ttys.n && !list_has(&opt.ttys, t->path + 5) && !list_has(&opt.ttys, t->path))
		return 0;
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

/* who is sending: the invoking user (SUDO_USER, when root got here by sudo) */
static const char *sender_name(void)
{
	struct passwd *pw;
	if (getuid() == 0 && getenv("SUDO_USER"))
		return getenv("SUDO_USER");
	pw = getpwuid(getuid());
	return pw ? pw->pw_name : "someone";
}

static void build_banner(struct buf *out)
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
	if (fd < 0)
		return errno;
	if (priv_gid != (gid_t)-1 && setegid(getgid()) != 0) {	/* give the extra group back; if we cannot, do not write */
		int e = errno;
		close(fd);
		return e;
	}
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

/* ---------- the GUI channel (-G) ---------- */

/*
 * Linux, "notify": a desktop notification on each user's session bus
 * (org.freedesktop.Notifications.Notify), which X11 and Wayland desktops both implement.  The D-Bus wire
 * protocol is spoken directly (a few dozen lines, no libdbus/libsystemd): EXTERNAL authentication, Hello, Notify.
 * To reach another user, wall2 must be root: it switches to that uid in a child process before connecting,
 * because the bus authenticates by uid.
 *
 * Cygwin, "msg": the Windows msg.exe, which pops a box on the Windows sessions (Windows Home has no msg.exe).
 */
enum { GUI_NONE = 0, GUI_NOTIFY = 1, GUI_MSG = 2 };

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

static void sanitize_for_gui(struct buf *out, const char *s, size_t n)
{
	buf_add_safe(out, s, n, 2);	/* control characters shown as ^X, newlines kept */
}

#ifdef GUI_NOTIFY_OK

struct guiuser { uid_t uid; char name[64]; };

static void gui_add(struct guiuser **l, size_t *n, size_t *cap, uid_t uid)
{
	struct passwd *pw = getpwuid(uid);
	if (!pw || !user_ok(pw->pw_name))
		return;
	for (size_t i = 0; i < *n; i++)
		if ((*l)[i].uid == uid)
			return;
	if (*n == *cap) {
		*cap = *cap ? *cap * 2 : 8;
		*l = xrealloc(*l, *cap * sizeof **l);
	}
	(*l)[*n].uid = uid;
	snprintf((*l)[*n].name, sizeof (*l)[*n].name, "%s", pw->pw_name);
	(*n)++;
}

/* users who have a session bus: /run/user/UID/bus, and our own if DBUS_SESSION_BUS_ADDRESS is set */
static size_t collect_gui(struct guiuser **out)
{
	size_t n = 0, cap = 0;
	DIR *d = opendir("/run/user");
	struct dirent *de;
	const char *env = getenv("DBUS_SESSION_BUS_ADDRESS");

	*out = NULL;
	while (d && (de = readdir(d))) {
		char *end, path[64];
		struct stat st;
		long v = strtol(de->d_name, &end, 10);
		if (!de->d_name[0] || *end || v < 0)
			continue;
		snprintf(path, sizeof path, "/run/user/%ld/bus", v);
		if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode))
			gui_add(out, &n, &cap, (uid_t)v);
	}
	if (d)
		closedir(d);
	if (env && *env)
		gui_add(out, &n, &cap, getuid());
	return n;
}

/* --- minimal D-Bus (little-endian) --- */

static void b_align(struct buf *b, size_t n)
{
	while (b->len % n)
		buf_add(b, "", 1);
}
static void b_byte(struct buf *b, unsigned char v) { buf_add(b, (const char *)&v, 1); }
static void b_u32(struct buf *b, uint32_t v) { b_align(b, 4); buf_add(b, (const char *)&v, 4); }
static void b_str(struct buf *b, const char *s)
{
	size_t n = strlen(s);
	b_u32(b, (uint32_t)n);
	buf_add(b, s, n + 1);
}
static void b_sig(struct buf *b, const char *s)
{
	size_t n = strlen(s);
	b_byte(b, (unsigned char)n);
	buf_add(b, s, n + 1);
}

/* a header field: STRUCT(BYTE code, VARIANT value) */
static void hfield(struct buf *f, unsigned char code, char type, const char *val)
{
	char sg[2] = { type, 0 };
	b_align(f, 8);
	b_byte(f, code);
	if (type == 'g') {
		b_sig(f, "g");
		b_sig(f, val);
	} else {
		b_sig(f, sg);
		b_str(f, val);
	}
}

static void build_call(struct buf *m, uint32_t serial, const char *dest, const char *path, const char *iface,
		       const char *member, const char *sig, const struct buf *body)
{
	struct buf f = { 0 };
	unsigned char fixed[12] = { 'l', 1, 0, 1 };
	uint32_t blen = body ? (uint32_t)body->len : 0, flen;

	hfield(&f, 1, 'o', path);
	hfield(&f, 2, 's', iface);
	hfield(&f, 3, 's', member);
	hfield(&f, 6, 's', dest);
	if (sig && *sig)
		hfield(&f, 8, 'g', sig);
	flen = (uint32_t)f.len;
	memcpy(fixed + 4, &blen, 4);
	memcpy(fixed + 8, &serial, 4);
	buf_add(m, (const char *)fixed, 12);
	buf_add(m, (const char *)&flen, 4);
	buf_add(m, f.p, f.len);
	b_align(m, 8);
	if (body && body->len)
		buf_add(m, body->p, body->len);
	free(f.p);
}

static int read_exact(int fd, void *p, size_t n)
{
	char *c = p;
	while (n) {
		ssize_t r = read(fd, c, n);
		if (r > 0) {
			c += r;
			n -= (size_t)r;
		} else if (r == 0) {
			errno = ECONNRESET;
			return -1;
		} else if (errno == EINTR) {
			continue;
		} else {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				errno = ETIMEDOUT;
			return -1;
		}
	}
	return 0;
}

static int send_all(int fd, const void *p, size_t n)
{
	const char *c = p;
	while (n) {
		ssize_t w = send(fd, c, n, MSG_NOSIGNAL);
		if (w > 0) {
			c += w;
			n -= (size_t)w;
		} else if (w < 0 && errno == EINTR) {
			continue;
		} else {
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
				errno = ETIMEDOUT;
			return -1;
		}
	}
	return 0;
}

struct reply { int type; uint32_t reply_serial; char err[96]; };

static int read_reply(int fd, struct reply *r)
{
	unsigned char h[16], *m;
	uint32_t blen, flen;
	size_t hdr, total, pos, end;

	if (read_exact(fd, h, 16))
		return -1;
	if (h[0] != 'l' || h[3] != 1) {
		errno = EPROTO;
		return -1;
	}
	memcpy(&blen, h + 4, 4);
	memcpy(&flen, h + 12, 4);
	if (flen > 65536 || blen > (1u << 20)) {
		errno = EPROTO;
		return -1;
	}
	hdr = (16 + (size_t)flen + 7) & ~(size_t)7;
	total = hdr + blen;
	m = xrealloc(NULL, total);
	memcpy(m, h, 16);
	if (read_exact(fd, m + 16, total - 16)) {
		int e = errno;
		free(m);
		errno = e;
		return -1;
	}
	r->type = m[1];
	r->reply_serial = 0;
	r->err[0] = '\0';
	pos = 16;
	end = 16 + (size_t)flen;
	while (pos < end) {
		unsigned code, sl;
		char sc;
		pos = (pos + 7) & ~(size_t)7;
		if (pos + 3 > end)
			break;
		code = m[pos++];
		sl = m[pos++];
		if (!sl || pos + sl + 1 > end)
			break;
		sc = (char)m[pos];
		pos += sl + 1;
		if (sc == 'u') {
			pos = (pos + 3) & ~(size_t)3;
			if (pos + 4 > end)
				break;
			if (code == 5)
				memcpy(&r->reply_serial, m + pos, 4);
			pos += 4;
		} else if (sc == 's' || sc == 'o') {
			uint32_t n;
			pos = (pos + 3) & ~(size_t)3;
			if (pos + 4 > end)
				break;
			memcpy(&n, m + pos, 4);
			pos += 4;
			if ((size_t)n + 1 > end - pos)
				break;
			if (code == 4)
				snprintf(r->err, sizeof r->err, "%.*s", (int)n, (const char *)m + pos);
			pos += (size_t)n + 1;
		} else if (sc == 'g') {
			if (pos >= end)
				break;
			pos += 1 + (size_t)m[pos] + 1;
		} else {
			break;
		}
	}
	free(m);
	return 0;
}

/* send a call and wait for its reply: 0 ok; ENODEV nobody owns the service; EPROTO any other D-Bus error */
static int bus_call(int fd, uint32_t serial, const struct buf *msg)
{
	struct reply r;
	if (send_all(fd, msg->p, msg->len))
		return errno;
	for (int i = 0; i < 64; i++) {	/* skip signals such as NameAcquired */
		if (read_reply(fd, &r))
			return errno ? errno : EPROTO;
		if ((r.type == 2 || r.type == 3) && r.reply_serial == serial) {
			if (r.type == 2)
				return 0;
			return strstr(r.err, "ServiceUnknown") || strstr(r.err, "NameHasNoOwner") ? ENODEV : EPROTO;
		}
	}
	return EPROTO;
}

/* where the session bus is: our own DBUS_SESSION_BUS_ADDRESS (path or abstract), else /run/user/UID/bus */
static int bus_connect(uid_t uid)
{
	struct sockaddr_un sa;
	socklen_t len;
	const char *addr = uid == getuid() ? getenv("DBUS_SESSION_BUS_ADDRESS") : NULL;
	struct timeval tv = { 5, 0 };
	int fd;

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (addr && !strncmp(addr, "unix:path=", 10)) {
		size_t n = strcspn(addr + 10, ",;");
		if (n >= sizeof sa.sun_path)
			return -ENAMETOOLONG;
		memcpy(sa.sun_path, addr + 10, n);
		len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
	} else if (addr && !strncmp(addr, "unix:abstract=", 14)) {
		size_t n = strcspn(addr + 14, ",;");
		if (n + 1 >= sizeof sa.sun_path)
			return -ENAMETOOLONG;
		memcpy(sa.sun_path + 1, addr + 14, n);	/* sun_path[0] stays NUL: abstract */
		len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
	} else {
		snprintf(sa.sun_path, sizeof sa.sun_path, "/run/user/%u/bus", (unsigned)uid);
		len = (socklen_t)sizeof sa;
	}
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	if (connect(fd, (struct sockaddr *)&sa, len) != 0) {
		int e = errno;
		close(fd);
		return -e;
	}
	return fd;
}

static void xml_escape(struct buf *out, const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		switch (s[i]) {
		case '&': buf_puts(out, "&amp;"); break;
		case '<': buf_puts(out, "&lt;"); break;
		case '>': buf_puts(out, "&gt;"); break;
		default: buf_add(out, s + i, 1);
		}
	}
}

/* in a child: show SUMMARY/TEXT as USER's notification.  0 on success, else an errno-style code. */
static int gui_notify_child(const struct guiuser *u, const char *summary, const char *text)
{
	char dec[16], hex[40], line[256], resp[256];
	struct buf call = { 0 }, body = { 0 };
	size_t n = 0, lenpos, start;
	int fd, rc;

	if (u->uid != getuid()) {
		struct passwd *pw = getpwuid(u->uid);
		if (geteuid() != 0)
			return EPERM;
		if (!pw || initgroups(pw->pw_name, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 ||
		    setuid(u->uid) != 0 || geteuid() != u->uid)
			return errno ? errno : EPERM;
	}
	fd = bus_connect(u->uid);
	if (fd < 0)
		return -fd;

	/* EXTERNAL: the uid as decimal text, hex-encoded; then BEGIN */
	snprintf(dec, sizeof dec, "%u", (unsigned)geteuid());
	for (size_t i = 0; dec[i]; i++)
		snprintf(hex + 2 * i, 3, "%02x", (unsigned char)dec[i]);
	line[0] = '\0';	/* the protocol starts with one NUL byte */
	n = (size_t)snprintf(line + 1, sizeof line - 1, "AUTH EXTERNAL %s\r\n", hex) + 1;
	if (send_all(fd, line, n))
		return errno;
	for (n = 0; n < sizeof resp - 1; n++) {
		if (read_exact(fd, resp + n, 1))
			return errno;
		if (resp[n] == '\n')
			break;
	}
	resp[n < sizeof resp - 1 ? n : sizeof resp - 1] = '\0';
	if (strncmp(resp, "OK ", 3) != 0)
		return EACCES;
	if (send_all(fd, "BEGIN\r\n", 7))
		return errno;

	build_call(&call, 1, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", NULL, NULL);
	if ((rc = bus_call(fd, 1, &call)) != 0)
		return rc;

	/* Notify(s app_name, u replaces_id, s icon, s summary, s body, as actions, a{sv} hints, i expire) */
	b_str(&body, PROGRAM);
	b_u32(&body, 0);
	b_str(&body, "dialog-information");
	b_str(&body, summary);
	b_str(&body, text);
	b_u32(&body, 0);			/* no actions */
	b_u32(&body, 0);			/* hints: length, patched below */
	lenpos = body.len - 4;
	b_align(&body, 8);
	start = body.len;
	b_str(&body, "urgency");		/* {"urgency": byte 2}: critical, so it stays until dismissed */
	b_sig(&body, "y");
	b_byte(&body, 2);
	{
		uint32_t hl = (uint32_t)(body.len - start);
		memcpy(body.p + lenpos, &hl, 4);
	}
	b_u32(&body, 0);			/* expire_timeout 0: never */
	call.len = 0;
	build_call(&call, 2, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
		   "org.freedesktop.Notifications", "Notify", "susssasa{sv}i", &body);
	rc = bus_call(fd, 2, &call);
	close(fd);
	return rc;
}
#endif /* GUI_NOTIFY_OK */

#ifdef __CYGWIN__
/* in a child: run msg.exe for WHO ("*" = every session); does not return */
static void gui_msg_exec(const char *who, const char *text)
{
	char timearg[32];
	static const char *const exes[] = { "/cygdrive/c/Windows/System32/msg.exe", "/cygdrive/c/Windows/Sysnative/msg.exe" };

	snprintf(timearg, sizeof timearg, "/TIME:%d", opt.timeout ? opt.timeout : 1);
	for (size_t i = 0; i < sizeof exes / sizeof *exes; i++)
		if (access(exes[i], X_OK) == 0)
			execl(exes[i], "msg", who, timearg, text, (char *)NULL);
	execlp("msg", "msg", who, timearg, text, (char *)NULL);
	_exit(127);
}
#endif

/* list who the GUI channel would reach; returns how many */
static size_t gui_list(void)
{
	size_t n = 0;
#ifdef GUI_NOTIFY_OK
	if (opt.gui == GUI_NOTIFY) {
		struct guiuser *u;
		n = collect_gui(&u);
		for (size_t i = 0; i < n; i++)
			printf("%-16s %-10s %-8s %s\n", u[i].name, "(gui)", "-", "notify");
		free(u);
	}
#endif
#ifdef __CYGWIN__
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
	struct buf plain = { 0 };

	*jobs = NULL;
	fflush(NULL);
	sanitize_for_gui(&plain, body, blen);
#ifdef GUI_NOTIFY_OK
	if (opt.gui == GUI_NOTIFY) {
		struct buf xml = { 0 };
		struct guiuser *u;
		char summary[192], host[HOST_NAME_MAX + 1] = "";
		size_t nu;

		gethostname(host, sizeof host - 1);
		snprintf(summary, sizeof summary, "Broadcast message from %s@%s", sender_name(), host);
		xml_escape(&xml, plain.p ? plain.p : "", plain.len);	/* the body of a notification may carry markup */
		nu = collect_gui(&u);
		for (size_t i = 0; i < nu; i++) {
			pid_t pid = fork();
			if (pid == 0)
				_exit(gui_notify_child(&u[i], summary, xml.p ? xml.p : ""));
			if (pid > 0)
				job_add(jobs, &n, &cap, pid, u[i].name);
		}
		free(u);
		free(xml.p);
	}
#endif
#ifdef __CYGWIN__
	if (opt.gui == GUI_MSG) {
		size_t nt = opt.users.n ? opt.users.n : 1;
		for (size_t i = 0; i < nt; i++) {
			const char *who = opt.users.n ? opt.users.v[i] : "*";
			pid_t pid = fork();
			if (pid == 0)
				gui_msg_exec(who, plain.p ? plain.p : "");
			if (pid > 0)
				job_add(jobs, &n, &cap, pid, who);
		}
	}
#endif
	free(plain.p);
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
	char *copy = strdup(s), *save = NULL;
	unsigned mask = 0;
	if (!copy)
		die(E_ERR, "out of memory");
	for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
		if (!strcmp(tok, "auto"))
			mask |= SRC_AUTO;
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
#ifndef GUI_NOTIFY_OK
	if (opt.gui == GUI_NOTIFY)
		die(E_ERR, "--gui=notify is not available on this system");
#endif
#ifndef __CYGWIN__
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
	if (getegid() != getgid()) {
		priv_gid = getegid();
		if (setegid(getgid()) != 0)
			die(E_ERR, "cannot drop group privileges: %s", strerror(errno));
	}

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
	if (opt.sources & SRC_AUTO) {
		opt.sources &= ~(unsigned)SRC_AUTO;
		opt.sources |= auto_sources();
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
		size_t ngui = opt.gui ? gui_list() : 0;
		return ntarget || ngui ? 0 : E_NONE;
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
