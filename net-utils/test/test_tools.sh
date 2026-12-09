#!/usr/bin/env bash
#
# test_tools.sh - tests for liblogins and the tools built on it (w2, users2, write2, and who2's terminals):
# a child on its own pseudo-terminal that this script owns is found (as the controlling terminal of a process),
# listed and written to; the message is read back from the pty master.
# Usage: bash net-utils/test/test_tools.sh
# Needs Linux or Cygwin (/proc), a C compiler and python3 (for the pty); skips itself otherwise.  Nothing is sent to a
# real terminal: every send names the test pty (write2 USER pts/N).  Nothing outside a temporary directory is touched.
#
# Exit 0 = all passed (or skipped), 1 = something failed.
set -uo pipefail

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
LIB="$here/../liblogins/lg_util.c $here/../liblogins/lg_term.c $here/../liblogins/lg_display.c $here/../liblogins/lg_notify.c"

case "$(uname -s)" in Linux|CYGWIN*) os_ok=1 ;; *) os_ok= ;; esac
if [ -z "$os_ok" ] || ! command -v "${CC:-cc}" >/dev/null || ! command -v python3 >/dev/null; then
  echo "tools tests: skipped (needs Linux or Cygwin, a C compiler and python3)"; exit 0
fi

PASS=0; FAIL=0; CUR=""
t()    { CUR="$*"; }
ok()   { PASS=$((PASS + 1)); printf '  ok    %s: %s\n' "$CUR" "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  FAIL  %s: %s\n' "$CUR" "$1"; }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

SANDBOX=$(mktemp -d)
trap 'rm -rf "$SANDBOX"' EXIT
ME=$(id -un)

t build
for tool in w2 users2 write2 who2; do
  if ! ${CC:-cc} -O2 -Wall -Wextra -Werror -o "$SANDBOX/$tool" "$here/../$tool.c" $LIB 2> "$SANDBOX/cc.log"; then
    bad "$tool does not compile"; cat "$SANDBOX/cc.log"; echo "tools tests: $PASS passed, $FAIL failed"; exit 1
  fi
done
ok "w2, users2, write2 and who2 compile with -Wall -Wextra -Werror"
if ${CC:-cc} -O2 -Wall -Wextra -Werror -I"$here/.." -o "$SANDBOX/libtest" "$here/liblogins_test.c" $LIB 2> "$SANDBOX/cc.log"; then
  check "liblogins: text safety and source lists" '"$SANDBOX/libtest" > "$SANDBOX/libtest.out" 2>&1 || { cat "$SANDBOX/libtest.out"; false; }'
else bad "liblogins_test does not compile"; cat "$SANDBOX/cc.log"; fi

t options
for tool in w2 users2 write2 who2; do
  check "$tool --version"  '"$SANDBOX/$tool" --version | grep -q "^$tool "'
  check "$tool --help"     '"$SANDBOX/$tool" --help | grep -q "^Usage: $tool"'
  check "$tool: unknown option: status 1" '"$SANDBOX/$tool" --bogus >/dev/null 2>&1; [ $? = 1 ]'
done
"$SANDBOX/write2" > /dev/null 2>&1; check "write2 without a user: status 1" '[ $? = 1 ]'
"$SANDBOX/users2" extra > /dev/null 2>&1; check "users2 with a stray argument: status 1" '[ $? = 1 ]'

# The pty: a child whose controlling terminal is its slave; the helper then runs every tool and reads the master.
cat > "$SANDBOX/ptyhelper.py" <<'PY'
import os, pty, sys, time, select, subprocess, json
D = sys.argv[1]
rd, wr = os.pipe()
pid, master = pty.fork()
if pid == 0:                       # child: its controlling terminal is the pty slave; it tells us the name
    os.write(wr, os.ttyname(0).encode()); os.close(wr)
    time.sleep(60); os._exit(0)
os.close(wr)
slave = os.read(rd, 256).decode()
time.sleep(0.3)
short = slave[len("/dev/"):]
me = os.environ["USER_UNDER_TEST"]
res = {"slave": slave, "short": short, "child": pid}
os.chmod(slave, 0o620)                                    # mesg y (some systems create ptys 0600)

def run(tool, args, stdin=None):
    return subprocess.run([os.path.join(D, tool)] + args, capture_output=True, text=True, input=stdin,
                          stdin=None if stdin is not None else subprocess.DEVNULL) if stdin is None else \
           subprocess.run([os.path.join(D, tool)] + args, capture_output=True, text=True, input=stdin)

def drain():
    data = b""
    while select.select([master], [], [], 0.3)[0]:
        try: chunk = os.read(master, 4096)
        except OSError: break
        if not chunk: break
        data += chunk
    return data.decode("utf-8", "replace")

res["who"] = run("who2", ["-S", "procs", "--terminals", "-T", "-u", "-U", me]).stdout
res["who_h"] = run("who2", ["-S", "procs", "--terminals", "-H"]).stdout
res["who_q"] = run("who2", ["-S", "procs", "--terminals", "-q"]).stdout
res["who_utmp_rc"] = run("who2", ["-S", "utmp", "--terminals", "-U", "nosuchuser_xyz"]).returncode
res["w"] = run("w2", ["-S", "procs", "--terminals", me]).stdout
res["w_s"] = run("w2", ["-S", "procs", "--terminals", "-h", "-s", "-f", me]).stdout
res["w_nobody_rc"] = run("w2", ["-S", "procs", "-h", "nosuchuser_xyz"]).returncode
res["users"] = run("users2", ["-S", "procs", "--terminals"]).stdout
res["users_u"] = run("users2", ["-S", "procs", "--terminals", "-u"]).stdout
res["users_c"] = run("users2", ["-S", "procs", "--terminals", "-c"]).stdout

r = run("write2", ["-S", "procs", me, short], stdin="hello there\nesc:\x1b[2Jend\n")
res["write_rc"] = r.returncode; res["write_err"] = r.stderr; res["got"] = drain()
r = run("write2", ["-S", "procs", me, "pts/99999"], stdin="x\n")
res["write_badtty_rc"] = r.returncode; res["write_badtty_err"] = r.stderr
r = run("write2", ["-S", "procs", "nosuchuser_xyz"], stdin="x\n")
res["write_nouser_rc"] = r.returncode; res["write_nouser_err"] = r.stderr
os.chmod(slave, 0o600)                                    # `mesg n`
r = run("write2", ["-S", "procs", me, short], stdin="refused\n")
res["write_mesgn_rc"] = r.returncode; res["write_mesgn_err"] = r.stderr; res["got_mesgn"] = drain()
res["who_mesgn"] = run("who2", ["-S", "procs", "--terminals", "-T", "-U", me]).stdout
os.chmod(slave, 0o620)
os.kill(pid, 9); os.waitpid(pid, 0)
print(json.dumps(res))
PY
USER_UNDER_TEST="$ME" python3 -I "$SANDBOX/ptyhelper.py" "$SANDBOX" > "$SANDBOX/pty.json" 2> "$SANDBOX/pty.err"
pj() { python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); v=d[sys.argv[2]]; print(v, end="")' "$SANDBOX/pty.json" "$1"; }
# root, or on Cygwin an elevated shell (Administrators + High mandatory level 0x63000 = 405504 and up)
PRIV=0
if [ "$(id -u)" = 0 ]; then PRIV=1
elif case "$(uname -s)" in CYGWIN*) true ;; *) false ;; esac && id -G | tr ' ' '\n' | grep -qx 544 \
     && id -G | tr ' ' '\n' | grep -qE '^(405504|409600|413696)$'; then PRIV=1; fi

