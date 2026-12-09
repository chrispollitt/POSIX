#!/bin/bash
# vault-autounlock-install.sh [--host HOST] [--key NAME] [--force] [--undo [--purge]] [--profile FILE]
# RUN ON: the Windows laptop, in Cygwin.  Unlocks the auth vault on cpbee (see `auth`) by itself when you open a shell, so
# `ssh -t cpbee auth unlock` is not needed each morning:
#   - the vault passphrase is kept in ~/.config/auth-unlock/master.blob, encrypted with Windows DPAPI (CurrentUser): only
#     YOUR Windows logon can decrypt it, on THIS machine;
#   - ~/.config/auth-unlock/auto-unlock.sh decrypts it and sends it over ssh to gpg-preset-passphrase on cpbee, which hands it
#     to gpg-agent for the vault's key grips (the passphrase goes over the ssh channel on stdin, never on a command line);
#   - ~/.bash_profile runs it in the background in each interactive shell; it does nothing when the vault is already unlocked.
# Needs on cpbee: `auth init` done, `allow-preset-passphrase` in ~/.gnupg/gpg-agent.conf (added here if missing).
#   --host HOST    the vault host (default cpbee)           --key NAME   the vault's gpg key (default auth-vault)
#   --force        ask for the passphrase again             --profile F  the profile to edit (default ~/.bash_profile)
#   --undo         take the block out of ~/.bash_profile;   --undo --purge also delete ~/.config/auth-unlock
# The passphrase is asked at the prompt, checked by really unlocking the vault, and never shown.
# A copy of ~/.bash_profile goes to ~/BAK/ first (the 3 newest are kept).  Tests: test/test_dpapi_unlock.sh
set -eu
PSX=${PSX:-/cygdrive/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe}
HOSTV=cpbee; KEYNAME=auth-vault
D=$HOME/.config/auth-unlock
PROFILE=$HOME/.bash_profile
force=0; undo=0; purge=0
while [ $# -gt 0 ]; do
  case $1 in
    --host) shift; HOSTV=${1:?--host needs a name} ;;
    --key) shift; KEYNAME=${1:?--key needs a name} ;;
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
T=$(mktemp -d "${TMPDIR:-/tmp}/vault-install.XXXXXX"); trap 'rm -rf "$T"' EXIT

backup() {   # copy FILE into BAK/ next to it; keep the 3 newest
  local f=$1 b d
  [ -f "$f" ] || return 0
  b=$(basename "$f"); d=$(dirname "$f")/BAK; mkdir -p "$d"
  cp -p "$f" "$d/$b.bak-$(date +%Y%m%d-%H%M%S)"
  # shellcheck disable=SC2012
  ls -1t "$d/$b".bak-* | tail -n +4 | while IFS= read -r o; do rm -f "$o"; done
}

