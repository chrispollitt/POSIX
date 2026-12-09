/*
 * liblogins - who is logged in, on terminals and on desktops (Linux and Cygwin).
 *
 * Where utmp is gone (Debian 13 and later), or logind knows no tty for ssh sessions, or a terminal runs outside
 * any login session (GNOME Terminal's shells are user services), `who`, `w` and `wall` find only part of the
 * logins.  This library finds the rest by reading /proc itself.  No libraries beyond libc (no libsystemd, no
 * libdbus), static, and it never exits or prints: functions return 0 / a count / a negative errno.
 *
 * Terminals   lg_scan() -> struct lg_term  (utmp, logind sessions, every controlling tty)
 * Displays    lg_scan() -> struct lg_display  (X11 and Wayland sessions, ssh -X forwards)
 * Delivery    lg_open_tty(), lg_write_tty()  (the setgid-tty dance), lg_notify() (desktop notification), lg_msg_exec()
 * Text        struct lg_buf, lg_buf_safe()  (text a terminal can only show, never obey)
 *
 * Link with liblogins.a.  The tools in this directory (wall2, who2, w2, users2, write2) are the examples.
 */
#ifndef LOGINS_H
#define LOGINS_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>

/* the D-Bus notifier speaks little-endian D-Bus and needs a Linux-style /run/user; msg.exe is Cygwin's */
#if !defined(__CYGWIN__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define LG_HAVE_NOTIFY 1
#endif
#ifdef __CYGWIN__
#define LG_HAVE_MSG 1
#endif

/* where terminals are looked for (bit mask) */
enum {
	LG_SRC_UTMP   = 1,	/* the utmp file, if there is one */
	LG_SRC_LOGIND = 2,	/* logind sessions, found from the cgroup of each process in /proc */
	LG_SRC_PROCS  = 4,	/* the controlling tty of every process (graphical terminals, tmux panes, WSL, Cygwin) */
	LG_SRC_AUTO   = 8	/* what suits this system, see lg_auto_sources() */
};
#define LG_SRC_ALL (LG_SRC_UTMP | LG_SRC_LOGIND | LG_SRC_PROCS)

/* what lg_scan looks for (bit mask) */
enum { LG_TERMS = 1, LG_DISPLAYS = 2 };

/* lg_scan flags */
enum {
	LG_DETAIL = 1,		/* also fill login, host, pid, what, jcpu and pcpu of terminals (reads more of /proc) */
	LG_STALE  = 2,		/* displays: also sockets nobody listens on any more */
	LG_LONG   = 4		/* displays: "what" is the whole command line, not just the program name */
};

struct lg_opts {
	unsigned sources;	/* LG_SRC_*; 0 = LG_SRC_AUTO */
	unsigned kinds;		/* LG_TERMS and/or LG_DISPLAYS; 0 = LG_TERMS */
	unsigned flags;		/* LG_DETAIL, LG_STALE, LG_LONG */
};

struct lg_term {
	char path[96];		/* /dev/pts/1 */
	char user[64];		/* who the terminal belongs to */
	char session[24];	/* logind session id, "" if the terminal is in none */
	char host[64];		/* where the login came from ("" = local or not known; with LG_DETAIL or from utmp) */
	dev_t rdev;
	unsigned src;		/* the LG_SRC_* bits that found it */
	time_t login;		/* when it started (utmp, else the earliest process on it); 0 = not known */
	time_t active;		/* last input (the device's access time); 0 = not known */
	/* with LG_DETAIL: the foreground process and the time used on the terminal */
	pid_t pid;		/* 0 = none found */
	char what[200];		/* its command line */
	double jcpu;		/* seconds of CPU used by every process on the terminal (children included) */
	double pcpu;		/* seconds used by the foreground process */
};

struct lg_display {
	char user[64];		/* who runs the server (for a forward: whose forward) */
	char display[40];	/* ":0", "wayland-0" */
	char type[12];		/* xorg xwayland xvfb vnc nested xwin xrdp x11 forward tcp wayland */
	char what[200];		/* the program holding it, or the whole command line with LG_LONG */
	time_t since;		/* 0 = not known */
	pid_t pid;		/* 0 = not known (the holder is another user's process: run as root) */
	int display_no;		/* n of :n, -1 for Wayland */
	int stale;		/* nobody listens on the socket any more */
};

