/*
 * liblogins - graphical sessions (X11 and Wayland).  Nothing is asked of the X servers themselves; the traces
 * they leave are enough:
 *
 *   /tmp/.X11-unix/Xn         the socket of display :n (owner, time)
 *   $RUNDIR/UID/wayland-n     the socket of a Wayland compositor
 *   /proc/net/unix            whether anyone is listening on a socket (a stale one is left by a crashed server),
 *                             and the socket's inode
 *   /proc/PID/fd, cmdline     which process holds the socket, and what it is (Xorg, Xvfb, Xvnc, sshd ...)
 *   /proc/net/tcp{,6}         listeners on ports 6000-6063: an ssh -X forward (127.0.0.1) or a server with -listen tcp
 *
 * For tests, LG_X11_DIR and LG_RUN_DIR replace /tmp/.X11-unix and /run/user.
 */
#include "lg_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <pwd.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

struct row {
	struct lg_display d;
	unsigned long inode;
};

struct ds {
	struct row *rows;
	size_t nrows, caprows;
	unsigned flags;
	int have_unix_table;
};

/* ---------- processes ---------- */

struct dproc { pid_t pid; uid_t uid; char argv0[64]; char cmd[200]; };
struct procs { struct dproc *v; size_t n; };

static int load_procs(struct procs *ps)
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
		struct dproc *p;
		const char *base;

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
		if (lg_grow(&ps->v, &cap, ps->n + 1, sizeof *ps->v) != 0) {
			closedir(d);
			return -ENOMEM;
		}
		p = &ps->v[ps->n++];
		base = strrchr(buf, '/');
		p->pid = (pid_t)pid;
		p->uid = st.st_uid;
		lg_scopy(p->argv0, sizeof p->argv0, base ? base + 1 : buf);
		for (size_t i = 0; i + 1 < n; i++)	/* arguments are separated by NULs */
			if (buf[i] == '\0')
				buf[i] = ' ';
		lg_scopy(p->cmd, sizeof p->cmd, buf);
	}
	if (d)
		closedir(d);
	return 0;
}

