# net-utils: install the tools where the system finds them.
#
#   make                 what is here and where it would go
#   sudo make install    the command-line tools          -> $(PREFIX)/bin           (any machine)
#                        and the C tools that suit this machine, when there is a C compiler (else a note, not an error):
#                        wall2 who2 w2 users2 write2 (Linux, Cygwin; built on liblogins/), msg (Cygwin only); built as the user who ran sudo
#   sudo make install-cpbee   the cpbee router parts      (run on cpbee, after `make install`), from ../cmpi-router
#        $(PREFIX)/sbin/upnp-sync-cmrouter     passes UPnP mappings on to the upstream router
#        $(TRAFFIC_DIR)/router.py, router.html the /router web page (the traffic service is restarted)
#      setup-router.sh is not copied: it runs from the repo (~/cmpi-router is a symlink to ../cmpi-router), and
#      `sudo ./bin/setup-router.sh upnp` there installs miniupnpd, the systemd units and the firewall rules itself.
#   (each C tool can also be done alone; `make install` does all of these that suit the machine)
#   make liblogins/liblogins.a   the static library behind the C tools (who is logged in: terminals and desktops)
#   make wall2 who2 w2 users2 write2   the C tools: wall, who (+ X11/Wayland sessions), w, users, write, for systems where
#                        utmp is gone and logind knows no tty for ssh sessions; install-NAME installs one + its man page
#   make wall2 && sudo make install-wall2   (also write2) install it set-group-ID tty (so users can write to each other's terminals)
#   make msg && make install-msg   (Cygwin) build and install msg, a stand-in for the msg.exe that Windows Home lacks;
#                        skipped if this Windows has its own msg.exe (FORCE=1 to install it anyway)
#   make check           syntax of everything, and the tests that need nothing but a shell (the C tools' too, where there is a C compiler)
#   make diff            repo against the installed copies (what `install` would change)
#   sudo make uninstall  remove what `install` and `install-cpbee` put in place (not setup-router.sh's own work)
#
# Variables: PREFIX (/usr/local), DESTDIR (staging root, for packaging or a dry run), TRAFFIC_DIR (/opt/trafficgraph),
#            CC, CFLAGS (the C tools), TTY_GROUP (tty when root installs on a system that has that group; empty =
#            install wall2 and write2 plain mode 755, as on Cygwin or for a non-root PREFIX), MANDIR ($(PREFIX)/share/man).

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
TTY_GROUP   ?= $(if $(filter 0,$(shell id -u)),$(if $(shell getent group tty 2>/dev/null),tty))
MANDIR      ?= $(PREFIX)/share/man

# the C tools that suit this machine: they read /proc (Linux, Cygwin) through liblogins; msg is the Windows WTS API (Cygwin)
# wall2 and write2 are installed set-group-ID tty (to write to other users' terminals); the rest are plain
UNAME      := $(shell uname -s)
SGID_TOOLS := wall2 write2
PLAIN_TOOLS := who2 w2 users2
CTOOLS     := $(SGID_TOOLS) $(PLAIN_TOOLS)
NATIVE     := $(if $(filter Linux CYGWIN%,$(UNAME)),$(CTOOLS)) $(if $(filter CYGWIN%,$(UNAME)),msg)
LIB        := liblogins/liblogins.a
LIBOBJ     := $(patsubst %.c,%.o,$(wildcard liblogins/lg_*.c))
LIBHDR     := liblogins/logins.h liblogins/lg_internal.h
# under sudo, build as the user who ran it, so the repo does not fill with root-owned binaries
BUILD_AS := $(if $(SUDO_USER),$(if $(filter 0,$(shell id -u)),sudo -u $(SUDO_USER)))

.PHONY: all help install uninstall install-tools install-native install-cpbee uninstall-cpbee install-msg uninstall-msg uninstall-whox clean check diff \
	$(addprefix install-,$(CTOOLS)) $(addprefix uninstall-,$(CTOOLS))

all help:
	@echo "tools     -> $(DESTDIR)$(PREFIX)/bin:  $(TOOLS)"
	@echo "cpbee     -> $(DESTDIR)$(PREFIX)/sbin/upnp-sync-cmrouter, $(DESTDIR)$(TRAFFIC_DIR)/router.{py,html}"
	@echo "C tools   -> $(DESTDIR)$(PREFIX)/bin, with man pages, by \`make install\` (or alone: install-wall2 install-who2 install-w2 install-users2 install-write2 install-msg); for this machine: $(NATIVE)"
	@echo "             wall2, write2: setgid tty when root installs them (plain 755 otherwise); who2 w2 users2: who, w, users that also see ssh/desktop terminals and X11/Wayland sessions"
	@echo "             msg: Cygwin / Windows Home only (a stand-in for the msg.exe that Home lacks)"
	@echo "make install | install-cpbee | install-wall2 ... | install-msg | check | diff | uninstall      (see the top of this Makefile)"

install: install-tools install-native

# build and install the C tools that suit this machine; no compiler, or a tool that will not build, is a note, not a failure
install-native:
	@for t in $(NATIVE); do \
	  if ! command -v $(CC) >/dev/null 2>&1; then echo "no C compiler ($(CC)): $$t not built or installed"; continue; fi; \
	  if $(BUILD_AS) $(MAKE) --no-print-directory CC='$(CC)' CFLAGS='$(CFLAGS)' LDFLAGS='$(LDFLAGS)' $$t && $(MAKE) --no-print-directory install-$$t; then :; \
	  else echo "$$t: not installed (see the messages above)"; fi; \
	done

