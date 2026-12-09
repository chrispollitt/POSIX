#!/bin/bash
# Tests for dpapi-askpass-install.sh and vault-autounlock-install.sh, with a fake HOME, a fake powershell.exe (DPAPI replaced by
# base64), a fake keychain and a fake ssh that plays cpbee's gpg-agent.  Needs ssh-keygen; touches only a temp dir.
# Run (in Cygwin or Linux):  bash net-utils/test/test_dpapi_unlock.sh
here=$(cd "$(dirname "$0")/.." && pwd)
command -v ssh-keygen >/dev/null || { echo "SKIP: ssh-keygen is not installed"; exit 0; }
command -v base64 >/dev/null || { echo "SKIP: base64 is not installed"; exit 0; }
T=$(mktemp -d "${TMPDIR:-/tmp}/dpapi-test.XXXXXX"); trap 'rm -rf "$T"' EXIT
pass=0; failn=0
ok()   { pass=$((pass+1)); }
bad()  { failn=$((failn+1)); echo "FAIL: $1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/    | /'; }
has()  { case "$3" in *"$2"*) ok ;; *) bad "$1 (wanted: $2)" "$3" ;; esac; }
hasnt(){ case "$3" in *"$2"*) bad "$1 (did not want: $2)" "$3" ;; *) ok ;; esac; }
eq()   { [ "$2" = "$3" ] && ok || bad "$1 (wanted '$2', got '$3')"; }
# cygpath turns a path into C:\... in Cygwin and is absent on Linux: the fakes cope with both
u() { if command -v cygpath >/dev/null; then cygpath -u "$1"; else printf '%s' "$1"; fi; }
if ! command -v cygpath >/dev/null; then
  mkdir -p "$T/bin"; printf '#!/bin/sh\n[ "$1" = -w ] && shift; printf "%%s\\n" "$1"\n' >"$T/bin/cygpath"; chmod +x "$T/bin/cygpath"
fi
mkdir -p "$T/bin"

# ---- fakes ---------------------------------------------------------------------------------------------------------------------
cat >"$T/bin/fakeps" <<EOF
#!/bin/bash
# fake powershell: -File protect.ps1 (stdin -> base64), -File unprotect.ps1 -BlobFile F (base64 -> text)
while [ \$# -gt 0 ]; do case \$1 in -File) f=\$2; shift ;; -BlobFile) b=\$2; shift ;; esac; shift; done
case \$(basename "\$(echo "\$f" | tr '\\\\' /)") in
  protect.ps1)   base64 -w0 2>/dev/null || base64 ;;
  unprotect.ps1) base64 -d < "\$($(command -v cygpath >/dev/null && echo 'cygpath -u "$b"' || echo 'echo "$b"'))" ;;
esac
EOF
printf '#!/bin/sh\necho keychain-fake "$@"\n' >"$T/bin/keychain"
# fake ssh = cpbee: gpg key listing, config edit, preset (stdin), keyinfo, auth list (works only with the right passphrase)
cat >"$T/bin/ssh" <<EOF
#!/bin/bash
cmd=\$*
echo "\$cmd" >>"$T/ssh.log"
case \$cmd in
  *list-secret-keys*) printf 'sec:u:255:22:AA:1::::::scESC:::+::ed25519:::0:\nfpr:::::::::F1:\ngrp:::::::::AAAA1111AAAA1111AAAA1111AAAA1111AAAA1111:\nssb:u:255:18:BB:1::::::e:::+::cv25519:::\nfpr:::::::::F2:\ngrp:::::::::BBBB2222BBBB2222BBBB2222BBBB2222BBBB2222:\n' ;;
  *allow-preset-passphrase*) exit 0 ;;
  *gpg-preset-passphrase*) IFS= read -r P; printf '%s' "\$P" >"$T/cached"; exit 0 ;;
  *keyinfo*) [ -s "$T/cached" ] && echo "S KEYINFO BBBB D - - 1 P - - -" || echo "S KEYINFO BBBB D - - - C - - -" ;;
  *"auth list"*) [ "\$(cat "$T/cached" 2>/dev/null)" = vaultpass ] || exit 4 ;;
  *) exit 1 ;;
esac
EOF
chmod +x "$T/bin/"*
export PATH="$T/bin:$PATH"
PS=$(u "$T/bin/fakeps")

