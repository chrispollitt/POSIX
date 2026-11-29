#!/usr/bin/env bash
#
# test_cups_setup.sh - tests for cups-setup's configure-cups.sh.
#
# Only what needs no root, no network and no CUPS: the cupsd.conf it writes (printed from, and written into a
# sandbox with --config-only, using a real Debian cupsd.conf as the starting file), its option checks and its
# firewall plan through net-utils/lan-port.  Installing CUPS and making the queue are left to a run on the box itself.
#
# Exit 0 = all passed, 1 = something failed.
set -uo pipefail

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
C=$(CDPATH= cd -- "$here/.." && pwd)
CUPS="$C/scripts/configure-cups.sh"
DEBIAN="$here/fixtures/cupsd.conf.debian"

PASS=0; FAIL=0; CUR=""
t()    { CUR="$*"; }
ok()   { PASS=$((PASS + 1)); printf '  ok    %s: %s\n' "$CUR" "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  FAIL  %s: %s\n' "$CUR" "$1"; }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
has()  { grep -qF -- "$2" "$1"; }

SANDBOX=$(mktemp -d)
trap 'rm -rf "$SANDBOX"' EXIT
export CUPS_SETUP_SUDO=""
export CUPS_SETUP_IFACE=wan0
export CUPS_SETUP_LAN_CIDR=192.168.1.68/24
export LAN_PORT_DIR="$SANDBOX/no-router-setup"
OUT="$SANDBOX/out"
cups() { "$CUPS" "$@"; }
conf() { cups --print-config cupsd.conf "$@"; }

# --------------------------------------------------------------------------
t "syntax and usage"
check "bash -n configure-cups.sh" 'bash -n "$CUPS"'
check "-h prints the usage" '"$CUPS" -h | grep -q "^Usage:"'
check "the fixture is a Debian cupsd.conf (Listen localhost:631, an empty <Location />)" 'has "$DEBIAN" "Listen localhost:631" && grep -A2 -x "<Location />" "$DEBIAN" | grep -q "Order allow,deny"'

# --------------------------------------------------------------------------
t "cupsd.conf: a Debian file"
conf "$DEBIAN" > "$SANDBOX/new.conf"
N="$SANDBOX/new.conf"
check "Port 631 replaces Listen localhost:631, once" '[ "$(grep -c "^Port 631" "$N")" = 1 ] && ! grep -q "^Listen localhost:631" "$N"'
check "  at the old Listen line (before the socket Listen)" 'awk "/^Port 631/ { p = NR } /^Listen \/run\/cups\/cups.sock/ { s = NR } END { exit !(p && s && p < s) }" "$N"'
check "the socket Listen stays" 'has "$N" "Listen /run/cups/cups.sock"'
check "<Location /> allows this machine and the network (normalised from the interface address)" 'sed -n "/^<Location \/>/,/^<\/Location>/p" "$N" | grep -qx "  Allow localhost" && sed -n "/^<Location \/>/,/^<\/Location>/p" "$N" | grep -qx "  Allow 192.168.1.0/24"'
check "  after its Order line" 'sed -n "/^<Location \/>/,/^<\/Location>/p" "$N" | awk "/Order/ { o = NR } /Allow/ { if (!a) a = NR } END { exit !(o && a > o) }"'
check "/admin and its siblings get no Allow (they stay local)" '[ "$(grep -c "^  Allow" "$N")" = 2 ]'
check "nothing else changed: 6 lines differ (Listen gone; the Port comment and line, the Allow comment and two, added)" '[ "$(diff "$DEBIAN" "$N" | grep -c "^[<>]")" = 6 ]'
conf "$N" | cmp -s - "$N"
check "idempotent: its own output goes through unchanged" '[ $? = 0 ]'

t "cupsd.conf: what cupsctl and earlier runs leave"
cat > "$SANDBOX/odd.conf" <<'EOF'
LogLevel warn
Listen localhost:631
Listen 0.0.0.0:631
Port 631
Listen /run/cups/cups.sock
Browsing Yes
<Location />
  Order allow,deny
  Allow @LOCAL
  Allow 10.9.9.0/24
</Location>
<Location /admin>
  Order allow,deny
</Location>
EOF
conf "$SANDBOX/odd.conf" > "$SANDBOX/odd.out"
O="$SANDBOX/odd.out"
check "every Listen/Port 631 goes, one Port 631 comes" '[ "$(grep -c "631" "$O")" = 1 ] && has "$O" "Port 631"'
check "Allow @LOCAL and the old network are replaced" '! has "$O" "@LOCAL" && ! has "$O" "10.9.9.0" && has "$O" "Allow 192.168.1.0/24"'
check "/admin untouched" 'sed -n "/^<Location \/admin>/,/^<\/Location>/p" "$O" | grep -vq Allow'
printf 'Browsing Yes\n<Location /admin>\n  Order allow,deny\n</Location>\n' > "$SANDBOX/noroot.conf"
conf "$SANDBOX/noroot.conf" > "$SANDBOX/noroot.out"
check "no <Location /> at all: one is added, with the Allow lines" 'has "$SANDBOX/noroot.out" "<Location />" && sed -n "/^<Location \/>/,/^<\/Location>/p" "$SANDBOX/noroot.out" | grep -q "Allow 192.168.1.0/24" && has "$SANDBOX/noroot.out" "Port 631"'
conf "$SANDBOX/noroot.out" | cmp -s - "$SANDBOX/noroot.out"
check "  and that is idempotent too" '[ $? = 0 ]'
printf '<Location />\n</Location>\n' > "$SANDBOX/noorder.conf"
conf "$SANDBOX/noorder.conf" > "$SANDBOX/noorder.out"
check "<Location /> with no Order line gets one" 'sed -n "/^<Location \/>/,/^<\/Location>/p" "$SANDBOX/noorder.out" | grep -qx "  Order allow,deny"'
conf /dev/null > "$SANDBOX/empty.out"
check "an empty file becomes a working one" 'has "$SANDBOX/empty.out" "Port 631" && has "$SANDBOX/empty.out" "Allow localhost"'

t "cupsd.conf: --allow"
cups --allow 10.0.0.7/8 --allow 172.16.5.5/24 --print-config cupsd.conf "$DEBIAN" > "$SANDBOX/two.out"
check "each network, normalised, and not the interface's subnet" 'has "$SANDBOX/two.out" "Allow 10.0.0.0/8" && has "$SANDBOX/two.out" "Allow 172.16.5.0/24" && ! has "$SANDBOX/two.out" "192.168.1"'
cups --allow 0.0.0.0/0 --print-config cupsd.conf "$DEBIAN" > "$OUT" 2>&1
check "0.0.0.0/0 is refused: everyone" '[ $? = 1 ] && has "$OUT" "would let everyone print"'
cups --allow nonsense --print-config cupsd.conf "$DEBIAN" > "$OUT" 2>&1
check "a network that is not one is refused" '[ $? = 1 ] && has "$OUT" "not an IPv4 CIDR"'
CUPS_SETUP_LAN_CIDR= CUPS_SETUP_IFACE=nosuchif0 cups --print-config cupsd.conf "$DEBIAN" > "$OUT" 2>&1
check "no address on the interface and no --allow: it asks for one" '[ $? = 1 ] && has "$OUT" "no IPv4 on nosuchif0"'

# --------------------------------------------------------------------------
t "options"
cups --printer 'bad name' --print-config cupsd.conf "$DEBIAN" > "$OUT" 2>&1;      check "a queue name with a space is refused" '[ $? = 1 ] && has "$OUT" "is not a queue name"'
cups --printer 'a;b' --print-config cupsd.conf "$DEBIAN" > "$OUT" 2>&1;           check "  and one with a semicolon" '[ $? = 1 ]'
cups --uri 'file:///etc/passwd' --config-only > "$OUT" 2>&1;                      check "a device URI of another kind is refused" '[ $? = 1 ] && has "$OUT" "is not a device URI"'
cups --uri 'socket://h:9100 -o x' --config-only > "$OUT" 2>&1;                    check "  and one with a space" '[ $? = 1 ] && has "$OUT" "no spaces or quotes"'
cups --preset nosuch --config-only > "$OUT" 2>&1;                                 check "an unknown preset is refused, naming the known one" '[ $? = 1 ] && has "$OUT" "oki-c3200n"'
cups --media 'a4;rm' --config-only > "$OUT" 2>&1;                                 check "a media name is plain" '[ $? = 1 ]'
cups --description "it's" --config-only > "$OUT" 2>&1;                            check "a description has no quotes" '[ $? = 1 ]'
cups --packages 'cups; reboot' --config-only > "$OUT" 2>&1;                       check "package names are plain" '[ $? = 1 ]'
cups > "$OUT" 2>&1;                                                               check "install with no --uri: says so, before asking for root" '[ $? = 1 ] && has "$OUT" "--uri: where is the printer"'
cups --uri socket://192.168.10.66:9100 > "$OUT" 2>&1;                             check "  with a URI but no driver: says so" '[ $? = 1 ] && has "$OUT" "which driver"'
cups --bogus > "$OUT" 2>&1;                                                       check "an unknown option exits 2" '[ $? = 2 ]'
cups --print-config inn.conf x > "$OUT" 2>&1;                                     check "--print-config knows only cupsd.conf" '[ $? = 2 ]'

# --------------------------------------------------------------------------
t "--config-only into a sandbox"
E="$SANDBOX/etc-cups"; mkdir -p "$E"; cp "$DEBIAN" "$E/cupsd.conf"
CUPS_SETUP_ETC="$E" cups --config-only > "$OUT" 2>&1
check "writes the file and says so" '[ $? = 0 ] && has "$OUT" "cupsd.conf  : written" && has "$E/cupsd.conf" "Port 631"'
check "the old file is in BAK/" '[ "$(ls "$E"/BAK/cupsd.conf.bak-* | wc -l)" = 1 ] && has "$(ls "$E"/BAK/cupsd.conf.bak-* | head -1)" "Listen localhost:631"'
check "mode 640" '[ "$(stat -c %a "$E/cupsd.conf")" = 640 ]'
CUPS_SETUP_ETC="$E" cups --config-only > "$OUT" 2>&1
check "again: unchanged, no new backup" '[ $? = 0 ] && has "$OUT" "cupsd.conf  : unchanged" && [ "$(ls "$E"/BAK/cupsd.conf.bak-* | wc -l)" = 1 ]'
for n in 10.1.0.0/16 10.2.0.0/16 10.3.0.0/16 10.4.0.0/16 10.5.0.0/16; do
  CUPS_SETUP_ETC="$E" cups --allow "$n" --config-only > /dev/null 2>&1; sleep 1
done
check "only the 3 newest backups are kept" '[ "$(ls "$E"/BAK/cupsd.conf.bak-* | wc -l)" = 3 ]'
mkdir -p "$SANDBOX/etc-empty"
CUPS_SETUP_ETC="$SANDBOX/etc-empty" cups --config-only > "$OUT" 2>&1
check "no cupsd.conf yet: made from nothing" '[ $? = 0 ] && has "$SANDBOX/etc-empty/cupsd.conf" "Port 631"'

# --------------------------------------------------------------------------
t "firewall plan (no router lists: the runtime rule)"
NFT="$SANDBOX/ruleset"
cat > "$NFT" <<'EOF'
table inet filter {
	chain input {
		type filter hook input priority filter; policy drop;
		iifname "lo" accept
		ct state established,related accept
	}
}
EOF
LAN_PORT_RULESET="$NFT" cups --firewall-plan > "$OUT" 2>&1
check "drop policy, no rule: the nft rule on wan0" 'grep -qx "nft add rule inet filter input iifname \"wan0\" tcp dport 631 accept" "$OUT"'
LAN_PORT_RULESET="$NFT" cups --iface lan0 --firewall-plan > "$OUT" 2>&1
check "--iface lan0: on lan0 instead" 'grep -qx "nft add rule inet filter input iifname \"lan0\" tcp dport 631 accept" "$OUT"'
sed -i 's|ct state|tcp dport 631 accept\n\t\tct state|' "$NFT"
LAN_PORT_RULESET="$NFT" cups --firewall-plan > "$OUT" 2>&1
check "already accepted: nothing to open" 'has "$OUT" "nothing to open" && ! has "$OUT" "nft add rule"'

t "firewall plan (a cmpi-router box: the wan0 list)"
D="$SANDBOX/router-setup"; mkdir -p "$D"
printf '#!/bin/sh\n# LAN_UDP_PORTS_FILE WAN_PORTS_FILE WAN_UDP_PORTS_FILE\nexit 0\n' > "$SANDBOX/router"; chmod +x "$SANDBOX/router"
LAN_PORT_DIR="$D" LAN_PORT_ROUTER="$SANDBOX/router" LAN_PORT_RULESET="$SANDBOX/none" cups --printer cmprinter --firewall-plan > "$OUT" 2>&1
check "wan0: listed in wan0-tcp-ports, with a comment naming the queue, then the reload" 'has "$OUT" "would add '"'"'631  # CUPS IPP: shared printer cmprinter (cups-setup)'"'"' to $D/wan0-tcp-ports" && has "$OUT" "then run setup-router.sh fw"'
LAN_PORT_DIR="$D" LAN_PORT_ROUTER="$SANDBOX/router" LAN_PORT_RULESET="$SANDBOX/none" cups --iface lan0 --firewall-plan > "$OUT" 2>&1
check "--iface lan0: the lan0 list" 'has "$OUT" "to $D/lan0-tcp-ports" && ! has "$OUT" wan0'
printf '#!/bin/sh\nexit 0\n' > "$SANDBOX/router-old"; chmod +x "$SANDBOX/router-old"
LAN_PORT_DIR="$D" LAN_PORT_ROUTER="$SANDBOX/router-old" LAN_PORT_RULESET="$SANDBOX/none" cups --firewall-plan > "$OUT" 2>&1
check "a setup-router.sh without WAN lists: refused before anything changes" 'has "$OUT" "REFUSED: setup-router.sh has no WAN lists" && [ ! -e "$D/wan0-tcp-ports" ]'

echo
echo "cups-setup: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
