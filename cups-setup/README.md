# cups-setup

Share a network printer from the master (cpbee) with machines that cannot reach it themselves. CUPS runs on the
master, holds the queue and the driver, and answers IPP (TCP 631) to the network you name. A phone, tablet or laptop
then adds the printer as `ipp://HOST:631/printers/NAME`: Android's built-in print service, iOS, macOS and Linux
all do that with no app and no driver of their own.

The case it was made for: the printer sits on cpbee's LAN (`lan0`, 192.168.10.0/24, behind NAT), and a phone is on
cmrouter's Wi-Fi, which is upstream of cpbee's `wan0` (192.168.1.0/24). The phone cannot see the printer, but it can
see cpbee.

| file | what |
|---|---|
| [scripts/configure-cups.sh](scripts/configure-cups.sh) | on the master: install CUPS and the driver, configure it for the network, make the shared queue, open the port (only with `--open-firewall`), check it the way a client would |
| [tests/test_cups_setup.sh](tests/test_cups_setup.sh) | the config file it writes (from a real Debian `cupsd.conf`, [fixture](tests/fixtures/cupsd.conf.debian)), its option checks and its firewall plan |

The shared shell helpers come from [`../mail-setup/lib/common.sh`](../mail-setup/lib/common.sh).

## The server

```sh
# the Okidata C3200n at 192.168.10.66, for phones on wan0's network:
sudo ./scripts/configure-cups.sh --firewall-plan --uri socket://192.168.10.66:9100 --preset oki-c3200n   # what opening the port would do
sudo ./scripts/configure-cups.sh --open-firewall --test-page \
     --uri socket://192.168.10.66:9100 --preset oki-c3200n
```

Linux with systemd and apt (Debian, Ubuntu, Raspberry Pi OS). Safe to re-run; `-h` has every option. It:

1. installs `cups`, `cups-client`, `ghostscript`, `cups-filters` and the driver packages the printer needs;
2. sets what it needs in `/etc/cups/cupsd.conf`, and nothing else:
   - **`Port 631`**: listen on every address. A `Listen` line per address would break when DHCP changes it; the
     firewall decides who is let in;
   - **`<Location />`**: only this machine and the `--allow` networks (default: the subnet of `--iface`, `wan0`)
     may print or browse; everyone else gets 403. `/admin` stays local. The `Allow` lines of `<Location />` are
     rewritten on every run; `Allow @LOCAL` (what `cupsctl --share-printers` adds) is replaced by the named networks.

   A file that changes is backed up first, in `BAK/` beside it (the 3 newest are kept);
3. restarts CUPS if the file changed, and waits for port 631;
4. makes the queue from `--uri` and the `--ppd` driver, shared, with its paper size (`--media`, Letter by default),
   and makes it the default printer if there is none;
5. the firewall, through [`net-utils/lan-port`](../net-utils/lan-port) like the other servers, for `--iface` (it
   calls it the way `wan-port` does, with `LAN_PORT_IF`): on a cmpi-router box port 631 is listed in
   `/etc/router-setup/wan0-tcp-ports` and the firewall reloaded once, and there it is open to private source addresses
   only (or what `/etc/router-setup/wan0-from` says). **This is an exposure change** (it lets that network talk to
   CUPS), so it is off unless you say `--open-firewall`; `--firewall-plan` shows it;
6. asks CUPS for `http://ADDRESS:631/printers/NAME` from this machine's own address on `--iface`, which goes through
   the same access rule a client meets, and prints the URL to give out.

`--print-config cupsd.conf FILE` prints what step 2 would make of FILE, and `--config-only` writes just that file
(`CUPS_SETUP_ETC` for a sandbox), for CUPS installed some other way.

## On the phone

Android: Settings > Connected devices > Connection preferences > Printing > Default Print Service > ⋮ > Add printer,
and type the URL the script ends with, e.g. `ipp://192.168.1.68:631/printers/cmprinter`. The phone must be on the
network `--allow` names. iOS and macOS: add an IP printer, protocol IPP, the same host and `printers/cmprinter` as the
queue. The first page of a job takes a while to start (see the C3200n below).

The address is cpbee's DHCP address on `--iface`: reserve it on the upstream router (cmrouter), or the URL breaks the
day it changes (`Misc/Router-Actiontec-T3200M`: `cmrouter reservations`). cpbee's is already reserved.

## Drivers: when the printer speaks neither PostScript nor PCL

A printer that takes PostScript or PCL works with a generic driver. The **Okidata C3200n** does not: it accepts a
job on port 9100 and **prints nothing**, with no error on either side, because the only language it understands is
Oki's host-based **HIPERC** (the printer's own IPP answer says `printer-info: HIPERC,SDL`). CUPS therefore has to do
the rendering, with the open-source `foo2hiperc` filter from foo2zjs; Debian packages it as
`printer-driver-foo2zjs` (+ `-common`), and `foomatic-db-compressed-ppds` has the C3200 PPD. `--preset oki-c3200n`
installs those and picks `foo2zjs/Oki-C3200.ppd`. Notes from using it:

- the first page takes 15 to 30 seconds to start, because CUPS renders it on the server and streams the raster;
- the queue defaults to monochrome (`ColorMode`), Letter, tray Auto; change them with `lpoptions -p NAME -o ...`;
- the raw port 9100 works; the printer's IPP is at `/ipp` (not `/printers/...`), if you ever want
  `--uri ipp://HOST/ipp`;
- tell a driver problem from a network one: if CUPS shows the job as completed and nothing prints, the printer is
  discarding what it was sent, so look at the language before anything else.

For another printer pick its driver with `--ppd REGEX` (matched against `lpinfo -m`) and its packages with
`--packages`.

## Tests

```sh
bash tests/test_cups_setup.sh      # no root, no network, no CUPS: 46 checks
```

Installing CUPS and making the queue for real is left to a run on the box itself.
