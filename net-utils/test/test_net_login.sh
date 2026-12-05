#!/bin/bash
# Tests for net-login (ssh-mfa / sudo-mfa / telnet-netrc, ftp-tickets, ssh-wwl) and get_mfa_code.py, with a fake ssh and a fake telnet that ask for
# a code / a password the way the real ones do.  Needs expect and python3; touches only a temp dir.   Run:  bash test/test_net_login.sh
here=$(cd "$(dirname "$0")/.." && pwd)
command -v expect >/dev/null || { echo "SKIP: expect is not installed"; exit 0; }
command -v python3 >/dev/null || { echo "SKIP: python3 is not installed"; exit 0; }
T=$(mktemp -d "${TMPDIR:-/tmp}/netlogin-test.XXXXXX"); trap 'rm -rf "$T"' EXIT
pass=0; failn=0
ok()   { pass=$((pass+1)); }
bad()  { failn=$((failn+1)); echo "FAIL: $1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/    | /'; }
has()  { case "$3" in *"$2"*) ok ;; *) bad "$1 (wanted: $2)" "$3" ;; esac; }
eq()   { [ "$2" = "$3" ] && ok || bad "$1 (wanted '$2', got '$3')"; }

SECRET=GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ          # RFC 6238 test secret ("12345678901234567890")  allowlist secret
cat >"$T/tokens.json" <<EOF
{"boxhost": {"alice": "$SECRET", "chris": "$SECRET"},"shared.example.org": "$SECRET", "oldlogin": "$SECRET"}
EOF
GET="$here/get_mfa_code.py"

