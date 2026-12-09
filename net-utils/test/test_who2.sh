#!/usr/bin/env bash
#
# test_who2.sh - tests for who2's graphical sessions, against fake displays: sockets in a scratch directory held by
# processes that call themselves Xvfb / weston / sshd-session, a stale socket nobody listens on, and a TCP listener
# on 127.0.0.1:6062.  (The terminals are in test_tools.sh.)
# Usage: bash net-utils/test/test_who2.sh
# Needs Linux or Cygwin (/proc), a C compiler and python3; skips itself otherwise.  No X server is needed and
# nothing outside a temporary directory is touched (liblogins reads LG_X11_DIR and LG_RUN_DIR for the scratch dirs).
#
# Exit 0 = all passed (or skipped), 1 = something failed.
set -uo pipefail

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC="$here/../who2.c $here/../liblogins/lg_util.c $here/../liblogins/lg_term.c $here/../liblogins/lg_display.c $here/../liblogins/lg_notify.c"

case "$(uname -s)" in Linux|CYGWIN*) ok_os=1 ;; *) ok_os= ;; esac
if [ -z "$ok_os" ] || ! command -v "${CC:-cc}" >/dev/null || ! command -v python3 >/dev/null; then
  echo "who2 tests: skipped (needs Linux or Cygwin, a C compiler and python3)"; exit 0
fi

