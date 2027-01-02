#!/usr/bin/env python3
"""Test the USB host battery log against temporary files, without hardware or delays."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "tools/usbhost/drain-log.sh"
BATTERY = "class/power_supply/battery/"
USB = "class/power_supply/apple-pmu-usb/online"
LIGHT = "class/backlight/panel/brightness"
ROLE = "bus/platform/devices/fixture.phy/otg_role"
BASE = {BATTERY + "current_now": "-250000", BATTERY + "charge_full": "4230000",
        BATTERY + "voltage_now": "3999000", BATTERY + "capacity": "55",
        LIGHT: "12", ROLE: "host"}
STUBS = """
i2cget() {
    echo read >>calls
    cat pmu
}
sleep() {
    echo "$1" >>waits
    if [ -e next ]; then
        mv next fake/class/power_supply/battery/current_now
    fi
    # Limit the legacy loop when running the negative tests.
    case "$1" in 1|2|10) ;; *) exit 99 ;; esac
}
"""


class DrainLog(unittest.TestCase):
    def sample(self, changes=None, seconds="0", step="1", code=0):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name, value in {**BASE, **(changes or {})}.items():
                if value is None:
                    continue
                path = root / name if name in ("pmu", "next") else root / "fake" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(value + "\n")
            script = SCRIPT.read_text().replace("/sys/", "fake/")
            self.assertNotIn("/sys/", script)
            result = subprocess.run(["sh", "-c", STUBS + script, "drain-log", "test", seconds, step],
                                    cwd=root, capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, code, result.stdout + result.stderr)
            self.waits = (root / "waits").read_text().splitlines() if (root / "waits").exists() else []
            self.direct = (root / "calls").exists()
            if code:
                self.assertFalse(result.stdout)
                return
            self.assertFalse(result.stderr)
            self.header, columns, *rows, self.mean = result.stdout.splitlines()
            self.assertEqual(columns, "# t_s pct mV mA bl vbus")
            for row in rows:
                self.assertEqual(len(row.split()), 6)
            return rows

    def test_documented_run(self):
        rows = self.sample({"pmu": "0x6f"}, "300", "10")
        self.assertEqual(rows, [f"{t} 55 3999 -250 12 1" for t in range(0, 301, 10)])
        self.assertEqual(self.waits, ["10"] * 30)
        self.assertEqual(self.mean, "# mean -250 mA over 31 samples: a full battery lasts 16 h 55 min at this draw")

    def test_gauge_recovers(self):
        for bad in (None, "", "error", "1+1", "32768000"):
            with self.subTest(bad=bad):
                rows = self.sample({BATTERY+"current_now": bad, "next": "-150000", USB: "1"}, "3", "2")
                self.assertEqual(rows, ["0 55 3999 - 12 1", "2 55 3999 -150 12 1"])
                self.assertEqual(self.waits, ["2"])
                self.assertIn("mean -150 mA over 1 sample", self.mean)

    def test_missing_sensors(self):
        rows = self.sample({key: None for key in BASE})
        self.assertEqual(rows, ["0 - - - - -"])
        self.assertIn("role=-", self.header)
        self.assertIn("charge_full=- ", self.header)
        self.assertIn("mean unavailable", self.mean)
        self.assertNotIn("lasts", self.mean)
        self.assertEqual(self.waits, [])

    def test_usb_state_independent_of_current(self):
        for value, expected in (("0", "0"), ("1", "1"), ("", "-"), ("bad", "-")):
            with self.subTest(value=value):
                self.assertEqual(self.sample({USB: value}), ["0 55 3999 -250 12 " + expected])
                self.assertFalse(self.direct)

    def test_present_driver_missing_online(self):
        rows = self.sample({"class/power_supply/apple-pmu-usb/type": "USB",
                            "pmu": "0x6f", ROLE: "host\ndevice"})
        self.assertEqual(rows, ["0 55 3999 -250 12 -"])
        self.assertFalse(self.direct)
        self.assertIn("role=-", self.header)

    def test_legacy_pmu(self):
        for value, expected in (("0x23", "0"), ("0x40", "1"), (None, "-"), ("", "-"), ("bad", "-")):
            with self.subTest(value=value):
                self.assertEqual(self.sample({"pmu": value}), ["0 55 3999 -250 12 " + expected])
                self.assertTrue(self.direct)

    def test_zero_and_partial_values(self):
        rows = self.sample({BATTERY+"current_now": "0", BATTERY+"capacity": "0",
                            BATTERY+"voltage_now": "65535000", LIGHT: "0", USB: "1"})
        self.assertEqual(rows, ["0 0 - 0 0 1"])
        self.assertIn("mean 0 mA", self.mean)
        self.assertNotIn("lasts", self.mean)
        self.sample({BATTERY+"charge_full": "invalid"})
        self.assertNotIn("lasts", self.mean)

    def test_bad_times(self):
        for duration, step in (("0", "0"), ("20", "-1"), ("-1", "1"), ("bad", "5"), ("10", "1.5")):
            with self.subTest(duration=duration, step=step):
                self.sample(seconds=duration, step=step, code=64)
                self.assertFalse(self.direct)
                self.assertFalse(self.waits)


if __name__ == "__main__":
    unittest.main()
