"""The EQ setting and the car queries, end to end short of Bluetooth: no Pi, adapter or car needed."""
import json
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import ble_control
import car_data
import native_sound
import obd
import obd_debug


class QueryRules(unittest.TestCase):
    def test_reads_only(self):
        self.assertEqual(obd_debug.check("7e4", "22 01 01"), (0x7E4, "220101"))
        self.assertEqual(obd_debug.check("AT", "atrv"), (None, "ATRV"))
        for hdr, cmd in (("7E4", "1003"), ("7E4", "2E010100"), ("7E4", "3101FF00"), ("7E4", "14FFFFFF"),
                         ("7E4", "3E00"), ("7E4", "2701"), ("7E4", "1101"), ("7D1", "220101"), ("7D4", "220101"),
                         ("7D2", "220101"), ("730", "220101"), ("7DF", "220101"), ("7EC", "220101"), ("123", "220101"),
                         ("7E4", ""), ("7E4", "2201010"), ("7E4", "zz"), ("7E4", "22010101010101010101"),
                         ("AT", "ATZ"), ("AT", "ATSP0"), ("AT", "ATRV\rATZ"), ("", "")):
            with self.assertRaises(ValueError, msg=f"{hdr} {cmd}"):
                obd_debug.check(hdr, cmd)

    def test_replies(self):
        p = obd_debug.parse
        self.assertEqual(p(["62F44926F40D00"], "62"), {"hex": "62F44926F40D00"})
        self.assertEqual(p(["00A", "0:620101AABBCC", "1:DDEEFF11AAAAAA", "STOPPED"], "62"), {"hex": "620101AABBCCDDEEFF11"})
        self.assertEqual(p(["7F2278", "620101AA"], "62"), {"hex": "620101AA"})
        self.assertEqual(p(["7F2231"], "62"), {"err": "no such id"})
        self.assertEqual(p(["NODATA"], "62"), {"err": "no answer"})
        self.assertEqual(p([], "62"), {"err": "no answer"})
        self.assertIn("cut short", p(["00A", "0:620101AABBCC"], "62")["err"])
        self.assertEqual(p(["4300"], "43"), {"hex": "4300"})


class Remote(unittest.TestCase):
    """The engine's side with a fake adapter: commands in, notifications out."""

    def setUp(self):
        elm = obd.Elm327(port="fake")
        long = bytes.fromhex("62F190") + bytes(range(200))
        lines = [f"{len(long):03X}"] + [f"{i % 16:X}:{long[a:a + 7].hex().upper()}"
                                        for i, a in enumerate(range(0, len(long), 7))]
        self.long = long
        elm.ser = obd.FakeSerial({cmd: ["\r".join(reply) + "\r\r>"] for cmd, reply in {
            "22F449F40D": ["62F44980F40D32"], "22E003": ["62E00301020304"], "22F190": lines,
            "22E0FF": ["7F2231"], "ATRV": ["12.6V"]}.items()})
        self.reader = obd.IoniqReader(elm, rpm_every=0)
        self.settings = car_data.Settings()
        self.native = native_sound.NativeSound("null")
        self.addCleanup(self.native.sock.close)
        engine = SimpleNamespace(settings=self.settings, native=self.native, link=SimpleNamespace(reader=self.reader),
                                 reader=self.reader, fresh=True, speed=0, info="", message="")
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.file = Path(folder.name) / "settings.json"
        self.control = ble_control.ControlServer(engine, [], lambda s: car_data.save_settings(s, self.file),
                                                 log=lambda m: None)
        self.sent = []
        self.control._notify = lambda uuid, data: self.sent.append((uuid, data))
        self.control._telemetry = lambda native=False: b""

    def answers(self, want):
        got, pieces, end = {}, {}, time.monotonic() + 5
        while len(got) < want and time.monotonic() < end:
            self.control._pump(time.monotonic())
            for uuid, data in self.sent:
                if uuid == ble_control.OBD:
                    self.assertLessEqual(len(data), 182)
                    ident, i, n, text = data.decode().split(" ", 3)
                    pieces.setdefault(ident, []).append(text)
                    if len(pieces[ident]) == int(n):
                        got[ident] = json.loads("".join(pieces[ident]))
            self.sent.clear()
            time.sleep(0.002)
        return got

    def test_queries_between_reads(self):
        self.reader.start()
        for i, q in enumerate(("7E5 22E003", "7E5 22F190", "7E5 22E0FF", "AT ATRV", "7D1 220101", "7E5 2EE00301")):
            self.control.apply(f"obd {i} {q}")
        got = self.answers(6)
        self.reader.stop()
        self.reader.join(2)
        self.assertEqual(got["0"]["hex"], "62E00301020304")
        self.assertEqual(got["1"]["hex"], self.long.hex().upper())
        self.assertEqual(got["2"]["err"], "no such id")
        self.assertEqual(got["3"]["text"], "12.6V")
        self.assertIn("safety", got["4"]["err"])
        self.assertIn("isn't a read", got["5"]["err"])
        self.assertEqual(self.reader.speed, 50)          # the engine's own reads carried on
        self.assertEqual(self.control.engine.message, "")

    def test_nobody_left_waiting(self):
        replies = []
        obd_debug.ask(self.reader, "7E5", "22E003", replies.append)
        self.reader.stop()
        self.reader.run()
        obd_debug.ask(self.reader, "7E5", "22E003", replies.append)
        obd_debug.ask(None, "7E5", "22E003", replies.append)
        self.assertEqual(len(replies), 3)
        self.assertTrue(all("err" in r or "hex" in r for r in replies))

    def test_eq(self):
        commands = []
        self.native.command = commands.append
        for text in ("set eq_bass -3.5", "set eq_treble 40", "set eq_mid nan"):
            self.control.apply(text)
        self.native.settings(self.settings)
        self.assertIn("eq -3.5 0.0 12.0", commands)
        self.assertEqual(json.loads(self.control._status())["nat"]["eq"], [-3.5, 0.0, 12.0])
        again = car_data.load_settings(car_data.Settings(), self.file, log=lambda m: None)
        self.assertEqual((again.eq_bass, again.eq_mid, again.eq_treble), (-3.5, 0.0, 12.0))

    def test_status_fits_a_notification(self):
        e = self.control.engine
        e.info, e.message, e.speed = "x" * 60, "y" * 120, 188.8
        self.settings.native_sound = "Cadillac CT5-V Blackwing, supercharged V8 (game sets)"
        self.settings.eq_bass = self.settings.eq_mid = self.settings.eq_treble = -11.5
        self.native.state = {"g": 8, "rpm": 12345, "kmh": 188.8, "lim": 1, "td": "hard to 100 km/h", "ur": 9999,
                             "cpu": 100.0, "live": 1, "cs": 1}
        self.native.state_at = time.monotonic()
        self.assertLessEqual(len(self.control._status()), 512)


