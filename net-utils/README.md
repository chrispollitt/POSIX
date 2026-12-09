# net-utils

Small tools for the home LAN (the `cmnet` domain, with the server `cpbee`): who is who, where the passwords are
kept, and the ports and routes of the network. Each tool documents itself: run it with `-h`, or read the
docstring at the top of the file. Python 3 and bash only; they run on Linux, macOS and Cygwin.

| tool | what it is |
|---|---|
| [auth](auth) | password vault on cpbee |
| [identity](identity) | who is who: the logins a person uses on each service (no secrets) |
| [net-login](net-login) | one script for `ssh-mfa`, `sudo-mfa`, `ssh-wwl`, `telnet-netrc` and `ftp-tickets`: logs in and answers the password / one-time-code prompts (mode = the name it is called by) |
| [get_mfa_code.py](get_mfa_code.py) | the current one-time code (TOTP) for a host, from the vault or a token file; used by `net-login` |
| [mfa-seed](mfa-seed) | `auth seed` plus a check: makes your one-time-code seed in the vault, shows it as a QR code for a phone app, and verifies the first code |
| [qr-show](qr-show) | draw a QR code in the terminal (ANSI colours, or sixel); pure Python, no packages |
| [netrc-retire](netrc-retire) | moves what is left in a `~/.netrc` into `~/.mu-tickets` (names only on screen, never a secret) so the netrc can be deleted; `--apply` makes the changes |
| [lan-port](lan-port) | open, close and audit the LAN ports of cpbee; called `wan-port` (a symlink) it does the same for the ports cpbee offers to the network upstream of wan0 |
| [wall2.c](wall2.c) | `wall` that works where utmp is gone and logind knows no tty for ssh sessions (Debian 13); C, libc only (built on liblogins); man page [wall2.1](wall2.1) |
| [who2.c](who2.c), [w2.c](w2.c), [users2.c](users2.c), [write2.c](write2.c) | `who`, `w`, `users` and `write` for systems where utmp is gone: they also see the ssh and desktop terminals the originals miss, and `who2`/`w2` list the X11 and Wayland sessions (this replaces the old `whox`); C, libc only; man pages [who2.1](who2.1), [w2.1](w2.1), [users2.1](users2.1), [write2.1](write2.1) |
| [liblogins/](liblogins/) | the static library under all of them: who is logged in, on terminals and on desktops (and the code to write to them); see [liblogins/README.md](liblogins/README.md) |
| [msg.c](msg.c) | a stand-in for `msg.exe`, which Windows Home lacks (Cygwin; `WTSSendMessage`); same command line; man page [msg.1](msg.1) |
| [traceroute-plus.sh](traceroute-plus.sh) | traceroute that also asks each hop about itself |
| [auth-on-cpbee.sh](auth-on-cpbee.sh) | install or update `auth` and `identity` on cpbee |
| [dpapi-askpass-install.sh](dpapi-askpass-install.sh) | Cygwin laptop: keep the ssh-key passphrases under Windows DPAPI and load the keys once through one `keychain` agent for every shell (`--undo` takes it out) |
| [vault-autounlock-install.sh](vault-autounlock-install.sh) | Cygwin laptop: unlock the `auth` vault on cpbee from the Windows logon in each new shell, so `ssh -t cpbee auth unlock` is not needed (`--undo` takes it out) |
| [cpbee-sudo-mfa-setup.sh](cpbee-sudo-mfa-setup.sh) | make `sudo` on cpbee ask for a one-time code, and turn direct root login off |
| [USAGE.md](USAGE.md) | day-to-day use of `identity` and `auth`: unlocking, adding and changing passwords, how the tools get them |

## identity and auth together

`identity` says **who** you are on each service (`chris` on the mail server, `chris-pollitt` on IRC) and holds no
secrets. `auth` holds the **secrets** for those logins. A record in `auth` is `SCHEME@HOST LOGIN -> secret`;
when you leave the login out of `auth get`, it asks `identity` for the login of the current person on that
scheme and host. `auth check` compares the two lists and reports a record with no identity line and the reverse.
`auth render tickets` then writes the vault's passwords into `~/.mu-tickets` (net-login, ftp-tickets and the tv apps read it), so the tools
that read those files keep working.

## auth

