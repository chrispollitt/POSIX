#!/bin/bash
# dpapi-askpass-install.sh [--force] [--undo [--purge]] [--profile FILE]
# RUN ON: the Windows laptop, in Cygwin.  Lets every Cygwin shell load your ssh keys without typing their passphrases:
#   - keychain keeps ONE ssh-agent for all shells; ~/.bash_profile starts/finds it (interactive shells only);
#   - the passphrase of each key (id_ed25519, id_ed25519_github) is kept in ~/.ssh/dpapi/KEY.blob, encrypted with Windows
#     DPAPI (scope CurrentUser): only YOUR Windows logon can decrypt it, on THIS machine, so a blob is useless anywhere else;
#   - ~/.ssh/dpapi/askpass.sh is the SSH_ASKPASS program: ssh-add asks it, it asks Windows to decrypt the blob.
# Safe to run again: a key that already has a blob is skipped (--force asks again); the ~/.bash_profile block is added once.
#   --undo         remove the block from ~/.bash_profile (keychain stays, and asks for the passphrases itself again)
#   --undo --purge also delete ~/.ssh/dpapi (the blobs and the helper)
# The passphrase is asked at the prompt, checked against the key, and never shown or put on a command line.
# A copy of ~/.bash_profile goes to ~/BAK/ first (the 3 newest are kept).  Tests: test/test_dpapi_unlock.sh
set -eu
PSX=${PSX:-/cygdrive/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe}
KEYS=${KEYS:-"id_ed25519 id_ed25519_github"}      # askpass.sh only answers for these two names
D=$HOME/.ssh/dpapi
PROFILE=$HOME/.bash_profile
force=0; undo=0; purge=0
while [ $# -gt 0 ]; do
  case $1 in
    --force) force=1 ;;
    --undo) undo=1 ;;
    --purge) purge=1 ;;
    --profile) shift; PROFILE=${1:?--profile needs a file} ;;
    -h|--help) sed -n '2,/^set -eu/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option: $1 (try -h)" >&2; exit 2 ;;
  esac
  shift
done
STAMP=$(date +%F)
T=$(mktemp -d "${TMPDIR:-/tmp}/dpapi-install.XXXXXX"); trap 'rm -rf "$T"' EXIT

backup() {   # copy FILE into BAK/ next to it; keep the 3 newest
  local f=$1 b d
  [ -f "$f" ] || return 0
  b=$(basename "$f"); d=$(dirname "$f")/BAK; mkdir -p "$d"
  cp -p "$f" "$d/$b.bak-$(date +%Y%m%d-%H%M%S)"
  # shellcheck disable=SC2012
  ls -1t "$d/$b".bak-* | tail -n +4 | while IFS= read -r o; do rm -f "$o"; done
}

# the plain line the block wraps, and the block (indented like the line)
plain='  eval "$(keychain --eval --quiet --agents ssh id_ed25519 id_ed25519_github)"'
askline='    eval "$(SSH_ASKPASS="$HOME/.ssh/dpapi/askpass.sh" SSH_ASKPASS_REQUIRE=force keychain --eval --quiet --agents ssh id_ed25519 id_ed25519_github)"'   # allowlist secret
region() {
  cat <<EOF
  # >>> dpapi-askpass (dpapi-askpass-install.sh, $STAMP): passphrases from Windows-logon-protected blobs; undo: dpapi-askpass-install.sh --undo
  if [ -r "\$HOME/.ssh/dpapi/askpass.sh" ]; then
$askline
  else
$(printf '%s' "$plain" | sed 's/^/  /')
  fi
  # <<< dpapi-askpass
EOF
}
full_block() {   # used when ~/.bash_profile has no keychain line at all
  cat <<EOF
# ssh-agent ($STAMP): keychain keeps ONE agent for every Cygwin shell and asks for the passphrase of
# ~/.ssh/id_ed25519 and ~/.ssh/id_ed25519_github once (interactive shells only); scripts and bash -lc just pick up that
# agent if it is running.
if [[ \$- == *i* ]] && type keychain >/dev/null 2>&1; then
$(region)
elif [[ -r ~/.keychain/\$(uname -n)-sh ]]; then
  . ~/.keychain/\$(uname -n)-sh
fi
EOF
}