class Gear(unittest.TestCase):
    """The selector, from replies recorded on the car, through to the reversing flag."""
    SEEN = {"P": "62E004FFFF0000EC05F60200000000AE7100100000000004000000000000FFF80000",
            "R": "62E004FFFF0000EC05F602000000009C7107100000000004000000000000FFF80000",
            "N": "62E004FFFF0000EC05F602000000009A7106100000000004000000000000FFF80000",
            "D": "62E004FFFF0000EC05F602000000009A7105100000000004000000000000FFF80000"}

    def test_decode(self):
        for gear, reply in self.SEEN.items():
            self.assertEqual(obd.gear_of(bytes.fromhex(reply)), gear)
            self.assertIn(f"gear selector: {gear}", obd_debug.explain("7E2", reply))
        for bad in ("", "62E004", self.SEEN["R"][:34], "62E005" + self.SEEN["R"][6:], self.SEEN["R"].replace("7107", "7103")):
            self.assertIsNone(obd.gear_of(bytes.fromhex(bad)))

    def reader(self):
        """A reader on a fake car: set .lever and .kmh; .asked counts selector reads."""
        car = SimpleNamespace(lever="P", kmh=0, asked=0)

        class Elm:
            def read_vcu_fast(_):
                return {"pedal": 0.0, "speed": float(car.kmh)}

            def read_mode22(_, hdr, cmd, rax=None, timeout=0):
                car.asked += 1
                return bytes.fromhex(self.SEEN.get(car.lever, ""))
        return car, obd.IoniqReader(Elm(), rpm_every=0)

    def drive(self, reader, seconds, clock):
        for _ in range(int(seconds / 0.03)):
            clock[0] += 0.03
            reader.poll_once()

    def test_follows_the_lever(self):
        car, r = self.reader()
        clock = [100.0]
        with patch("obd.time.monotonic", lambda: clock[0]):
            for lever in "PRNDRP":
                car.lever = lever
                self.drive(r, 0.6, clock)
                self.assertEqual(r.gear, lever)
            car.lever, car.kmh = "D", 5
            self.drive(r, 1.2, clock)
            car.kmh, car.asked = 60, 0
            self.drive(r, 20, clock)
            self.assertEqual((r.gear, car.asked), ("D", 0))     # at speed the pedal isn't held up
            car.lever, car.kmh = "R", 4
            self.drive(r, 1.2, clock)
            self.assertEqual(r.gear, "R")
            car.lever, car.kmh = "?", 0                         # no answer: remembered briefly, then unknown
            self.drive(r, 1, clock)
            self.assertEqual(r.gear, "R")
            self.drive(r, 4, clock)
            self.assertIsNone(r.gear)

    def test_reversing_is_the_lever_not_the_motor(self):
        reader = SimpleNamespace(fresh=True, speed=0.0, pedal=0.0, motor_rpm=0, motor_rpm_signed=0, battery_current=0,
                                 rpm_at=time.monotonic(), updated_at=time.monotonic(), gear="P")
        e = car_data.DataEngine(car_data.Settings(), SimpleNamespace(reader=reader))
        control = ble_control.ControlServer(e, [], lambda s: None)
        for gear, rpm, reversing in (("P", 0, 0), ("R", 0, 2), ("R", 500, 2), ("D", -500, 0), ("N", -500, 0), (None, -500, 0)):
            reader.gear, reader.motor_rpm_signed = gear, rpm
            e.tick()
            for native in (False, True):
                self.assertEqual(control._telemetry(native=native)[1] & 2, reversing, (gear, rpm))
            self.assertEqual(json.loads(control._status())["sel"], gear or "")