install-tools:
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin
	$(INSTALL) -m 755 $(TOOLS) $(DESTDIR)$(PREFIX)/bin/
	cd $(DESTDIR)$(PREFIX)/bin && for l in $(MFA_LINKS); do ln -sf net-login $$l; done
	cd $(DESTDIR)$(PREFIX)/bin && for l in $(PORT_LINKS); do ln -sf lan-port $$l; done

# liblogins: who is logged in (terminals and desktops), the library the C tools are built on
liblogins/%.o: liblogins/%.c $(LIBHDR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(LIB): $(LIBOBJ)
	$(AR) rcs $@ $(LIBOBJ)

$(CTOOLS): %: %.c $(LIB) liblogins/logins.h liblogins/lgtool.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LIB)

# build first (make wall2), then install with sudo: a build under sudo would leave a root-owned binary here
$(addprefix install-,$(SGID_TOOLS)): install-%: %
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANDIR)/man1
	$(INSTALL) $(if $(TTY_GROUP),-m 2755 -g $(TTY_GROUP),-m 755) $* $(DESTDIR)$(PREFIX)/bin/
	$(INSTALL) -m 644 $*.1 $(DESTDIR)$(MANDIR)/man1/

$(addprefix install-,$(PLAIN_TOOLS)): install-%: %
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANDIR)/man1
	$(INSTALL) -m 755 $* $(DESTDIR)$(PREFIX)/bin/
	$(INSTALL) -m 644 $*.1 $(DESTDIR)$(MANDIR)/man1/
	@if [ "$*" = who2 ]; then $(MAKE) --no-print-directory uninstall-whox; fi

$(addprefix uninstall-,$(CTOOLS)): uninstall-%:
	rm -f $(DESTDIR)$(PREFIX)/bin/$* $(DESTDIR)$(PREFIX)/bin/$*.exe $(DESTDIR)$(MANDIR)/man1/$*.1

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

# whox was folded into who2 (who2 --displays); an old install is removed by install-who2 and by uninstall
uninstall-whox:
	@if [ -e $(DESTDIR)$(PREFIX)/bin/whox ] || [ -e $(DESTDIR)$(PREFIX)/bin/whox.exe ] || [ -e $(DESTDIR)$(MANDIR)/man1/whox.1 ]; then \
	  rm -f $(DESTDIR)$(PREFIX)/bin/whox $(DESTDIR)$(PREFIX)/bin/whox.exe $(DESTDIR)$(MANDIR)/man1/whox.1; \
	  echo "removed the old whox (who2 --displays shows the same sessions)"; fi

clean:
	rm -f $(CTOOLS) $(addsuffix .exe,$(CTOOLS)) msg msg.exe liblogins/*.o $(LIB)

install-cpbee:
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/sbin
	$(INSTALL) -m 755 $(CPR)/bin/upnp-sync-cmrouter $(DESTDIR)$(PREFIX)/sbin/
	@if [ -d $(DESTDIR)$(TRAFFIC_DIR) ] || [ -n "$(DESTDIR)" ]; then \
	  $(INSTALL) -d $(DESTDIR)$(TRAFFIC_DIR) && \
	  $(INSTALL) -m 644 $(CPR)/traffic/router.py $(CPR)/traffic/router.html $(DESTDIR)$(TRAFFIC_DIR)/ && \
	  if [ -z "$(DESTDIR)" ] && systemctl is-enabled trafficgraph >/dev/null 2>&1; then systemctl restart trafficgraph && echo "trafficgraph restarted"; fi; \
	else echo "$(TRAFFIC_DIR) not found: traffic graphs are not installed here, the /router page files were skipped"; fi

uninstall: uninstall-cpbee $(addprefix uninstall-,$(CTOOLS)) uninstall-msg uninstall-whox
	cd $(DESTDIR)$(PREFIX)/bin && rm -f $(TOOLS) $(MFA_LINKS) $(PORT_LINKS)

uninstall-cpbee:
	rm -f $(DESTDIR)$(PREFIX)/sbin/upnp-sync-cmrouter

check:
	@for f in auth-askpass auth-canary auth-ftp auth-telnet git-credential-auth lan-port mfa-seed traceroute-plus.sh dpapi-askpass-install.sh vault-autounlock-install.sh test/test_lan_port.sh test/test_net_login.sh test/test_dpapi_unlock.sh $(CPR)/bin/setup-router.sh $(CPR)/bin/upnp-sync-cmrouter; do bash -n $$f || exit 1; done
	@python3 -c "import ast,sys; [ast.parse(open(f).read(), f) for f in sys.argv[1:]]" $(CPR)/traffic/router.py monthly-digest auth identity get_mfa_code.py netrc-retire qr-show
	@bash test/test_lan_port.sh | tail -1
	@bash test/test_net_login.sh | tail -3
	@bash test/test_dpapi_unlock.sh | tail -3
	@python3 test/test_qr.py </dev/null 2>&1 | tail -3
	@python3 -W ignore test/test_netrc_retire.py 2>&1 | tail -3
	@bash test/test_wall2.sh | tail -3
	@bash test/test_who2.sh | tail -3
	@bash test/test_tools.sh | tail -3
	@bash test/test_msg.sh | tail -3

diff:
	@for f in $(TOOLS); do diff -q $$f $(DESTDIR)$(PREFIX)/bin/$$f 2>&1 | sed 's/^/tools: /'; done; true
	@diff -q $(CPR)/bin/upnp-sync-cmrouter $(DESTDIR)$(PREFIX)/sbin/upnp-sync-cmrouter 2>&1 | sed 's/^/sbin: /'; true
	@for f in router.py router.html; do diff -q $(CPR)/traffic/$$f $(DESTDIR)$(TRAFFIC_DIR)/$$f 2>&1 | sed 's/^/page: /'; done; true