PASS=0; FAIL=0; CUR=""
t()    { CUR="$*"; }
ok()   { PASS=$((PASS + 1)); printf '  ok    %s: %s\n' "$CUR" "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  FAIL  %s: %s\n' "$CUR" "$1"; }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

has_content() { [ -n "$(head -c 1 "$1" 2>/dev/null)" ]; }      # /proc files report size 0, so test -s will not do
SANDBOX=$(mktemp -d)
HOLDERS=()
cleanup() { for p in "${HOLDERS[@]:-}"; do [ -n "$p" ] && kill "$p" 2>/dev/null; done; rm -rf "$SANDBOX"; }
trap cleanup EXIT
W="$SANDBOX/who2"
OUT="$SANDBOX/out"
ME=$(id -un); UID_=$(id -u)
# only the graphical sessions: --displays leaves the real terminals out
w() { LG_X11_DIR="$SANDBOX/x11" LG_RUN_DIR="$SANDBOX/run" "$W" "$@" > "$OUT" 2>&1 < /dev/null; RC=$?; }

t build
if ${CC:-cc} -O2 -Wall -Wextra -Werror -o "$W" $SRC 2> "$SANDBOX/cc.log"; then ok "compiles with -Wall -Wextra -Werror"
else bad "compile failed"; cat "$SANDBOX/cc.log"; echo "who2 tests: $PASS passed, $FAIL failed"; exit 1; fi

t options
w --version;  check "--version"        '[ $RC = 0 ] && grep -q "^who2 " "$OUT"'
w --help;     check "--help"           '[ $RC = 0 ] && grep -q "^Usage: who2" "$OUT"'
w --bogus;    check "unknown option: status 1" '[ $RC = 1 ]'
w extra;      check "stray argument: status 1"  '[ $RC = 1 ]'
w -S nowhere; check "bad source: status 1"      '[ $RC = 1 ] && grep -q "unknown source" "$OUT"'
w --terminals --displays; check "--terminals with --displays: status 1" '[ $RC = 1 ]'
mkdir -p "$SANDBOX/x11" "$SANDBOX/run/$UID_"
w -XH;        check "nothing running: status 2, only the heading" '[ $RC = 2 ] && [ "$(wc -l < "$OUT")" = 1 ] && grep -q "^NAME" "$OUT"'

# holders: processes whose argv[0] is a server name and that keep a socket open
cat > "$SANDBOX/holder.py" <<'PY'
import os, socket, sys, time
kind, where = sys.argv[1], sys.argv[2]
if kind == "unix":
    s = socket.socket(socket.AF_UNIX); s.bind(where); s.listen(1)
elif kind == "stale":                    # a socket file nobody listens on: bind, then close (the file stays)
    s = socket.socket(socket.AF_UNIX); s.bind(where); s.close()
else:
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try: s.bind(("127.0.0.1", int(where))); s.listen(1)
    except OSError: print("busy", flush=True); sys.exit(0)
print("ready", flush=True)
time.sleep(120)
PY
NHOLD=0
start() {   # start NAME KIND WHERE [extra arg]: a holder called NAME; sets PID_ and REPLY_ ("ready" or "busy")
  local name=$1 log; shift
  NHOLD=$((NHOLD + 1)); log="$SANDBOX/holder.$NHOLD"
  ( exec -a "$name" python3 -I "$SANDBOX/holder.py" "$@" > "$log" 2>&1 ) &
  PID_=$!; HOLDERS+=("$PID_"); REPLY_=
  for _ in $(seq 1 100); do
    REPLY_=$(head -n1 "$log" 2>/dev/null); [ -n "$REPLY_" ] && break
    sleep 0.1
  done
}
start Xvfb unix "$SANDBOX/x11/X77" :77;  XPID=$PID_
start Xvfb stale "$SANDBOX/x11/X78" :78
start weston unix "$SANDBOX/run/$UID_/wayland-5"; WPID=$PID_
start sshd-session tcp 6062; FPID=$PID_; TCP_OK=1; [ "$REPLY_" = ready ] || TCP_OK=

t "x11 servers"
w -XH;        check "the live display is listed with its user and type" 'grep -E "^$ME +:77 .*\(xvfb" "$OUT" >/dev/null'
if has_content /proc/net/unix; then
  w -Xu;      check "its pid is the holder's" 'grep -E "^$ME +:77 .* $XPID \(xvfb Xvfb\)" "$OUT" >/dev/null'
  w -X;       check "a stale socket is hidden"  '! grep -q ":78" "$OUT"'
  w -Xa;      check "-a shows it, marked stale" 'grep -E ":78 .*\(stale\)" "$OUT" >/dev/null'
else
  printf '  skip  no /proc/net/unix here: stale-socket and pid-by-socket checks\n'
fi
w -X;         check "the type comes from the process name (found by its :77 argument if need be)" 'grep -E "^$ME +:77 .*\(xvfb" "$OUT" >/dev/null'

t "wayland"
w -X;         check "a compositor socket is a wayland row" 'grep -E "^$ME +wayland-5 .*\(wayland" "$OUT" >/dev/null'
if has_content /proc/net/unix; then
  w -Xu;      check "with the holder's pid and name" 'grep -E "^$ME +wayland-5 .* $WPID \(wayland weston\)" "$OUT" >/dev/null'
fi

t "ssh forwards"
if [ -n "$TCP_OK" ] && has_content /proc/net/tcp; then
  w -X;       check "a loopback listener on 6062 is a forward" 'grep -E "^$ME +:62 .*\(forward" "$OUT" >/dev/null'
else
  printf '  skip  port 6062 busy or no usable /proc/net/tcp (WSL1 and Cygwin have none): forward check\n'
fi

t "filters"
w -X -U "$ME" -q;        check "-q counts the logins" 'grep -qE "^# users=[2-9]" "$OUT"'
w -X -U nosuchuser_xyz;  check "-U with nobody: status 2" '[ $RC = 2 ]'
w --type xvfb;           check "--type xvfb: only the Xvfb row (no terminals)" 'grep -q ":77" "$OUT" && ! grep -q wayland "$OUT" && ! grep -q "pts/" "$OUT"'
w --type wayland;        check "--type wayland: only the compositor" 'grep -q wayland-5 "$OUT" && ! grep -q ":77" "$OUT"'
w -X --long --type xvfb; check "--long shows the whole command line" 'grep -q "holder.py" "$OUT"'
w --terminals;           check "--terminals leaves the graphical sessions out" '! grep -qE ":77|wayland-5" "$OUT"'

echo
echo "who2 tests: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