The LAN's one place for passwords: a gpg-encrypted vault on cpbee, asked from any machine over ssh (nothing is
stored on the client). On cpbee the commands work on the vault directly; elsewhere they run `ssh cpbee auth ...`.
Unlock once at a terminal (`ssh -t cpbee auth unlock`); while it is locked a read exits 4.

```bash
auth get imaps cpbee              # the secret (the login comes from identity, or the only one in the vault)
auth set imaps,smtp@cpbee chris   # store a secret; prompted without echo (--stdin for scripts)
auth list                         # records, no secrets
auth totp HOST                    # the current 6-digit code, from a record stored with --kind totp
auth seed lan LOGIN              # make, store and print (once) your LAN-wide one-time-code seed; `seed HOST LOGIN` for one machine only
auth totp HOST LOGIN --verify CODE   # check a code (the codes before and after count too)
auth import netrc                 # take ~/.netrc into the vault (also: tickets, foo; -n plans only)
auth render tickets               # write the passwords into ~/.mu-tickets between BEGIN/END auth lines
auth check                        # the vault against identity
```

A scheme may be a comma list (`imaps,smtp@cpbee`): one secret for those schemes only, rendered as one ticket line
each. `imap`/`imaps`, `smtp`/`smtps`, `irc`/`ircs` and `http`/`https` match as one; `*` is any scheme; a bare host
gets the LAN domain.

## identity

A plain list, one line per login, with a reason on every line, and no passwords. By default `~/.config/identities`
(`$IDENTITY_FILE`), plus `/etc/identities` read-only.

```bash
identity list [PERSON]
identity login PERSON SCHEME HOST      # that person's login there
identity plan add PERSON SCHEME@HOST LOGIN --why TEXT   # then the same with `add`
identity check                         # compare the list with the apps' configuration files
```

`check` reads `~/.netrc`, `~/.mu-tickets` and the tvmail, tvchat, tvcal and Floyd configurations, and reports
unregistered logins, conflicts, duplicates and admin names that are not registered.

### Who is an administrator, and where

Three places say who may administer a machine: the sudoers files on a Linux box (cpbee), the Administrators group on a Windows
machine, and the list here. A row with the scheme `sudo` is the list's claim, one per person and machine:

```
chris   sudo@cpbee.cmnet      chris      # in sudoers
chris   sudo@cmlaptop.cmnet   chris      # Administrators
```

