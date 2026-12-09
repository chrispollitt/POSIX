# Using identity and auth, day to day

`identity` says **who** you are on each service (logins, no secrets). `auth` holds the **secrets** for those
logins in an encrypted vault on cpbee. This page is the everyday view; `auth --help` and `identity --help` have
every option, and [README.md](README.md) has the overview.

## The picture in five lines

- The vault is one gpg file on cpbee (`~/.local/share/auth/vault.gpg`), encrypted to the key `auth-vault`.
- Writing to it needs no passphrase. **Reading it does**, and that is what "unlock" means.
- On any other machine, `auth` runs `ssh cpbee auth ...`; nothing is stored on the client.
- The old file `~/.mu-tickets` is **generated** from the vault by `auth render tickets`. `~/.netrc` is retired: nothing reads it, `auth render netrc` is gone, and `netrc-retire` moves what is left in one into `~/.mu-tickets` so you can delete it (see below).
- The tv apps (tvmail, tvchat, tvcal, tvcontacts) can ask the vault directly with `password_cmd` (see below) and read the
  files only as a fallback. Tools that can read nothing else (Mailutils, ftp ...) still read the generated files.

## How often do I unlock the vault?

About **once per working day, and only when you touch the vault itself.**

```bash
ssh -t cpbee auth unlock      # asks for the vault passphrase once; gpg-agent on cpbee keeps it
```

- The agent keeps the passphrase **8 hours** from the last use, and **24 hours at most** in any case
  (`default-cache-ttl 28800`, `max-cache-ttl 86400`, set by `auth-on-cpbee.sh`).
- You need it for `auth get | set | remove | list | totp | render | import | check`. Each exits **4** and says
  "vault is locked" if the cache has run out. Unlock and run it again.
- You do **not** need it for ordinary use. Mail, calendar, contacts and ftp read the already-rendered files,
  so they keep working while the vault is locked.
