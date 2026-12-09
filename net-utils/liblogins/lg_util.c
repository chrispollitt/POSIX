/* liblogins - text buffers, privilege, terminal opening and writing, source names */
#include "lg_internal.h"

#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

int lg_grow(void *pp, size_t *cap, size_t need, size_t elt)
{
	void **p = pp;
	size_t nc = *cap ? *cap : 16;
	void *q;

	if (need <= *cap)
		return 0;
	while (nc < need)
		nc *= 2;
	q = realloc(*p, nc * elt);
	if (!q)
		return -1;
	*p = q;
	*cap = nc;
	return 0;
}

/* ---------- text ---------- */

void lg_buf_add(struct lg_buf *b, const char *s, size_t n)
{
	if (b->err)
		return;
	if (lg_grow(&b->p, &b->cap, b->len + n + 1, 1) != 0) {
		b->err = 1;
		return;
	}
	memcpy(b->p + b->len, s, n);
	b->len += n;
	b->p[b->len] = '\0';
}

void lg_buf_puts(struct lg_buf *b, const char *s) { lg_buf_add(b, s, strlen(s)); }

void lg_buf_free(struct lg_buf *b)
{
	free(b->p);
	memset(b, 0, sizeof *b);
}

void lg_buf_safe(struct lg_buf *b, const char *s, size_t n, int nl)
{
	int cont = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (cont) {
			if ((c & 0xC0) == 0x80) {
				lg_buf_add(b, (const char *)&c, 1);
				cont--;
				continue;
			}
			cont = 0;	/* broken sequence: treat C as a fresh byte */
		}
		if (c == '\n') {
			lg_buf_puts(b, nl == 1 ? "\r\n" : nl == 2 ? "\n" : " ");
		} else if (c == '\t') {
			lg_buf_puts(b, "\t");
		} else if (c < 0x20) {
			char t[2] = { '^', (char)(c + 0x40) };
			lg_buf_add(b, t, 2);
		} else if (c == 0x7f) {
			lg_buf_puts(b, "^?");
		} else if (c < 0x80) {
			lg_buf_add(b, (const char *)&c, 1);
		} else if (c >= 0xC2 && c <= 0xF4) {
			if (c == 0xC2 && i + 1 < n && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] <= 0x9f) {
				lg_buf_puts(b, "?");	/* C1 control in UTF-8 */
				i++;
				continue;
			}
			lg_buf_add(b, (const char *)&c, 1);
			cont = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
		} else {
			lg_buf_puts(b, "?");
		}
	}
}

/* ---------- who is who ---------- */

/*
 * Root, or on Cygwin, which has none, an elevated shell: a member of Administrators (gid 544) whose token has a
 * High (or higher) mandatory level.  Cygwin numbers the levels 0x60000 + the level's RID: High is 0x63000
 * (S-1-16-12288), System 0x64000.  A plain user, or an administrator in a shell that has not been elevated, is not.
 */
