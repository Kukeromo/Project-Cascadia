#!/usr/bin/env python3
"""Exercise the real wifi command with a private filesystem and fake clients."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "initramfs/usr/bin/wifi"
# No host network or process management commands in PATH. The fake client
# records its lifetime in the pidfile. A lease requires both it and a link.
MOCK = r"""#!/bin/sh
case "${0##*/}" in
    cascadia-board) echo p105 ;;
    pkill) : ;;
    kill) echo "stop $1" >>events ;;
    sleep) [ "$1" != 0.05 ] || real_sleep 0.005 ;;
    wpa_supplicant)
        [ ! -f fail-wpa ] || exit 1
        echo "$$" >run/wifi/wpa.pid ;;
    wpa_cli) echo wpa_state=SCANNING ;;
    wpa_passphrase) printf 'psk=%064d\n' 0 ;;
    iw)
        [ "$3" = link ] || exit 0
        if [ -f pause ] && mv pause waiting 2>/dev/null; then
            i=0
            while [ ! -f resume ] && [ "$i" -lt 400 ]; do
                real_sleep 0.01; i=$((i+1))
            done
        fi
        if [ -f joined ]; then
            echo 'Connected to mock'
            echo 'SSID: example'
        fi ;;
    ip)
        [ "$*" = '-4 addr show wlan0' ] && [ -f joined ] &&
            [ -s run/wifi/udhcpc.pid ] && [ ! -f no-lease ] &&
            echo 'inet 192.0.2.10/24' ;;
    setsid)
        [ ! -f fail-dhcp ] || exit 1
        echo "start $$ $*" >>events
        echo "$$" >run/wifi/udhcpc.pid ;;
esac
"""


class Wifi(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for folder in ("etc/wifi/networks", "sys/class/net/wlan0", "bin",
                       "sys/bus/platform/drivers/ehci-platform"):
            (self.root / folder).mkdir(parents=True)
        (self.root / "etc/wifi/networks/6578616d706c65.conf").write_text("# ssid: example\n")
        commands = ("iw", "ip", "setsid", "wpa_supplicant", "wpa_cli",
                    "wpa_passphrase", "sleep",
                    "kill", "pkill", "cascadia-board")
        # Cover shell builtins too (kill and, under BusyBox, several applets).
        mocks = "".join('%s() { ./bin/%s "$@"; }\n' % (cmd, cmd) for cmd in commands if "-" not in cmd)
        source = SCRIPT.read_text().replace("IF=wlan0", mocks + "IF=wlan0", 1)
        for prefix in ("/sys/", "/run/", "/etc/"):
            source = source.replace(prefix, "." + prefix)
        (self.root / "wifi").write_text(source)
        (self.root / "wifi").chmod(0o700)
        for cmd in ("mkdir", "flock", "cat", "grep", "rm", "sed", "awk", "head",
                    "od", "tr", "mv", "real_sleep"):
            (self.root / "bin" / cmd).symlink_to(shutil.which("sleep" if cmd == "real_sleep" else cmd))
        for cmd in commands:
            path = self.root / "bin" / cmd
            path.write_text(MOCK)
            path.chmod(0o700)
        self.options = dict(cwd=self.root, env={"PATH": str(self.root / "bin")},
                            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def command(self, *args, code=0):
        out = subprocess.run(["./wifi", *args], timeout=5, **self.options)
        self.assertEqual(out.returncode, code, out.stdout)
        return out.stdout

    def events(self):
        path = self.root / "events"
        return path.read_text().splitlines() if path.exists() else []

    def test_fast_and_late_lease(self):
        (self.root / "joined").touch()
        self.assertIn("192.0.2.10", self.command("up"))
        (self.root / "no-lease").touch()
        self.assertIn("no address", self.command("connect", "example", code=1))
        (self.root / "no-lease").unlink()
        self.assertIn("Address: 192.0.2.10", self.command("status"))

    def test_new_network_saved_once_even_when_late(self):
        self.assertIn("Still trying", self.command("connect", "demo", code=1))
        saved = self.root / "etc/wifi/networks/64656d6f.conf"
        self.assertIn("# ssid: demo", saved.read_text())
        self.assertEqual(saved.stat().st_mode & 0o077, 0)
        self.assertEqual(list((self.root / "run/wifi").glob("new.*.conf")), [])
        self.assertEqual(len(self.events()), 1)

    def test_late_association_without_second_join(self):
        self.assertIn("Still trying", self.command("up", code=1))
        self.assertEqual(len(self.events()), 1)
        event = self.events()[0]
        self.assertEqual(event.split()[2:], ["udhcpc", "-f", "-i", "wlan0", "-p",
                                            "./run/wifi/udhcpc.pid", "-S"])
        (self.root / "joined").touch()
        self.assertIn("Address: 192.0.2.10", self.command("status"))
        self.command("down")
        self.assertIn("stop " + event.split()[1], self.events())
        self.assertFalse((self.root / "run/wifi/udhcpc.pid").exists())

    def replace_waiting_join(self, initial, replacement):
        # Pause the first 'iw link' until the second command has returned.
        (self.root / "joined").unlink(missing_ok=True)
        (self.root / "resume").unlink(missing_ok=True)
        (self.root / "pause").touch()
        starts = self.events()
        with subprocess.Popen(["./wifi", *initial], **self.options) as old:
            try:
                end = time.monotonic() + 2
                while not (self.root / "waiting").exists() and time.monotonic() < end:
                    time.sleep(0.01)
                self.assertTrue((self.root / "waiting").exists())
                (self.root / "waiting").unlink()
                (self.root / "joined").touch()
                self.command(*replacement)
            finally:
                (self.root / "resume").touch()
            output = old.communicate(timeout=3)[0]
            self.assertEqual(old.returncode, 1, output)
        new = self.events()[len(starts):]
        return sum(line.startswith("start ") for line in new)

    def test_overlapping_joins_and_down(self):
        for replacement in ("up", "down"):
            with self.subTest(replacement=replacement):
                starts = self.replace_waiting_join(["up"], [replacement])
                self.assertEqual(starts, int(replacement == "up"))

    def test_replaced_join_cannot_overwrite_new_settings(self):
        starts = self.replace_waiting_join(["connect", "demo"], ["connect", "demo", "mock-only"])
        self.assertEqual(starts, 1)
        saved = self.root / "etc/wifi/networks/64656d6f.conf"
        self.assertIn("key_mgmt=WPA-PSK", saved.read_text())
        self.assertEqual(list((self.root / "run/wifi").glob("new.*.conf")), [])

    def test_reset_replaces_the_background_client(self):
        self.command("up", code=1)
        first = self.events()[0].split()[1]
        (self.root / "etc/wifi/auto").touch()
        (self.root / "joined").touch()
        self.assertIn("192.0.2.10", self.command("reset"))
        self.assertIn("stop " + first, self.events())
        self.assertEqual(sum(line.startswith("start ") for line in self.events()), 2)

    def test_start_failures_are_reported(self):
        (self.root / "fail-wpa").touch()
        out = self.command("connect", "demo", "mock-only", code=1)
        self.assertIn("wpa_supplicant did not start", out)
        self.assertEqual(list((self.root / "run/wifi").glob("new.*.conf")), [])
        self.assertFalse((self.root / "etc/wifi/networks/64656d6f.conf").exists())
        self.assertEqual(self.events(), [])
        (self.root / "fail-wpa").unlink()
        (self.root / "joined").touch()
        (self.root / "fail-dhcp").touch()
        self.assertIn("DHCP client did not start", self.command("up", code=1))


if __name__ == "__main__":
    unittest.main()