static const struct dproc *proc_of(const struct procs *ps, pid_t pid)
{
	for (size_t i = 0; i < ps->n; i++)
		if (ps->v[i].pid == pid)
			return &ps->v[i];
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
struct socks { struct usock *v; size_t n; };

static int load_unix(struct ds *s, struct socks *us)
{
	FILE *f = fopen("/proc/net/unix", "r");
	char line[PATH_MAX + 128];
	size_t cap = 0;

	if (!f)
		return 0;
	s->have_unix_table = 1;
	if (!fgets(line, sizeof line, f)) {	/* header */
		fclose(f);
		return 0;
	}
	while (fgets(line, sizeof line, f)) {
		unsigned flags;
		unsigned long inode;
		char path[PATH_MAX] = "";
		/* Num RefCount Protocol Flags Type St Inode Path */
		if (sscanf(line, "%*s %*x %*x %x %*x %*x %lu %4095s", &flags, &inode, path) < 2 || !path[0])
			continue;
		if (lg_grow(&us->v, &cap, us->n + 1, sizeof *us->v) != 0) {
			fclose(f);
			return -ENOMEM;
		}
		us->v[us->n].inode = inode;
		us->v[us->n].flags = flags;
		lg_scopy(us->v[us->n].path, sizeof us->v[us->n].path, path);
		us->n++;
	}
	fclose(f);
	return 0;
}

static struct row *new_row(struct ds *s)
{
	struct row *r;
	if (lg_grow(&s->rows, &s->caprows, s->nrows + 1, sizeof *s->rows) != 0)
		return NULL;
	r = &s->rows[s->nrows++];
	memset(r, 0, sizeof *r);
	r->d.display_no = -1;
	return r;
}

static void set_user(struct row *r, uid_t uid)
{
	struct passwd *pw = getpwuid(uid);
	if (pw)
		lg_scopy(r->d.user, sizeof r->d.user, pw->pw_name);
	else
		snprintf(r->d.user, sizeof r->d.user, "%u", (unsigned)uid);
}

/* a socket file: add it unless nobody listens on it (then only with LG_STALE, marked stale) */
static int add_socket(struct ds *s, const struct socks *us, const char *path, const char *display, int display_no,
		      const char *type)
{
	struct stat st;
	struct row *r;
	unsigned long inode = 0;
	int listening = !s->have_unix_table;	/* no /proc/net/unix (Cygwin): believe the file */

	if (lstat(path, &st) != 0 || !S_ISSOCK(st.st_mode))
		return 0;
	for (size_t i = 0; i < us->n; i++) {
		if (!strcmp(us->v[i].path, path) || (us->v[i].path[0] == '@' && !strcmp(us->v[i].path + 1, path))) {
			if (us->v[i].flags & 0x10000) {	/* SO_ACCEPTCON: listening */
				listening = 1;
				inode = us->v[i].inode;
			}
		}
	}
	if (!listening && !(s->flags & LG_STALE))
		return 0;
	if (!(r = new_row(s)))
		return -ENOMEM;
	set_user(r, st.st_uid);
	lg_scopy(r->d.display, sizeof r->d.display, display);
	lg_scopy(r->d.type, sizeof r->d.type, type);
	r->d.since = st.st_mtime;
	r->inode = inode;
	r->d.stale = !listening;
	r->d.display_no = display_no;
	return 0;
}

static int scan_x11(struct ds *s, const struct socks *us)
{
	const char *dir = getenv("LG_X11_DIR");
	DIR *d = opendir(dir ? dir : "/tmp/.X11-unix");
	struct dirent *de;
	int rc = 0;

	while (!rc && d && (de = readdir(d))) {
		char *end, path[PATH_MAX], disp[40];
		long n;
		if (de->d_name[0] != 'X')
			continue;
		n = strtol(de->d_name + 1, &end, 10);
		if (*end || end == de->d_name + 1 || n < 0)
			continue;
		snprintf(path, sizeof path, "%s/%s", dir ? dir : "/tmp/.X11-unix", de->d_name);
		snprintf(disp, sizeof disp, ":%ld", n);
		rc = add_socket(s, us, path, disp, (int)n, "x11");
	}
	if (d)
		closedir(d);
	return rc;
}

static int scan_wayland(struct ds *s, const struct socks *us)
{
	const char *base = getenv("LG_RUN_DIR");
	DIR *d = opendir(base ? base : "/run/user");
	struct dirent *de;
	int rc = 0;

	while (!rc && d && (de = readdir(d))) {
		char *end, dirpath[PATH_MAX];
		DIR *sub;
		struct dirent *se;
		long uid = strtol(de->d_name, &end, 10);
		if (*end || uid < 0 || !de->d_name[0])
			continue;
		snprintf(dirpath, sizeof dirpath, "%s/%s", base ? base : "/run/user", de->d_name);
		if (!(sub = opendir(dirpath)))
			continue;
		while (!rc && (se = readdir(sub))) {
			char path[PATH_MAX + 300];
			if (strncmp(se->d_name, "wayland-", 8) != 0 || !isdigit((unsigned char)se->d_name[8]) || strchr(se->d_name, '.'))
				continue;
			snprintf(path, sizeof path, "%s/%s", dirpath, se->d_name);
			rc = add_socket(s, us, path, se->d_name, -1, "wayland");
		}
		closedir(sub);
	}
	if (d)
		closedir(d);
	return rc;
}

/* listeners on TCP 6000-6063: ssh -X forwards and servers started with -listen tcp */
static int scan_tcp(struct ds *s, const char *file)
{
	FILE *f = fopen(file, "r");
	char line[512];
	int rc = 0;

	if (!f)
		return 0;
	if (!fgets(line, sizeof line, f)) {
		fclose(f);
		return 0;
	}
	while (!rc && fgets(line, sizeof line, f)) {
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
		for (size_t i = 0; i < s->nrows; i++)
			if (s->rows[i].d.display_no == (int)(port - 6000))
				dup = 1;		/* the same display, already seen by its unix socket */
		if (dup)
			continue;
		if (!(r = new_row(s))) {
			rc = -ENOMEM;
			break;
		}
		set_user(r, (uid_t)uid);
		snprintf(r->d.display, sizeof r->d.display, ":%u", port - 6000);
		/* loopback (127.0.0.1 = 0100007F, ::1) means a forward; anything else a server that listens */
		*colon = '\0';
		lg_scopy(r->d.type, sizeof r->d.type,
			 (!strcmp(local, "0100007F") || !strcmp(local, "00000000000000000000000001000000")) ? "forward" : "tcp");
		r->inode = inode;
		r->d.display_no = (int)(port - 6000);
		r->d.since = 0;
	}
	fclose(f);
	return rc;
}

/* ---------- who holds each socket ---------- */

static void find_holders(struct ds *s)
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
			for (size_t i = 0; i < s->nrows; i++) {
				if (s->rows[i].d.pid || !s->rows[i].inode)
					continue;
				snprintf(want, sizeof want, "socket:[%lu]", s->rows[i].inode);
				if (!strcmp(target, want))
					s->rows[i].d.pid = (pid_t)pid;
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
static pid_t find_server_by_display(const struct procs *ps, int n)
{
	char tag[24];
	snprintf(tag, sizeof tag, " :%d", n);
	for (size_t i = 0; i < ps->n; i++) {
		const char *at;
		if (!is_x_server_name(ps->v[i].argv0))
			continue;
		at = strstr(ps->v[i].cmd, tag);
		if (at && !isdigit((unsigned char)at[strlen(tag)]))
			return ps->v[i].pid;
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

static void identify(struct ds *s, const struct procs *ps)
{
	for (size_t i = 0; i < s->nrows; i++) {
		struct row *r = &s->rows[i];
		const struct dproc *p;
		if (!r->d.pid && r->d.display_no >= 0 && strcmp(r->d.type, "forward") && strcmp(r->d.type, "tcp"))
			r->d.pid = find_server_by_display(ps, r->d.display_no);
		p = r->d.pid ? proc_of(ps, r->d.pid) : NULL;
		if (p) {
			const char *t = type_of(p->argv0, r->d.type);
			/* a Wayland socket belongs to the compositor, whatever it is called */
			if (strcmp(r->d.type, "wayland") != 0)
				lg_scopy(r->d.type, sizeof r->d.type, t);
			if (r->d.display_no >= 0 && strcmp(r->d.type, "forward") && strcmp(r->d.type, "tcp"))
				set_user(r, p->uid);
			lg_scopy(r->d.what, sizeof r->d.what, (s->flags & LG_LONG) ? p->cmd : p->argv0);
			if (!r->d.since)
				r->d.since = proc_start(r->d.pid);
		} else if (!strcmp(r->d.type, "forward")) {
			lg_scopy(r->d.what, sizeof r->d.what, "ssh X11 forwarding (localhost)");
		} else if (!strcmp(r->d.type, "tcp")) {
			lg_scopy(r->d.what, sizeof r->d.what, "tcp listener");
		}
		if (r->d.stale)
			strncat(r->d.what, r->d.what[0] ? " (stale)" : "(stale)", sizeof r->d.what - strlen(r->d.what) - 1);
	}
}

static int row_cmp(const void *a, const void *b)
{
	const struct row *x = a, *y = b;
	int c = strcmp(x->d.user, y->d.user);
	if (c)
		return c;
	return strcmp(x->d.display, y->d.display);
}

int lg_scan_displays(struct lg_list *l, unsigned flags)
{
	struct ds s;
	struct socks us = { NULL, 0 };
	struct procs ps = { NULL, 0 };
	int rc;

	memset(&s, 0, sizeof s);
	s.flags = flags;
	if ((rc = load_unix(&s, &us)) == 0 &&
	    (rc = scan_x11(&s, &us)) == 0 &&
	    (rc = scan_wayland(&s, &us)) == 0 &&
	    (rc = scan_tcp(&s, "/proc/net/tcp")) == 0 &&
	    (rc = scan_tcp(&s, "/proc/net/tcp6")) == 0 &&
	    (rc = load_procs(&ps)) == 0) {
		find_holders(&s);
		identify(&s, &ps);
		qsort(s.rows, s.nrows, sizeof *s.rows, row_cmp);
		if (s.nrows) {
			l->displays = malloc(s.nrows * sizeof *l->displays);
			if (!l->displays) {
				rc = -ENOMEM;
			} else {
				for (size_t i = 0; i < s.nrows; i++)
					l->displays[i] = s.rows[i].d;
				l->ndisplays = s.nrows;
			}
		}
	}
	free(us.v);
	free(ps.v);
	free(s.rows);
	return rc;
}
