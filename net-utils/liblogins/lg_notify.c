/*
 * liblogins - the desktop channel.
 *
 * Linux: a notification on a user's session bus (org.freedesktop.Notifications.Notify), which X11 and Wayland
 * desktops both implement.  The D-Bus wire protocol is spoken directly (a few dozen lines, no libdbus/libsystemd):
 * EXTERNAL authentication, Hello, Notify.  To reach another user the caller must be root: lg_notify() switches to
 * that uid before connecting, because the bus authenticates by uid.
 *
 * Cygwin: the Windows msg.exe, which pops a box on the Windows sessions (Windows Home has none; see msg(1)).
 */
#include "lg_internal.h"

#include <dirent.h>
#include <grp.h>
#include <pwd.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#ifdef LG_HAVE_NOTIFY

static int add_user(struct lg_gui **l, size_t *n, size_t *cap, uid_t uid, int (*ok)(const char *, void *), void *arg)
{
	struct passwd *pw = getpwuid(uid);

	if (!pw || (ok && !ok(pw->pw_name, arg)))
		return 0;
	for (size_t i = 0; i < *n; i++)
		if ((*l)[i].uid == uid)
			return 0;
	if (lg_grow(l, cap, *n + 1, sizeof **l) != 0)
		return -ENOMEM;
	(*l)[*n].uid = uid;
	lg_scopy((*l)[*n].name, sizeof (*l)[*n].name, pw->pw_name);
	(*n)++;
	return 0;
}

int lg_gui_users(int (*ok)(const char *user, void *arg), void *arg, struct lg_gui **out)
{
	size_t n = 0, cap = 0;
	DIR *d = opendir("/run/user");
	struct dirent *de;
	const char *env = getenv("DBUS_SESSION_BUS_ADDRESS");
	int rc = 0;

	*out = NULL;
	while (!rc && d && (de = readdir(d))) {
		char *end, path[64];
		struct stat st;
		long v = strtol(de->d_name, &end, 10);
		if (!de->d_name[0] || *end || v < 0)
			continue;
		snprintf(path, sizeof path, "/run/user/%ld/bus", v);
		if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode))
			rc = add_user(out, &n, &cap, (uid_t)v, ok, arg);
	}
	if (d)
		closedir(d);
	if (!rc && env && *env)
		rc = add_user(out, &n, &cap, getuid(), ok, arg);
	if (rc) {
		free(*out);
		*out = NULL;
		return rc;
	}
	return (int)n;
}

/* --- minimal D-Bus (little-endian) --- */

static void b_align(struct lg_buf *b, size_t n)
{
	while (b->len % n)
		lg_buf_add(b, "", 1);
}
static void b_byte(struct lg_buf *b, unsigned char v) { lg_buf_add(b, (const char *)&v, 1); }
static void b_u32(struct lg_buf *b, uint32_t v) { b_align(b, 4); lg_buf_add(b, (const char *)&v, 4); }
static void b_str(struct lg_buf *b, const char *s)
{
	size_t n = strlen(s);
	b_u32(b, (uint32_t)n);
	lg_buf_add(b, s, n + 1);
}
static void b_sig(struct lg_buf *b, const char *s)
{
	size_t n = strlen(s);
	b_byte(b, (unsigned char)n);
	lg_buf_add(b, s, n + 1);
}

/* a header field: STRUCT(BYTE code, VARIANT value) */
static void hfield(struct lg_buf *f, unsigned char code, char type, const char *val)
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