class Sweep(unittest.TestCase):
    def test_command(self):
        sent = []
        e = SimpleNamespace(settings=car_data.Settings(), native=SimpleNamespace(command=sent.append))
        control = ble_control.ControlServer(e, [], lambda s: None)
        for text in ("sweep -30", "sweep 0", "sweep stop"):
            control.handle(text)
        self.assertEqual(sent, ["sweep -30.0", "sweep -6.0", "sweep stop"])      # never at full level

    def test_finds_known_distortion_and_rolloff(self):
        """A simulated speaker (80 Hz rolloff, 2 % second harmonic left, 3 % third right), started late, on another clock."""
        import contextlib, io
        import numpy as np
        import measure_speakers as m
        A = 10 ** (-12 / 20)
        L, R = m.signal(-12).T
        y = L + 0.04 / A * L ** 2 + R - 0.12 / A ** 2 * R ** 3
        n = len(y)
        s = 1j * np.fft.rfftfreq(n, 1 / m.SR) / 80
        y = np.fft.irfft(np.fft.rfft(y) * s * s / (s * s + 1.414 * s + 1), n) * 0.3
        y = np.interp(np.arange(0, n - 1, 1.00005), np.arange(n), y)              # 50 ppm between the two clocks
        y = np.concatenate([np.zeros(77777), y, np.zeros(30000)])
        y += np.random.default_rng(1).normal(0, 3e-4, len(y))
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            m.write(d + "/a.wav", np.stack([y, y * 0], 1))
            got = m.analyse(d + "/a.wav", 1)
            m.write(d + "/b.wav", np.random.default_rng(2).normal(0, 0.01, (n, 2)))
            self.assertIsNone(m.analyse(d + "/b.wav", 1))                         # only noise: says so
        at = lambda side, key, hz: got[side][key][m.BANDS.index(hz)]
        for side, percent in (("left", 2.0), ("right", 3.3)):
            self.assertAlmostEqual(at(side, "db", 80) - at(side, "db", 1000), -3, delta=0.6)
            self.assertAlmostEqual(at(side, "db", 40) - at(side, "db", 1000), -12.3, delta=0.6)
            self.assertAlmostEqual(at(side, "distortion", 1000), percent, delta=0.3)


class PackFolder(unittest.TestCase):
    def test_deleted_by_hand(self):
        """A pack folder deleted (or half deleted) by hand is noticed, and its sounds aren't offered."""
        import shutil
        import packs
        with tempfile.TemporaryDirectory() as d, patch("packs.PACKS", Path(d)):
            self.assertEqual(packs.stamp(), ())
            pack = Path(d) / "P"
            (pack / "patches").mkdir(parents=True)
            for n in "ab":
                (pack / f"patches/{n}.json").write_text('{"nodes": []}')
            (pack / "pack.json").write_text(json.dumps({"format": 1, "name": "P", "patches": [
                {"name": n, "file": f"patches/{n}.json"} for n in "ab"]}))
            full = packs.stamp()
            self.assertEqual(packs.stamp(), full)
            self.assertEqual(list(packs.installed()), ["a", "b"])
            (pack / "patches/a.json").unlink()
            half = packs.stamp()
            self.assertNotEqual(half, full)
            self.assertEqual(list(packs.installed()), ["b"])
            (Path(d) / ".P.unpacking").mkdir()
            self.assertEqual(packs.stamp(), half)
            shutil.rmtree(pack)
            self.assertEqual((packs.stamp(), packs.installed()), ((), {}))