struct lg_list {
	struct lg_term *terms;
	size_t nterms;
	struct lg_display *displays;
	size_t ndisplays;
};

/* ---- finding ---- */

/* what LG_SRC_AUTO means here: Cygwin utmp+procs; Linux utmp+logind, plus procs where there is no utmp file */
unsigned lg_auto_sources(void);
/* "utmp,logind", "all", "auto" ... -> mask.  0, or -EINVAL for an unknown word or an empty list */
int lg_parse_sources(const char *csv, unsigned *mask);
/* "utmp+logind" for the bits of SRC (only the three real sources) */
const char *lg_source_names(unsigned src, char *out, size_t sz);

/* look; the result is empty on failure.  0, or -ENOMEM, -ENOENT (no /proc) */
int lg_scan(const struct lg_opts *o, struct lg_list *out);
void lg_free(struct lg_list *l);

/* is USER the primary or a supplementary member of GID? */
int lg_user_in_group(const char *user, gid_t gid);
/* root, or on Cygwin an elevated shell (an Administrator whose token has the High mandatory level) */
int lg_privileged(void);

/* ---- terminals ---- */

/*
 * Call first thing in a set-group-ID-tty program: puts the extra group aside, so everything runs with the
 * caller's own group except lg_open_tty().  0, or -errno (carry on only with an error message).
 */
int lg_drop_group(void);
/* open the terminal for writing (non-blocking, not as controlling tty), holding the extra group only for the open;
 * checks it is still the same character device and a tty.  The fd, or -errno (-EACCES: mesg n or not ours) */
int lg_open_tty(const struct lg_term *t);
/* does the terminal accept messages from others (group write bit; mesg y)? */
int lg_term_mesg(const struct lg_term *t);
/* write all of S to the non-blocking FD, giving up after TIMEOUT seconds.  0, or an errno (ETIMEDOUT) */
int lg_write_tty(int fd, const char *s, size_t n, int timeout);

/* ---- text ---- */

struct lg_buf { char *p; size_t len, cap; int err; };	/* err: out of memory, the rest of the data is lost */
void lg_buf_add(struct lg_buf *b, const char *s, size_t n);
void lg_buf_puts(struct lg_buf *b, const char *s);
void lg_buf_free(struct lg_buf *b);
/*
 * Add S so a terminal can do nothing with it but show it: control characters become ^X, DEL ^?, C1 controls and
 * bytes that are not UTF-8 become '?'.  Tabs pass.  NL: what a newline becomes: 0 a space, 1 CR LF, 2 stays.
 */
void lg_buf_safe(struct lg_buf *b, const char *s, size_t n, int nl);

/* ---- the desktop ---- */

struct lg_gui { uid_t uid; char name[64]; };

/*
 * Users with a desktop session bus (Linux): /run/user/UID/bus, and the caller's own DBUS_SESSION_BUS_ADDRESS.
 * OK, if not NULL, says whether to include a user.  *OUT is malloc'ed; returns how many, or -errno.
 */
int lg_gui_users(int (*ok)(const char *user, void *arg), void *arg, struct lg_gui **out);
/*
 * Show TEXT as a desktop notification (org.freedesktop.Notifications) to U.  Meant to run in a child process:
 * for another user it needs root and switches to that user for good.  APP names the sender; SUMMARY is one
 * line, TEXT may have several; both are made safe and markup-proof.  0, or an errno: EPERM (not root, for
 * another user), ENODEV (no notification service), ECONNREFUSED / ENOENT (no session bus), ETIMEDOUT, ...
 */
int lg_notify(const struct lg_gui *u, const char *app, const char *summary, const char *text, size_t len);
/* Cygwin: run msg.exe for WHO ("*" = every session); returns only if it could not be started (errno) */
int lg_msg_exec(const char *who, const char *text, int timeout);

#endif /* LOGINS_H */