# ---- get_mfa_code.py ----------------------------------------------------------------------------------------------------
v=$(python3 - "$GET" <<'EOF'
import importlib.util, sys
spec = importlib.util.spec_from_file_location("gmc", sys.argv[1]); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
print(m.totp("GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ", now=59, digits=8), m.totp("GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ", now=1111111109, digits=8))
print(m.totp("gezd gnbv-gy3t qojq gezdgnbvgy3tqojq", now=59))
EOF
)
eq "RFC 6238 vectors" "94287082 07081804
287082" "$v"
sec=$(( $(date +%s) % 30 )); [ $sec -ge 25 ] && sleep $(( 32 - sec ))     # keep the comparisons inside one 30 s code period
c1=$(MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" boxhost alice); [[ $c1 =~ ^[0-9]{6}$ ]] && ok || bad "host+user shape gives 6 digits: $c1"
c2=$(MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" boxhost chris); eq "host shape, other user" "$c1" "$c2"
c3=$(MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" shared.example.org); eq "host-keyed string" "$c1" "$c3"
c4=$(MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" shared); eq "short host name falls back" "$c1" "$c4"
c5=$(MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" otherhost oldlogin); eq "old shape keyed by login" "$c1" "$c5"
out=$(MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" nosuchhost 2>&1); rc=$?
eq "unknown host exits 1" 1 "$rc"; case "$out" in *"$SECRET"*) bad "secret leaked in error";; *) ok;; esac
python3 "$GET" >/dev/null 2>&1; eq "no args exits 2" 2 $?
# --verify: a token file accepts the code now (and the neighbours), refuses others, exit 3 for no seed; with the vault it asks `auth totp --verify`
MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" --verify "$c1" boxhost alice; eq "--verify: the current code" 0 $?
MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" --verify 000000 boxhost alice; eq "--verify: a wrong code" 1 $?
MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" python3 "$GET" --verify "$c1" nosuchhost; eq "--verify: no seed" 3 $?
cat >"$T/vaultauth" <<'EOF'
#!/bin/bash
# fake vault front end: totp HOST [USER] [--digits N] [--verify CODE]
v=""; while [ $# -gt 0 ]; do [ "$1" = "--verify" ] && v=$2; shift; done
if [ -z "$v" ]; then echo 123456; exit 0; fi
[ "$v" = 123456 ] && exit 0 || exit 1
EOF
chmod +x "$T/vaultauth"
MFA_AUTH="$T/vaultauth" python3 "$GET" --verify 123456 h u; eq "--verify through the vault: accepted" 0 $?
MFA_AUTH="$T/vaultauth" python3 "$GET" --verify 654321 h u; eq "--verify through the vault: refused" 1 $?


# ---- fakes --------------------------------------------------------------------------------------------------------------
cat >"$T/fakessh" <<'EOF'
#!/bin/bash
# fake ssh: [-t] [opts] host [cmd...];  with "sudo" as the command it behaves like sudo with a password and a code
while [[ $1 == -* ]]; do case $1 in -o|-l|-p) shift ;; esac; shift; done
host=${1#*@}; shift
want() { MFA_NO_VAULT=1 MFA_TOKENS="$FAKE_TOKENS" python3 "$FAKE_GET" "$host" ${FAKE_USER:-} ; }
if [ "$1" = sudo ]; then
  shift; n=0
  while [ $n -lt 3 ]; do
    printf '[sudo] password for chris: '; read -r -s pw; echo
    if [ "$pw" != "$FAKE_PW" ]; then echo "Sorry, try again."; n=$((n+1)); continue; fi
    if [ -n "${FAKE_CODE:-1}" ]; then printf 'Verification code: '; read -r code; echo; [ "$code" = "$(want)" ] || { echo "Sorry, try again."; n=$((n+1)); continue; }; fi
    echo "sudo-ok: $*"; exit 7
  done
  echo "sudo: 3 incorrect password attempts"; exit 1   # allowlist secret
fi
printf 'Token: '; read -r code; echo
if [ "$code" != "$(want)" ]; then echo "Permission denied, please try again."; printf 'Token: '; read -r code; echo; [ "$code" = "$(want)" ] || { echo "Permission denied (publickey,keyboard-interactive)."; exit 255; }; fi
echo "Ready!"
if [ $# -gt 0 ]; then echo "ran on $host: $*"; exit 3; fi
echo "interactive on $host"; sleep 1; exit 0
EOF
cat >"$T/faketelnet" <<'EOF'
#!/bin/bash
printf 'Username: '; read -r u; echo
printf 'Password: '; read -r -s p; echo
if [ "$u" = "$FAKE_TUSER" ] && [ "$p" = "$FAKE_TPW" ]; then echo "Welcome to $1:$2"; sleep 1; echo "logged-in-as $u"; sleep 1; exit 0; fi
echo "Invalid login"; exit 1
EOF
cat >"$T/fakeftp" <<'EOF'
#!/bin/bash
# fake ftp: only used as  ftp -n [options] HOST [PORT]  (no auto-login); the user logs in with "user LOGIN" and a Password: prompt  # allowlist secret
[ "$1" = -n ] || { echo "fakeftp: expected -n first, got: $*" >&2; exit 9; }
shift; while [[ ${1:-} == -* ]]; do shift; done
echo "Connected to $1 (port ${2:-21})."; echo "220 fake ftp ready"
while printf 'ftp> '; read -r cmd arg; do
  case $cmd in
    user) u=$arg; printf 'Password: '; read -r -s p; echo
          if [ "$u" = "$FAKE_TUSER" ] && [ "$p" = "$FAKE_TPW" ]; then echo "230 User $u logged in."; else echo "530 Login incorrect."; fi ;;
    quit|bye) echo "221 Goodbye."; exit 0 ;;
    *) echo "?Invalid command" ;;
  esac
done
EOF
chmod +x "$T/fakessh" "$T/faketelnet" "$T/fakeftp"
mkdir "$T/bin"; for n in ssh-mfa sudo-mfa telnet-netrc telnet-tickets ftp-tickets ssh-wwl ssh-box sudo-box telnet-bad; do ln -s "$here/net-login" "$T/bin/$n"; done
printf 'box   boxhost   alice   Ready!\ndefault-telnet vax.example.org\n' >"$T/aliases"
# ~/.mu-tickets: SCHEME://LOGIN:PASSWORD@HOST, login and password percent-encoded; the scheme says what the login is for  # allowlist secret
{ echo '# comment'
  echo 'telnet://nobody:nope@other.example.org'                                 # allowlist secret
  echo 'telnet://system:pa%20ss%22w0rd@vax.example.org'                         # allowlist secret
  echo 'ftp://system:pa%20ss%22w0rd@vax.example.org'                            # allowlist secret
  echo '*://system:pa%20ss%22w0rd@star.example.org'                             # allowlist secret
  echo 'sudo://chris:sudopw@boxhost'                                            # allowlist secret
  echo 'sudo://alice:alicepw@boxhost'                                           # allowlist secret
  echo 'ftp://chris:ftponly@ftponly.example.org'; } >"$T/tickets"               # allowlist secret
chmod 600 "$T/tickets"
export MFA_PLATFORM=unix
export MFA_SSH="$T/fakessh" MFA_TELNET="$T/faketelnet" MFA_TICKETS="$T/tickets" MFA_ALIASES="$T/aliases" MFA_GETCODE="$GET" MFA_QUIET=1
export FAKE_TOKENS="$T/tokens.json" FAKE_GET="$GET" MFA_NO_VAULT=1 MFA_TOKENS="$T/tokens.json" FAKE_PW=sudopw FAKE_TUSER=system FAKE_TPW='pa ss"w0rd'

# ---- ssh mode -----------------------------------------------------------------------------------------------------------
out=$(FAKE_USER=alice "$T/bin/ssh-mfa" alice@boxhost 'uptime -p' </dev/null 2>&1); rc=$?
has "ssh-mfa: command ran" "ran on boxhost: uptime -p" "$out"; eq "ssh-mfa: remote status passed on" 3 "$rc"
case "$out" in *"Token: "*) ok;; *) bad "ssh-mfa: saw the prompt" "$out";; esac
out=$(FAKE_USER=alice "$T/bin/ssh-box" -o StrictHostKeyChecking=no 'echo hi' </dev/null 2>&1); rc=$?
has "ssh-box alias: host from the aliases file" "ran on boxhost: echo hi" "$out"; eq "ssh-box: status" 3 "$rc"
out=$( (sleep 4) | FAKE_USER=alice "$T/bin/ssh-box" 2>&1 ); rc=$?
has "ssh-box interactive: reached the shell" "interactive on boxhost" "$out"; eq "ssh-box interactive: status 0" 0 "$rc"
out=$(FAKE_USER=alice "$T/bin/ssh-mfa" -l alice -p 2222 boxhost 'a b' </dev/null 2>&1); has "ssh-mfa: option with a value is not the host" "ran on boxhost: a b" "$out"
out=$(FAKE_USER=alice "$here/net-login" ssh alice@boxhost true </dev/null 2>&1); has "net-login ssh: mode as first word" "ran on boxhost: true" "$out"
out=$(FAKE_USER=wrong MFA_TRIES=1 "$T/bin/ssh-mfa" alice@boxhost true </dev/null 2>&1); rc=$?
case "$out" in *"login failed"*|*"giving up"*) ok;; *) bad "ssh-mfa: rejected code ends the login" "$out";; esac; eq "ssh-mfa: rejected exit status" 1 "$rc"
out=$("$T/bin/ssh-mfa" </dev/null 2>&1); rc=$?; eq "ssh-mfa: no host is a usage error" 2 "$rc"
out=$("$T/bin/ssh-mfa" --help </dev/null 2>&1); has "ssh-mfa --help" "ssh-mfa    HOST" "$out"