- `auth status` (or `auth locked`) prints `unlocked` or `locked` without asking for the passphrase; exit 0 when unlocked, 4 when locked, so scripts can test it.
- `ssh cpbee auth lock` forgets the passphrase right away (it clears gpg-agent's cache, for every user of that agent). Reboot of cpbee, or `gpgconf --kill gpg-agent` there, locks it too.
- Want it tighter (cpbee shared with others)? Lower the two numbers in `~/.gnupg/gpg-agent.conf` on cpbee.

Lost the passphrase or the key? The vault cannot be read. The secret key is backed up off-site (done
2026-11-04); keep that backup and the passphrase safe.

## Add, update, delete

Always: `SCHEME@HOST LOGIN`. A bare host gets the LAN domain (`cpbee` is `cpbee.cmnet`). Unlock first.

```bash
auth list                              # what is in the vault (no secrets)
auth list imaps@cpbee                  # just one service

auth set https@cpbee:5232 michelle     # ADD: prompts twice, no echo
auth set https@cpbee:5232 michelle     # UPDATE: same command; it says "changed" instead of "added"
printf '%s\n' "$PW" | auth set imap,imaps,smtp,smtps@cpbee chris --stdin   # from a script (never on a command line)
auth set 2fa@whatwelove.org whatwelo --kind totp    # a TOTP seed (base32 text, as the site shows it)

auth remove https@cpbee:5232 michelle # DELETE one record
auth remove imaps@cpbee chris          # on a multi-scheme record: drops that scheme (imap and imaps count as one), keeps the others
```

**Type the real login.** In `auth set SCHEME@HOST LOGIN` the word `LOGIN` stands for the login name (`whatwelo`, `chris` ...): it is
not typed as it is. `auth set` (and `bar`, and `identity add`) refuse a placeholder word (`LOGIN`, `USER`, `ADMINNAME` ...) before asking
for the secret; `--allow-placeholder` takes one if it really is the login. `auth import` skips such logins, and `auth check` reports any
that are already in the vault (`PLACEHOLDER`), and a login held twice with the same secret in one tier (`DUPLICATE`) or with two
secrets for one scheme (`CONFLICT`). A copy in the service tier of a master record is by design and is not a finding.

Notes:

- **One record can serve several schemes**: `imap,imaps,smtp,smtps@cpbee`. Use a comma list when the same login
  and secret apply to all of them (tvmail asks `imap://`, others ask `imaps://`; Mailutils matches exactly).
- `--note TEXT` keeps a reminder with the record. `--kind` is `password` (default) or `totp`.
- Matching ignores the port; `https@cpbee:5232` keeps `:5232` only for rendering.
- Changing a secret keeps where the record came from: a record imported from the old `~/.foo` manager stays
  out of every rendered file, and one imported from a netrc keeps the scheme `*` in the tickets.

### After a change: render

The tools do not see a new password until the files are regenerated:

```bash
auth render tickets -n        # dry run: shows the plan, no secrets
auth render tickets           # writes ~/.mu-tickets (mail, calendar, contacts, IRC, and the ftp/telnet/sudo/rdp logins that net-login reads); backs up the old one first
```

Run it on **each machine whose files should change** (laptop, and anyone else's account on cpbee). Each run
keeps a `.bak-DATE` copy of the previous file; those backups are plaintext, so delete them when the result is
right. Only the block between `# BEGIN auth` / `# END auth` (and older lines for the same login) is touched;
the rest of the file stays yours.

## How do systems get a password?

There is **no SSO, no export and no agent socket** today. Four ways exist, in order of how much they
are used:

| Way | How it works | Used by |
|---|---|---|
| **1. Rendered file** | `auth render tickets` writes `~/.mu-tickets` (mode 600) from the vault. The tool reads its usual file. | Mailutils, ftp/telnet to the VAX (through `ftp-tickets` / `telnet-netrc`), Delta Chat's smtp login, and the tv apps on a machine where `password_cmd` is not set |
| **1b. `password_cmd`** | The app runs `auth get {scheme} {host} {user}` itself when it needs the password and keeps nothing on disk: `[auth] password_cmd = auth get {scheme} {host} {user}` in `tvmail.conf`, `tvcal.conf` or `tvchat.conf` (`$TVMAIL_PASSWORD_CMD` etc. for one run). A locked vault or a missing record falls through to the files. `tv-passwords-setup`, `tvmail/setup.sh` and Floyd's `!setup` set it when the vault holds the login (TUIs#80); on other machines it is off until one of them runs. | tvmail, tvchat, tvcal, tvcontacts |
| **2. Ask the vault** | A script runs `auth get SCHEME HOST [LOGIN]` (prints the secret on stdout, exit 1 if none, 4 if locked) or `auth totp HOST` (prints the 6-digit code). Works from any machine over ssh. | `ssh-wwl` (TOTP for whatwelove.org; the old `get2fa_code.py` is its fallback) |
| **2b. Askpass** | `auth-askpass` is one `SSH_ASKPASS` / `SUDO_ASKPASS` / `GIT_ASKPASS` program: it reads the prompt, then calls `auth get` (see the header of the file for the prompt-to-record table). `export SUDO_ASKPASS=$(command -v auth-askpass)`, then `sudo -A cmd`. | ssh, sudo, git |
| **3. Type it** | `auth get` in your own terminal when you need a password once. | you |

Things to know:

- Way 1 means the secret **is a plaintext file on that machine** (mode 600), exactly as before. The vault
  protects the master copy and gives one place to change a password; it does not encrypt the rendered files.
- Way 2 needs the vault unlocked at that moment. Scripts should handle exit 4 (`ssh -t cpbee auth unlock`).
- Other Unix users and services (Floyd, Michelle) and jobs do not read your master vault. They get **service
  records** (next section), which need no unlock.
- A sudo password is root: keep it, if at all, only in the **master** tier (never the service tier), and prefer sudoers
  entries for named commands.
- **git:** `git config --global credential.helper auth` (the file `git-credential-auth` on the PATH) answers git from
  `auth get https HOST [LOGIN]`; store a token with `auth set https@github.com YOURLOGIN`.
- **`auth render tickets --tmp`** writes a fresh file into a private directory (`$XDG_RUNTIME_DIR`, else `/dev/shm`, else the
  temp dir; mode 700) and prints its path as the last line, for tools that take a file name and should not leave one in `~`.
- **`auth ca [--out FILE]`** prints the LAN's CA file (public, no unlock): the Simple Inc Signing CA and Root CA, which every cpbee service's certificate (mail, Radicale, the Delta Chat gateway, IRC, web) chains to. Point a client's `cafile` at it instead of setting `verify = false`. It is `/etc/ssl/Simple_Inc/lan/lan-ca.pem` on cpbee (`$AUTH_CA_PATH` overrides; the old `~/.config/tvchat/cpbee-ca.pem` is the fallback). `--smtp` is still accepted and does nothing: port 587 chains to the same CA.
- **The old Foo_Bar libraries and `~/.foo/bar` are retired (POSIX #11 Phase C, 2026-12-02):** the laptop's LAN shim (`shims/Foo_Bar_lan.php`), `netrc-to-tickets` and `auth import foo` were removed from this repo (they are in git history). `auth foo LABEL` and `auth bar LABEL LOGIN` stay: the webhost's deployed shim still speaks them.
- **`auth-ftp HOST [options]`** and **`auth-telnet HOST [PORT]`** log in to the VAX (or any ftp/telnet host) from `auth get ftp|telnet HOST`: auth-ftp writes a private one-line `.netrc` in a mode-700 directory and removes it when ftp ends; auth-telnet answers `Username:` and `Password:` with expect. Store the login once: `auth set ftp,telnet@cpvax system`.
- **Setup scripts file their passwords in `~/.mu-tickets`, not `~/.netrc`:** `configure-tvchat.sh` (`irc://NICK:...@HOST`), `configure-tvchat-delta.sh` (`imaps://LOGIN:...@HOST`), `configure-floyd.sh` (`imaps://` and `smtp://` for floyd in `~floyd/.mu-tickets`) and tvmail's `setup.sh` (`imaps://` and `smtp://`) ask for the password (or read `$CHAT_SETUP_PASS`) and add one `scheme://LOGIN:PASSWORD@HOST` line per scheme, login and password percent-encoded (so a password with spaces or quotes is fine), mode 600. The line goes to the end of the file, after any `# BEGIN auth` ... `# END auth` block, so `auth render tickets` keeps it; a line for the same scheme, login and host is replaced; the old file is copied to `BAK/mu-tickets.<stamp>` beside it, the 3 newest kept. The shared writer is `add_ticket` in `mail-setup/lib/tickets.sh`. The backends still read `~/.netrc` as a last fallback, but nothing creates one: after running `netrc-retire --apply` (if the branch has landed) the file can be deleted. <!-- allowlist secret -->
- **`sudo-mfa`, `ssh-wwl`, `telnet-netrc` and `ftp-tickets`** are all `net-login` (installed in `/usr/local/bin`, not `~/bin`) and read **`~/.mu-tickets`**, never `~/.netrc`: a line `sudo://LOGIN:PASSWORD@HOST` answers sudo's prompt, `telnet://` and `ftp://` the VAX's `Username:` / `Password:` (`ftp-tickets` runs `ftp -n`, so the `.netrc` of ftp itself is never read), `rdp://` a Remote Desktop login, and `*://` any of them; the short host name matches too. Put them there with `auth set sudo@cpbee chris` (or `ftp,telnet@cpvax system`) and `auth render tickets`; a tool that finds no line asks for the password and offers to save a line (outside the auth block, so a later render keeps it). `ssh-wwl` needs no password (the webhost wants a one-time code from the vault) and its shortcut is built in. <!-- allowlist secret -->
- **Deleting `~/.netrc`:** nothing reads it any more, and `auth render netrc` is gone. `netrc-retire` shows (names only) what each entry of one would become, `netrc-retire --apply` adds the ones `~/.mu-tickets` lacks (the old sudo-mfa password of this machine becomes `sudo://`, anything else `*://`), and says when the file can be deleted; it never deletes it. Run `auth render tickets` first so the vault's ftp/telnet logins are already covered. The ftp of the system, if you still call it by hand, is replaced by `ftp-tickets` (or `auth-ftp`).
- Not done: retiring the rendered files on machines that use `password_cmd`. They stay as the fallback for now (POSIX#11 is closed; it covered the old stores, not these).

## Jobs: cron and Scheduled Tasks (the service tier)

A job cannot type the vault passphrase, so it uses a second tier:

- **Service tier:** records stored with `--service` live in `service.gpg`, encrypted to a key with **no
  passphrase**. Put in it only what a job truly needs. These secrets are protected by file permissions on cpbee
  and by the ssh restrictions below, not by a passphrase.
- **One ssh key per job or machine**, tied to a forced command (`auth serve NAME`) that can only `get`, `foo` or `totp`,
  only from the service tier, and only the records on that client's allow list. A stolen job key cannot list,
  change, or read anything else.

```bash
# once, on cpbee's side (from any machine, you at the keyboard):
auth set --service imaps@cpbee chris --note "nightly mail check"     # a service record
# on the machine that runs the job:
ssh-keygen -t ed25519 -N '' -f ~/.ssh/auth_service                   # a key with no passphrase, for this job only
auth enroll nightly --allow imaps@cpbee/chris --stdin < ~/.ssh/auth_service.pub

# in the job (cron line, Scheduled Task, script): no unlock, no prompt
pw=$(auth get imaps cpbee chris)            # uses ~/.ssh/auth_service automatically when nothing is typing at it

auth clients                                # who is enrolled and what each may read
auth unenroll nightly                       # revoke
```

On a client, `auth get` and `auth totp` use `~/.ssh/auth_service` when stdin is not a terminal (or when
`AUTH_SERVICE_KEY` names a key file), and fall back to your normal ssh key if that fails. On cpbee itself a job
reads the service tier directly. `auth list` marks service records `[service]`.

**A job key must be mode 600** (`chmod 600 ~/.ssh/auth_service`): ssh silently ignores a key file that others can read, and
sshd on cpbee then throttles connections after the failed attempts, so the job (and your own ssh) fails for a while.

**A worked example:** `auth-canary` (installed as `~/bin/auth-canary`) is a harmless job: it fetches its own record with the
job key, tries a master-tier record with that key alone (must be refused) and appends one line (no secret) to
`~/.local/state/auth-canary.log`. On cmlaptop it runs from the Scheduled Task `auth-canary` (`bash.exe -c "export HOME=...;
~/bin/auth-canary"`; under Task Scheduler the Windows tools come first on the PATH, so use `uname -n`, not `hostname`); on
cpbee from a crontab line (`17 6 * * * ~/bin/auth-canary`; cron's PATH is `/usr/bin:/bin`, so jobs set their own).
Copy it for a real job.

First time only: `auth init-service` on cpbee (the install script `auth-on-cpbee.sh` does it).

### A machine with its own store (the webhost)

A host that cannot reach cpbee (whatwelove.org is outside the LAN) keeps its own service tier. Install `auth` there
(it is `~/local/usr/bin/auth`), create the file `~/.config/auth/local` (its presence makes `auth` use the local files
instead of ssh to cpbee), and run `auth init-service`. Jobs there call `~/local/usr/bin/auth get SCHEME HOST LOGIN`
directly; no ssh and no unlock are involved. Fill it with `auth set --service ...` (the old `auth import foo` is gone).
This store is separate
from cpbee's: a password changed in one is not changed in the other. <!-- allowlist secret -->

- `~/.config/auth/local` makes `auth` use the local files. The word `kill-agent` in that file makes `auth` stop the
  gpg-agent after each call, so nothing keeps running on the shared host.
- The webhost store has no dependency on cpbee: it works with cpbee down or unreachable.
- New or changed secrets reach the webhost by hand: log in with `ssh-wwl` and run `~/local/usr/bin/auth set --service ...` there. There is no push tool, and the webhost TOTP seed stays in the master tier (ssh-wwl is person-unlocked).
- Every language's `Foo_Bar` library (bash, perl, python, js) goes through `Foo_Bar_w.php`, so the one PHP shim
  (deployed on the webhost; the source was `shims/Foo_Bar.php`, now only in git history) covers them all. No per-language shims are needed.
- **`foo -p` on the webhost (fixed 2026-11-11):** `foo -p LABEL` used to print `failed` twice because the webhost's
  `~/user_bash/Foo_Bar.bash` was an old copy with no `-p` handling. The `-p` version (WebApps `user_bash/Foo_Bar.bash`)
  is installed there now; the old file is `Foo_Bar.bash.orig`.
- **`bar` works through the shim:** `bar($login, $secret, $label)` stores the entry in the service tier under that label
  (what `foo($label)` answers); `bar("-delete", x, $label)` removes it. The webhost's Python is 3.7: `auth` parses options
  and arguments in any order, so `auth set --service SCHEME@HOST LOGIN` and `auth set SCHEME@HOST LOGIN --service` should both work (checked on
  Python 3.11 and 3.12; on the webhost only the shim's options-last `bar` call has been run).

## Changing a password, start to finish

1. Change it on the service (mail account, Radicale, router ...).
2. `ssh -t cpbee auth unlock` (if it is locked).
3. `auth set SCHEME@HOST LOGIN` and type the new one.
4. `auth render tickets` on every machine that uses it.
5. Try the tool. Delete the `.bak-*` files with `rm -i ~/.mu-tickets.bak-*`.

## identity: who is who

The list is `~/.config/identities` (one line per login, with a reason). No secrets.

```bash
identity list                          # the whole list (or: identity list chris)
identity login chris imaps cpbee       # which login does chris use there?   -> chris
identity person irc cpbee Floyd        # whose login is this?                -> floyd
identity admins                        # logins flagged admin (Floyd's admins)

identity plan add michelle https@cpbee michelle --why "..."   # what add would do; changes nothing
identity add  chris https@cpbee.cmnet chris --why "calendar"  # add a line (the list is backed up first)
identity remove chris https@cpbee.cmnet chris
identity check                         # list vs the configs (tickets, netrc, tvchat/tvmail/tvcal confs)
```

tvchat's `[people]` table (who is who across its accounts, for invitations) can be made from this list instead of by
hand: `tvchat-backend people-from-identity` prints the block, and `tvchat-backend people-from-identity --check` reports where
the table in `tvchat.conf` disagrees (TUIs#79). A person whose rows are all `bot` is left out.

When you leave the login out of `auth get`, `auth` asks `identity` which login the current person uses on
that service. Add the identity line **before** (or along with) the vault record for a new login.

## Keeping the two in step

```bash
auth check          # LAN records with no identity line, and identity lines with no vault secret
auth check --all    # also outside hosts (gmail, github ...)
identity check      # logins in use that the list does not know; Floyd's admins; duplicates; AND the vault (runs auth check)
identity check --no-vault   # the list against the config files only
```

`identity check` now audits both in one command: it runs `auth check` (names and logins, never a secret) and adds its
NOIDENTITY and NOSECRET lines. A locked vault is a note, not a finding. `sudo@` rows and `sudo` vault records are
skipped by `auth check`: they say who is an OS administrator, and the OS and `sudo-mfa` hold that.
Until the vault is filled for everyone (Delta Chat, Floyd's IRC, talk and Live Helper Chat logins, Radicale users,
`cpollitt` on the VAX) the NOSECRET lines remain: that is POSIX#9.

A line flagged `nosecret` (`identity add floyd talk@cpbee floyd bot nosecret --why ...`) is one the vault is not expected to
hold a password for: a talk name, or a login whose password only its owner knows. `auth check` skips it.

`auth ssh-check [HOST...]` says which ssh key opens which host (`ok  cpbee  key ~/.ssh/id_rsa`, `denied`, `unreachable`);
with no host it asks every host that has a `sudo@` row. The keys stay on the machines; the vault holds none.

The master copy of the list on cpbee is `/etc/identities` (root:root 644; `identity` reads it as well as `~/.config/identities`).
Publish a change with `TO_BE_RUN/REUSABLE/cpbee-identities-master.sh`. `identity add` and `remove` keep the 3 newest backups
in `BAK/` beside the list. `configure-floyd.sh` takes Floyd's `admins =` from `identity admins` unless `--admins` is given.

## When something goes wrong

| Symptom | Fix |
|---|---|
| `vault is locked or unreadable` / exit 4 | `ssh -t cpbee auth unlock` |
| `ssh cpbee auth ...` fails | cpbee down, or no ssh key on this machine |
| Mail says "no password for cpbee" | the tickets file lacks that host spelling: `auth render tickets` (it writes both `cpbee` and `cpbee.cmnet`) |
| `bad toplevel token` in a netrc | a `#` comment in a `~/.netrc`; Mailutils reads it as a word. Better: `netrc-retire`, then delete the file |
| `auth set` says "the two did not match" | typed it differently twice; run again |
| Wrong password rendered | `auth list SCHEME@HOST` to see the records; fix with `auth set`, then render | <!-- allowlist secret -->
| Two records answer one lookup | the exact scheme wins over `*`; remove the one you do not want |

## Cheat sheet

```bash
ssh -t cpbee auth unlock                      # once a day, when you will touch the vault
auth list | auth get imaps cpbee | auth totp whatwelove.org
auth set SCHEME@HOST LOGIN                    # add or change
auth remove SCHEME@HOST LOGIN
auth render tickets                      # then the tools see it
auth check ; identity check
```
