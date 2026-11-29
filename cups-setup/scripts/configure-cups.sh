#!/usr/bin/env bash
#
# configure-cups.sh
#
# Share a network printer from this box (the master, cpbee) with the machines that cannot reach it
# themselves: CUPS runs here, holds the print queue and the driver, and answers IPP (631) to the
# network you name - e.g. a phone on cmrouter's Wi-Fi, which sees cpbee's wan0 address but not the
# printer behind it on lan0.  Android's built-in print service, iOS, macOS and Linux then add it
# as ipp://HOST:631/printers/NAME with no app and no driver of their own.  The script:
#
#   1. installs cups (and the driver packages the printer needs: --preset, --packages);
#   2. sets what it needs in /etc/cups/cupsd.conf - and nothing else:
#        Port 631      listen on every address (the firewall, 5., decides who is let in;
#                      a Listen line per address would break when DHCP changes it)
#        <Location />  only this machine and the --allow networks may print or browse; /admin
#                      stays local.  The Allow lines of <Location /> are rewritten on every run.
#      (a file that changes is backed up first: BAK/ beside it, the 3 newest kept);
#   3. restarts cups if the file changed, and waits for port 631;
#   4. makes the queue NAME from --uri and the --ppd driver, shared, with its paper size, and makes
#      it the default printer if there is none yet.  Existing queue of that name: set up again;
#   5. the firewall, only with --open-firewall (by default it says what is needed): TCP 631 on the
#      interface that faces the network (--iface, default wan0), through ../../net-utils/lan-port
#      called as wan-port does (LAN_PORT_IF) - on a cmpi-router box listed in
#      /etc/router-setup/wan0-tcp-ports, the firewall reloaded once, the port checked.  There it is
#      open to private addresses only (or what /etc/router-setup/wan0-from says).
#      THIS IS AN EXPOSURE CHANGE: it lets that network talk to CUPS.  --firewall-plan shows it.
#
# Ends by asking CUPS for the queue the way a client would (from this machine's address on --iface),
# and printing the URL to give a phone.  Re-runnable.  Linux with systemd (Debian, Ubuntu, Raspberry Pi OS).
#
# Printers: a printer that speaks PostScript or PCL works with a generic driver.  Some "network"
# printers only take their maker's own host-based format and silently throw away anything else
# (the Okidata C3200n: it accepts the job on port 9100 and prints nothing); those need their
# open-source driver - see the README.  --preset oki-c3200n does it for that one.
#
# Usage:
#   sudo ./configure-cups.sh --uri URI (--ppd REGEX | --preset NAME) [options]
#
# Options:
#   --uri URI            where the printer is: socket://192.168.10.66:9100 (raw port), ipp://HOST/ipp, lpd://HOST/queue
#   --ppd REGEX          the driver: the first line of `lpinfo -m` that matches REGEX (its first word is the PPD id)
#   --preset NAME        oki-c3200n: the foo2hiperc driver packages and its --ppd (an explicit --ppd wins)
#   --packages "A B"     more packages to install before looking for the driver
#   --printer NAME       the queue's name (default: cmprinter)
#   --description TXT    its description (default: the name)
#   --media NAME         paper size (default: na_letter_8.5x11in; a4 for most of the world)
#   --allow CIDR         a network that may use it, besides this machine (repeatable; default: the subnet of --iface)
#   --iface IF           the interface the clients come in on (default: wan0)
#   --open-firewall      open TCP 631 as described in 5. above
#   --test-page          print a short text page when done (uses paper)
#   --config-only        just write cupsd.conf (into $CUPS_SETUP_ETC, /etc/cups): no package, no service,
#                        no queue, no firewall
#   --firewall-plan      print what step 5 would do and exit - no root, nothing changed
#   --print-config cupsd.conf FILE
#                        print FILE (a cupsd.conf) as step 2 would leave it and exit - no root, nothing changed
#   -h | --help          show this header
#
set -euo pipefail

