#!/usr/bin/env bash
#
# test_wall2.sh - tests for wall2: build it, then send messages to a pseudo-terminal this script owns.
# Usage: bash net-utils/test/test_wall2.sh
# Needs Linux or Cygwin (/proc), a C compiler and python3 (for the pty); skips itself otherwise.  Nothing is sent to a
# real terminal: every send is pinned to the pty the test creates (wall2 -T).  Nothing outside a temporary
# directory is touched.
#
# Exit 0 = all passed (or skipped), 1 = something failed.
set -uo pipefail

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC="$here/../wall2.c"

case "$(uname -s)" in Linux|CYGWIN*) os_ok=1 ;; *) os_ok= ;; esac
if [ -z "$os_ok" ] || ! command -v "${CC:-cc}" >/dev/null || ! command -v python3 >/dev/null; then
  echo "wall2 tests: skipped (needs Linux or Cygwin, a C compiler and python3)"; exit 0
fi

PASS=0; FAIL=0; CUR=""
t()    { CUR="$*"; }
ok()   { PASS=$((PASS + 1)); printf '  ok    %s: %s\n' "$CUR" "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  FAIL  %s: %s\n' "$CUR" "$1"; }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

SANDBOX=$(mktemp -d)
trap 'rm -rf "$SANDBOX"' EXIT
W="$SANDBOX/wall2"
OUT="$SANDBOX/out"
w() { "$W" "$@" > "$OUT" 2>&1 < /dev/null; RC=$?; }                 # output in $OUT, status in $RC

t build
if ${CC:-cc} -O2 -Wall -Wextra -Werror -o "$W" "$SRC" 2> "$SANDBOX/cc.log"; then ok "compiles with -Wall -Wextra -Werror"
else bad "compile failed"; cat "$SANDBOX/cc.log"; echo "wall2 tests: $PASS passed, $FAIL failed"; exit 1; fi

t options
w --version;  check "--version"        '[ $RC = 0 ] && grep -q "^wall2 " "$OUT"'
w --help;     check "--help"           '[ $RC = 0 ] && grep -q "^Usage: wall2" "$OUT"'
w --bogus;    check "unknown option: status 1" '[ $RC = 1 ] && grep -q "Try .wall2 --help" "$OUT"'
w -t abc x;   check "bad timeout: status 1"    '[ $RC = 1 ] && grep -q "invalid timeout" "$OUT"'
w -S nowhere x; check "bad source: status 1"   '[ $RC = 1 ] && grep -q "unknown source" "$OUT"'
w -g nosuchgroup_x x; check "bad group: status 1" '[ $RC = 1 ] && grep -q "unknown group" "$OUT"'
w;            check "no message: status 1"     '[ $RC = 1 ] && grep -q "no message" "$OUT"'
w -f "$SANDBOX/missing";  check "missing file: status 1" '[ $RC = 1 ]'
w -f /dev/null x;         check "message and --file: status 1" '[ $RC = 1 ] && grep -q "not both" "$OUT"'
# root, or on Cygwin an elevated shell (Administrators + High mandatory level 0x63000 = 405504 and up)
PRIV=0
if [ "$(id -u)" = 0 ]; then PRIV=1
elif case "$(uname -s)" in CYGWIN*) true ;; *) false ;; esac && id -G | tr ' ' '\n' | grep -qx 544 \
     && id -G | tr ' ' '\n' | grep -qE '^(405504|409600|413696)$'; then PRIV=1; fi
if [ "$PRIV" = 0 ]; then w -n x; check "--nobanner is refused to an ordinary user" '[ $RC = 1 ] && grep -q "only" "$OUT"'
else w -n -q -T /dev/no-such-tty x; check "--nobanner is allowed to root / an elevated shell" '[ $RC = 2 ]'; fi

t "no terminals"
w -S utmp -u no-such-user-x -q hello;  check "nobody matched: status 2, quiet" '[ $RC = 2 ] && [ ! -s "$OUT" ]'
w -S utmp -l -u no-such-user-x;        check "--list with none: status 2"     '[ $RC = 2 ] && [ ! -s "$OUT" ]'

# A child on its own pty: wall2 -S procs finds it as the controlling terminal of a process, delivers, and the
# test reads the message back from the pty master.  Every send is pinned to that pty with -T: the user's own
# terminals must never get a test message.
ME=$(id -un)
# a group the user is not in (root on Linux; there is none called root on Cygwin)
NOGROUP=$(getent group | cut -d: -f1,3 | while IFS=: read -r n g; do
  case " $(id -G) " in *" $g "*) ;; *) echo "$n"; break ;; esac
done)
export NOGROUP
cat > "$SANDBOX/ptyhelper.py" <<'PY'
import os, pty, sys, time, select, subprocess, json
W = sys.argv[1]
rd, wr = os.pipe()
pid, master = pty.fork()
if pid == 0:                       # child: its controlling terminal is the pty slave; it tells us the name
    os.write(wr, os.ttyname(0).encode()); os.close(wr)
    time.sleep(60); os._exit(0)