# ---- sudo mode ----------------------------------------------------------------------------------------------------------
out=$(FAKE_USER=chris "$T/bin/sudo-mfa" boxhost id -un </dev/null 2>&1); rc=$?
has "sudo-mfa: password and code answered" "sudo-ok: id -un" "$out"; eq "sudo-mfa: sudo's status passed on" 7 "$rc"
case "$out" in *sudopw*) bad "sudo-mfa: password echoed" "$out";; *) ok;; esac   # allowlist secret
out=$(FAKE_USER=chris FAKE_CODE= "$T/bin/sudo-mfa" boxhost id </dev/null 2>&1); has "sudo-mfa: password only (no code prompt)" "sudo-ok: id" "$out"
out=$(FAKE_USER=chris FAKE_PW=different "$T/bin/sudo-mfa" boxhost id </dev/null 2>&1); rc=$?
has "sudo-mfa: wrong password stops" "sudo password rejected" "$out"; eq "sudo-mfa: wrong password status" 1 "$rc"   # allowlist secret
out=$(FAKE_USER=alice FAKE_PW=alicepw "$T/bin/sudo-box" id </dev/null 2>&1); has "sudo-box: alias user picks that ticket login" "sudo-ok: id" "$out"
out=$(FAKE_USER=chris "$T/bin/sudo-mfa" nohost.example.org id </dev/null 2>&1); rc=$?
has "sudo-mfa: an unknown host has no ticket (there is no default entry)" "no entry for nohost.example.org" "$out"; eq "sudo-mfa: unknown host status" 1 "$rc"
out=$(FAKE_USER=chris "$T/bin/sudo-mfa" ftponly.example.org id </dev/null 2>&1); rc=$?
has "sudo-mfa: an ftp:// ticket is not a sudo password" "no entry for ftponly.example.org" "$out"; eq "sudo-mfa: wrong-scheme status" 1 "$rc"
out=$(MFA_TICKETS="$T/missing" "$T/bin/sudo-mfa" boxhost id </dev/null 2>&1); rc=$?; eq "sudo-mfa: no tickets file is an error" 1 "$rc"
# the old ~/.netrc is no longer read: a netrc line for the host does not answer sudo
printf 'machine boxhost login chris password sudopw\n' >"$T/oldnetrc"; chmod 600 "$T/oldnetrc"      # allowlist secret
out=$(HOME="$T/nohome" NETRC="$T/oldnetrc" MFA_TICKETS="$T/missing" FAKE_USER=chris "$T/bin/sudo-mfa" boxhost id </dev/null 2>&1); rc=$?; eq "sudo-mfa: ~/.netrc is not used any more" 1 "$rc"

# ---- sudo mode, local (no ssh) -------------------------------------------------------------------------------------------
cat >"$T/fakesudo" <<'EOF'
#!/bin/bash
# fake local sudo: password, then a code, then runs "as root"
host=$(hostname -s); me=$(id -un)
n=0
while [ $n -lt 3 ]; do
  printf '[sudo] password for %s: ' "$me"; read -r -s pw; echo
  if [ "$pw" != "$FAKE_LPW" ]; then echo "Sorry, try again."; n=$((n+1)); continue; fi
  printf 'Verification code: '; read -r code; echo
  [ "$code" = "$(MFA_NO_VAULT=1 MFA_TOKENS="$FAKE_TOKENS" python3 "$FAKE_GET" "$host" "$me")" ] || { echo "Sorry, try again."; n=$((n+1)); continue; }
  echo "local-sudo-ok: $*"; exit 4
done
echo "sudo: 3 incorrect password attempts"; exit 1   # allowlist secret
EOF
chmod +x "$T/fakesudo"
LH=$(hostname -s); LU=$(id -un)
printf '{"%s": {"%s": "%s"}}\n' "$LH" "$LU" "$SECRET" >"$T/ltokens.json"
printf 'sudo://%s:localpw@%s\n' "$LU" "$LH" >"$T/ltickets"; chmod 600 "$T/ltickets"      # allowlist secret
printf 'sudo://a:b@elsewhere\n' >"$T/ltickets3"; chmod 600 "$T/ltickets3"      # allowlist secret
ln -s "$here/net-login" "$T/bin/sudo-local"; ln -s "$here/net-login" "$T/bin/sudo-gui"
export FAKE_LPW=localpw
lenv() { MFA_SUDO="$T/fakesudo" MFA_TICKETS="$T/ltickets" MFA_TOKENS="$T/ltokens.json" FAKE_TOKENS="$T/ltokens.json" "$@"; }
out=$(lenv "$T/bin/sudo-mfa" --local id -un </dev/null 2>&1); rc=$?
has "sudo-mfa --local: password and code answered" "local-sudo-ok: id -un" "$out"; eq "sudo-mfa --local: status passed on" 4 "$rc"
out=$(lenv "$T/bin/sudo-local" systemctl status ssh </dev/null 2>&1); has "sudo-local (by name)" "local-sudo-ok: systemctl status ssh" "$out"
out=$(lenv "$T/bin/sudo-mfa" "$LH" id </dev/null 2>&1); has "sudo-mfa with this machine's own name" "local-sudo-ok: id" "$out"
out=$(lenv "$T/bin/sudo-mfa" localhost -u root id </dev/null 2>&1); has "sudo-mfa localhost, sudo options kept" "local-sudo-ok: -u root id" "$out"
out=$(MFA_LOCAL=1 lenv "$T/bin/sudo-mfa" id </dev/null 2>&1); has "sudo-mfa with MFA_LOCAL=1" "local-sudo-ok: id" "$out"
out=$( (sleep 3) | lenv "$T/bin/sudo-mfa" --local -u root 2>&1 ); has "sudo-mfa --local with only options is interactive (runs, ok)" "local-sudo-ok: -u root" "$out"
out=$(FAKE_LPW=other lenv "$T/bin/sudo-mfa" --local id </dev/null 2>&1); rc=$?
has "sudo-mfa --local: wrong password stops" "sudo password rejected" "$out"; eq "sudo-mfa --local: wrong password status" 1 "$rc"   # allowlist secret
out=$(MFA_TICKETS="$T/ltickets3" MFA_SUDO="$T/fakesudo" "$T/bin/sudo-mfa" --local id </dev/null 2>&1); rc=$?
has "sudo-mfa --local: no ticket for this machine" "no entry for $LH" "$out"; eq "sudo-mfa --local: no entry status" 1 "$rc"

