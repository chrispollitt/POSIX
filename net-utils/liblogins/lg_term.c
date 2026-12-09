/* liblogins - terminals: utmp, logind sessions, controlling ttys */
#include "lg_internal.h"

#include <dirent.h>
#include <pwd.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <utmpx.h>

struct ctx {
	struct lg_list *l;
	size_t cap;
};

/* ---------- the list ---------- */

static int add_term(struct ctx *c, const char *path, const char *user, unsigned src, const char *session,
		    time_t login, const char *host)
{
	struct lg_list *l = c->l;
	char real[PATH_MAX];
	struct stat st;
	struct lg_term *t;

	if (strncmp(path, "/dev/", 5) != 0 || !realpath(path, real) || strncmp(real, "/dev/", 5) != 0)
		return 0;	/* utmp is not trustworthy: only real device nodes under /dev */
	if (strlen(real) >= sizeof t->path || stat(real, &st) != 0 || !S_ISCHR(st.st_mode))
		return 0;

	for (size_t i = 0; i < l->nterms; i++) {
		t = &l->terms[i];
		if (t->rdev == st.st_rdev) {
			t->src |= src;
			if (!t->session[0] && session)
				lg_scopy(t->session, sizeof t->session, session);
			if (!t->host[0] && host)
				lg_scopy(t->host, sizeof t->host, host);
			if (!t->login && login)
				t->login = login;
			return 0;
		}
	}
	if (lg_grow(&l->terms, &c->cap, l->nterms + 1, sizeof *l->terms) != 0)
		return -ENOMEM;
	t = &l->terms[l->nterms++];
	memset(t, 0, sizeof *t);
	memcpy(t->path, real, strlen(real) + 1);	/* the length was checked above */
	if (user && *user) {
		lg_scopy(t->user, sizeof t->user, user);
	} else {
		struct passwd *pw = getpwuid(st.st_uid);	/* the owner of a tty is who logged in on it */
		if (pw)
			lg_scopy(t->user, sizeof t->user, pw->pw_name);
		else
			snprintf(t->user, sizeof t->user, "%u", (unsigned)st.st_uid);
	}
	if (session)
		lg_scopy(t->session, sizeof t->session, session);
	if (host)
		lg_scopy(t->host, sizeof t->host, host);
	t->rdev = st.st_rdev;
	t->src = src;
	t->login = login;
	t->active = st.st_atime;
	return 0;
}

/* ---------- utmp ---------- */

static int collect_utmp(struct ctx *c)
{
	struct utmpx *u;
	int rc = 0;

	setutxent();
	while (!rc && (u = getutxent()) != NULL) {
		char line[sizeof u->ut_line + 1], user[sizeof u->ut_user + 1], host[sizeof u->ut_host + 1], path[sizeof line + 8];
		if (u->ut_type != USER_PROCESS)
			continue;
		snprintf(line, sizeof line, "%.*s", (int)sizeof u->ut_line, u->ut_line);
		snprintf(user, sizeof user, "%.*s", (int)sizeof u->ut_user, u->ut_user);
		snprintf(host, sizeof host, "%.*s", (int)sizeof u->ut_host, u->ut_host);
		if (!line[0] || !user[0] || line[0] == ':')	/* ":0" is an X display */
			continue;
		if (line[0] == '/')
			snprintf(path, sizeof path, "%s", line);
		else
			snprintf(path, sizeof path, "/dev/%s", line);
		rc = add_term(c, path, user, LG_SRC_UTMP, NULL, (time_t)u->ut_tv.tv_sec, host[0] ? host : NULL);
	}
	endutxent();
	return rc;
}

/* ---------- processes ---------- */

struct proc {
	pid_t pid, ppid, pgrp, tpgid;
	unsigned long tty;		/* tty_nr of /proc/PID/stat; 0 = none */
	char path[96];			/* the terminal's device path, "" = none */
	unsigned long long start;	/* clock ticks after boot */
	unsigned long long utime, stime, cutime, cstime;
	char scope[24];			/* logind session id from the cgroup name */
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
		size_t n;
		if (!p)
			continue;
		p += strlen("/session-");
		n = strspn(p, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
		if (n && n < sz && strncmp(p + n, ".scope", 6) == 0) {
			memcpy(out, p, n);
			out[n] = '\0';
			break;
		}
	}
	fclose(f);
}

