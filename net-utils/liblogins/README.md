# liblogins

Who is logged in, on terminals and on desktops, for Linux and Cygwin. A static library (`liblogins.a`), libc only
(no libsystemd, no libdbus), used by `wall2`, `who2`, `w2`, `users2` and `write2`. The header is
[logins.h](logins.h); a function never exits or prints, it returns 0, a count or a negative errno.

Why: on Debian 13 there is no utmp, logind has no tty for ssh sessions, and graphical terminals live outside every
login session, so `who`, `w` and `wall` find only part of the logins. The library reads `/proc` itself.

## Finding

```c
struct lg_opts o = { .sources = LG_SRC_AUTO, .kinds = LG_TERMS | LG_DISPLAYS, .flags = LG_DETAIL };
struct lg_list l;
if (lg_scan(&o, &l) == 0) {
    for (size_t i = 0; i < l.nterms; i++)    printf("%s on %s\n", l.terms[i].user, l.terms[i].path);
    for (size_t i = 0; i < l.ndisplays; i++) printf("%s runs %s\n", l.displays[i].user, l.displays[i].display);
    lg_free(&l);
}
```

* **Terminals** (`struct lg_term`): path, user, logind session, host, login time, last input, and with `LG_DETAIL`
  the foreground process, its command line and CPU use. Sources (`LG_SRC_*`): the utmp file; logind sessions
  (found from the cgroup of each process); every controlling tty (`procs`). `LG_SRC_AUTO` is utmp + logind, plus
  procs where there is no utmp file, and utmp + procs on Cygwin.
* **Displays** (`struct lg_display`): X11 and Wayland sockets, who holds them, what kind, `ssh -X` forwards.

## Delivering

* `lg_drop_group()` first thing in a set-group-ID-tty program, then `lg_open_tty()` takes the group back only to open a
  terminal (and checks it is still the same device); `lg_write_tty()` writes with a time limit; `lg_term_mesg()` is
  `mesg y`?
* `lg_buf_safe()` makes text a terminal can only show: control characters become `^X`.
* `lg_gui_users()` and `lg_notify()`: a desktop notification over D-Bus (Linux; for another user, root);
  `lg_msg_exec()`: Windows `msg.exe` (Cygwin).

## Building

`make liblogins/liblogins.a` (the tools do it themselves), then `cc -o tool tool.c liblogins/liblogins.a`.
[lgtool.h](lgtool.h) is a header of small helpers for the command-line tools, not part of the library.
Tests: `test/test_tools.sh` (with `test/liblogins_test.c`), `test/test_who2.sh`, `test/test_wall2.sh`.