# already root: no prompts, the command is simply run (fake MFA_UID=0; no tickets and no tokens needed)
cat >"$T/rootsudo" <<'EOF'
#!/bin/bash
echo "root-direct-sudo: $*"; exit 6
EOF
chmod +x "$T/rootsudo"
out=$(MFA_UID=0 MFA_TICKETS="$T/missing" "$T/bin/sudo-mfa" --local echo hello root </dev/null 2>&1); rc=$?
eq "root, local: command run directly" "hello root" "$out"; eq "root, local: status 0" 0 "$rc"
out=$(MFA_UID=0 "$T/bin/sudo-mfa" --local sh -c 'exit 3' </dev/null 2>&1); rc=$?; eq "root, local: command's status passed on" 3 "$rc"
out=$(MFA_UID=0 MFA_SUDO="$T/rootsudo" MFA_TICKETS="$T/missing" "$T/bin/sudo-mfa" --local -u bob id </dev/null 2>&1); rc=$?
has "root, local, sudo options: plain sudo, no expect" "root-direct-sudo: -u bob id" "$out"; eq "root, local, sudo options: status" 6 "$rc"
out=$(MFA_UID=0 MFA_SUDO="$T/rootsudo" MFA_TICKETS="$T/missing" "$T/bin/sudo-mfa" --local </dev/null 2>&1); has "root, local, no args: sudo -i" "root-direct-sudo: -i" "$out"
out=$(MFA_UID=0 "$T/bin/sudo-mfa" --local no-such-command-xyz </dev/null 2>&1); rc=$?; eq "root, local: missing command is an error" 127 "$rc"
out=$(MFA_UID=1000 MFA_TICKETS="$T/missing" MFA_SUDO="$T/fakesudo" "$T/bin/sudo-mfa" --local echo hi </dev/null 2>&1); rc=$?; eq "not root, local: the ticket is needed again" 1 "$rc"

# ---- sudo mode, local, on Windows (Cygwin): already admin / ssh localhost / RunAsAdminClient; the vault gives the code itself ----
cat >"$T/winssh" <<'EOF'
#!/bin/bash
# fake "ssh localhost": optionally asks for a password and a code the way sshd with PAM would
if [ -n "${WIN_PW:-}" ]; then printf 'chris@localhost password: '; read -r -s p; echo; [ "$p" = "$WIN_PW" ] || { echo "Permission denied, please try again."; exit 255; }; fi
if [ -n "${WIN_CODE:-}" ]; then printf 'Verification code: '; read -r c; echo; [ "$c" = "$WIN_CODE" ] || { echo "Permission denied (publickey)."; exit 255; }; fi
echo "elevated-ssh: $*"; exit 5
EOF
cat >"$T/winrunas" <<'EOF'
#!/bin/bash
echo "elevated-gui: $*"; exit 8
EOF
chmod +x "$T/winssh" "$T/winrunas"
sec=$(( $(date +%s) % 30 )); [ $sec -ge 25 ] && sleep $(( 32 - sec ))
CODE=$(MFA_NO_VAULT=1 MFA_TOKENS="$T/ltokens.json" python3 "$GET" "$LH" "$LU")
wenv() { MFA_PLATFORM=windows MFA_SSH="$T/winssh" MFA_RUNAS_CLIENT="$T/winrunas" MFA_NO_VAULT=1 MFA_TOKENS="$T/ltokens.json" MFA_TICKETS="$T/ltickets" "$@"; }
out=$(MFA_ADMIN_CMD=true wenv "$T/bin/sudo-mfa" --local echo "already admin" </dev/null 2>&1); rc=$?
eq "windows, admin: runs it directly (no code needed)" "already admin" "$out"; eq "windows, admin: status 0" 0 "$rc"
out=$(MFA_ADMIN_CMD=true wenv "$T/bin/sudo-mfa" --local -i "exit 4" </dev/null 2>&1); rc=$?; eq "windows, admin: leading options dropped, status passed on" 4 "$rc"
out=$(MFA_ADMIN_CMD=false wenv "$T/bin/sudo-mfa" --local -i net user </dev/null 2>&1); rc=$?
has "windows, not admin: the vault gives the code by itself, then ssh localhost" "elevated-ssh: localhost net user" "$out"; eq "windows, not admin: status of the elevated command" 5 "$rc"
out=$(MFA_ADMIN_CMD=false wenv "$T/bin/sudo-gui" notepad.exe C:/x.txt </dev/null 2>&1); rc=$?
has "windows, not admin, sudo-gui: RunAsAdminClient" "elevated-gui: notepad.exe C:/x.txt" "$out"; eq "windows gui: status" 8 "$rc"
out=$(MFA_ADMIN_CMD=false wenv "$T/bin/sudo-mfa" --gui regedit </dev/null 2>&1); has "windows, --gui flag" "elevated-gui: regedit" "$out"
out=$(MFA_ADMIN_CMD=false wenv env MFA_TOKENS="$T/tokens.json" "$T/bin/sudo-mfa" --local net user </dev/null 2>&1); rc=$?
has "windows, no seed for this machine: nothing runs, says how to make one" "mfa-seed" "$out"; eq "windows, no seed: status 1" 1 "$rc"
case "$out" in *elevated-ssh*) bad "windows, no seed: the command ran" "$out";; *) ok;; esac
out=$(MFA_ADMIN_CMD=false wenv env MFA_TOKENS="$T/tokens.json" MFA_NO_CODE=1 "$T/bin/sudo-mfa" --local net user </dev/null 2>&1); has "windows, MFA_NO_CODE=1 skips the gate" "elevated-ssh: localhost net user" "$out"
out=$(MFA_NO_CODE=1 MFA_ADMIN_CMD=false wenv "$T/bin/sudo-mfa" --local </dev/null 2>&1); has "windows, no command: plain ssh localhost (a shell)" "elevated-ssh: localhost" "$out"
out=$(MFA_NO_CODE=1 MFA_ADMIN_CMD=false wenv "$T/bin/sudo-mfa" --gui </dev/null 2>&1); rc=$?; eq "windows --gui with no command is a usage error" 2 "$rc"
out=$(MFA_ADMIN_CMD=false wenv "$T/bin/sudo-mfa" "$LH" net user </dev/null 2>&1); has "windows, this machine's own name as host" "elevated-ssh: localhost net user" "$out"
out=$(WIN_CODE="$CODE" MFA_ADMIN_CMD=false wenv "$T/bin/sudo-mfa" --local net user </dev/null 2>&1); rc=$?
has "windows: a code prompt from ssh localhost is answered from the vault" "elevated-ssh: localhost net user" "$out"; eq "windows, code prompt: status" 5 "$rc"
out=$(WIN_PW=localpw MFA_ADMIN_CMD=false wenv "$T/bin/sudo-mfa" --local net user </dev/null 2>&1); rc=$?     # allowlist secret
has "windows: a password prompt from ssh localhost is answered from ~/.mu-tickets" "elevated-ssh: localhost net user" "$out"; eq "windows, password prompt: status" 5 "$rc"   # allowlist secret
# a locked vault is told apart from a missing seed (get_mfa_code exit 4), and without a terminal nothing is asked
cat >"$T/lockedauth" <<'EOF'
#!/bin/bash
exit 4
EOF
chmod +x "$T/lockedauth"
MFA_AUTH="$T/lockedauth" MFA_NO_VAULT= MFA_TOKENS="$T/none.json" python3 "$GET" "$LH" "$LU" >/dev/null 2>&1; eq "get_mfa_code: locked vault exits 4" 4 $?
out=$(MFA_ADMIN_CMD=false wenv env MFA_NO_VAULT= MFA_AUTH="$T/lockedauth" MFA_TOKENS="$T/none.json" "$T/bin/sudo-mfa" --local net user </dev/null 2>&1); rc=$?
has "windows, locked vault, no terminal: refuses, nothing runs" "vault is locked" "$out"; eq "windows, locked vault: status 1" 1 "$rc"

