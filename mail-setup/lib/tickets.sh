# shellcheck shell=bash
# lib/tickets.sh - file a login in ~/.mu-tickets.  Source it (common.sh does; configure-floyd.sh, which does not
# source common.sh, sources it by itself):
#
#     . "$here/../../mail-setup/lib/tickets.sh"
#
# add_ticket FILE LOGIN HOST SCHEME... < PASSWORD
#   File a login in a ~/.mu-tickets style file (default home of every password the tv* apps and net-login read; the
#   ~/.netrc is retired): one `SCHEME://LOGIN:PASSWORD@HOST` line per SCHEME, LOGIN and PASSWORD percent-encoded, so a  # allowlist secret: format
#   password may hold spaces, quotes, '@' or ':'.  The password comes on stdin (never a command line).  Re-runnable:
#   a line for the same scheme, login and host is replaced; the rest of the file is kept, and the line goes to the end,
#   after any `# BEGIN auth` ... `# END auth` block (written by `auth render tickets`, which then leaves it alone).
#   The file is mode 600; the old one is copied to BAK/mu-tickets.<stamp> beside it, the 3 newest kept.
#   $TICKET_OWNER (user[:group]) is what root sets for another person's home.  Exit 1 when it could not be written.
#   Backends ask for: imaps (mail; tvchat's Delta Chat lookup takes imaps for imap), smtp, irc (SASL), https (calendar).
add_ticket_py='
import glob, os, re, shutil, sys, time
from urllib.parse import quote, unquote
path, login, host = sys.argv[1:4]
schemes = sys.argv[4:]
pw = sys.stdin.read()
pw = pw[:-1] if pw.endswith("\n") else pw
if not (path and login and host and schemes and pw):
    sys.exit("add_ticket: a file, login, host, scheme and password are all needed")
enc = lambda s: quote(s, safe="")
shape = re.compile(r"^([A-Za-z*][\w+.*-]*)://([^:@/]*)(?::[^@/]*)?@([^:/\s]+)(?::\d+)?/?$")
def same(ln, scheme):                    # a ticket for this scheme, login and host
    m = shape.match(ln.strip())
    return bool(m and m.group(1).lower() == scheme.lower() and unquote(m.group(2)) == login
                and m.group(3).lower() == host.lower())
lines, exists = [], os.path.exists(path)
if exists:
    with open(path, encoding="utf-8", errors="replace") as fh:
        lines = fh.read().splitlines()
kept, inside = [], False
for ln in lines:
    if ln.startswith("# BEGIN auth"):
        inside = True
    elif ln.startswith("# END auth"):
        inside = False
    elif not inside and any(same(ln, s) for s in schemes):
        continue                         # replaced below
    elif inside and any(same(ln, s) for s in schemes):
        sys.stderr.write("note: the auth block of %s also has %s for %s: it comes first, so `auth set` the new "
                         "password too\n" % (path, host, login))
    kept.append(ln)
out = kept + ["%s://%s:%s@%s" % (s, enc(login), enc(pw), host) for s in schemes]  # allowlist secret: format
d = os.path.dirname(os.path.abspath(path))
os.umask(0o077)
def own(p):
    if os.environ.get("TICKET_OWNER") and hasattr(shutil, "chown"):
        user, _, grp = os.environ["TICKET_OWNER"].partition(":")
        shutil.chown(p, user or None, grp or None)
if exists:
    bak = os.path.join(d, "BAK")
    os.makedirs(bak, mode=0o700, exist_ok=True)
    own(bak)
    name = "mu-tickets." + time.strftime("%Y%m%d%H%M%S")
    n, dest = 0, os.path.join(bak, name)
    while os.path.exists(dest):          # two runs in one second
        n += 1
        dest = os.path.join(bak, "%s.%d" % (name, n))
    shutil.copy2(path, dest)
    os.chmod(dest, 0o600)
    own(dest)
    for old in sorted(glob.glob(os.path.join(bak, "mu-tickets.*")))[:-3]:
        os.remove(old)
tmp = "%s.new.%d" % (path, os.getpid())
with open(tmp, "w", encoding="utf-8") as fh:
    fh.write("\n".join(out) + "\n")
os.chmod(tmp, 0o600)
own(tmp)
os.replace(tmp, path)
'
add_ticket() {
  local py
  py=$(find_python 2>/dev/null || command -v python3) || { echo "python3 is needed to file a ticket" >&2; return 1; }
  "$py" -I -c "$add_ticket_py" "$@"
}