# awk helper: MODE=replace-line  swaps the first line equal to $PLAIN for the file $NEW;
#             MODE=replace-region swaps the marked region for the file $NEW;
#             MODE=insert        puts the file $NEW before "# Run RC files" (or at the end).
edit_profile() {
  local mode=$1 newfile=$2 out=$T/profile.new
  awk -v mode="$mode" -v newf="$newfile" -v plain="$plain" '
    function emit(   l) { while ((getline l < newf) > 0) print l; close(newf); done = 1 }
    mode == "replace-line"   && !done && $0 == plain { emit(); next }
    mode == "replace-region" && /# >>> dpapi-askpass/ { skipping = 1; if (!done) emit(); next }
    mode == "replace-region" && skipping { if (/# <<< dpapi-askpass/) skipping = 0; next }
    mode == "insert" && !done && /^# Run RC files/ { emit(); print "" }
    { print }
    END { if (mode == "insert" && !done) { print ""; emit() } }
  ' "$PROFILE" >"$out"
  backup "$PROFILE"
  cat "$out" >"$PROFILE"       # keep the file's mode and owner
}

if [ $undo = 1 ]; then
  if [ -f "$PROFILE" ] && grep -q '# >>> dpapi-askpass' "$PROFILE"; then
    printf '%s\n' "$plain" >"$T/new"
    edit_profile replace-region "$T/new"
    echo "removed the dpapi-askpass block from $PROFILE (keychain now asks for the passphrases itself)"
  else
    echo "$PROFILE has no dpapi-askpass block"
  fi
  if [ $purge = 1 ] && [ -d "$D" ]; then rm -rf "$D"; echo "deleted $D"; fi
  exit 0
fi

command -v keychain >/dev/null || { echo "keychain is not installed: run the Cygwin setup and add the package 'keychain'" >&2; exit 1; }
[ -x "$PSX" ] || { echo "no Windows PowerShell at $PSX (set PSX=...)" >&2; exit 1; }

echo "== helper files in $D"
mkdir -p "$D"; chmod 700 "$D"
cat >"$D/protect.ps1" <<'EOF'
Add-Type -AssemblyName System.Security
$s = [Console]::In.ReadToEnd().Trim()
$b = [Text.Encoding]::UTF8.GetBytes($s)
$p = [Security.Cryptography.ProtectedData]::Protect($b, $null, 'CurrentUser')
[Console]::Out.Write([Convert]::ToBase64String($p))
EOF
cat >"$D/unprotect.ps1" <<'EOF'
param([string]$BlobFile)
Add-Type -AssemblyName System.Security
$t = (Get-Content -Raw -LiteralPath $BlobFile).Trim()
$p = [Convert]::FromBase64String($t)
$b = [Security.Cryptography.ProtectedData]::Unprotect($p, $null, 'CurrentUser')
[Console]::Out.Write([Text.Encoding]::UTF8.GetString($b))
EOF
cat >"$D/askpass.sh" <<'EOF'
#!/bin/bash
set -o pipefail
export PATH=/usr/bin:/bin:$PATH
[[ $1 =~ /\.ssh/(id_ed25519_github|id_ed25519)([^A-Za-z0-9_.-]|$) ]] || exit 1
name=${BASH_REMATCH[1]}
D="$(cd "$(dirname "$0")" && pwd)"
[ -s "$D/$name.blob" ] || exit 1
out=$("/cygdrive/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$(cygpath -w "$D/unprotect.ps1")" \
      -BlobFile "$(cygpath -w "$D/$name.blob")" 2>/dev/null | tr -d '\r') || exit 1
[ -n "$out" ] || exit 1
printf '%s\n' "$out"
EOF
chmod 755 "$D/askpass.sh"
# askpass.sh names the stock powershell path; follow PSX when it was changed (tests)
if [ "$PSX" != /cygdrive/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe ]; then
  sed -i "s|\"/cygdrive/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe\"|\"$PSX\"|" "$D/askpass.sh"
fi

echo "== passphrases"
for k in $KEYS; do
  key=$HOME/.ssh/$k
  if [ ! -f "$key" ]; then echo "  $k: no such key, skipped"; continue; fi
  if ssh-keygen -y -P '' -f "$key" >/dev/null 2>&1; then echo "  $k: has no passphrase, nothing to store"; continue; fi
  if [ -s "$D/$k.blob" ] && [ $force = 0 ]; then echo "  $k: already stored (--force to replace)"; continue; fi
  IFS= read -rsp "  passphrase for $k: " pass; echo
  [ -n "$pass" ] || { echo "  $k: empty, skipped"; continue; }
  printf '%s' "$pass" | "$PSX" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$(cygpath -w "$D/protect.ps1")" 2>/dev/null | tr -d '\r' >"$T/$k.blob" || true
  unset pass
  [ -s "$T/$k.blob" ] || { echo "  $k: Windows would not encrypt it (is this a Windows logon session?)" >&2; exit 1; }
  old=; [ -f "$D/$k.blob" ] && { old=$T/$k.old; cp -p "$D/$k.blob" "$old"; }
  cp "$T/$k.blob" "$D/$k.blob"
  # the whole chain, as keychain's ssh-add will use it (in a throwaway agent): askpass.sh -> Windows -> passphrase -> the key loads
  # (timeout: with a wrong passphrase some ssh-add builds retry or wait instead of failing)
  if timeout 30 ssh-agent bash -c 'SSH_ASKPASS=$1 SSH_ASKPASS_REQUIRE=force ssh-add "$2" </dev/null' _ "$D/askpass.sh" "$key" >/dev/null 2>&1; then
    echo "  $k: stored and checked"
  else
    if [ -n "$old" ]; then cp "$old" "$D/$k.blob"; else rm -f "$D/$k.blob"; fi
    echo "  $k: that passphrase does not open the key; nothing stored.  Run again." >&2
    exit 1
  fi
done

echo "== $PROFILE"
touch "$PROFILE"
if grep -q '# >>> dpapi-askpass' "$PROFILE"; then
  echo "  block already there"
elif grep -qxF "$plain" "$PROFILE"; then
  region >"$T/new"; edit_profile replace-line "$T/new"; echo "  block added around the existing keychain line"
else
  full_block >"$T/new"; edit_profile insert "$T/new"; echo "  keychain block added"
fi
echo "== done: open a new Cygwin shell; ssh-add -l should list the keys (undo: $0 --undo)"