# with a terminal: a missing ~/.mu-tickets entry is asked for, and once it has worked it can be saved (driven through a pty)
: >"$T/emptytickets"; chmod 600 "$T/emptytickets"
cat >"$T/drive.exp" <<'EOF'
set timeout 30
spawn $env(NL) sudo --local id
expect "not shown):"
send "localpw\r"
expect -re {Save it in}
send "y\r"
expect eof
catch wait r
puts "\nEXIT=[lindex $r 3]"
EOF
out=$(NL="$here/net-login" MFA_PLATFORM=unix MFA_SUDO="$T/fakesudo" MFA_TICKETS="$T/emptytickets" MFA_TOKENS="$T/ltokens.json" FAKE_TOKENS="$T/ltokens.json" expect "$T/drive.exp" 2>&1)
has "with a terminal: asks for the missing password" "no entry for $LH" "$out"
has "with a terminal: the sudo then works with it" "local-sudo-ok: id" "$out"
has "with a terminal: offers to save, and does" "saved in" "$out"
case $(cat "$T/emptytickets") in *"sudo://$LU:"*"@$LH"*) ok;; *) bad "saved ticket line" "$(sed -E "s#:[^:@/]*@#:<hidden>@#" "$T/emptytickets")";; esac   # allowlist secret
[[ $(stat -c %a "$T/emptytickets") =~ ^[67]00$ ]] && ok || bad "saved tickets file is private (no group/other access)"
ls "$T"/BAK/emptytickets.* >/dev/null 2>&1 && ok || bad "the old tickets file was backed up"

# ---- WSL: the distro's own sudo, Windows admin through the interop client, and WSL's own host name ------------------------------
cat >"$T/wslrunas" <<'EOF'
#!/bin/bash
echo "elevated-gui: $* (from $PWD)"; exit 9
EOF
chmod +x "$T/wslrunas"
mkdir "$T/wincwd"
printf '{"%s-wsl": {"%s": "%s"}, "%s": {"%s": "%s"}}\n' "$LH" "$LU" "$SECRET" "$LH" "$LU" "$SECRET" >"$T/wtokens.json"     # the fake sudo asks for the real hostname, net-login for HOST-wsl
printf 'sudo://%s:localpw@%s-wsl\n' "$LU" "$LH" >"$T/wtickets"; chmod 600 "$T/wtickets"      # allowlist secret
wslenv() { MFA_PLATFORM=wsl MFA_RUNAS_CLIENT="$T/wslrunas" MFA_WIN_CWD="$T/wincwd" MFA_NO_VAULT=1 MFA_TOKENS="$T/wtokens.json" MFA_TICKETS="$T/wtickets" MFA_SUDO="$T/fakesudo" MFA_SSH="$T/winssh" FAKE_TOKENS="$T/wtokens.json" "$@"; }
sec=$(( $(date +%s) % 30 )); [ $sec -ge 25 ] && sleep $(( 32 - sec ))
out=$(cd /tmp && wslenv "$T/bin/sudo-gui" notepad.exe C:/x.txt </dev/null 2>&1); rc=$?
has "wsl, sudo-gui: the Windows client runs after the vault gate" "elevated-gui: notepad.exe C:/x.txt" "$out"; eq "wsl, sudo-gui: status" 9 "$rc"
has "wsl, sudo-gui: started from a Windows directory, not the WSL one" "(from $T/wincwd)" "$out"
out=$(cd /tmp && wslenv "$T/bin/sudo-mfa" --gui regedit </dev/null 2>&1); has "wsl, --gui flag" "elevated-gui: regedit" "$out"
out=$(wslenv env MFA_TOKENS="$T/tokens.json" "$T/bin/sudo-gui" regedit </dev/null 2>&1); rc=$?
has "wsl, sudo-gui with no seed: nothing runs, says how to make one" "mfa-seed" "$out"; eq "wsl, no seed: status 1" 1 "$rc"
out=$(MFA_NO_CODE=1 wslenv "$T/bin/sudo-gui" </dev/null 2>&1); rc=$?; eq "wsl, sudo-gui with no command is a usage error" 2 "$rc"
out=$(wslenv "$T/bin/sudo-mfa" --local id </dev/null 2>&1); rc=$?
has "wsl, plain sudo-mfa --local is the distro's own sudo" "local-sudo-ok: id" "$out"; eq "wsl, own sudo: status" 4 "$rc"
out=$(wslenv "$T/bin/sudo-mfa" "${LH}-wsl" id </dev/null 2>&1); has "wsl, HOSTNAME-wsl as the host is this machine (local sudo)" "local-sudo-ok: id" "$out"
out=$(wslenv "$T/bin/sudo-mfa" "$LH" id </dev/null 2>&1)
has "wsl, the plain machine name is the Windows host: ssh, not local" "elevated-ssh: -t $LH sudo id" "$out"

