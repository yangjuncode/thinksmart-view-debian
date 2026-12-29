# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""thinksmart-light: declares the light sensor, and leaves its infrared LED at one pulse."""
import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
LIGHT = os.path.join(HERE, "..", "rootfs", "usr", "local", "sbin", "thinksmart-light")
BUS = "sys/devices/platform/i2c-sensors/i2c-0"
IIO = "sys/bus/iio/devices/iio:device"
# what the driver starts with (drivers/iio/light/vcnl4000.c of 7.1.3)
DRIVER = {"in_proximity_integration_time": "0.000096\n", "in_proximity_oversampling_ratio": "8\n",
          "in_proximity_calibbias": "0.120000\n"}


class Light(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.d = self.tmp.name
        self.write(BUS + "/new_device", "")
        self.write(IIO + "0/name", "bmc150_accel\n")
        self.write(IIO + "1/name", "vcnl4000\n")
        for name, value in DRIVER.items():
            self.write(f"{IIO}1/{name}", value)
        self.module(there=True)
        with open(LIGHT, encoding="utf-8") as f:            # the real script, with /sys in a folder of the test
            script = f.read()
        self.assertIn(" /sys/", script)
        self.write("thinksmart-light", script.replace(" /sys/", f" {self.d}/sys/"))

    def write(self, name, text):
        path = os.path.join(self.d, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def read(self, name):
        with open(os.path.join(self.d, name), encoding="utf-8") as f:
            return f.read()

    def module(self, there):
        os.chmod(self.write("bin/modprobe", f"#!/bin/sh\nexit {0 if there else 1}\n"), 0o755)

    def run_it(self):
        """Runs the service, which never fails: the sensor is optional. Returns its log."""
        r = subprocess.run(["sh", os.path.join(self.d, "thinksmart-light")], text=True, stdout=subprocess.PIPE,
                           env=dict(os.environ, PATH=self.d + "/bin:" + os.environ["PATH"]), stderr=subprocess.STDOUT,
                           timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout)
        return r.stdout

    def test_declared_with_one_pulse(self):
        """The driver lights the LED for every reading of the light: its 8 pulses may be too much for it."""
        self.assertEqual(self.run_it(), "light sensor: iio:device1\n")          # and not read: that alone lights it
        self.assertEqual(self.read(BUS + "/new_device"), "vcnl4200 0x51\n")
        self.assertEqual({name: self.read(f"{IIO}1/{name}") for name in DRIVER},
                         dict(DRIVER, in_proximity_oversampling_ratio="1\n"))

    def test_already_declared(self):
        """By a device tree with the sensor in it, or by this service started again."""
        os.mkdir(os.path.join(self.d, BUS, "0-0051"))
        self.write(IIO + "1/in_proximity_oversampling_ratio", "8\n")
        self.assertEqual(self.run_it(), "light sensor: iio:device1\n")
        self.assertEqual(self.read(BUS + "/new_device"), "")
        self.assertEqual(self.read(IIO + "1/in_proximity_oversampling_ratio"), "1\n")

    def test_the_pulses_that_stay_are_said(self):
        name = os.path.join(self.d, IIO + "1", "in_proximity_oversampling_ratio")
        os.unlink(name)
        os.mkdir(name)                                      # nobody can write there, not even root
        self.assertIn("its infrared LED is left at 8 pulses\nlight sensor: iio:device1\n", self.run_it())

    def test_no_sensor(self):
        self.write(IIO + "1/name", "something else\n")
        self.assertEqual(self.run_it(), "vcnl4200 declared on i2c-0 but no IIO device: chip not answering?\n")
        os.rename(os.path.join(self.d, BUS), os.path.join(self.d, "elsewhere"))
        self.assertEqual(self.run_it(), "no i2c-sensors bus: no light sensor\n")
        self.module(there=False)
        self.assertIn("vcnl4000 module not installed: no light sensor", self.run_it())


if __name__ == "__main__":
    unittest.main()