class PackCopy(unittest.TestCase):
    def test_slow_copy(self):
        """A copy that pauses is waited for, not failed; one that never goes on is, in the end."""
        import io, zipfile
        import packs
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w") as z:
            z.writestr("pack.json", json.dumps({"format": 1, "name": "P", "patches": [{"name": "a", "file": "patches/a.json"}]}))
            z.writestr("patches/a.json", '{"nodes": []}')
        whole, said, clock = buf.getvalue(), [], [1000.0]
        with tempfile.TemporaryDirectory() as d, patch("packs.PACKS", Path(d) / "packs"), patch("packs.INBOX", Path(d) / "inbox"), \
                patch("packs.MOUNTS", ()), patch("packs.time.monotonic", lambda: clock[0]):
            (Path(d) / "inbox").mkdir()
            zp = Path(d) / "inbox/p.vcspack.zip"

            def looks(n):
                done = False
                for _ in range(n):
                    clock[0] += 5
                    done = packs.install_waiting(said.append) or done
                return done
            zp.write_bytes(whole[:80])
            self.assertFalse(looks(60))                      # five minutes without a byte
            self.assertTrue(zp.exists())
            self.assertEqual(len(said), 1)                   # said once
            zp.write_bytes(whole)
            self.assertTrue(looks(3))
            self.assertEqual(list(packs.installed()), ["a"])
            self.assertFalse(zp.exists())
            zp.write_bytes(whole[:80])
            looks(125)
            self.assertTrue(zp.with_name(zp.name + ".failed").exists())
            self.assertIn("copy it again", said[-1])


class WhyNoData(unittest.TestCase):
    def test_reasons(self):
        off = lambda problem: SimpleNamespace(reader=None, problem=problem)
        silent = SimpleNamespace(reader=SimpleNamespace(fresh=False), problem="")
        live = SimpleNamespace(reader=SimpleNamespace(fresh=True), problem="")
        why = car_data.why_no_data
        self.assertEqual((why(None), why(live)), ("", ""))
        self.assertIn("not found", why(off("no OBD adapter found (see: python obd.py scan)")))
        self.assertIn("won't open", why(off("could not open /dev/ttyUSB0: busy")))
        self.assertIn("allowed", why(off("/dev/ttyUSB0 is not readable by this user. Pick one:")))
        self.assertIn("isn't answering", why(silent))
        self.assertLessEqual(len(why(off("x" * 300))), 70)

    def test_in_the_status(self):
        """The reason goes out while there's no data, and the longest status still fits a notification."""
        link = SimpleNamespace(reader=None, problem="y" * 90, state="connecting")
        engine = car_data.DataEngine(car_data.Settings(), link)
        engine.message = "m" * 90
        state = {"g": 7, "rpm": 7000, "kmh": 100.5, "lim": 1, "td": "hard to 100 km/h", "ur": 1000, "cpu": 100.0, "live": 0, "cs": 1}
        engine.native = SimpleNamespace(status=lambda: state)
        engine.settings.native_sound = "Dodge Charger R/T 1969 from inside"
        control = ble_control.ControlServer(engine, [], lambda s: None)
        sent = control._status()
        self.assertEqual(json.loads(sent)["why"], ("OBD dongle: " + "y" * 90)[:70])
        self.assertLessEqual(len(sent) + len(',"svc":"running"'), 512)
        engine.fresh = True
        self.assertNotIn("why", json.loads(control._status()))