# ---- remote GUI: ssh -X for Unix hosts (starting the X server), Remote Desktop for Windows hosts ---------------------------------
cat >"$T/guissh" <<'EOF'
#!/bin/bash
# fake ssh for the GUI tests: "uname -s" answers $FAKE_UNAME (nothing and status 255 when it is empty); anything else shows what it got
if [ "${*: -2}" = "uname -s" ]; then [ -n "${FAKE_UNAME:-}" ] && { echo "$FAKE_UNAME"; exit 0; }; exit 255; fi
echo "x11-ssh: $* (DISPLAY=${DISPLAY:-})"; exit 6
EOF
cat >"$T/fakexserver" <<'EOF'
#!/bin/bash
# a fake X server: listens on a unix socket for 40 s
rm -f "$FAKE_XSOCK"
exec python3 -c '
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.bind(sys.argv[1]); s.listen(5); s.settimeout(1)
end = time.time() + 40
while time.time() < end:
    try:
        s.accept()[0].close()
    except socket.timeout:
        pass
' "$FAKE_XSOCK"
EOF
cat >"$T/fakemstsc" <<'EOF'
#!/bin/bash
f=$1; command -v cygpath >/dev/null && f=$(cygpath -u "$f")
echo "mstsc ran with an rdp file:"; tr -d '\r' < "$f"
EOF
cat >"$T/fakecmdkey" <<'EOF'
#!/bin/bash
echo "cmdkey $*" >> "$FAKE_LOG"
case $1 in /list:*) [ -n "${FAKE_HAVE:-}" ] && echo "    Target: ${1#/list:}";; esac
exit 0
EOF
chmod +x "$T/guissh" "$T/fakexserver" "$T/fakemstsc" "$T/fakecmdkey"
ln -s "$here/net-login" "$T/bin/ssh-gui"
printf '{"rdphost": {"winuser": "%s"}}\n' "$SECRET" >"$T/rtokens.json"
printf 'rdp://winuser:rdppw@rdphost\n' >"$T/rtickets"; chmod 600 "$T/rtickets"      # allowlist secret
export FAKE_LOG="$T/cmdkey.log" FAKE_XSOCK="$T/Xsock"
genv() { MFA_SSH="$T/guissh" MFA_XSERVER="$T/fakexserver" MFA_XSOCKET="$T/Xsock" MFA_MSTSC="$T/fakemstsc" MFA_CMDKEY="$T/fakecmdkey" \
         MFA_X11=untrusted MFA_NO_VAULT=1 MFA_TOKENS="$T/rtokens.json" MFA_TICKETS="$T/rtickets" "$@"; }
