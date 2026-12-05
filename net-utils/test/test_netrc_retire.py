#!/usr/bin/env python3
"""Tests for netrc-retire: what is covered, added, left to decide; never a secret in the output; the netrc is never deleted."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOL = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "netrc-retire")

NETRC = "\n".join([
    "# machine <hostname> login <username> password <pw>",                      # allowlist secret
    'machine cpvax login system password "va x\\"pw"',                          # allowlist secret
    'machine cpvax.cmnet login system password "va x\\"pw"',                    # allowlist secret
    "machine thishost login chris password sudo-pw-1",                          # allowlist secret
    "machine other.example login ann password p@ss/w0rd",                       # allowlist secret
    "machine clash.example login bob password netrc-side",                      # allowlist secret
    "default login anon password anonpw",                                       # allowlist secret
    "macdef init",
    "ls",
]) + "\n"
TICKETS = "\n".join([
    "# BEGIN auth (written by auth render; edit the vault, not this block)",
    "ftp://system:va%20x%22pw@cpvax.cmnet",                                     # allowlist secret
    "telnet://system:va%20x%22pw@cpvax.cmnet",                                  # allowlist secret
    "# END auth",
    "imaps://bob:vault-side@clash.example",                                     # allowlist secret
]) + "\n"


class T(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp(prefix="netrc-retire-")
        self.netrc = os.path.join(self.d, ".netrc")
        self.tickets = os.path.join(self.d, ".mu-tickets")
        self.env = dict(os.environ, NETRC_RETIRE_HOST="thishost")

    def tearDown(self):
        shutil.rmtree(self.d, ignore_errors=True)

    def put(self, path, text):
        with open(path, "w") as fh:
            fh.write(text)
        os.chmod(path, 0o600)

    def run_tool(self, *args):
        r = subprocess.run([sys.executable, TOOL, "--netrc", self.netrc, "--tickets", self.tickets] + list(args),
                           env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
        return r.returncode, r.stdout, r.stderr

    def test_plan_names_only(self):
        self.put(self.netrc, NETRC)
        self.put(self.tickets, TICKETS)
        rc, out, _ = self.run_tool()
        self.assertEqual(rc, 1)
        self.assertRegex(out, r"covered\s+cpvax\s+login system")
        self.assertRegex(out, r"covered\s+cpvax\.cmnet\s+login system")
        self.assertRegex(out, r"add\s+thishost\s+login chris\s+as sudo://")
        self.assertRegex(out, r"add\s+other\.example\s+login ann\s+as \*://")
        self.assertRegex(out, r"DIFFERS\s+clash\.example\s+login bob")
        self.assertRegex(out, r"skipped\s+\(default\)")
        for secret in ("sudo-pw-1", "p@ss", "w0rd", "netrc-side", "vault-side", "va x", "anonpw"):
            self.assertNotIn(secret, out)
        self.assertIn("--apply", out)
        with open(self.tickets) as fh:                                      # a plan changes nothing
            self.assertEqual(fh.read(), TICKETS)

    def test_apply_adds_lines_and_checks_again(self):
        self.put(self.netrc, NETRC)
        self.put(self.tickets, TICKETS)
        rc, out, _ = self.run_tool("--apply")
        self.assertEqual(rc, 1)                                             # the DIFFERS one is still for you to decide
        self.assertIn("added 2 lines", out)
        with open(self.tickets) as fh:
            txt = fh.read()
        self.assertTrue(txt.startswith(TICKETS))                            # the old text is untouched, new lines go after
        self.assertIn("sudo://chris:sudo-pw-1@thishost\n", txt)             # allowlist secret
        self.assertIn("*://ann:p%40ss%2Fw0rd@other.example\n", txt)         # allowlist secret
        self.assertNotIn("netrc-side", txt)
        self.assertEqual(os.stat(self.tickets).st_mode & 0o077, 0)
        baks = os.listdir(os.path.join(self.d, "BAK"))
        self.assertEqual(len([b for b in baks if b.startswith(".mu-tickets.")]), 1)
        for secret in ("sudo-pw-1", "p@ss", "p%40ss"):
            self.assertNotIn(secret, out)
        self.assertTrue(os.path.exists(self.netrc))                         # never deleted by the tool
        rc2, out2, _ = self.run_tool("--apply")                              # nothing more to add; DIFFERS remains
        self.assertEqual(rc2, 1)
        self.assertNotIn("added", out2)

    def test_all_done_says_it_can_be_deleted(self):
        self.put(self.netrc, "machine thishost login chris password sudo-pw-1\n")  # allowlist secret
        self.put(self.tickets, "")
        rc, out, _ = self.run_tool("--apply")
        self.assertEqual(rc, 0)
        self.assertIn("can be deleted", out)
        rc, out, _ = self.run_tool()
        self.assertEqual((rc, "covered" in out), (0, True))

    def test_missing_netrc_and_empty_netrc(self):
        rc, out, _ = self.run_tool()
        self.assertEqual(rc, 0)
        self.assertIn("does not exist", out)
        self.put(self.netrc, "# only a comment\n")
        rc, out, _ = self.run_tool()
        self.assertEqual(rc, 0)
        self.assertIn("can be deleted", out)

    def test_short_and_full_host_names_are_one_machine(self):
        self.put(self.netrc, "machine cpbee login chris password pw1\n")           # allowlist secret
        self.put(self.tickets, "sudo://chris:pw1@cpbee.cmnet\n")                    # allowlist secret
        rc, out, _ = self.run_tool()
        self.assertEqual(rc, 0)
        self.assertRegex(out, r"covered\s+cpbee")

    def test_usage(self):
        rc, _, err = self.run_tool("--bogus")
        self.assertEqual(rc, 2)
        self.assertIn("usage", err)


if __name__ == "__main__":
    unittest.main()