class Health(unittest.TestCase):
    """The recorder and its report: what they say about a dropped dongle, low voltage and a power cut."""
    FINE = {"power": 0, "usb": {"1-1": "Vgate [0403:6015] = the OBD dongle", "1-2": "DAC [1:2]"},
            "services": {"virtual-car-sound": "active/running, 0 restarts"}, "bluetooth": True, "temp": 50.0}

    def test_changes(self):
        import health
        said = "\n".join(health.changes(None, self.FINE))
        for part in ("power: fine", "the OBD dongle", "Bluetooth radio: there", "active/running"):
            self.assertIn(part, said)
        self.assertEqual(health.changes(self.FINE, self.FINE), [])
        bad = dict(self.FINE, power=0x50005, usb={"1-2": "DAC [1:2]"}, bluetooth=False, temp=82.0)
        said = "\n".join(health.changes(self.FINE, bad))
        for part in ("LOW VOLTAGE now", "slowed down now", "GONE from port 1-1: Vgate", "MISSING", "HOT"):
            self.assertIn(part, said)
        self.assertIn("no OBD dongle at the start", "\n".join(health.changes(None, bad)))
        self.assertEqual(health.describe(None), "power: unknown")

    def test_report(self):
        import contextlib, io
        import health
        old, new = "a" * 32, "b" * 32
        told = {(old, "-u"): [(9, 0, "health: power: LOW VOLTAGE now (0x50005)"), (10, 0, "car: no OBD adapter found; retrying every 2 s"),
                              (11, 0, "health: alive, up 0 min, 50 C, power: fine (0x0)"), (700, 0, "car: x"), (701, 0, "car: x")],
                (old, "-k"): [(8, 0, "hwmon hwmon1: Undervoltage detected!")], (old, "-n"): [(720, 0, "whatever")],
                (new, "-u"): [(5, 0, "player: first live car data on V8")], (new, "-n"): [(60, 0, "x")]}
        out = io.StringIO()
        with patch("health.entries", lambda boot, *m: iter(told.get((boot, m[0]), []))), contextlib.redirect_stdout(out), \
                patch("health._run", return_value=f"IDX BOOT ID\n -1 {old} Sun\n  0 {new} Mon"):
            health.report()
        first, second = out.getvalue().split("=== start 0")
        for part in ("start -1: ran 12 min", "ENDED SUDDENLY", "NEVER ARRIVED", "low-voltage warnings: 1", "no OBD adapter", "car: x  (x2)"):
            self.assertIn(part, first)
        self.assertNotIn("alive", first)
        self.assertIn("still running", second)
        self.assertIn("car data: yes", second)

    def test_log_replay_keeps_what_happened(self):
        import ble_service
        with tempfile.TemporaryDirectory() as d, patch("ble_control.BLE_SOCKET", d + "/ble"):
            svc = ble_service.BleService()
            svc._add_log("12:00:00 car: no OBD adapter found; retrying every 2 s")
            for i in range(5000):
                svc._add_log(f"12:00:01 player: V8 |   0 km/h pedal   0 % | gear 1   {i} rpm | car no data | 1 underruns")
            self.assertIn("no OBD adapter", svc.backlog[0])
            self.assertEqual(len(svc.backlog), 1 + ble_service.LOG_ROUTINE)
            self.assertIn("4999 rpm", svc.backlog[-1])
            svc._in.close(), svc._out.close()


class Power(unittest.TestCase):
    """restart / reboot, with systemctl, sudo and kill replaced: nothing here is really restarted."""

    def run_it(self, what, results):
        calls = []

        def run(cmd, **_):
            calls.append(cmd)
            return results.pop(0)
        with patch("ble_control.subprocess.run", run), patch("ble_control.os.kill") as kill:
            return ble_control.power(what), calls, kill

    def test_restart(self):
        said, _, kill = self.run_it("restart", [SimpleNamespace(stdout="4321\n")])
        self.assertEqual(said, "")
        kill.assert_called_once_with(4321, ble_control.signal.SIGTERM)
        for pid in ("0\n", "", "1\n"):
            said, _, kill = self.run_it("restart", [SimpleNamespace(stdout=pid)])
            self.assertIn("isn't running", said)
            kill.assert_not_called()

    def test_reboot(self):
        ok, no = SimpleNamespace(returncode=0), SimpleNamespace(returncode=1)
        said, calls, _ = self.run_it("reboot", [ok])
        self.assertEqual((said, calls), ("", [["sudo", "-n", "systemctl", "reboot"]]))
        said, calls, _ = self.run_it("reboot", [no, no])
        self.assertIn("install_service.sh", said)
        self.assertEqual(len(calls), 2)

    def test_bluetooth_service_does_it_itself(self):
        import ble_service
        with tempfile.TemporaryDirectory() as d, patch("ble_control.BLE_SOCKET", d + "/ble"), \
                patch("ble_control.MAIN_SOCKET", d + "/none"), patch("ble_control.power", return_value="No.") as power:
            svc = ble_service.BleService()
            svc._svc, svc._svc_at = "active", time.monotonic()
            svc._command("reboot")
            end = time.monotonic() + 2
            while not svc._notice() and time.monotonic() < end:
                time.sleep(0.01)
            power.assert_called_once_with("reboot")
            self.assertEqual(json.loads(svc._status())["msg"], "No.")
            svc._in.close(), svc._out.close()


if __name__ == "__main__":
    unittest.main()
