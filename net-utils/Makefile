# net-utils: install the tools where the system finds them.
#
#   make                 what is here and where it would go
#   sudo make install    the command-line tools          -> $(PREFIX)/bin           (any machine)
#   sudo make install-cpbee   the cpbee router parts      (run on cpbee, after `make install`), from ../cmpi-router
#        $(PREFIX)/sbin/upnp-sync-cmrouter     passes UPnP mappings on to the upstream router
#        $(TRAFFIC_DIR)/router.py, router.html the /router web page (the traffic service is restarted)
#      setup-router.sh is not copied: it runs from the repo (~/cmpi-router is a symlink to ../cmpi-router), and
#      `sudo ./bin/setup-router.sh upnp` there installs miniupnpd, the systemd units and the firewall rules itself.
#   make wall2           build wall2 (C; wall that works where utmp is gone and logind knows no tty for ssh sessions)
#   make wall2 && sudo make install-wall2   install it set-group-ID tty (so users can write to each other's terminals) + man page
#   make msg && make install-msg   (Cygwin) build and install msg, a stand-in for the msg.exe that Windows Home lacks;
#                        skipped if this Windows has its own msg.exe (FORCE=1 to install it anyway)
#   make whox && make install-whox   build and install whox (C; who for X11/Wayland sessions) + man page
#   make check           syntax of everything, and the tests that need nothing but a shell (wall2's, msg's and whox's too, where there is a C compiler)
#   make diff            repo against the installed copies (what `install` would change)
#   sudo make uninstall  remove what `install` and `install-cpbee` put in place (not setup-router.sh's own work)
#
# Variables: PREFIX (/usr/local), DESTDIR (staging root, for packaging or a dry run), TRAFFIC_DIR (/opt/trafficgraph),
#            CC, CFLAGS (wall2), WALL2_GROUP (tty if the system has that group; empty = install wall2 plain mode 755, as on Cygwin), MANDIR ($(PREFIX)/share/man).

PREFIX      ?= /usr/local
DESTDIR     ?=
TRAFFIC_DIR ?= /opt/trafficgraph

TOOLS     := monthly-digest auth auth-askpass auth-canary auth-ftp auth-telnet get_mfa_code.py git-credential-auth identity lan-port mfa-seed net-login netrc-retire qr-show traceroute-plus.sh
# net-login does ssh/sudo/telnet/ftp logins by the name it is called by; these symlinks to it are installed beside it, in $(PREFIX)/bin
# (/usr/local/bin), never in ~/bin: a copy there would shadow them.  ssh-wwl is "ssh-mfa" to the webhost (built-in shortcut).
# Add more (sudo-cpbee, ...) with:  make install MFA_LINKS="ssh-mfa sudo-mfa telnet-netrc ssh-wwl sudo-cpbee"
MFA_LINKS ?= ssh-mfa ssh-gui sudo-mfa telnet-netrc telnet-tickets ftp-tickets ssh-wwl sudo-gui
# lan-port is also installed under this name (wan-port: the same script for wan0, picked by the name it is called by).
PORT_LINKS ?= wan-port
CPR       := ../cmpi-router
INSTALL   := install
CC          ?= cc
CFLAGS      ?= -O2 -Wall -Wextra
WALL2_GROUP ?= $(if $(shell getent group tty 2>/dev/null),tty)
MANDIR      ?= $(PREFIX)/share/man

.PHONY: all help install uninstall install-tools install-cpbee uninstall-cpbee install-wall2 uninstall-wall2 install-msg uninstall-msg install-whox uninstall-whox clean check diff

all help:
	@echo "tools     -> $(DESTDIR)$(PREFIX)/bin:  $(TOOLS)"
	@echo "cpbee     -> $(DESTDIR)$(PREFIX)/sbin/upnp-sync-cmrouter, $(DESTDIR)$(TRAFFIC_DIR)/router.{py,html}"
	@echo "wall2     -> make wall2 && sudo make install-wall2   ($(DESTDIR)$(PREFIX)/bin/wall2, setgid $(WALL2_GROUP), and its man page)"
	@echo "msg       -> (Cygwin, Windows Home) make msg && make install-msg   (a stand-in for the msg.exe that Home lacks)"
	@echo "whox      -> make whox && make install-whox   ($(DESTDIR)$(PREFIX)/bin/whox and its man page: who for X11/Wayland sessions)"
	@echo "make install | install-cpbee | install-wall2 | install-msg | install-whox | check | diff | uninstall      (see the top of this Makefile)"

install: install-tools

install-tools:
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin
	$(INSTALL) -m 755 $(TOOLS) $(DESTDIR)$(PREFIX)/bin/
	cd $(DESTDIR)$(PREFIX)/bin && for l in $(MFA_LINKS); do ln -sf net-login $$l; done
	cd $(DESTDIR)$(PREFIX)/bin && for l in $(PORT_LINKS); do ln -sf lan-port $$l; done

wall2: wall2.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ wall2.c