os.close(wr)
slave = os.read(rd, 256).decode()
time.sleep(0.3)
me = os.environ["USER_UNDER_TEST"]
res = {"slave": slave}
os.chmod(slave, 0o620)                                    # mesg y (some systems create ptys 0600)

def run(args, **kw):
    return subprocess.run([W] + args, capture_output=True, text=True, stdin=subprocess.DEVNULL, **kw)

def drain():
    data = b""
    while select.select([master], [], [], 0.3)[0]:
        try: chunk = os.read(master, 4096)
        except OSError: break
        if not chunk: break
        data += chunk
    return data.decode("utf-8", "replace")

res["list"] = run(["-S", "procs", "-l", "-T", slave]).stdout
r = run(["-S", "procs", "-T", slave, "-v", "hello", "world"]); res["send_rc"] = r.returncode; res["send_out"] = r.stdout; res["got"] = drain()
r = run(["-S", "procs", "-T", slave, "-B", "-n", "x"]); res["nobanner_rc"] = r.returncode
r = run(["-S", "procs", "-T", slave, "-B", "-q", "esc:\x1b[2Jend\x07bell"]); res["esc_rc"] = r.returncode; res["esc"] = drain()
r = run(["-S", "procs", "-T", slave, "-x", me, "-q", "x"]); res["excl_rc"] = r.returncode
ng = os.environ.get("NOGROUP", "")
res["grp_rc"] = run(["-S", "procs", "-T", slave, "-g", ng, "-q", "x"]).returncode if ng else "skip"
r = run(["-S", "procs", "-T", slave, "-B", "-f", sys.argv[2]]); res["file_rc"] = r.returncode; res["file"] = drain()
r = subprocess.run([W, "-S", "procs", "-T", slave, "-B", "-f", "-"], input="from stdin\n", capture_output=True, text=True); res["stdin_rc"] = r.returncode; res["stdin"] = drain()
r = run(["-S", "procs", "-T", slave, "-m", "-q", "x"]); res["mesg_rc"] = r.returncode
os.chmod(slave, 0o600)                                    # `mesg n`
r = run(["-S", "procs", "-T", slave, "-m", "-q", "x"]); res["mesgn_rc"] = r.returncode
r = run(["-S", "procs", "-T", slave, "-v", "x"]); res["mesgn_plain_rc"] = r.returncode
os.chmod(slave, 0o620)
os.kill(pid, 9); os.waitpid(pid, 0)
print(json.dumps(res))
PY
printf 'line one\nline two\n' > "$SANDBOX/msg.txt"
USER_UNDER_TEST="$ME" python3 -I "$SANDBOX/ptyhelper.py" "$W" "$SANDBOX/msg.txt" > "$SANDBOX/pty.json" 2> "$SANDBOX/pty.err"
pj() { python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); v=d[sys.argv[2]]; print(v if not isinstance(v,str) else v, end="")' "$SANDBOX/pty.json" "$1"; }

if [ -s "$SANDBOX/pty.json" ]; then
  SLAVE=$(pj slave)
  t "delivery to a pty"
  check "--list shows the pty"                '[[ "$(pj list)" == *"${SLAVE#/dev/}"* ]]'
  check "message words joined, status 0"      '[ "$(pj send_rc)" = 0 ] && [[ "$(pj got)" == *"hello world"* ]]'
  check "banner names the sender and host"    '[[ "$(pj got)" == *"Broadcast message from $ME@"* ]]'
  check "bell is rung by default"             '[[ "$(pj got)" == *$'"'"'\a'"'"'* ]]'
  check "--verbose reports delivery"          '[[ "$(pj send_out)" == *"delivered"* ]]'
  check "CRLF line ends"                      '[[ "$(pj got)" == *$'"'"'\r\n'"'"'* ]]'
  t "safety"
  check "ESC and BEL in the message are shown as ^[ and ^G" '[[ "$(pj esc)" == *"esc:^[[2Jend^Gbell"* ]] && [[ "$(pj esc)" != *$'"'"'\x1b'"'"'* ]]'
  t "filters"
  check "--exclude-user leaves the user out: status 2" '[ "$(pj excl_rc)" = 2 ]'
  check "--group NAME excludes a non-member: status 2"  '[ "$(pj grp_rc)" = skip ] || [ "$(pj grp_rc)" = 2 ]'
  t "input"
  check "--file reads a file, keeps its lines" '[[ "$(pj file)" == *"line one"* && "$(pj file)" == *"line two"* ]]'
  check "--file - reads stdin"                 '[[ "$(pj stdin)" == *"from stdin"* ]]'
  t "mesg"
  check "--respect-mesg with mesg y: delivered"   '[ "$(pj mesg_rc)" = 0 ]'
  check "--respect-mesg with mesg n: left out, status 2" '[ "$(pj mesgn_rc)" = 2 ]'
else
  t "delivery to a pty"; bad "pty helper produced nothing"; cat "$SANDBOX/pty.err"
fi

echo
echo "wall2 tests: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