# set -e stops at the first failing command - say where, never silently; -E: inside functions too
set -E
trap 'rc=$?; printf "ERROR: configure-cups.sh stopped at line %s (exit %s): %s\n" "$LINENO" "$rc" "$BASH_COMMAND" >&2' ERR

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
# the shared helpers (log/warn/die/step/pkg_install/cidr_check, OS + SUDO, lan_port) are mail-setup's
. "$here/../../mail-setup/lib/common.sh"
# tests set CUPS_SETUP_SUDO= (empty) so nothing ever escalates
[ "${CUPS_SETUP_SUDO+set}" = set ] && SUDO="$CUPS_SETUP_SUDO"

ETC="${CUPS_SETUP_ETC:-/etc/cups}"
UNIT="${CUPS_SETUP_UNIT:-cups}"
IFACE="${CUPS_SETUP_IFACE:-wan0}"
PORT=631

URI=""; PPD_RE=""; PRESET=""; EXTRA_PKGS=""
PRINTER="cmprinter"; DESCRIPTION=""; MEDIA="na_letter_8.5x11in"
ALLOW=()
OPEN_FW=0; TEST_PAGE=0; CONFIG_ONLY=0
MODE=install       # install | print-config | firewall-plan
PRINT_FROM=""

while [ $# -gt 0 ]; do
  case "$1" in
    --uri)           URI="${2:?}"; shift 2 ;;
    --ppd)           PPD_RE="${2:?}"; shift 2 ;;
    --preset)        PRESET="${2:?}"; shift 2 ;;
    --packages)      EXTRA_PKGS="${2:?}"; shift 2 ;;
    --printer)       PRINTER="${2:?}"; shift 2 ;;
    --description)   DESCRIPTION="${2:?}"; shift 2 ;;
    --media)         MEDIA="${2:?}"; shift 2 ;;
    --allow)         ALLOW+=("${2:?}"); shift 2 ;;
    --iface)         IFACE="${2:?}"; shift 2 ;;
    --open-firewall) OPEN_FW=1; shift ;;
    --test-page)     TEST_PAGE=1; shift ;;
    --config-only)   CONFIG_ONLY=1; shift ;;
    --firewall-plan) MODE=firewall-plan; shift ;;
    --print-config)  MODE=print-config
                     [ "${2:?}" = cupsd.conf ] || { echo "--print-config: only cupsd.conf" >&2; exit 2; }
                     PRINT_FROM="${3:?--print-config cupsd.conf FILE: which cupsd.conf to start from}"; shift 3 ;;
    -h|--help)       usage "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

# ---- the options ----------------------------------------------------------------------------------------
case "$PRESET" in
  '') ;;
  oki-c3200n)
    # Oki's own "HIPERC" host-based format, which is all the C3200n understands: foo2hiperc (in foo2zjs) makes it
    EXTRA_PKGS="printer-driver-foo2zjs printer-driver-foo2zjs-common foomatic-db-compressed-ppds${EXTRA_PKGS:+ $EXTRA_PKGS}"
    [ -n "$PPD_RE" ] || PPD_RE='foo2zjs/Oki-C3200\.ppd' ;;
  *) die "--preset: '$PRESET' is not one I know (oki-c3200n)" ;;
esac
case "$PRINTER" in *[!A-Za-z0-9_-]*|'') die "--printer: '$PRINTER' is not a queue name (letters, digits, - and _)" ;; esac
[ -n "$DESCRIPTION" ] || DESCRIPTION="$PRINTER"
case "$DESCRIPTION" in *[\"\'\\]*|*$'\n'*) die "--description: no quotes, backslashes or newlines" ;; esac
case "$MEDIA" in *[!A-Za-z0-9_.-]*|'') die "--media: '$MEDIA' is not a media name (na_letter_8.5x11in, iso_a4_210x297mm)" ;; esac
case "$IFACE" in *[!A-Za-z0-9_.-]*|'') die "--iface: '$IFACE' is not an interface name" ;; esac
case "$EXTRA_PKGS" in *[!A-Za-z0-9.+_\ -]*) die "--packages: package names only" ;; esac
if [ -n "$URI" ]; then
  case "$URI" in
    socket://?*|ipp://?*|ipps://?*|lpd://?*|http://?*|https://?*) ;;
    *) die "--uri: '$URI' is not a device URI (socket://HOST:9100, ipp://HOST/ipp, lpd://HOST/queue ...)" ;;
  esac
  case "$URI" in *[[:space:]\'\"\\]*) die "--uri: no spaces or quotes" ;; esac
fi
case "$PPD_RE" in *$'\n'*) die "--ppd: one line" ;; esac