# build first (make wall2), then install with sudo: a build under sudo would leave a root-owned wall2 here
install-wall2: wall2
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANDIR)/man1
	$(INSTALL) $(if $(WALL2_GROUP),-m 2755 -g $(WALL2_GROUP),-m 755) wall2 $(DESTDIR)$(PREFIX)/bin/
	$(INSTALL) -m 644 wall2.1 $(DESTDIR)$(MANDIR)/man1/

uninstall-wall2:
	rm -f $(DESTDIR)$(PREFIX)/bin/wall2 $(DESTDIR)$(MANDIR)/man1/wall2.1

# msg: Cygwin only (the Windows WTS API); leaves a Windows that has its own msg.exe alone unless FORCE=1
msg: msg.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ msg.c -lwtsapi32

install-msg: msg
	@if [ -z "$(FORCE)" ] && [ -e "$$(cygpath -S 2>/dev/null)/msg.exe" ]; then \
	  echo "this Windows has its own msg.exe; not installing the stand-in (FORCE=1 to install it anyway)"; \
	else \
	  $(INSTALL) -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANDIR)/man1 && \
	  $(INSTALL) -m 755 msg $(DESTDIR)$(PREFIX)/bin/ && \
	  $(INSTALL) -m 644 msg.1 $(DESTDIR)$(MANDIR)/man1/ && echo "installed msg"; \
	fi

uninstall-msg:
	rm -f $(DESTDIR)$(PREFIX)/bin/msg $(DESTDIR)$(PREFIX)/bin/msg.exe $(DESTDIR)$(MANDIR)/man1/msg.1

whox: whox.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ whox.c

install-whox: whox
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANDIR)/man1
	$(INSTALL) -m 755 whox $(DESTDIR)$(PREFIX)/bin/
	$(INSTALL) -m 644 whox.1 $(DESTDIR)$(MANDIR)/man1/

uninstall-whox:
	rm -f $(DESTDIR)$(PREFIX)/bin/whox $(DESTDIR)$(PREFIX)/bin/whox.exe $(DESTDIR)$(MANDIR)/man1/whox.1

clean:
	rm -f wall2 wall2.exe msg msg.exe whox whox.exe

install-cpbee:
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/sbin
	$(INSTALL) -m 755 $(CPR)/bin/upnp-sync-cmrouter $(DESTDIR)$(PREFIX)/sbin/
	@if [ -d $(DESTDIR)$(TRAFFIC_DIR) ] || [ -n "$(DESTDIR)" ]; then \
	  $(INSTALL) -d $(DESTDIR)$(TRAFFIC_DIR) && \
	  $(INSTALL) -m 644 $(CPR)/traffic/router.py $(CPR)/traffic/router.html $(DESTDIR)$(TRAFFIC_DIR)/ && \
	  if [ -z "$(DESTDIR)" ] && systemctl is-enabled trafficgraph >/dev/null 2>&1; then systemctl restart trafficgraph && echo "trafficgraph restarted"; fi; \
	else echo "$(TRAFFIC_DIR) not found: traffic graphs are not installed here, the /router page files were skipped"; fi

uninstall: uninstall-cpbee uninstall-wall2 uninstall-msg uninstall-whox
	cd $(DESTDIR)$(PREFIX)/bin && rm -f $(TOOLS) $(MFA_LINKS) $(PORT_LINKS)

uninstall-cpbee:
	rm -f $(DESTDIR)$(PREFIX)/sbin/upnp-sync-cmrouter

check:
	@for f in auth-askpass auth-canary auth-ftp auth-telnet git-credential-auth lan-port mfa-seed traceroute-plus.sh test/test_lan_port.sh test/test_net_login.sh $(CPR)/bin/setup-router.sh $(CPR)/bin/upnp-sync-cmrouter; do bash -n $$f || exit 1; done
	@python3 -c "import ast,sys; [ast.parse(open(f).read(), f) for f in sys.argv[1:]]" $(CPR)/traffic/router.py monthly-digest auth identity get_mfa_code.py netrc-retire qr-show
	@bash test/test_lan_port.sh | tail -1
	@bash test/test_net_login.sh | tail -3
	@python3 test/test_qr.py </dev/null 2>&1 | tail -3
	@python3 -W ignore test/test_netrc_retire.py 2>&1 | tail -3
	@bash test/test_wall2.sh | tail -3
	@bash test/test_msg.sh | tail -3
	@bash test/test_whox.sh | tail -3

diff:
	@for f in $(TOOLS); do diff -q $$f $(DESTDIR)$(PREFIX)/bin/$$f 2>&1 | sed 's/^/tools: /'; done; true
	@diff -q $(CPR)/bin/upnp-sync-cmrouter $(DESTDIR)$(PREFIX)/sbin/upnp-sync-cmrouter 2>&1 | sed 's/^/sbin: /'; true
	@for f in router.py router.html; do diff -q $(CPR)/traffic/$$f $(DESTDIR)$(TRAFFIC_DIR)/$$f 2>&1 | sed 's/^/page: /'; done; true