if [ -s "$SANDBOX/pty.json" ]; then
  SHORT=$(pj short)
  t who2
  check "lists the pty, with its user, from processes alone" '[[ "$(pj who)" == *"$ME"*"$SHORT"* ]]'
  check "-T shows + for mesg y"         '[[ "$(pj who)" =~ $ME\ +\+\ $SHORT ]]'
  check "-T shows - for mesg n"         '[[ "$(pj who_mesgn)" =~ $ME\ +-\ $SHORT ]]'
  check "-u adds an idle time and the foreground process id" '[[ "$(pj who)" =~ $SHORT\ +[0-9-]+\ [0-9:]+\ +[.0-9:a-z?]+\ +[0-9]+ ]]'
  check "-H prints the headings"        '[[ "$(pj who_h)" == NAME* ]]'
  check "-q counts the logins"          '[[ "$(pj who_q)" == *"# users="* ]]'
  check "utmp alone, nobody: status 2"  '[ "$(pj who_utmp_rc)" = 2 ]'
  t w2
  check "lists the pty"                 '[[ "$(pj w)" == *"$ME"*"$SHORT"* ]]'
  check "the heading line has uptime, users and load" '[[ "$(pj w)" == *" up "*" user"*"load average:"* ]]'
  check "the column heading"            '[[ "$(pj w)" == *"USER     TTY"*"LOGIN@"*"JCPU"*"PCPU"*"WHAT"* ]]'
  check "WHAT is the foreground process (the child on the pty)" '[[ "$(pj w)" == *"$SHORT"*"ptyhelper"* ]]'
  check "-s -f -h: no FROM, LOGIN@, JCPU, PCPU, heading" '[[ "$(pj w_s)" == "USER"* ]] && [[ "$(pj w_s)" != *LOGIN@* ]] && [[ "$(pj w_s)" != *FROM* ]] && [[ "$(pj w_s)" != *"load average"* ]]'
  check "a user nobody has: status 2"   '[ "$(pj w_nobody_rc)" = 2 ]'
  t users2
  check "names the user"                '[[ " $(pj users) " == *" $ME "* ]]'
  check "-u: each user once"            '[ "$(pj users_u | tr " " "\n" | grep -cx "$ME")" = 1 ]'
  check "-c counts"                     '[ "$(pj users_c)" -ge 1 ] 2>/dev/null'
  t write2
  check "sent, status 0"                '[ "$(pj write_rc)" = 0 ]'
  check "header names the sender"       '[[ "$(pj got)" == *"Message from $ME@"* ]]'
  check "the lines arrive, ending in CR"  '[[ "$(pj got)" == *"hello there"$'"'"'\r'"'"'* ]]'
  check "ends with EOF"                 '[[ "$(pj got)" == *"EOF"* ]]'
  check "ESC is shown as ^["            '[[ "$(pj got)" == *"esc:^[[2Jend"* ]] && [[ "$(pj got)" != *$'"'"'\x1b'"'"'* ]]'
  check "a terminal the user does not have: status 1" '[ "$(pj write_badtty_rc)" = 1 ] && [[ "$(pj write_badtty_err)" == *"not a terminal of"* ]]'
  check "a user nobody is: status 1"    '[ "$(pj write_nouser_rc)" = 1 ] && [[ "$(pj write_nouser_err)" == *"not logged in"* ]]'
  if [ "$PRIV" = 0 ]; then
    check "mesg n is refused: status 1, nothing written" '[ "$(pj write_mesgn_rc)" = 1 ] && [[ "$(pj write_mesgn_err)" == *"messages disabled"* ]] && [[ "$(pj got_mesgn)" != *refused* ]]'
  else
    printf '  skip  mesg n is refused (root may write anyway)\n'
  fi
else
  bad "pty helper produced nothing"; cat "$SANDBOX/pty.err"
fi

echo
echo "tools tests: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