lan_subnet() {
  [ -n "${CUPS_SETUP_LAN_CIDR:-}" ] && { echo "$CUPS_SETUP_LAN_CIDR"; return 0; }
  ip -4 -o addr show dev "$IFACE" 2>/dev/null | awk '{print $4; exit}' | grep .
}
if [ "${#ALLOW[@]}" = 0 ]; then
  net=$(lan_subnet || true)
  if [ -n "$net" ]; then ALLOW=("$net")
  elif [ "$MODE" = firewall-plan ]; then ALLOW=()
  else die "no IPv4 on $IFACE - name the network with --allow CIDR (and --iface)"; fi
fi
for i in "${!ALLOW[@]}"; do
  ALLOW[$i]=$(cidr_check "${ALLOW[$i]}") || die "--allow: '${ALLOW[$i]}' is not an IPv4 CIDR"
  case "${ALLOW[$i]}" in 0.0.0.0/*) die "--allow ${ALLOW[$i]} would let everyone print - name the network" ;; esac
done

# --------------------------------------------------------------------------
# cupsd.conf
# --------------------------------------------------------------------------
# make_cupsd_conf FILE -> FILE as we leave it, on stdout.  Only two things are ours: the Port line (every
# `Listen ...:631` and `Port 631` goes, one `Port 631` comes where the first stood) and the Allow lines of
# <Location /> (all go; ours come after its Order line).  Our own comment lines start "# cups-setup:" and are
# dropped and written again, so a re-run changes nothing.
make_cupsd_conf() {
  awk -v allow="localhost ${ALLOW[*]:-}" '
    function port_line() {
      print "# cups-setup: every address; the firewall decides who is let in"
      print "Port 631"
      done_port = 1
    }
    function allow_lines(   n, a, i) {
      print "  # cups-setup: who may print (the other networks get 403)"
      n = split(allow, a, " ")
      for (i = 1; i <= n; i++) print "  Allow " a[i]
    }
    BEGIN { inroot = 0; done_port = 0; seen_order = 0; saw_root = 0 }
    /^[ \t]*# cups-setup:/ { next }
    /^[ \t]*(Listen[ \t]+(localhost|127\.0\.0\.1|0\.0\.0\.0|\*|\[::1?\]):631|Port[ \t]+631)[ \t]*$/ { if (!done_port) port_line(); next }
    /^<Location \/>[ \t]*$/ { if (!done_port) port_line(); inroot = 1; saw_root = 1; seen_order = 0; print; next }
    inroot && /^[ \t]*Allow[ \t]/ { next }
    inroot && /^[ \t]*Order[ \t]/ { print; seen_order = 1; allow_lines(); next }
    inroot && /^<\/Location>/ { if (!seen_order) { print "  Order allow,deny"; allow_lines() } inroot = 0; print; next }
    /^<Location[ \t]/ { if (!done_port) port_line(); print; next }
    { print }
    END {
      if (!done_port) port_line()
      if (!saw_root) { print "<Location />"; print "  Order allow,deny"; allow_lines(); print "</Location>" }
    }' "$1"
}

if [ "$MODE" = print-config ]; then
  [ -r "$PRINT_FROM" ] || die "--print-config: cannot read $PRINT_FROM"
  make_cupsd_conf "$PRINT_FROM"
  exit 0
fi

# --------------------------------------------------------------------------
# the firewall: lan-port lists TCP 631 for IFACE (the list is IFACE-tcp-ports) and reloads the firewall once;
# elsewhere it plans the runtime nft rule.  fw_plan exits 0: nothing to do, 3: it would open the port, 1: it refuses.
# --------------------------------------------------------------------------
LAN_PORT_SPECS=("$PORT/tcp" "CUPS IPP: shared printer $PRINTER (cups-setup)")
fw_plan() { LAN_PORT_IF=$IFACE LAN_PORT_IIF=$IFACE lan_port plan "${LAN_PORT_SPECS[@]}"; }
fw_add()  { LAN_PORT_IF=$IFACE LAN_PORT_IIF=$IFACE lan_port add "${LAN_PORT_SPECS[@]}"; }
if [ "$MODE" = firewall-plan ]; then fw_plan || true; exit 0; fi

# --------------------------------------------------------------------------
# from here on: the real thing
# --------------------------------------------------------------------------
if [ "$CONFIG_ONLY" != 1 ]; then
  [ -n "$URI" ] || die "--uri: where is the printer? (socket://HOST:9100 ...)"
  [ -n "$PPD_RE" ] || die "--ppd REGEX (a line of 'lpinfo -m') or --preset NAME: which driver?"
  [ "$IS_LINUX" = 1 ] || die "Linux only"
  if [ "$(id -u)" != 0 ] && [ -z "$SUDO" ]; then die "run as root (no sudo found)"; fi
  [ -d /run/systemd/system ] || die "this needs systemd"
fi

# backup_keep3 FILE: BAK/ beside FILE holds copies of what we replaced; only the 3 newest stay
backup_keep3() {
  local f="$1" d b
  [ -e "$f" ] || return 0
  d=$(dirname "$f")/BAK; b=$(basename "$f")
  $SUDO mkdir -p "$d"
  $SUDO cp -p "$f" "$d/$b.bak-$(date +%Y%m%d-%H%M%S)"
  # shellcheck disable=SC2012
  ls -1t "$d/$b".bak-* 2>/dev/null | tail -n +4 | while IFS= read -r old; do $SUDO rm -f "$old"; done
}

step "CUPS for $IFACE: queue $PRINTER (allow: localhost ${ALLOW[*]})"

# 1. the packages ------------------------------------------------------------------
if [ "$CONFIG_ONLY" != 1 ]; then
  [ "$PKG" = apt ] || die "this installs with apt (Debian, Ubuntu, Raspberry Pi OS); install CUPS and the driver by hand and re-run with --config-only"
  want="cups cups-client ghostscript cups-filters${EXTRA_PKGS:+ $EXTRA_PKGS}"
  missing=""
  for p in $want; do dpkg -s "$p" >/dev/null 2>&1 || missing="$missing $p"; done
  if [ -n "$missing" ]; then
    # shellcheck disable=SC2086
    pkg_install $missing
    log "packages    : installed$missing"
  else
    log "packages    : all installed ($want)"
  fi
fi

# 2. cupsd.conf --------------------------------------------------------------------
changed=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
if [ -r "$ETC/cupsd.conf" ]; then base="$ETC/cupsd.conf"
elif $SUDO test -r "$ETC/cupsd.conf" 2>/dev/null; then $SUDO cat "$ETC/cupsd.conf" > "$tmp/base"; base="$tmp/base"
else base=/dev/null; fi
make_cupsd_conf "$base" > "$tmp/cupsd.conf"
if $SUDO cmp -s "$tmp/cupsd.conf" "$ETC/cupsd.conf" 2>/dev/null; then
  log "cupsd.conf  : unchanged"
else
  backup_keep3 "$ETC/cupsd.conf"
  $SUDO install -d -m 755 "$ETC"
  # root:lp 640 is what the package gives it
  $SUDO install -m 640 "$tmp/cupsd.conf" "$ETC/cupsd.conf"
  if getent group lp >/dev/null 2>&1; then $SUDO chgrp lp "$ETC/cupsd.conf" 2>/dev/null || true; fi
  changed=1
  log "cupsd.conf  : written"
fi
[ "$CONFIG_ONLY" = 1 ] && { log "(--config-only: the file is in $ETC; nothing else was done)"; exit 0; }

# 3. the service -------------------------------------------------------------------
$SUDO systemctl enable "$UNIT" >/dev/null 2>&1 || true
if [ "$changed" = 1 ] || ! systemctl is-active -q "$UNIT"; then
  $SUDO systemctl restart "$UNIT" || true
fi
up() { ss -ltnH 2>/dev/null | awk '{print $4}' | grep -Eq "(^|[^0-9])(0\.0\.0\.0|\*|\[::\]):$PORT\$"; }
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do up && break; sleep 1; done
if ! up; then
  warn "cupsd is not listening on every address, TCP $PORT - the last journal and error_log lines:"
  $SUDO journalctl -u "$UNIT" -n 20 --no-pager >&2 || true
  $SUDO tail -n 10 /var/log/cups/error_log >&2 2>/dev/null || true
  die "$UNIT did not come up on $PORT - the old file is in $ETC/BAK"
fi
log "service     : $UNIT listening on every address, TCP $PORT"

# 4. the queue ---------------------------------------------------------------------
ppd=$(lpinfo -m 2>/dev/null | awk -v re="$PPD_RE" '$0 ~ re { print $1; exit }')
if [ -z "$ppd" ]; then
  warn "no driver matches '$PPD_RE'; what 'lpinfo -m' has that looks like it:"
  lpinfo -m 2>/dev/null | grep -i -E "${PPD_RE%%[\\.*]*}" | head -8 >&2 || true
  die "no driver for '$PPD_RE' (--ppd REGEX against 'lpinfo -m'; a package may be missing: --packages)"
fi
# the "drivers are deprecated" warning is CUPS 2.4's about PPDs in general, every time
$SUDO lpadmin -p "$PRINTER" -E -v "$URI" -m "$ppd" -D "$DESCRIPTION" \
    -o printer-is-shared=true -o "media=$MEDIA" 2> >(grep -v 'Printer drivers are deprecated' >&2) \
  || die "lpadmin could not make the queue $PRINTER ($URI, $ppd)"
log "queue       : $PRINTER -> $URI  [$ppd]"
if lpstat -d 2>/dev/null | grep -q 'no system default'; then
  $SUDO lpadmin -d "$PRINTER" && log "default     : $PRINTER is the default printer"
fi

# 5. the firewall ------------------------------------------------------------------
rc=0; plan=$(fw_plan 2>&1) || rc=$?
if [ "$rc" = 0 ]; then
  log "firewall    : nothing to open"
elif [ "$OPEN_FW" != 1 ]; then
  warn "the firewall does not open the CUPS port yet (this is what lets $IFACE's network reach the printer):"
  warn "re-run with --open-firewall, which does this:"
  printf '%s\n' "$plan" | while IFS= read -r l; do warn "  $l"; done
else
  fw_add || die "the firewall was not opened (see above): CUPS runs, but clients on $IFACE cannot reach it yet"
fi

# 6. the check, the way a client sees it -------------------------------------------
addr=$(ip -4 -o addr show dev "$IFACE" 2>/dev/null | awk '{sub("/.*","",$4); print $4; exit}')
if [ -n "$addr" ] && command -v curl >/dev/null 2>&1; then
  code=$(curl -s -m 8 -o /dev/null -w '%{http_code}' "http://$addr:$PORT/printers/$PRINTER" || true)
  if [ "$code" = 200 ]; then log "check       : GET /printers/$PRINTER from $addr -> 200"
  else warn "GET http://$addr:$PORT/printers/$PRINTER gave '$code', not 200 - is $addr inside ${ALLOW[*]} ?"; fi
fi
if [ "$TEST_PAGE" = 1 ]; then
  printf '%s test page\n%s\nIf you can read this, printing works.\n' "$PRINTER" "$(date)" > "$tmp/test.txt"
  $SUDO lp -d "$PRINTER" -t "cups-setup test" "$tmp/test.txt" && log "test page   : sent (the first page takes a while to start)"
fi

cat <<EOF

== CUPS ==
  Give clients:   ipp://${addr:-THIS-HOST}:$PORT/printers/$PRINTER
                  Android: Settings > Connected devices > Connection preferences > Printing >
                  Default Print Service > ... > Add printer; iOS and macOS: add an IP printer, protocol IPP.
                  ${addr:+$addr comes from $IFACE's DHCP lease: reserve it on the router so the URL stays good.}
  Queue:          lpstat -t ; lpstat -W all -o $PRINTER
  Log:            journalctl -u $UNIT ; /var/log/cups/error_log (access_log: who printed)
EOF