static void build_call(struct lg_buf *m, uint32_t serial, const char *dest, const char *path, const char *iface,
		       const char *member, const char *sig, const struct lg_buf *body)
{
	struct lg_buf f = { 0 };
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
	lg_buf_add(m, (const char *)fixed, 12);
	lg_buf_add(m, (const char *)&flen, 4);
	if (!f.err)
		lg_buf_add(m, f.p, f.len);
	b_align(m, 8);
	if (body && body->len)
		lg_buf_add(m, body->p, body->len);
	if (f.err)
		m->err = 1;
	lg_buf_free(&f);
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
	if (!(m = malloc(total)))
		return errno = ENOMEM, -1;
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
static int bus_call(int fd, uint32_t serial, const struct lg_buf *msg)
{
	struct reply r;
	if (msg->err)
		return ENOMEM;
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

/* text for a notification: shown safely (newlines kept when NL is 2), and markup-proof */
static void xml_safe(struct lg_buf *out, const char *s, size_t n, int nl)
{
	struct lg_buf safe = { 0 };

	lg_buf_safe(&safe, s, n, nl);
	for (size_t i = 0; safe.p && i < safe.len; i++) {
		switch (safe.p[i]) {
		case '&': lg_buf_puts(out, "&amp;"); break;
		case '<': lg_buf_puts(out, "&lt;"); break;
		case '>': lg_buf_puts(out, "&gt;"); break;
		default: lg_buf_add(out, safe.p + i, 1);
		}
	}
	if (safe.err)
		out->err = 1;
	lg_buf_free(&safe);
}

int lg_notify(const struct lg_gui *u, const char *app, const char *summary, const char *text, size_t tlen)
{
	char dec[16], hex[40], line[256], resp[256];
	struct lg_buf call = { 0 }, body = { 0 }, sum = { 0 }, txt = { 0 };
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
	if (send_all(fd, line, n)) {
		rc = errno;
		goto out;
	}
	for (n = 0; n < sizeof resp - 1; n++) {
		if (read_exact(fd, resp + n, 1)) {
			rc = errno;
			goto out;
		}
		if (resp[n] == '\n')
			break;
	}
	resp[n < sizeof resp - 1 ? n : sizeof resp - 1] = '\0';
	if (strncmp(resp, "OK ", 3) != 0) {
		rc = EACCES;
		goto out;
	}
	if (send_all(fd, "BEGIN\r\n", 7)) {
		rc = errno;
		goto out;
	}

	build_call(&call, 1, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", NULL, NULL);
	if ((rc = bus_call(fd, 1, &call)) != 0)
		goto out;

	xml_safe(&sum, summary, strlen(summary), 0);
	xml_safe(&txt, text, tlen, 2);
	/* Notify(s app_name, u replaces_id, s icon, s summary, s body, as actions, a{sv} hints, i expire) */
	b_str(&body, app);
	b_u32(&body, 0);
	b_str(&body, "dialog-information");
	b_str(&body, sum.p ? sum.p : "");
	b_str(&body, txt.p ? txt.p : "");
	b_u32(&body, 0);			/* no actions */
	b_u32(&body, 0);			/* hints: length, patched below */
	lenpos = body.len - 4;
	b_align(&body, 8);
	start = body.len;
	b_str(&body, "urgency");		/* {"urgency": byte 2}: critical, so it stays until dismissed */
	b_sig(&body, "y");
	b_byte(&body, 2);
	if (!body.err) {
		uint32_t hl = (uint32_t)(body.len - start);
		memcpy(body.p + lenpos, &hl, 4);
	}
	b_u32(&body, 0);			/* expire_timeout 0: never */
	call.len = 0;
	if (call.p)
		call.p[0] = '\0';
	build_call(&call, 2, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
		   "org.freedesktop.Notifications", "Notify", "susssasa{sv}i", &body);
	rc = body.err || sum.err || txt.err ? ENOMEM : bus_call(fd, 2, &call);
out:
	close(fd);
	lg_buf_free(&call);
	lg_buf_free(&body);
	lg_buf_free(&sum);
	lg_buf_free(&txt);
	return rc;
}

#else /* !LG_HAVE_NOTIFY */

int lg_gui_users(int (*ok)(const char *user, void *arg), void *arg, struct lg_gui **out)
{
	(void)ok;
	(void)arg;
	*out = NULL;
	return 0;
}

int lg_notify(const struct lg_gui *u, const char *app, const char *summary, const char *text, size_t len)
{
	(void)u; (void)app; (void)summary; (void)text; (void)len;
	return ENOSYS;
}

#endif /* LG_HAVE_NOTIFY */

int lg_msg_exec(const char *who, const char *text, int timeout)
{
#ifdef LG_HAVE_MSG
	char timearg[32];
	static const char *const exes[] = { "/cygdrive/c/Windows/System32/msg.exe", "/cygdrive/c/Windows/Sysnative/msg.exe" };
	struct lg_buf safe = { 0 };

	lg_buf_safe(&safe, text, strlen(text), 2);	/* control characters shown as ^X, newlines kept */
	if (safe.err)
		return ENOMEM;
	snprintf(timearg, sizeof timearg, "/TIME:%d", timeout ? timeout : 1);
	for (size_t i = 0; i < sizeof exes / sizeof *exes; i++)
		if (access(exes[i], X_OK) == 0)
			execl(exes[i], "msg", who, timearg, safe.p ? safe.p : "", (char *)NULL);
	execlp("msg", "msg", who, timearg, safe.p ? safe.p : "", (char *)NULL);
	lg_buf_free(&safe);
	return errno ? errno : ENOENT;
#else
	(void)who; (void)text; (void)timeout;
	return ENOSYS;
#endif
}