sec=$(( $(date +%s) % 30 )); [ $sec -ge 25 ] && sleep $(( 32 - sec ))
# Windows host -> Remote Desktop.  First a dry run: what would be done, the password never shown
out=$(FAKE_UNAME=CYGWIN_NT-10.0 MFA_DRY=1 MFA_PLATFORM=windows genv "$T/bin/ssh-mfa" --gui rdphost </dev/null 2>&1); rc=$?
has "gui, windows host: Remote Desktop is chosen (uname says Cygwin)" "full address:s:rdphost" "$out"
has "gui, rdp: the stored credential is made for TERMSRV/host and the account" "/generate:TERMSRV/rdphost /user:rdphost\\winuser /pass:<hidden>" "$out"
has "gui, rdp: and removed afterwards" "/delete:TERMSRV/rdphost" "$out"
case "$out" in *rdppw*) bad "gui, rdp dry run showed the password" "$out";; *) ok;; esac
eq "gui, rdp dry run: status 0" 0 "$rc"
: >"$FAKE_LOG"
out=$(FAKE_UNAME=CYGWIN_NT-10.0 MFA_PLATFORM=windows genv "$T/bin/ssh-gui" rdphost notepad.exe </dev/null 2>&1); rc=$?
has "gui, rdp (by the name ssh-gui): mstsc gets an rdp file with the account" "username:s:rdphost\\winuser" "$out"
has "gui, rdp: a command becomes the session's shell" "alternate shell:s:notepad.exe" "$out"
has "gui, rdp: the credential was generated with the password from ~/.mu-tickets" "/generate:TERMSRV/rdphost /user:rdphost\\winuser /pass:rdppw" "$(cat "$FAKE_LOG")"      # allowlist secret
has "gui, rdp: and deleted when mstsc ended" "/delete:TERMSRV/rdphost" "$(cat "$FAKE_LOG")"
: >"$FAKE_LOG"
out=$(FAKE_HAVE=1 FAKE_UNAME=CYGWIN_NT-10.0 MFA_PLATFORM=windows genv "$T/bin/ssh-mfa" --gui rdphost </dev/null 2>&1)
case "$(cat "$FAKE_LOG")" in *generate*|*delete*) bad "gui, rdp: an existing stored credential was touched" "$(cat "$FAKE_LOG")";; *) ok;; esac
out=$(FAKE_UNAME=CYGWIN_NT-10.0 MFA_PLATFORM=windows genv env MFA_TOKENS="$T/tokens.json" "$T/bin/ssh-mfa" --gui rdphost </dev/null 2>&1); rc=$?
has "gui, rdp without a code seed: refuses, says how to make one" "mfa-seed" "$out"; eq "gui, rdp gate: status 1" 1 "$rc"
out=$(FAKE_UNAME= MFA_PLATFORM=windows genv "$T/bin/ssh-mfa" --gui nowhere.example </dev/null 2>&1); rc=$?
has "gui: a host that answers neither uname nor port 3389 is asked to be named" "--x11 or --rdp" "$out"; eq "gui, undecided: status 1" 1 "$rc"
out=$(MFA_DRY=1 MFA_PLATFORM=windows genv "$T/bin/ssh-mfa" --rdp rdphost </dev/null 2>&1); has "gui, --rdp forces Remote Desktop" "full address:s:rdphost" "$out"
# Unix host -> ssh -X; the X server is started when there is none (Windows/Cygwin), left alone when there is a DISPLAY (Linux, WSLg)
rm -f "$T/Xsock"
out=$(FAKE_UNAME=Linux DISPLAY= MFA_PLATFORM=windows genv "$T/bin/ssh-mfa" --gui boxy ls </dev/null 2>&1); rc=$?
has "gui, unix host: ssh -X" "x11-ssh: -X boxy ls" "$out"; eq "gui, x11: the remote status" 6 "$rc"
[ -S "$T/Xsock" ] && ok || bad "gui, x11 on Windows: the X server was started"
has "gui, x11 on Windows: DISPLAY is set for ssh" "(DISPLAY=:0)" "$out"
out=$(FAKE_UNAME=Linux DISPLAY=:7 MFA_PLATFORM=unix genv "$T/bin/ssh-mfa" --gui --trusted boxy xterm </dev/null 2>&1)
has "gui, --trusted: ssh -Y" "x11-ssh: -Y boxy xterm" "$out"
has "gui, x11 on a desktop: the DISPLAY there is kept" "(DISPLAY=:7)" "$out"
rm -f "$T/Xsock"
out=$(FAKE_UNAME=Linux DISPLAY=:7 MFA_PLATFORM=unix genv "$T/bin/ssh-mfa" --gui boxy </dev/null 2>&1); [ -e "$T/Xsock" ] && bad "gui, x11 with a DISPLAY: an X server was started anyway" || ok
out=$(FAKE_UNAME=Linux DISPLAY= MFA_PLATFORM=unix genv "$T/bin/ssh-mfa" --gui boxy </dev/null 2>&1); rc=$?
has "gui, x11 with no X session at all" "no X session here" "$out"; eq "gui, no X session: status 1" 1 "$rc"
out=$(FAKE_UNAME=Linux DISPLAY= MFA_PLATFORM=wsl genv "$T/bin/ssh-mfa" --x11 boxy </dev/null 2>&1); rc=$?
has "gui, WSL without WSLg: says what to do instead" "no X display in WSL" "$out"; eq "gui, wsl no display: status 1" 1 "$rc"
out=$(FAKE_UNAME=Linux DISPLAY=:0 MFA_PLATFORM=wsl genv "$T/bin/ssh-mfa" --gui boxy </dev/null 2>&1); has "gui, WSL with WSLg (a DISPLAY): ssh -X" "x11-ssh: -X boxy" "$out"
# the local X server decides: no untrusted cookie (Cygwin's XWin) means -Y, said out loud; one that can means -X
printf '#!/bin/bash\nexit 1\n' >"$T/xauth-no"; printf '#!/bin/bash\nexit 0\n' >"$T/xauth-yes"; chmod +x "$T/xauth-no" "$T/xauth-yes"
out=$(FAKE_UNAME=Linux DISPLAY=:7 MFA_PLATFORM=unix genv env MFA_X11= MFA_QUIET=0 MFA_XAUTH="$T/xauth-no" "$T/bin/ssh-mfa" --gui boxy </dev/null 2>&1)
has "gui, auto: an X server with no SECURITY extension gets -Y" "x11-ssh: -Y boxy" "$out"; has "gui, auto: and says why" "cannot restrict a remote program" "$out"
out=$(FAKE_UNAME=Linux DISPLAY=:7 MFA_PLATFORM=unix genv env MFA_X11= MFA_XAUTH="$T/xauth-yes" "$T/bin/ssh-mfa" --gui boxy </dev/null 2>&1)
has "gui, auto: an X server that can restrict gets -X" "x11-ssh: -X boxy" "$out"

# ---- telnet mode --------------------------------------------------------------------------------------------------------
out=$( (sleep 5) | "$T/bin/telnet-netrc" vax.example.org 2323 2>&1 ); has "telnet-netrc: logged in with a quoted password" "logged-in-as system" "$out"
has "telnet-netrc: port passed" "Welcome to vax.example.org:2323" "$out"
out=$( (sleep 5) | "$T/bin/telnet-netrc" 2>&1 ); has "telnet-netrc: no host uses default-telnet" "Welcome to vax.example.org:23" "$out"
out=$( (sleep 5) | "$T/bin/telnet-netrc" vax 2>&1 ); has "telnet-netrc: short name matches" "Welcome to vax:23" "$out"
out=$( (sleep 5) | "$T/bin/telnet-tickets" vax.example.org 2>&1 ); has "telnet-tickets: the same tool under its new name" "logged-in-as system" "$out"
out=$( (sleep 5) | "$T/bin/telnet-netrc" star.example.org 2>&1 ); has "telnet-netrc: a * ticket serves any scheme" "logged-in-as system" "$out"
printf 'telnet://system:wrong@vax.example.org\n' >"$T/tickets2"; chmod 600 "$T/tickets2"   # allowlist secret
out=$(MFA_TICKETS="$T/tickets2" "$T/bin/telnet-netrc" vax.example.org </dev/null 2>&1); has "telnet-netrc: bad password shows the host's answer" "Invalid login" "$out"
printf 'telnet://a:b@elsewhere\n' >"$T/tickets3"; chmod 600 "$T/tickets3"   # allowlist secret
out=$(MFA_TICKETS="$T/tickets3" "$T/bin/telnet-netrc" vax.example.org </dev/null 2>&1); rc=$?
has "telnet-netrc: no entry" "no entry for vax.example.org" "$out"; eq "telnet-netrc: no entry status" 1 "$rc"
printf 'machine vax.example.org login system password pw\n' >"$T/oldnetrc2"; chmod 600 "$T/oldnetrc2"      # allowlist secret
out=$(HOME="$T/nohome" NETRC="$T/oldnetrc2" MFA_TICKETS="$T/missing" "$T/bin/telnet-netrc" vax.example.org </dev/null 2>&1); rc=$?
has "telnet-netrc: ~/.netrc is not used any more" "no entry for vax.example.org" "$out"; eq "telnet-netrc: netrc-only status" 1 "$rc"