`identity check-admin [HOST...]` asks each machine (this one directly, the others over ssh; Linux: the `sudo`, `admin` and
`wheel` groups, and with `--root` the `ALL` rules in sudoers through `sudo-mfa`; Windows: `net localgroup Administrators`) and
reports **MISSING** (the list says administrator, the machine says not), **EXTRA** (an administrator the list does not know),
**UNREACHABLE**, a person-by-machine table, and the command that would reconcile each finding. It changes nothing, so you decide
which side is right. Built-in accounts (`root`, `Administrator`, Cygwin's `cyg_server`) are noted, not reported. `@os HOST linux|windows`
in the list skips asking the machine what it runs. Exit 3 on a finding, so a cron job can mail it. (`admin`, the flag on other rows, is
a different thing: a login that answers for the bots.)

## lan-port

Opens, closes and audits LAN ports on a cmpi-router box (cpbee) through its port lists, so a port is open because
it is listed and survives the next firewall reload.

```bash
lan-port list
lan-port check
lan-port plan 8080 "my service (project)"     # changes nothing; then `add` with the same arguments
lan-port remove 8080
lan-port upnp                                 # ports LAN clients opened by UPnP, and whether cmrouter forwards them too
```

UPnP itself is `sudo ./bin/setup-router.sh upnp` in cmpi-router: miniupnpd on lan0, whose mappings are passed on to the
router upstream of cpbee (cmrouter), so e.g. Vuze's port test can pass through both NATs.

### wan-port

`wan-port` is `lan-port` under another name (`make install` links it), for the *other* side of the router: a service
running on cpbee itself that clients on the network upstream of wan0 (cmrouter's Wi-Fi, 192.168.1.0/24) should reach,
for example CUPS for a phone. Same commands (`list`, `check`, `plan`, `add`, `remove`), its lists are
`/etc/router-setup/wan0-tcp-ports` and `wan0-udp-ports`, and `setup-router.sh fw` turns each listed port into
`iifname "wan0" ip saddr { ... } tcp dport PORT accept`.

```bash
wan-port plan 631 "CUPS: shared printer cmprinter (cups on cpbee)"
wan-port add  631 "CUPS: shared printer cmprinter (cups on cpbee)"
wan-port list
```

Only private source addresses (10/8, 172.16/12, 192.168/16) are ever allowed, never the internet; put ipv4/CIDR words in
`/etc/router-setup/wan0-from` to narrow that, e.g. `192.168.1.0/24`. It opens a port on cpbee only: it does not forward
anything to the LAN, which would be a DNAT rule (or UPnP), not an input port.

## traceroute-plus.sh

Runs a local traceroute, then logs in over ssh (key-based) to each intermediate hop and runs routing, interface and
traceroute commands there. Options are environment variables (`SKIP_REMOTE_TRACE`, `MAX_HOPS`, `SNIFF`,
`SNMP_COMMUNITY` ...), listed at the top of the script.

```bash
./traceroute-plus.sh TARGET [ssh_username]
```

## auth-on-cpbee.sh

Run from the laptop. Copies `auth` and `identity` to cpbee, installs them in `/usr/local/bin` (sudo, asked there),
sets how long gpg-agent keeps the passphrase, and runs `auth init` (you choose the passphrase) if there is no vault
yet. Safe to run again: an existing vault is left alone, so it also updates the tools.

```bash
./auth-on-cpbee.sh
```

## wall2

`wall` on Debian 13 finds nobody over ssh: there is no utmp, and it asks logind for each session's tty, which logind
does not have for ssh logins. `wall2` finds the terminals itself (utmp if present, plus the login sessions from
`/proc`; no libsystemd) and adds the usual GNU extras. C; Linux and Cygwin (on Cygwin, which has no logind, the
terminals come from the processes' controlling ttys: `/dev/ptyN`; the same scan is used wherever there is no utmp file: it
reaches graphical terminals such as GNOME Terminal, which logind does not list, and in WSL and containers, where
`who` and `w` see nobody).

```bash
make wall2 && sudo make install-wall2      # setgid tty, so users can write to each other's terminals; + man wall2
                                           # (no tty group, e.g. Cygwin: plain mode 755; you reach your own terminals)
wall2 "Back in five minutes"               # or: echo text | wall2,  wall2 -f file
wall2 -l -v                                # who would get it (nothing sent)
wall2 -u chris,guest -s -t 10 "..."        # only those users, not this terminal, 10 s patience
wall2 -S all -T pts/3 "..."                # also graphical terminals and tmux panes; one terminal only
wall2 -G "Lunch is here"                   # also a desktop notification (X11/Wayland, over D-Bus); on Cygwin, msg.exe
```

`-G` needs root to reach other users' desktops (their session bus is theirs); you always reach your own.
Control characters in the message are shown as `^X`; `mesg n` is honoured for other users' terminals (root can
override it, unless `--respect-mesg`). Exit 0 all delivered, 2 nobody matched, 3 some failed. `man wall2`.

## who2, w2, users2, write2

On Debian 13 `who`, `w`, `users` and `write` miss logins: there is no utmp, logind has no tty for ssh sessions
(the blank TTY column of `w`), and a graphical terminal such as GNOME Terminal runs outside any login session.
These four find every login the way `wall2` does, and `who2` and `w2` also list the **graphical sessions** (X11
displays, Wayland compositors, VNC servers, `ssh -X` forwards, from the traces their servers leave: the
`/tmp/.X11-unix` and `wayland-N` sockets, `/proc/net/unix` to tell a live one from a crashed server's, `/proc` for
the holder, TCP 6000-6063 for forwards) with no library and no X server. Linux and Cygwin. Run as root to see
every holder's pid and every ssh client's address. This replaces the old `whox`: `who2 --displays` is the same list.

```bash
who2 -H -T -u                       # NAME LINE TIME IDLE PID COMMENT: terminals and graphical sessions, + or - for mesg
who2 --displays --type vnc,xvfb,forward   # only those kinds (xorg xwayland xvfb vnc nested xwin forward tcp wayland ...)
w2                                  # w's columns, with the TTY and FROM filled in, and the displays
w2 -s chris                         # short form (no LOGIN@, JCPU, PCPU), one user
users2 -u                           # chris root
write2 chris                        # type a message; the user's most recently used terminal that accepts messages
write2 -a chris                     # every terminal of the user;  write2 chris pts/3 picks one
make who2 w2 users2 write2 && sudo make install-write2 install-who2 install-w2 install-users2   # or: sudo make install
```

For the session of a logged-in user (rather than who runs the server) `loginctl list-sessions` shows Type and Display.

## msg (Windows Home)

Windows Home has no `msg.exe`, but the API it wraps (`WTSSendMessage`) is in every edition. `msg.c` is the same
command (`msg {user | session | id | @file | *} [/SERVER:x] [/TIME:s] [/V] [/W] [message]`, plus `/L` to list the
sessions without sending), built under Cygwin. `wall2 -G` uses it when the real one is missing.

```bash
make msg && make install-msg      # skipped on a Windows that has its own msg.exe (FORCE=1 to install anyway)
msg \* /TIME:30 "Back in five minutes"
msg \* /L                         # who would get it
```

## dpapi-askpass-install.sh and vault-autounlock-install.sh

Two installers for a Windows laptop running Cygwin, so a new shell needs no passphrase typing. Both keep the secret in a
**DPAPI blob** (`CurrentUser` scope: only your Windows logon can decrypt it, only on that machine, so a blob is useless
if copied), ask for it at a prompt, check it before keeping it, and add one marked block to `~/.bash_profile` (a copy
goes to `~/BAK/` first). Run each again any time; `--undo` removes the block, `--undo --purge` also deletes the blobs.

```bash
./dpapi-askpass-install.sh      # ~/.ssh/dpapi/: askpass.sh + a blob per key; keychain runs ONE ssh-agent for all shells
./vault-autounlock-install.sh   # ~/.config/auth-unlock/: auto-unlock.sh + master.blob; each shell unlocks the vault on cpbee
```

- `dpapi-askpass-install.sh` handles `~/.ssh/id_ed25519` and `~/.ssh/id_ed25519_github` (a key with no passphrase is
  skipped). It proves each passphrase by loading the key into a throwaway agent through `askpass.sh`. Needs `keychain`.
- `vault-autounlock-install.sh` reads the vault key's keygrips from cpbee, makes sure `allow-preset-passphrase` is in
  cpbee's `gpg-agent.conf`, and proves the passphrase by really reading the vault (`auth list`). `auto-unlock.sh` sends the
  passphrase to `gpg-preset-passphrase` on cpbee over ssh stdin (never on a command line), and does nothing when the vault is
  already unlocked. `--host` and `--key` change the server and the gpg key name.
- **What this trades:** anything running as you on the logged-in laptop can decrypt the blobs, the same as it could read an
  unlocked agent. The vault itself is as unlocked as before (the agent's cache time on cpbee still applies).

Tests: `bash net-utils/test/test_dpapi_unlock.sh` (fake powershell, fake ssh, fake HOME; touches nothing real).

## Installing: make

```bash
sudo make install           # auth, identity, lan-port, traceroute-plus.sh -> /usr/local/bin; and, if there is a C compiler,
                            # wall2, who2, w2, users2, write2 (Linux, Cygwin) and msg (Cygwin) with their man pages
                            # (no compiler: a note, not an error); an old whox is removed
sudo make install-cpbee     # on cpbee: upnp-sync-cmrouter -> /usr/local/sbin, the /router page -> /opt/trafficgraph
                            # (traffic service restarted); the router code itself is ../cmpi-router
make diff                   # repo against the installed copies
make check                  # syntax checks and the lan-port, net-login, qr, wall2, who2, w2/users2/write2/liblogins and msg tests
```

## net-login: ssh, sudo and telnet that answer for you

`make install` puts `net-login` and `get_mfa_code.py` in `$(PREFIX)/bin` with three symlinks to `net-login`. The
script looks at the name it was called by:

| call | what it does |
|---|---|
| `ssh-mfa HOST [ssh options] [command]` | ssh; answers the host's `Token:` / `Verification code:` prompt with a fresh code from `get_mfa_code.py HOST` |
| `sudo-mfa HOST [ssh options] [sudo args]` | `ssh -t HOST sudo ...`; answers sudo's password from `~/.mu-tickets` (`sudo://`) and its code prompt from `get_mfa_code.py` (no sudo args: `sudo -i`) |
| `sudo-mfa --local [sudo args]` | the same for `sudo` on **this** machine, no ssh (also: the name `sudo-local`, `MFA_LOCAL=1`, or this machine's own name or `localhost` as the host). On Windows/Cygwin it elevates instead, see below |
| `sudo-gui COMMAND` (or `sudo-mfa --gui`) | Windows only: run a GUI program elevated through `RunAsAdminClient.exe` |
| `telnet-netrc [HOST [PORT]]` (also `telnet-tickets`) | telnet; answers `login:`/`Username:` and `Password:` from `~/.mu-tickets` (`telnet://`; the VAX works). The name keeps its old spelling; `~/.netrc` is no longer read |
| `ftp-tickets [ftp options] HOST [PORT]` | `ftp -n`, then `user LOGIN` and the password at ftp's own prompt, from `~/.mu-tickets` (`ftp://`); then you have the `ftp>` prompt |
| `ssh-wwl [ssh options] [command]` | `ssh-mfa` to the webhost (whatwelove.org, login whatwelo): the token prompt is answered with a fresh code from the vault (`auth totp`), or the token file. The shortcut is built in; it replaces the old standalone script in `~/bin` |

Any name starting with `ssh-`, `sudo-` or `telnet-` works. A name with another label is a shortcut from
`~/.config/mfa/aliases` (`KEY HOST [USER [READY-REGEX]]`): the lines `wwl whatwelove.org whatwelo Ready!` (`ssh-wwl`) and
`default-telnet cpvax` (what `telnet-netrc` uses with no host) are built in; a line in the file with the same key wins. Without a recognised name:
`net-login ssh|sudo|telnet|ftp ...`. More links: `make install MFA_LINKS="ssh-mfa sudo-mfa telnet-netrc ssh-wwl sudo-cpbee"`.

`get_mfa_code.py HOST [USER]` asks the vault first (`auth totp HOST [USER]`, record kind `totp`), then a token file
(`$MFA_TOKENS`, `~/.config/mfa/tokens.json`; shapes `{"HOST": "SECRET"}`, `{"HOST": {"USER": "SECRET"}}` and the old
`{"USER": "SECRET"}`). It needs no pip package.

Secrets never go on a command line or into the output. A seed for a *second factor* belongs in the master tier of the
vault (needs the vault unlocked), not the service tier. `sudo-mfa` only helps if the host's sudo asks for a code: see
[sudo needs a code on cpbee](#sudo-needs-a-code-on-cpbee). Tests: `bash net-utils/test/test_net_login.sh` (a fake ssh
and telnet; needs `expect`).

### Doing it for you: password, code, vault

In every mode and on every platform, `net-login` does the password, one-time-code and vault steps itself: the password comes
from `~/.mu-tickets`, the code from the vault (`get_mfa_code.py`). When someone is at the terminal and something is missing, it asks
and fixes it instead of failing:

| missing | what it does |
|---|---|
| the vault is locked | runs `ssh -t cpbee auth unlock` (you type the passphrase), then carries on |
| no code seed for the host | offers `mfa-seed HOST USER` (makes the seed, shows it once for a phone app) |
| no `~/.mu-tickets` entry | asks for the password (not shown); once it has worked it offers to save it in `~/.mu-tickets` as a `sudo://` (or `telnet://`, `ftp://`, `rdp://`) line outside the auth block (mode 600; the old file goes to `~/BAK`, 3 newest kept). `telnet-netrc` and `ftp-tickets` ask for the login too. To keep it in the vault instead: `auth set sudo@HOST LOGIN`, then `auth render tickets` |

`MFA_NO_PROMPT=1` (cron, scripts) turns all asking off: it then fails with a clear message.

### One seed per LAN user

The one-time-code seed belongs to the *person*, not to a machine: `mfa-seed` (no arguments) makes yours, stores it in the vault as
`2fa@lan YOU`, and draws a **QR code** to scan once. That one entry in your authenticator app is good for every machine.
`auth totp HOST YOU` uses a seed for that exact host if there is one, otherwise the LAN one, so `sudo-mfa`, `get_mfa_code.py`
and the cpbee `sudo` check all work from it. A machine that needs its own seed (a site that gave you one, or a reason to
keep it apart) gets it with `mfa-seed HOST`, which then wins for that host. Scan with the phone steady; the terminal font must be
small enough for the whole code to show (`MFA_QR=sixel` for a sixel terminal, `MFA_QR=none` to skip it; the seed is printed under it).

### Windows (Cygwin): elevation instead of sudo

Cygwin has no `sudo`, so on Windows `sudo-mfa --local` (and `sudo-local`, `sudo-gui`) elevate with what Windows offers. It
replaces the two helpers that were in `~/.bashrc` (a `sudo` function and the `sudo2` alias):

1. **Already an administrator** (`net session` succeeds): the command just runs (`bash -c`, like the old `eval`). Nothing is asked.
2. Otherwise **the vault must give a code for you** (the gate; nothing is typed): your LAN seed, or one for this machine. A locked
   vault is unlocked, and a missing seed is offered, as in the table above.
3. Then **terminal**: `ssh localhost COMMAND` (an elevated shell; no command gives you that shell). Any password or code prompt
   it shows is answered like in the other modes. Or **GUI** (`sudo-gui`, `sudo-mfa --gui`): `RunAsAdminClient.exe COMMAND`.

Leading options (`-i`, `-u x`, ...) are dropped, as the old function did. Make your seed once with `mfa-seed` (it
is also offered the first time). `MFA_NO_CODE=1` skips the gate for scripts.

**The gate is a speed bump, not a barrier.** It needs the vault unlocked, which needs your passphrase within the last 6 hours, so
a stranger at an idle session cannot elevate. But any process running as you can call `ssh localhost` or
`RunAsAdminClient.exe` directly and be elevated without a code; it stops mistakes and casual use, not malware. A real barrier
would need the localhost ssh path and the RunAsAdmin server (see `Windows/RunAsAdmin`) to demand the code themselves.

### Remote GUI: X11 and Remote Desktop

`ssh-mfa --gui HOST [command]` (or the name `ssh-gui`, a link `make install` makes) opens a graphical session, whatever the host is:

| the host is | what happens |
|---|---|
| Linux, macOS, BSD (`ssh HOST uname -s` says so) | `ssh -X` (`--trusted`: `-Y`), after starting the local X server if there is none |
| Windows (`uname` says CYGWIN, or port 3389 answers) | Remote Desktop, after the vault gate (the code check that stands in for a prompt) |

`--x11` or `--rdp` forces the choice. A command after the host is the program to run: over ssh for X11, the session's shell for RDP.

**X11.** The local X server: Cygwin starts `XWin :0 -multiwindow -clipboard` (`MFA_XSERVER` names another command); macOS opens
XQuartz; Linux and WSLg already have a `DISPLAY` and it is used as it is. WSL without WSLg has no X display and cannot start one
safely (WSL2 reaches Windows over the network, so the X server would have to listen on it): `ssh-mfa --gui` says so and stops;
use `--rdp`, update WSL for WSLg, or run an X server on Windows and set `DISPLAY`. Forwarding is untrusted (`-X`) when the local
server can restrict remote programs; Cygwin's XWin has no SECURITY extension, so there it is trusted (`-Y`) and says why; ssh
then prints "No xauth data; using fake authentication data", which is expected with XWin. The server (cpbee has `xauth` and
`X11Forwarding yes`) needs both; the remote side needs the program you want, for example `x11-apps` for `xeyes`.

**Remote Desktop.** On Windows and in WSL it writes a temporary `.rdp` file and opens `mstsc` on it; the Windows password for
`HOST\USER` comes from `~/.mu-tickets` (`rdp://`; or is asked for, and offered for saving) and is given to mstsc through a short-lived Windows
stored credential (`cmdkey /generate:TERMSRV/HOST`, deleted when mstsc ends; a credential for that host that already exists is
left alone). Elsewhere it uses `xfreerdp` with the password on stdin (macOS: the `rdp://` URL, which asks for it). `MFA_DRY=1`
shows what would run, the password hidden. Things to know: the target must run RDP (Windows Pro or Enterprise; Home cannot, <!-- allowlist secret -->
like cmlaptop) and have it switched on, and a client edition of Windows allows one session, so signing in over RDP locks the
console of that machine.

### WSL (Windows Subsystem for Linux) and virtual machines

**WSL** is a Linux machine for `net-login`: it needs `expect`, python3 and ssh (`apt install expect`), and `make install` or the
copies of `auth`, `identity`, `net-login`, `get_mfa_code.py`, `mfa-seed` and `qr-show` in `/usr/local/bin` with the four links. Then:

* `sudo-mfa --local`, `ssh-mfa`, `telnet-netrc` work as on Linux (the distro's own `sudo`; password from the distro's `~/.mu-tickets`; code
  from the vault over ssh).
* **Windows administrator rights** from inside WSL: `sudo-gui COMMAND` (or `sudo-mfa --gui`): the same vault gate as on Windows, then
  `/mnt/c/dos/RunAsAdminClient.exe` through WSL's interop, started from `/mnt/c` (the client sends its working directory to the server,
  and a `\\wsl$` path would not do). The elevated program is a Windows program.
* **Names:** WSL's hostname is the Windows machine's. So in WSL `net-login` calls itself `HOSTNAME-wsl` (`cmlaptop-wsl`), and the plain
  machine name means the Windows host: `sudo-mfa cmlaptop ...` there is ssh, not local. `identity check-admin` does the same; give the
  distro its own rows (`chris sudo@cmlaptop-wsl.cmnet chris`, `@os cmlaptop-wsl.cmnet linux`). Only a `check-admin` run inside that
  WSL can audit it (nothing ssh's into it).
* **PATH:** WSL puts the Windows and Cygwin `PATH` entries after its own. Keep `/usr/local/bin` first (a login shell does), or the
  Cygwin copy of `sudo-gui` is found and runs with Windows' idea of the machine.
* Detection: `/proc/version` mentions Microsoft, or `WSL_DISTRO_NAME` is set; `MFA_PLATFORM=wsl|windows|unix` overrides.

**Virtual machines** need nothing special. A Linux guest is a Linux machine and a Windows guest a Windows one (Cygwin, `expect`; RunAsAdmin for
GUI elevation). The guest must reach cpbee over ssh (NAT often hides the LAN name), and a cloned image carries its `~/.mu-tickets`, ssh keys and
any local seed with it. One LAN seed serves them all; list each guest in `identity` if you want its administrators audited.

## sudo needs a code on cpbee

A stolen ssh key for `chris@cpbee` should not be enough to become root. So on cpbee `sudo` asks for a one-time code
(TOTP, the kind an authenticator app shows) as well as your password, and direct root login over ssh is off. Logging in as
`chris` is unchanged: key only, no code.

**How it works.** The check is in PAM, not in a shell startup file, so it cannot be skipped by running `/usr/bin/sudo`,
a non-interactive shell or another shell (the webhost has no PAM access, which is why it checks in `~/.bashrc`
instead). One line in `/etc/pam.d/sudo`, after `@include common-auth`:

`auth required pam_google_authenticator.so secret=/etc/google-authenticator/${USER} user=root` <!-- allowlist secret -->

The seed is in `/etc/google-authenticator/chris`, owned by root, mode 400, so `chris` cannot read it. It is the same
seed as your LAN one (`2fa@lan chris`, or `2fa@cpbee chris` if cpbee had its own first), kept in the vault's **master** tier, which is what
lets the laptop make the code; it is not in the service tier on purpose, so a job key cannot read it and the vault has to be unlocked first.

**Setting it up (once).** From a terminal on the laptop, in a checkout with `net-login` and `get_mfa_code.py`:

```bash
net-utils/cpbee-sudo-mfa-setup.sh               # plan and checks only; changes nothing
APPLY=1 net-utils/cpbee-sudo-mfa-setup.sh       # does it
```

It asks for what is missing (it unlocks the vault, asks for your sudo password and checks it before changing anything,
and offers to save it in `~/.mu-tickets`). Then: installs `libpam-google-authenticator`; makes the seed; backs up
`/etc/pam.d/sudo` to `/etc/pam.d/BAK/sudo.STAMP` (3 newest kept) and adds the line; starts a root-owned 5-minute
timer that puts the backup back **unless** step 3 confirms; runs `sudo-mfa cpbee` to prove password and code both
work; and only then writes `PermitRootLogin no` to `/etc/ssh/sshd_config.d/20-no-root-login.conf` (`sshd -t`, reload,
and a check that `ssh root@cpbee` is refused). Options: `KEEP_ROOT_SSH=1` stops before the root-login step,
`DISABLE_ROOT_SSH=1` does only that step, `PHONE=1` prints an `otpauth://` line to add the seed to a phone app too.

**Using it.**

```bash
sudo-mfa cpbee -i                    # a root shell; password and code are answered for you
sudo-mfa --local -i                  # the same, run ON cpbee (no ssh); also: sudo-mfa cpbee ... or sudo-mfa localhost ... there
sudo-mfa cpbee systemctl status ssh  # one command (a new terminal each time, so a new code each time)
ssh -t cpbee sudo ...                # by hand: type the password, then the code from the vault or an app
auth totp cpbee chris                # the current code (vault unlocked)
```

`sudo-mfa` reads the password from `~/.mu-tickets` (`sudo://chris:PASSWORD@cpbee`, percent-encoded) and the code from <!-- allowlist secret -->
`get_mfa_code.py` (vault first). Run **on cpbee** it needs both there: a `machine cpbee ...` line in cpbee's own
`~/.mu-tickets` (`sudo://`), and the vault unlocked (`auth totp cpbee chris` works directly on cpbee). The local mode takes the host
name from `hostname -s` and the login from `id -un`, and runs `sudo` itself (`MFA_SUDO` to name another). If you are
already root, there is nothing to answer: `sudo-mfa --local CMD ...` just runs the command (and `sudo-mfa --local -u bob CMD`
or no arguments runs plain `sudo` with them), with no `~/.mu-tickets` line and no code needed. To run several root commands, use one shell or one `sh -c '...'`: a second
`sudo-mfa` within the same 30 seconds has to wait for the next code, because each code works once.

**How long things last (cpbee, 6 hours on purpose, like the webhost's login state).**

| | time | notes |
|---|---|---|
| the code | 30 s, and the previous and next code are accepted too; each works once; 3 tries per 30 s | `WINDOW_SIZE 3`, `DISALLOW_REUSE`, `RATE_LIMIT 3 30` in the seed file |
| the sudo ticket | 360 min | `Defaults:chris timestamp_timeout=360` in `/etc/sudoers.d/90-timeout`; per terminal, renewed by each sudo run; this is the only place a good code is remembered |
| the vault unlock | 6 h from the unlock | `default-cache-ttl` and `max-cache-ttl` 21600 in cpbee's `~/.gnupg/gpg-agent.conf`; after that, `ssh -t cpbee auth unlock`; needed only to make a code, not by a ticket you already hold |

Reloading gpg-agent (`gpgconf --reload gpg-agent`) locks the vault; unlock it again afterwards.

**Limits.** `sudo-mfa --local` on cpbee puts the sudo password in cpbee's `~/.mu-tickets` and gets the code from the vault
there, so while the vault is unlocked anything running as `chris` on cpbee can become root with it: on cpbee the code only
keeps out someone who has the ssh key but not the vault passphrase and cannot read `~/.mu-tickets`. Use it on cpbee for
convenience, not as a second barrier. While the vault is unlocked, anything running as `chris` on cpbee can read the seed through `auth`, so the
code is a real second factor only against someone who has the ssh key but not the vault passphrase. For full strength keep
the seed only in a phone app (`PHONE=1`) and remove it from the vault (`auth remove 2fa@cpbee chris`); `sudo-mfa` then
needs the code typed by hand. Keep an out-of-band way in (console, or another admin account with its own code): with root
ssh off and a broken PAM line, sudo is gone.

**Undo.** Each needs a working `sudo-mfa` / `sudo`, so do the PAM one first only if you can still get a code:

```bash
sudo-mfa cpbee cp -p /etc/pam.d/BAK/sudo.STAMP /etc/pam.d/sudo          # no code needed any more
sudo-mfa cpbee rm /etc/ssh/sshd_config.d/20-no-root-login.conf         # root ssh allowed again (then: systemctl reload ssh)
sudo-mfa cpbee rm -r /etc/google-authenticator                         # forget the seed (after the PAM line is gone)
auth remove 2fa@cpbee chris                                            # forget it in the vault
```

`PREFIX`, `DESTDIR` and `TRAFFIC_DIR` can be overridden (`make install DESTDIR=/tmp/stage` is a dry run).

## Tests

The tests live in [test/](test) and use throwaway directories; they touch none of your real files. Run them from the
`POSIX` folder (a Cygwin or Linux shell). `test_auth.py` needs `gpg` and takes about 40 seconds.

```bash
python3 net-utils/test/test_auth.py
python3 net-utils/test/test_identity.py
bash net-utils/test/test_lan_port.sh
bash net-utils/test/test_net_login.sh
bash net-utils/test/test_dpapi_unlock.sh
python3 net-utils/test/test_qr.py
```