new_home() {   # new_home NAME: a fake HOME with two keys (one with a passphrase, one without) and a profile
  H=$T/$1; rm -rf "$H"; mkdir -p "$H/.ssh"
  ssh-keygen -q -t ed25519 -N secretpass -f "$H/.ssh/id_ed25519" >/dev/null
  ssh-keygen -q -t ed25519 -N '' -f "$H/.ssh/id_ed25519_github" >/dev/null
  chmod 600 "$H/.ssh/id_ed25519" "$H/.ssh/id_ed25519_github"      # a temp dir may hand out 0740, which ssh refuses
  cat >"$H/.bash_profile" <<'EOF'
#!/bin/echo Must_be_sourced:
CHRIS_PROFILE_SET=1
# Run RC files
if [[ $- == *i* && $CHRIS_RC_RUN != 1 && -f ~/.bashrc ]]; then
  . ~/.bashrc
fi
EOF
}
run() { HOME=$H PSX=$PS "$@" 2>&1; }

# ---- dpapi-askpass-install.sh ---------------------------------------------------------------------------------------------------
I="$here/dpapi-askpass-install.sh"
new_home a
out=$(printf 'secretpass\n' | run bash "$I")
has "dpapi: key stored and checked" "id_ed25519: stored and checked" "$out"
has "dpapi: key without passphrase skipped" "id_ed25519_github: has no passphrase" "$out"
[ -s "$H/.ssh/dpapi/id_ed25519.blob" ] && ok || bad "dpapi: blob written"
[ -e "$H/.ssh/dpapi/id_ed25519_github.blob" ] && bad "dpapi: no blob for a key without passphrase" || ok
[ -x "$H/.ssh/dpapi/askpass.sh" ] && ok || bad "dpapi: askpass.sh executable"
prof=$(cat "$H/.bash_profile")
has "dpapi: block in profile" "# >>> dpapi-askpass" "$prof"
has "dpapi: keychain line" "keychain --eval --quiet --agents ssh id_ed25519 id_ed25519_github" "$prof"
before=${prof%%# >>> dpapi-askpass*}; after=${prof#*# <<< dpapi-askpass}
has "dpapi: block comes before Run RC files" "# Run RC files" "$after"
hasnt "dpapi: ... and not after it" "# Run RC files" "$before"
HOME=$H bash -n "$H/.bash_profile" && ok || bad "dpapi: profile is valid bash"
[ "$(ls "$H/BAK"/.bash_profile.bak-* 2>/dev/null | wc -l)" -ge 1 ] && ok || bad "dpapi: profile backed up to BAK/"
# askpass.sh answers for the key's prompt and for nothing else
a=$(HOME=$H "$H/.ssh/dpapi/askpass.sh" "Enter passphrase for \"$H/.ssh/id_ed25519\": " 2>&1)
eq "dpapi: askpass.sh gives the passphrase" secretpass "$a"
HOME=$H "$H/.ssh/dpapi/askpass.sh" "Password for root@host: " >/dev/null 2>&1 && bad "dpapi: askpass.sh refuses other prompts" || ok
# again: nothing changes
cp "$H/.bash_profile" "$T/prof1"
out=$(run bash "$I")
has "dpapi: second run keeps the blob" "already stored" "$out"
has "dpapi: second run keeps the block" "block already there" "$out"
cmp -s "$T/prof1" "$H/.bash_profile" && ok || bad "dpapi: second run leaves the profile alone"
# wrong passphrase with --force keeps the old blob
cp "$H/.ssh/dpapi/id_ed25519.blob" "$T/blob1"
out=$(printf 'wrongpass\n' | run bash "$I" --force); rc=$?
has "dpapi: wrong passphrase refused" "does not open the key" "$out"
cmp -s "$T/blob1" "$H/.ssh/dpapi/id_ed25519.blob" && ok || bad "dpapi: old blob restored after a wrong passphrase"
# undo: block gone, a plain keychain line stays, the profile still parses
out=$(run bash "$I" --undo)
prof=$(cat "$H/.bash_profile")
hasnt "dpapi: undo removes the block" "dpapi-askpass" "$prof"
has "dpapi: undo leaves the plain keychain line" 'eval "$(keychain --eval --quiet --agents ssh id_ed25519 id_ed25519_github)"' "$prof"
HOME=$H bash -n "$H/.bash_profile" && ok || bad "dpapi: profile valid after undo"
[ -d "$H/.ssh/dpapi" ] && ok || bad "dpapi: undo keeps the blobs"
run bash "$I" --undo --purge >/dev/null
[ -d "$H/.ssh/dpapi" ] && bad "dpapi: --purge deletes ~/.ssh/dpapi" || ok
# a profile that already has a plain keychain line: the block wraps that line, nothing is added twice
new_home b
cat >"$H/.bash_profile" <<'EOF'
if [[ $- == *i* ]] && type keychain >/dev/null 2>&1; then
  eval "$(keychain --eval --quiet --agents ssh id_ed25519 id_ed25519_github)"
fi
EOF
out=$(printf 'secretpass\n' | run bash "$I")
has "dpapi: wraps an existing keychain line" "block added around the existing keychain line" "$out"
[ "$(grep -c 'keychain --eval' "$H/.bash_profile")" = 2 ] && ok || bad "dpapi: two eval lines (askpass and plain fallback)" "$(cat "$H/.bash_profile")"
HOME=$H bash -n "$H/.bash_profile" && ok || bad "dpapi: wrapped profile is valid bash"

# ---- vault-autounlock-install.sh ------------------------------------------------------------------------------------------------
V="$here/vault-autounlock-install.sh"
new_home c; rm -f "$T/cached"
out=$(printf 'wrongpass\n' | run bash "$V")
has "vault: wrong passphrase refused" "could not unlock the vault" "$out"
[ -e "$H/.config/auth-unlock/master.blob" ] && bad "vault: no blob kept after a wrong passphrase" || ok
hasnt "vault: profile untouched after a failure" "vault-autounlock" "$(cat "$H/.bash_profile")"
rm -f "$T/cached"
out=$(printf 'vaultpass\n' | run bash "$V")
has "vault: unlocked" "the vault is unlocked" "$out$(cat "$T/ssh.log" 2>/dev/null)"
S=$(cat "$H/.config/auth-unlock/settings")
has "vault: settings host" "HOSTV=cpbee" "$S"
has "vault: settings grips" "GRIPS='AAAA1111AAAA1111AAAA1111AAAA1111AAAA1111 BBBB2222BBBB2222BBBB2222BBBB2222BBBB2222'" "$S"
has "vault: encryption grip is the last" "ENC=BBBB2222BBBB2222BBBB2222BBBB2222BBBB2222" "$S"
prof=$(cat "$H/.bash_profile")
has "vault: block in profile" "# >>> vault-autounlock" "$prof"
before=${prof%%# >>> vault-autounlock*}; after=${prof#*# <<< vault-autounlock}
has "vault: block comes before Run RC files" "# Run RC files" "$after"
hasnt "vault: ... and not after it" "# Run RC files" "$before"
HOME=$H bash -n "$H/.bash_profile" && ok || bad "vault: profile is valid bash"
# the helper by itself: already unlocked -> exit 0 without a preset; locked -> presets the stored passphrase
rm -f "$T/cached"
HOME=$H "$H/.config/auth-unlock/auto-unlock.sh" && [ "$(cat "$T/cached")" = vaultpass ] && ok || bad "vault: auto-unlock.sh presets the stored passphrase"
: >"$T/ssh.log"; HOME=$H "$H/.config/auth-unlock/auto-unlock.sh"
case $(cat "$T/ssh.log") in *gpg-preset-passphrase*) bad "vault: auto-unlock.sh leaves an unlocked vault alone" ;; *) ok ;; esac
# the passphrase never appears in a command line
case $(cat "$T/ssh.log") in *vaultpass*) bad "vault: passphrase on an ssh command line" ;; *) ok ;; esac
# second run and undo
cp "$H/.bash_profile" "$T/prof2"
out=$(run bash "$V"); has "vault: second run keeps the blob" "already stored" "$out"
cmp -s "$T/prof2" "$H/.bash_profile" && ok || bad "vault: second run leaves the profile alone"
run bash "$V" --undo >/dev/null
hasnt "vault: undo removes the block" "vault-autounlock" "$(cat "$H/.bash_profile")"
HOME=$H bash -n "$H/.bash_profile" && ok || bad "vault: profile valid after undo"
[ -s "$H/.config/auth-unlock/master.blob" ] && ok || bad "vault: undo keeps the blob"
run bash "$V" --undo --purge >/dev/null
[ -d "$H/.config/auth-unlock" ] && bad "vault: --purge deletes the folder" || ok

echo "dpapi/vault installers: $pass passed, $failn failed"
[ "$failn" = 0 ]
