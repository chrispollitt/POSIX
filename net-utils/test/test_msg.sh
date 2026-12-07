#!/usr/bin/env bash
#
# test_msg.sh - tests for msg, the stand-in for msg.exe on Windows Home (msg.c).
# Usage: bash net-utils/test/test_msg.sh
# Cygwin only (it needs the Windows WTS API); skips itself anywhere else.  It never shows a message box: every
# check either lists sessions (/L) or fails before anything is sent.
#
# Exit 0 = all passed (or skipped), 1 = something failed.
set -uo pipefail

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC="$here/../msg.c"

case "$(uname -s)" in CYGWIN*) ;; *) echo "msg tests: skipped (Cygwin only)"; exit 0 ;; esac
command -v "${CC:-cc}" >/dev/null || { echo "msg tests: skipped (no C compiler)"; exit 0; }

PASS=0; FAIL=0; CUR=""
t()    { CUR="$*"; }
ok()   { PASS=$((PASS + 1)); printf '  ok    %s: %s\n' "$CUR" "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  FAIL  %s: %s\n' "$CUR" "$1"; }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

SANDBOX=$(mktemp -d)
trap 'rm -rf "$SANDBOX"' EXIT
M="$SANDBOX/msg"
OUT="$SANDBOX/out"
m() { "$M" "$@" > "$OUT" 2>&1 < /dev/null; RC=$?; }

t build
if ${CC:-cc} -O2 -Wall -Wextra -Werror -o "$M" "$SRC" -lwtsapi32 2> "$SANDBOX/cc.log"; then ok "compiles with -Wall -Wextra -Werror"
else bad "compile failed"; cat "$SANDBOX/cc.log"; echo "msg tests: $PASS passed, $FAIL failed"; exit 1; fi

t options
m --version;       check "--version"                  '[ $RC = 0 ] && grep -q "^msg " "$OUT"'
m '/?';            check "/? shows the usage"         '[ $RC = 0 ] && grep -q "sessionname" "$OUT"'
m;                 check "no target: status 1"        '[ $RC = 1 ]'
m '*' '/TIME:x' /L; check "bad /TIME: status 1"       '[ $RC = 1 ] && grep -q "invalid /TIME" "$OUT"'

t "sessions"
m nosuchuser_xyz /L;     check "unknown user: Error [1168], status 1"   '[ $RC = 1 ] && grep -q "Error \[1168\]" "$OUT"'
m 987654 /L;             check "unknown session id: status 1"           '[ $RC = 1 ]'
m '*' /L;                check "/L * lists (or finds nobody): status 0"   '[ $RC = 0 ] || grep -q "Error \[1168\]" "$OUT"'
FIRST=$(awk 'NF >= 4 { print $1; exit }' "$OUT")
if [ -n "$FIRST" ]; then
  USERNAME_=$(awk 'NF >= 4 { print $4; exit }' "$OUT")
  NAME_=$(awk 'NF >= 4 { print $2; exit }' "$OUT")
  m "$FIRST" /L;         check "by session id"                 '[ $RC = 0 ] && grep -q "^$FIRST " "$OUT"'
  m "$NAME_" /L;         check "by session name"               '[ $RC = 0 ] && grep -q "^$FIRST " "$OUT"'
  m "$USERNAME_" /L;     check "by user name"                  '[ $RC = 0 ] && grep -q "^$FIRST " "$OUT"'
  m "SOMEDOMAIN\\$USERNAME_" /L; check "DOMAIN\\user form"      '[ $RC = 0 ] && grep -q "^$FIRST " "$OUT"'
  printf '%s\n%s\n' "$FIRST" "$USERNAME_" > "$SANDBOX/list"
  m "@$SANDBOX/list" /L; check "@file, no repeats"             '[ $RC = 0 ] && [ "$(grep -c "^$FIRST " "$OUT")" = 1 ]'
  printf '%s\nnosuchuser_xyz\n' "$FIRST" > "$SANDBOX/list2"
  m "@$SANDBOX/list2" /L; check "@file with an unknown name: status 1" '[ $RC = 1 ]'
  m "$FIRST";            check "no message and empty stdin: status 1, nothing shown" '[ $RC = 1 ] && grep -q "no message" "$OUT"'
else
  printf '  skip  no session with a user here: by-id, by-name, @file and no-message checks\n'
fi

echo
echo "msg tests: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
