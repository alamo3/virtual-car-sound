"""Pi-side controls and battery telemetry, with no Bluetooth or audio device."""
import json
import struct
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import ble_control
import main
import native_sound


class DriveMixTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.file = Path(folder.name) / "settings.json"
        self.settings = main.Settings()
        self.player = native_sound.NativeSound("null")
        self.addCleanup(self.player.sock.close)
        self.reader = SimpleNamespace(speed=55, pedal=22, motor_rpm_signed=4235,
                                      battery_current=-42.6, rpm_at=42.)
        engine = SimpleNamespace(settings=self.settings, native=self.player, reader=self.reader,
                                 fresh=True, speed=55, info="", message="")
        self.control = ble_control.ControlServer(engine, [], lambda s: main.save_settings(s, self.file))

    def test_battery_packet(self):
        with patch("ble_control.time.monotonic", return_value=42.5):
            phone = self.control._telemetry()
            packet = self.control._telemetry(native=True)
            self.assertEqual(phone[1], 1)
            self.assertEqual(len(packet), 10)
            self.assertEqual(packet[1] >> 2, 21)
            self.assertEqual(packet[2:9], phone[2:9])
            self.assertEqual(struct.unpack_from("<h", packet, 7)[0], -426)
            self.reader.rpm_at = 41.
            self.assertEqual(self.control._telemetry(native=True)[1], 1)
            self.reader.rpm_at = 42.
            self.reader.battery_current = None
            self.assertEqual(self.control._telemetry(native=True)[1], 1)

    def test_real_v8_comparison(self):
        commands = []
        self.player.command = commands.append
        self.control.voices[:] = list(native_sound.SOUNDS)
        self.control.handle("voice V8 vs real recording")
        self.player.settings(self.settings)
        self.assertIn("sound v8real", commands)
        self.control.handle("testdrive start")
        self.assertEqual(commands[-1], "testdrive start")
        self.assertTrue((native_sound.EFFECTS / "real_v8.wav").exists())

    def test_round_trip(self):
        commands = []
        self.player.command = commands.append
        self.control.handle("set mix_load 0.35")
        self.player.settings(self.settings)
        self.assertIn("mix 0.35 0.65 0.60 1.00 0.85 1.00 0.45", commands)
        self.assertEqual(json.loads(self.control._status())["nat"]["mix"][0], 35)
        self.control.handle("set realism 0")
        self.player.settings(self.settings)
        self.assertEqual(commands[-1], "mix off")
        restored = main.load_settings(main.Settings(), self.file)
        self.assertFalse(restored.realism)
        self.assertEqual(restored.mix_load, .35)