# ---- ftp mode (ftp-tickets): ftp -n, then "user LOGIN" and the password at ftp's own prompt ---------------------------------------
export MFA_FTP="$T/fakeftp"
out=$( (sleep 3; echo quit; sleep 1) | "$T/bin/ftp-tickets" vax.example.org 2>&1 ); has "ftp-tickets: logged in" "230 User system logged in." "$out"
has "ftp-tickets: the session goes on at the ftp> prompt" "221 Goodbye." "$out"
case "$out" in *'pa ss"w0rd'*|*'pa%20ss'*) bad "ftp-tickets: the password was shown" "$out";; *) ok;; esac   # allowlist secret
out=$( (sleep 3; echo quit; sleep 1) | "$T/bin/ftp-tickets" -i -p vax.example.org 2121 2>&1 ); has "ftp-tickets: options go to ftp, then host and port" "Connected to vax.example.org (port 2121)." "$out"
out=$( (sleep 3; echo quit; sleep 1) | "$T/bin/ftp-tickets" vax 2>&1 ); has "ftp-tickets: the short name matches" "230 User system logged in." "$out"
out=$( (sleep 3; echo quit; sleep 1) | "$T/bin/ftp-tickets" star.example.org 2>&1 ); has "ftp-tickets: a * ticket serves ftp" "230 User system logged in." "$out"
out=$( (sleep 3; echo quit; sleep 1) | MFA_TICKETS="$T/tickets2" "$T/bin/ftp-tickets" vax.example.org 2>&1 ); rc=$?
has "ftp-tickets: a telnet:// ticket is not an ftp login" "no entry for vax.example.org" "$out"; eq "ftp-tickets: wrong-scheme status" 1 "$rc"
out=$(MFA_TICKETS="$T/missing" "$T/bin/ftp-tickets" vax.example.org </dev/null 2>&1); rc=$?
has "ftp-tickets: no entry" "no entry for vax.example.org" "$out"; eq "ftp-tickets: no entry status" 1 "$rc"
out=$(HOME="$T/nohome" NETRC="$T/oldnetrc2" MFA_TICKETS="$T/missing" "$T/bin/ftp-tickets" vax.example.org </dev/null 2>&1); rc=$?; eq "ftp-tickets: ~/.netrc is not used any more" 1 "$rc"
out=$("$T/bin/ftp-tickets" </dev/null 2>&1); rc=$?; eq "ftp-tickets: no host is a usage error" 2 "$rc"
printf 'ftp://system:wrong@vax.example.org\n' >"$T/tickets4"; chmod 600 "$T/tickets4"   # allowlist secret
out=$( (sleep 3; echo quit; sleep 1) | MFA_TICKETS="$T/tickets4" "$T/bin/ftp-tickets" vax.example.org 2>&1 ); has "ftp-tickets: a refused login shows the server's answer" "530 Login incorrect." "$out"
# percent-encoded logins and passwords in the file are decoded: a login with an @ and a password with a space and a quote
printf 'ftp://sys%%40tem:pa%%20ss%%22w0rd@enc.example.org\n' >"$T/tickets5"; chmod 600 "$T/tickets5"      # allowlist secret
out=$( (sleep 3; echo quit; sleep 1) | FAKE_TUSER='sys@tem' MFA_TICKETS="$T/tickets5" "$T/bin/ftp-tickets" enc.example.org 2>&1 ); has "ftp-tickets: %XX in the login and password is decoded" "230 User sys@tem logged in." "$out"

# ---- ssh-wwl: the old standalone script is now net-login under that name (the shortcut is built in) -----------------------------
printf '{"whatwelove.org": {"whatwelo": "%s"}, "othernode.example.org": {"someone": "%s"}}\n' "$SECRET" "$SECRET" >"$T/wwltokens.json"
out=$(FAKE_USER=whatwelo FAKE_TOKENS="$T/wwltokens.json" MFA_TOKENS="$T/wwltokens.json" MFA_ALIASES="$T/missing" "$T/bin/ssh-wwl" 'uptime' </dev/null 2>&1); rc=$?
has "ssh-wwl: the host is whatwelove.org with no aliases file" "ran on whatwelove.org: uptime" "$out"; eq "ssh-wwl: remote status passed on" 3 "$rc"
out=$( (sleep 4) | FAKE_USER=whatwelo FAKE_TOKENS="$T/wwltokens.json" MFA_TOKENS="$T/wwltokens.json" MFA_ALIASES="$T/missing" "$T/bin/ssh-wwl" 2>&1 ); rc=$?
has "ssh-wwl: interactive, the code answered, 'Ready!' ends the wait" "interactive on whatwelove.org" "$out"; eq "ssh-wwl: interactive status 0" 0 "$rc"
printf 'wwl othernode.example.org someone Ready!\n' >"$T/aliases-wwl"
out=$(FAKE_USER=someone FAKE_TOKENS="$T/wwltokens.json" MFA_TOKENS="$T/wwltokens.json" MFA_ALIASES="$T/aliases-wwl" "$T/bin/ssh-wwl" 'true' </dev/null 2>&1)
has "ssh-wwl: a line in the aliases file wins over the built-in one" "ran on othernode.example.org: true" "$out"
out=$("$T/bin/telnet-bad" </dev/null 2>&1); rc=$?; has "unknown shortcut" 'no shortcut "bad"' "$out"; eq "unknown shortcut status" 2 "$rc"
out=$("$here/net-login" 2>&1); rc=$?; eq "net-login with no mode is a usage error" 2 "$rc"

echo "net-login tests: $pass passed, $failn failed"
[ "$failn" -eq 0 ]