block() {
  cat <<EOF
# >>> vault-autounlock (vault-autounlock-install.sh, $STAMP): unlock the auth vault on $HOSTV from the Windows logon; undo: vault-autounlock-install.sh --undo
if [[ \$- == *i* ]] && [ -x "\$HOME/.config/auth-unlock/auto-unlock.sh" ]; then
  ( "\$HOME/.config/auth-unlock/auto-unlock.sh" >/dev/null 2>&1 & )
fi
# <<< vault-autounlock
EOF
}
# MODE=remove drops the marked block; MODE=insert puts the file $NEW before "# Run RC files" (or at the end)
edit_profile() {
  local mode=$1 newfile=${2:-/dev/null} out=$T/profile.new
  awk -v mode="$mode" -v newf="$newfile" '
    function emit(   l) { while ((getline l < newf) > 0) print l; close(newf); done = 1 }
    mode == "remove" && /# >>> vault-autounlock/ { skipping = 1; next }
    mode == "remove" && skipping { if (/# <<< vault-autounlock/) skipping = 0; next }
    mode == "insert" && !done && /^# Run RC files/ { emit() }
    { print }
    END { if (mode == "insert" && !done) { print ""; emit() } }
  ' "$PROFILE" >"$out"
  backup "$PROFILE"
  cat "$out" >"$PROFILE"       # keep the file's mode and owner
}

if [ $undo = 1 ]; then
  if [ -f "$PROFILE" ] && grep -q '# >>> vault-autounlock' "$PROFILE"; then
    edit_profile remove
    echo "removed the vault-autounlock block from $PROFILE"
  else
    echo "$PROFILE has no vault-autounlock block"
  fi
  if [ $purge = 1 ] && [ -d "$D" ]; then rm -rf "$D"; echo "deleted $D"; fi
  exit 0
fi

[ -x "$PSX" ] || { echo "no Windows PowerShell at $PSX (set PSX=...)" >&2; exit 1; }
SSH="ssh -o BatchMode=yes -o ConnectTimeout=8"

echo "== asking $HOSTV for the vault key's grips"
grips=$($SSH "$HOSTV" "gpg --list-secret-keys --with-keygrip --with-colons '$KEYNAME'" 2>/dev/null | awk -F: '$1=="grp"{print $10}') || true
[ -n "$grips" ] || { echo "cannot read key '$KEYNAME' on $HOSTV over ssh (is ssh to $HOSTV working without a prompt? did \`auth init\` run?)" >&2; exit 1; }
GRIPS=$(echo $grips)                                   # one line, space separated
ENC=$(printf '%s\n' "$grips" | tail -n 1)              # the encryption subkey is listed last

echo "== $HOSTV: gpg-agent must accept preset passphrases"
$SSH "$HOSTV" 'f=~/.gnupg/gpg-agent.conf; grep -qx allow-preset-passphrase "$f" 2>/dev/null || { echo allow-preset-passphrase >>"$f"; gpgconf --reload gpg-agent; echo "  added to $f"; }' \
  || { echo "cannot edit ~/.gnupg/gpg-agent.conf on $HOSTV" >&2; exit 1; }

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
{
  printf 'HOSTV=%s\n' "$HOSTV"
  printf "GRIPS='%s'\n" "$GRIPS"
  printf 'ENC=%s\n' "$ENC"
  printf 'PSX=%s\n' "$PSX"
} >"$D/settings"
cat >"$D/auto-unlock.sh" <<'EOF'
#!/bin/bash
# auto-unlock.sh [--force]: unlock the auth vault on the server with the DPAPI-stored passphrase.  Quiet; exit 0 = unlocked (or already was).
export PATH=$PATH:/usr/bin:/bin
D="$(cd "$(dirname "$0")" && pwd)"
. "$D/settings"
if [ "$1" != "--force" ]; then
  c=$(timeout 20 ssh -o BatchMode=yes -o ConnectTimeout=5 "$HOSTV" "gpg-connect-agent 'keyinfo $ENC' /bye 2>/dev/null | head -n 1" 2>/dev/null | awk '{print $7}')
  [ "$c" = "1" ] && exit 0
fi
[ -s "$D/master.blob" ] || exit 1
pass=$("$PSX" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$(cygpath -w "$D/unprotect.ps1")" \
        -BlobFile "$(cygpath -w "$D/master.blob")" 2>/dev/null | tr -d '\r')
[ -n "$pass" ] || exit 1
REMOTE='gpg-connect-agent /bye </dev/null >/dev/null 2>&1
PP="$(gpgconf --list-dirs libexecdir 2>/dev/null)/gpg-preset-passphrase"; [ -x "$PP" ] || PP=/usr/lib/gnupg/gpg-preset-passphrase
IFS= read -r P || exit 1
for g in @GRIPS@; do printf "%s\n" "$P" | "$PP" --preset "$g" || exit 1; done'
REMOTE="${REMOTE//@GRIPS@/$GRIPS}"
printf '%s\n' "$pass" | timeout 40 ssh -o BatchMode=yes -o ConnectTimeout=8 "$HOSTV" "$REMOTE" >/dev/null 2>&1
rc=$?
unset pass
exit $rc
EOF
chmod 755 "$D/auto-unlock.sh"

echo "== passphrase"
if [ -s "$D/master.blob" ] && [ $force = 0 ]; then
  echo "  already stored (--force to replace); checking that it still unlocks"
else
  IFS= read -rsp "  vault passphrase: " pass; echo
  [ -n "$pass" ] || { echo "  empty, nothing stored" >&2; exit 1; }
  printf '%s' "$pass" | "$PSX" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$(cygpath -w "$D/protect.ps1")" 2>/dev/null | tr -d '\r' >"$T/master.blob" || true
  unset pass
  [ -s "$T/master.blob" ] || { echo "  Windows would not encrypt it (is this a Windows logon session?)" >&2; exit 1; }
  [ -f "$D/master.blob" ] && cp -p "$D/master.blob" "$T/master.old"
  cp "$T/master.blob" "$D/master.blob"
fi
# really unlock, then read the vault: gpg-preset-passphrase takes any text, only a read proves the passphrase (and the grips, and ssh)
if "$D/auto-unlock.sh" --force && $SSH "$HOSTV" auth list >/dev/null 2>&1; then
  echo "  the vault is unlocked"
else
  if [ -f "$T/master.old" ]; then cp "$T/master.old" "$D/master.blob"; else rm -f "$D/master.blob"; fi
  echo "  could not unlock the vault with that passphrase (or the grips are wrong); nothing kept.  Run again." >&2
  exit 1
fi

echo "== $PROFILE"
touch "$PROFILE"
if grep -q '# >>> vault-autounlock' "$PROFILE"; then
  echo "  block already there"
else
  block >"$T/new"; edit_profile insert "$T/new"; echo "  block added"
fi
echo "== done: a new Cygwin shell unlocks the vault by itself (undo: $0 --undo)"