int lg_privileged(void)
{
	if (geteuid() == 0)
		return 1;
#ifdef __CYGWIN__
	int n = getgroups(0, NULL), admin = 0, high = 0;
	if (n > 0) {
		gid_t *g = malloc((size_t)n * sizeof *g);
		if (!g)
			return 0;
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

int lg_user_in_group(const char *user, gid_t gid)
{
	struct passwd *pw = getpwnam(user);
	struct group *gr;

	if (pw && pw->pw_gid == gid)
		return 1;
	gr = getgrgid(gid);
	if (gr)
		for (char **m = gr->gr_mem; m && *m; m++)
			if (strcmp(*m, user) == 0)
				return 1;
	return 0;
}

/* ---------- sources ---------- */

/*
 * Cygwin has no logind and a utmp that holds nothing live: utmp + procs.  On Linux it is utmp + logind, plus
 * procs where there is no utmp file (Debian 13, WSL, a container, a minimal init): there `who` and `w` see only
 * what logind knows, which leaves out graphical terminals (GNOME Terminal runs its shells as user services,
 * outside any login session) and, without systemd, everything.
 */
unsigned lg_auto_sources(void)
{
#ifdef __CYGWIN__
	return LG_SRC_UTMP | LG_SRC_PROCS;
#else
	unsigned s = LG_SRC_UTMP | LG_SRC_LOGIND;
	if (access("/var/run/utmp", F_OK) != 0 && access("/run/utmp", F_OK) != 0)
		s |= LG_SRC_PROCS;
	return s;
#endif
}

int lg_parse_sources(const char *csv, unsigned *mask)
{
	char *copy = strdup(csv), *save = NULL;
	unsigned m = 0;
	int rc = 0;

	if (!copy)
		return -ENOMEM;
	for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
		if (!strcmp(tok, "auto"))
			m |= LG_SRC_AUTO;
		else if (!strcmp(tok, "all"))
			m |= LG_SRC_ALL;
		else if (!strcmp(tok, "utmp"))
			m |= LG_SRC_UTMP;
		else if (!strcmp(tok, "logind"))
			m |= LG_SRC_LOGIND;
		else if (!strcmp(tok, "procs"))
			m |= LG_SRC_PROCS;
		else
			rc = -EINVAL;
	}
	free(copy);
	if (!m)
		rc = -EINVAL;
	if (rc == 0)
		*mask = m;
	return rc;
}

const char *lg_source_names(unsigned s, char *out, size_t sz)
{
	out[0] = '\0';
	if (s & LG_SRC_UTMP)
		strncat(out, "utmp", sz - strlen(out) - 1);
	if (s & LG_SRC_LOGIND)
		strncat(out, out[0] ? "+logind" : "logind", sz - strlen(out) - 1);
	if (s & LG_SRC_PROCS)
		strncat(out, out[0] ? "+procs" : "procs", sz - strlen(out) - 1);
	return out;
}

/* ---------- terminals ---------- */

static gid_t priv_gid = (gid_t)-1;	/* the setgid group, held back until a tty is opened */

int lg_drop_group(void)
{
	if (getegid() != getgid()) {
		priv_gid = getegid();
		if (setegid(getgid()) != 0)
			return -errno;
	}
	return 0;
}

int lg_open_tty(const struct lg_term *t)
{
	struct stat st;
	int fd, e;

	if (priv_gid != (gid_t)-1 && setegid(priv_gid) != 0)
		priv_gid = (gid_t)-1;	/* carry on with our own group; the open decides */
	fd = open(t->path, O_WRONLY | O_NONBLOCK | O_NOCTTY);
	e = errno;
	if (priv_gid != (gid_t)-1 && setegid(getgid()) != 0) {	/* give the extra group back; if we cannot, do not write */
		e = errno;
		if (fd >= 0)
			close(fd);
		return -e;
	}
	if (fd < 0)
		return -e;
	if (fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode) || st.st_rdev != t->rdev || !isatty(fd)) {
		close(fd);
		return -ENOTTY;
	}
	return fd;
}

int lg_term_mesg(const struct lg_term *t)
{
	struct stat st;
	return stat(t->path, &st) == 0 && (st.st_mode & S_IWGRP);
}

static int ms_left(const struct timespec *deadline)
{
	struct timespec now;
	long ms;

	clock_gettime(CLOCK_MONOTONIC, &now);
	ms = (deadline->tv_sec - now.tv_sec) * 1000 + (deadline->tv_nsec - now.tv_nsec) / 1000000;
	return ms < 0 ? 0 : (int)(ms > INT_MAX ? INT_MAX : ms);
}

int lg_write_tty(int fd, const char *s, size_t n, int timeout)
{
	struct timespec deadline;
	size_t off = 0;

	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec += timeout;
	while (off < n) {
		ssize_t w = write(fd, s + off, n - off);
		if (w > 0) {
			off += (size_t)w;
		} else if (w < 0 && errno == EINTR) {
			continue;
		} else if (w < 0 && errno == EAGAIN) {
			int ms = ms_left(&deadline);
			struct pollfd p = { .fd = fd, .events = POLLOUT };
			if (ms == 0)
				return ETIMEDOUT;
			poll(&p, 1, ms);
		} else {
			return w < 0 ? errno : EIO;
		}
	}
	return 0;
}

void lg_free(struct lg_list *l)
{
	free(l->terms);
	free(l->displays);
	memset(l, 0, sizeof *l);
}