#ifndef __CYGWIN__
/* tty_nr -> device path.  pts and the ttyN / ttySN consoles directly, anything else by looking in /dev. */
static int tty_path(unsigned long nr, char *out, size_t sz)
{
	unsigned major = (nr >> 8) & 0xfff;
	unsigned minor = (nr & 0xff) | ((nr >> 12) & 0xfff00);
	DIR *d;
	struct dirent *de;
	int found = -1;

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

	if (!(d = opendir("/dev")))
		return -1;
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

static int read_proc(pid_t pid, struct proc *p)
{
	char path[64], buf[2048], *rp;
	FILE *f;
	size_t n;
	char state;
	int ppid, pgrp, sess, tpgid;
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
	/* fields after the name: state ppid pgrp session tty_nr tpgid, 5 more, utime stime cutime cstime, 4 more, starttime */
	if (sscanf(rp + 1, " %c %d %d %d %ld %d %*s %*s %*s %*s %*s %llu %llu %llu %llu %*s %*s %*s %*s %llu",
		   &state, &ppid, &pgrp, &sess, &tty, &tpgid,
		   &p->utime, &p->stime, &p->cutime, &p->cstime, &p->start) != 11)
		return -1;
	p->pid = pid;
	p->ppid = ppid;
	p->pgrp = pgrp;
	p->tpgid = tpgid;
	p->tty = (unsigned long)tty;
	p->path[0] = '\0';
	scope_of(pid, p->scope, sizeof p->scope);
#ifdef __CYGWIN__
	/* Cygwin numbers its ttys like Linux's (pty = 136) but names them /dev/ptyN, so ask for the name */
	snprintf(path, sizeof path, "/proc/%d/ctty", (int)pid);
	if ((f = fopen(path, "r"))) {
		char ctty[sizeof p->path];
		if (fgets(ctty, sizeof ctty, f)) {
			ctty[strcspn(ctty, "\n")] = '\0';
			lg_scopy(p->path, sizeof p->path, ctty);
		}
		fclose(f);
	}
#else
	if (p->tty && tty_path(p->tty, p->path, sizeof p->path) != 0)
		p->path[0] = '\0';
#endif
	return 0;
}

static const struct proc *find_proc(const struct proc *all, size_t n, pid_t pid)
{
	struct proc key;
	memset(&key, 0, sizeof key);
	key.pid = pid;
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

static time_t boot_time(void)
{
	FILE *f = fopen("/proc/stat", "r");
	char line[256];
	long btime = 0;

	if (!f)
		return 0;
	while (fgets(line, sizeof line, f))
		if (sscanf(line, "btime %ld", &btime) == 1)
			break;
	fclose(f);
	return (time_t)btime;
}

/* ---------- detail: who is on the terminal, from where, doing what ---------- */

/*
 * Where an ssh login came from: SSH_CONNECTION ("client-ip client-port server-ip server-port") in the environment
 * of the earliest process of the session that has it (sshd sets it for the session's processes; /proc/PID/environ
 * of another user's process needs root, and sshd's own per-session process is not readable at all).  Only
 * processes inside the logind scope count: a shell in an old tmux server would carry a stale address.
 */
static void session_host(const struct proc *all, size_t n, const char *session, char *out, size_t sz)
{
	const struct proc *best = NULL;
	char host[64] = "";

	for (size_t i = 0; i < n; i++) {
		char path[64], buf[8192];
		FILE *f;
		size_t len, pos;
		if (strcmp(all[i].scope, session) != 0 || (best && all[i].start >= best->start))
			continue;
		snprintf(path, sizeof path, "/proc/%d/environ", (int)all[i].pid);
		if (!(f = fopen(path, "r")))
			continue;
		len = fread(buf, 1, sizeof buf - 1, f);
		fclose(f);
		buf[len] = '\0';
		for (pos = 0; pos < len; pos += strlen(buf + pos) + 1) {
			if (strncmp(buf + pos, "SSH_CONNECTION=", 15) == 0) {
				size_t k = strcspn(buf + pos + 15, " ");
				if (k && k < sizeof host) {
					memcpy(host, buf + pos + 15, k);
					host[k] = '\0';
					best = &all[i];
				}
				break;
			}
		}
	}
	if (best)
		lg_scopy(out, sz, host);
}

static void cmdline_of(pid_t pid, char *out, size_t sz)
{
	char path[64], buf[512];
	FILE *f;
	size_t n;

	out[0] = '\0';
	snprintf(path, sizeof path, "/proc/%d/cmdline", (int)pid);
	if (!(f = fopen(path, "r")))
		return;
	n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	if (!n)
		return;
	buf[n] = '\0';
	for (size_t i = 0; i + 1 < n; i++)	/* arguments are separated by NULs */
		if (buf[i] == '\0')
			buf[i] = ' ';
	lg_scopy(out, sz, buf);
}

static void add_detail(struct lg_list *l, const struct proc *all, size_t n)
{
	long hz = sysconf(_SC_CLK_TCK);
	time_t btime = boot_time();

	if (hz <= 0)
		hz = 100;

	for (size_t i = 0; i < l->nterms; i++) {
		struct lg_term *t = &l->terms[i];
		unsigned long long ticks = 0, first = 0, fgstart = 0, fgticks = 0, lastticks = 0, last = 0;
		pid_t lastpid = 0;
		int have_first = 0, have_fg = 0;

		for (size_t k = 0; k < n; k++) {
			const struct proc *p = &all[k];
			if (!p->path[0] || strcmp(p->path, t->path) != 0)
				continue;
			ticks += p->utime + p->stime + p->cutime + p->cstime;
			if (!have_first || p->start < first) {
				first = p->start;
				have_first = 1;
			}
			if (p->tpgid > 0 && p->pgrp == p->tpgid && (!have_fg || p->start > fgstart ||
								    (p->start == fgstart && p->pid > t->pid))) {
				t->pid = p->pid;
				have_fg = 1;
				fgstart = p->start;
				fgticks = p->utime + p->stime;
			}
			if (!lastpid || p->start > last || (p->start == last && p->pid > lastpid)) {
				lastpid = p->pid;	/* for a system that does not say which process group is in front */
				last = p->start;
				lastticks = p->utime + p->stime;
			}
		}
		if (!have_fg && lastpid) {		/* Cygwin: the process started last on the terminal */
			t->pid = lastpid;
			fgticks = lastticks;
		}
		t->jcpu = (double)ticks / (double)hz;
		t->pcpu = (double)fgticks / (double)hz;
		if (!t->login && have_first && btime)
			t->login = btime + (time_t)(first / (unsigned long long)hz);
		if (t->pid)
			cmdline_of(t->pid, t->what, sizeof t->what);
		if (!t->host[0] && t->session[0])
			session_host(all, n, t->session, t->host, sizeof t->host);
	}
}

/* ---------- reading /proc ---------- */

static int collect_procs(struct ctx *c, unsigned src, unsigned flags)
{
	DIR *d = opendir("/proc");
	struct proc *all = NULL;
	size_t n = 0, cap = 0;
	struct dirent *de;
	int rc = 0;

	if (!d)
		return (src & (LG_SRC_LOGIND | LG_SRC_PROCS)) ? -ENOENT : 0;
	while ((de = readdir(d))) {
		char *end;
		long pid = strtol(de->d_name, &end, 10);
		if (*end || pid <= 0)
			continue;
		if (lg_grow(&all, &cap, n + 1, sizeof *all) != 0) {
			rc = -ENOMEM;
			break;
		}
		if (read_proc((pid_t)pid, &all[n]) == 0)
			n++;
	}
	closedir(d);
	if (rc) {
		free(all);
		return rc;
	}
	qsort(all, n, sizeof *all, proc_cmp);

	for (size_t i = 0; i < n && !rc; i++) {
		const char *path = all[i].path;
		if (!path[0])
			continue;
		if (src & LG_SRC_PROCS)
			rc = add_term(c, path, NULL, LG_SRC_PROCS, all[i].scope[0] ? all[i].scope : NULL, 0, NULL);
		if (!rc && (src & LG_SRC_LOGIND) && all[i].scope[0]) {
			/* keep it only if it descends from the leader of its own session scope */
			pid_t leader = scope_leader(all, n, all[i].scope);
			const struct proc *cur = &all[i];
			for (int hops = 0; hops < 512 && cur; hops++) {
				if (cur->pid == leader) {
					rc = add_term(c, path, NULL, LG_SRC_LOGIND, all[i].scope, 0, NULL);
					break;
				}
				const struct proc *par = find_proc(all, n, cur->ppid);
				if (!par || strcmp(par->scope, cur->scope) != 0)
					break;
				cur = par;
			}
		}
	}
	if (!rc && (flags & LG_DETAIL))
		add_detail(c->l, all, n);
	free(all);
	return rc;
}

/* ---------- the scan ---------- */

int lg_scan(const struct lg_opts *o, struct lg_list *out)
{
	unsigned src = o->sources ? o->sources : LG_SRC_AUTO, kinds = o->kinds ? o->kinds : LG_TERMS;
	struct ctx c;
	int rc = 0;

	memset(out, 0, sizeof *out);
	c.l = out;
	c.cap = 0;
	if (src & LG_SRC_AUTO) {
		src &= ~(unsigned)LG_SRC_AUTO;
		src |= lg_auto_sources();
	}
	if (kinds & LG_TERMS) {
		if (src & LG_SRC_UTMP)
			rc = collect_utmp(&c);
		if (!rc && ((src & (LG_SRC_LOGIND | LG_SRC_PROCS)) || (o->flags & LG_DETAIL)))
			rc = collect_procs(&c, src, o->flags);
	}
	if (!rc && (kinds & LG_DISPLAYS))
		rc = lg_scan_displays(out, o->flags);
	if (rc)
		lg_free(out);
	return rc;
}
