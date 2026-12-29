"""Bluetooth Low Energy control for the phone app (android/).

The Pi advertises a BLE service named "VirtualCarSound". No pairing is needed: the app
scans for the service, connects and talks over three characteristics:

  COMMAND  write, UTF-8 text, one command per write:
             voice <name>          switch voice
             volume <0..1>         master volume
             set <key> <value>     effects | virtual_gears | cruise_quiet
                                   (1/0), idle_hum (0..1)
             set realism 0|1       native drive mix bypass
             set mix_<key> <0..1>  load, pedal, cabin, cruise, regen, level, detail
             set eq_<band> <dB>    bass, mid, treble (-12..12): the native engine's EQ
             obd <id> <hdr> <hex>  one read-only query to the car (obd_debug.py), e.g.
                                   "obd 7 7E4 220101"; the reply comes on OBD
             restart               restart the sound engine | reboot: the whole Pi (neither goes
                                   through the engine, so they work when it's stuck)
             voices                send the voice list (on LIST, one name per notification,
                                   then "#end")
             status                send the status now
             testdrive start|stop  with --native-sound: a scripted drive (0-100-0 km/h)
             sweep <dBFS>|stop     with --native-sound: the speaker test (measure_speakers.py)
             gearshifts 0|1        with --native-sound: the native engine's gearbox
             rev <0..1>|off        with --native-sound: rev in place (the app's Rev slider)
           (with --native-sound, "voice" picks one of the native sounds: V8, Hypercar,
           Turbofan, Warp bubble)
  STATUS   read + notify, JSON, about once a second:
             {"v": voice, "vol": volume, "kmh": speed, "info": engine line,
              "car": data fresh?, "why": why not (left out when it is), "sel": the car's selector, P R N D or "", "fx": .., "vg": .., "cq": .., "ih": ..,
              "msg": last problem, e.g. a voice that failed to load ("" when all is well),
              with --native-sound also "nat": {"eq": [bass, mids, treble], "gears": gearbox on, "g": gear, "rpm", "kmh",
              "lim": limiter, "td": test drive stage or "", "ur": underruns, "cpu": %,
              "live": car data, "cs": settled for a steady cruise} -- only the settings
              until the player reports; the
              sounds are on LIST ("voices"))
  LIST     notify: the voice list, as above
  OBD      notify: replies to "obd", JSON cut into pieces, each "<id> <piece> <pieces> <text>"
  TELEMETRY  notify, as soon as each new reading arrives from the car (~25-30 a second;
           at least 25 a second even without one), 10 bytes little-endian -- the car's data,
           raw (not smoothed: the app smooths it itself, so it isn't delayed twice), for apps
           that make the sound themselves (Open Blue plays it through Android Auto):
             u8  version (1)
             u8  flags: bit0 data fresh, bit1 reversing (selector in R)
             u16 speed, km/h x 100
             u8  accelerator pedal, % x 2 (0..200)
             i16 motor rpm, signed (negative in reverse; 0 if unknown)
             i16 battery current, A x 10 (negative = regen / charging; 0 if unknown)
             u8  sequence number (wraps), to spot dropped packets

Every change is saved (settings.json), so the car starts the next drive the same way.
Runs on its own thread with its own asyncio loop; the audio loop reads the shared
Settings object each tick, so a change is picked up within ~20 ms (a voice switch builds
the new voice first, which can take a few seconds the first time).
"""
from __future__ import annotations

import asyncio
import collections
import glob
import time
import json
import math
import os
import signal
import struct
import subprocess
import threading

SERVICE = "7a6b0001-3c1e-4b7a-9d55-2f1c0e5b8a01"
COMMAND = "7a6b0002-3c1e-4b7a-9d55-2f1c0e5b8a01"
STATUS = "7a6b0003-3c1e-4b7a-9d55-2f1c0e5b8a01"
LIST = "7a6b0004-3c1e-4b7a-9d55-2f1c0e5b8a01"
TELEMETRY = "7a6b0005-3c1e-4b7a-9d55-2f1c0e5b8a01"
LOG = "7a6b0006-3c1e-4b7a-9d55-2f1c0e5b8a01"        # notify: the engine's log, a line at a time
OBD = "7a6b0007-3c1e-4b7a-9d55-2f1c0e5b8a01"        # notify: replies to "obd" (last, so the others keep their handles)
OBD_PIECE = 160              # characters of reply per notification (fits any MTU the app negotiates)
OBD_PER_TICK = 2
# with the separate Bluetooth service (ble_service.py): the engine and it talk over these
BLE_SOCKET = "/tmp/vcs-ble.sock"      # to the Bluetooth service: b"T"+packet, b"S"+status, b"V"+voices, b"O"+obd reply
REMOTE_SOCKETS = "/tmp/vcs-remote-"   # + pid + ".sock": desktop remotes over SSH, sent the same (remote_relay.py)
MAIN_SOCKET = "/tmp/vcs-main.sock"    # to the engine: the phone's commands, as text
TELEMETRY_HZ = 25
TELEMETRY_POLL_SEC = 0.004   # how often to look for a new reading to send
NAME = "VirtualCarSound"

MIX_KEYS = ("mix_load", "mix_pedal", "mix_cabin", "mix_cruise", "mix_regen", "mix_level", "mix_detail")
EQ_KEYS = ("eq_bass", "eq_mid", "eq_treble")
EQ_MAX_DB = 12.0
BOOL_KEYS = {"realism", "effects", "virtual_gears", "cruise_quiet"}
FLOAT_KEYS = {"idle_hum", "volume", *MIX_KEYS}


ENGINE_UNIT = "virtual-car-sound"
POWER = ("restart", "reboot")
NOTICE_SEC = 10.0                    # how long a problem with one of those shows in the app


def power(what: str) -> str:
    """Restart the engine's service or reboot this Pi; "" or, in words, why it didn't work."""
    try:
        if what == "restart":
            # it runs as this user and systemd starts it again whenever it ends: no root needed
            shown = subprocess.run(["systemctl", "show", "-p", "MainPID", "--value", ENGINE_UNIT],
                                   capture_output=True, text=True, timeout=5).stdout.strip()
            if not shown.isdigit() or int(shown) <= 1:
                return "The engine isn't running, so there's nothing to restart. Rebooting the Pi starts it."
            os.kill(int(shown), signal.SIGTERM)
            return ""
        # sudo: the one command install_service.sh allows; without it, polkit may still say yes
        for cmd in (["sudo", "-n", "systemctl", "reboot"], ["systemctl", "--no-ask-password", "reboot"]):
            if subprocess.run(cmd, capture_output=True, timeout=10).returncode == 0:
                return ""
        return "The Pi isn't set up to allow a reboot: run  sudo ./install_service.sh  on it once."
    except (OSError, subprocess.TimeoutExpired) as e:
        return f"Couldn't {what}: {e}"


class ControlServer:
    def __init__(self, engine, voice_names, save, log=print):
        self.engine = engine
        self.voices = list(voice_names)
        self.save = save                 # save(settings): persist after a change
        self.log = log
        self.loop: asyncio.AbstractEventLoop | None = None
        self.server = None
        self._stop = threading.Event()
        self._obd_out: collections.deque[bytes] = collections.deque()    # pieces of replies, to notify

    # --- thread / loop -------------------------------------------------------------
    def start(self):
        threading.Thread(target=self._run, name="ble-control", daemon=True).start()

    def stop(self):
        self._stop.set()

    RETRY_SEC = 10.0

    def _run(self):
        """Serve; if Bluetooth isn't there (adapter not up yet at boot, bluetoothd
        restarting, adapter unplugged), keep retrying every RETRY_SEC."""
        failures = 0
        while not self._stop.is_set():
            self.loop = asyncio.new_event_loop()
            try:
                self.loop.run_until_complete(self._serve())
                failures = 0                 # served until stop() or the link went away
            except Exception as e:           # no adapter, BlueZ down, no permission...
                if failures == 0 or failures % 30 == 0:     # don't flood the log
                    self.log(f"bluetooth control unavailable ({e}); retrying every "
                             f"{self.RETRY_SEC:.0f} s")
                failures += 1
            finally:
                if self.server is not None:      # unregister cleanly before retrying
                    try:
                        self.loop.run_until_complete(
                            asyncio.wait_for(self.server.stop(), timeout=5.0))
                    except Exception:
                        pass
                self.server = None
                self.loop.close()
            self._stop.wait(self.RETRY_SEC)

    async def _serve(self):
        from bless import (BlessServer, GATTAttributePermissions as P,
                           GATTCharacteristicProperties as C)
        self.server = BlessServer(name=NAME, loop=self.loop)
        self.server.read_request_func = self._on_read
        self.server.write_request_func = self._on_write
        await self.server.add_new_service(SERVICE)
        await self.server.add_new_characteristic(
            SERVICE, COMMAND, C.write | C.write_without_response, None, P.writeable)
        await self.server.add_new_characteristic(
            SERVICE, STATUS, C.read | C.notify, bytearray(self._status()), P.readable)
        await self.server.add_new_characteristic(
            SERVICE, LIST, C.read | C.notify, bytearray(b"#end"), P.readable)
        await self.server.add_new_characteristic(
            SERVICE, TELEMETRY, C.read | C.notify, bytearray(self._telemetry()), P.readable)
        await self.server.add_new_characteristic(
            SERVICE, LOG, C.read | C.notify, bytearray(b""), P.readable)
        await self.server.add_new_characteristic(
            SERVICE, OBD, C.read | C.notify, bytearray(b""), P.readable)
        await self.server.start()
        self.log(f"bluetooth control: advertising as {NAME!r}")
        quiet, n = 0, 0
        loop_time = self.loop.time
        last_status = loop_time()
        while not self._stop.is_set():
            await asyncio.sleep(TELEMETRY_POLL_SEC)
            now = loop_time()
            self._pump(now)
            if now - last_status < 1.0:  # the rest runs once a second
                continue
            last_status = now
            self._notify(STATUS, self._status())
            n += 1
            if n % 10 == 0:             # health check: BlueZ restarted / adapter gone?
                # either call raises if bluetoothd went away -> _run starts over
                adv = await self.server.is_advertising()
                conn = await self.server.is_connected()
                quiet = 0 if (adv or conn) else quiet + 1
                if quiet >= 2:          # not advertising and nobody connected: re-register
                    raise RuntimeError("advertisement lost")
        await self.server.stop()

    _seen_stamp = None
    _last_sent = 0.0

    def _pump(self, now: float):
        """Every TELEMETRY_POLL_SEC: a new reading goes out straight away; without one, a
        packet at least TELEMETRY_HZ times a second so the app knows we're here."""
        r = getattr(self.engine, "reader", None)
        stamp = getattr(r, "updated_at", None) if r is not None else None
        if stamp != self._seen_stamp or now - self._last_sent >= 1.0 / TELEMETRY_HZ:
            self._seen_stamp = stamp
            self._last_sent = now
            self._notify(TELEMETRY, self._telemetry())
        for _ in range(OBD_PER_TICK):
            if not self._obd_out:
                break
            self._notify(OBD, self._obd_out.popleft())

    # --- the car, for debugging -------------------------------------------------------
    def _obd(self, arg: str):
        """"<id> <hdr> <hex>": one query, answered on OBD when its turn comes."""
        ident, _, rest = arg.partition(" ")

        def reply(result: dict):              # (called on the reader's thread)
            text = json.dumps(result, separators=(",", ":"))
            pieces = [text[i:i + OBD_PIECE] for i in range(0, len(text), OBD_PIECE)]
            self._obd_out.extend(f"{ident} {i} {len(pieces)} {p}".encode("ascii") for i, p in enumerate(pieces))

        import obd_debug
        hdr, _, cmd = rest.partition(" ")
        link = getattr(self.engine, "link", None)
        obd_debug.ask(getattr(link, "reader", None), hdr, cmd, reply)

    # --- GATT callbacks (called on the loop's thread) -------------------------------
    def _on_read(self, characteristic, **_):
        if str(characteristic.uuid).lower() == STATUS:
            characteristic.value = bytearray(self._status())
        return characteristic.value

    def _on_write(self, characteristic, value, **_):
        if str(characteristic.uuid).lower() != COMMAND:
            return
        try:
            text = bytes(value).decode("utf-8").strip()
        except UnicodeDecodeError:
            return
        self._command(text)

    def _command(self, text: str):
        """A command from the phone: applied here, in the engine's process."""
        if text in POWER:
            return self._power(text)
        self.apply(text)
        if text.startswith("obd "):
            return
        if text == "voices":
            self.loop.create_task(self._send_list())
        else:
            self._notify(STATUS, self._status())

    notice, notice_until = "", 0.0

    def _power(self, what: str):
        def work():
            self.log(f"remote: {what}")
            problem = power(what)
            if problem:
                self.log(problem)
                self.notice, self.notice_until = problem, time.monotonic() + NOTICE_SEC
        threading.Thread(target=work, name=what, daemon=True).start()

    def _notice(self) -> str:
        return self.notice if time.monotonic() < self.notice_until else ""

    def apply(self, text: str):
        """Applies a command to the engine's settings, noting any problem for the app."""
        try:
            reply = self.handle(text)
        except Exception as e:
            reply = f"error: {e}"
        if reply:
            self.log(f"phone: {text!r} -> {reply}")
            if reply != "ok":
                self.engine.message = reply      # shown in the app

    async def _send_list(self):
        for name in self.voices:
            self._notify(LIST, name.encode("utf-8")[:240])
            await asyncio.sleep(0.02)    # let each notification go out
        self._notify(LIST, b"#end")

    def _notify(self, uuid, data: bytes):
        if self.server is None:
            return
        ch = self.server.get_characteristic(uuid)
        if ch is None:
            return
        ch.value = bytearray(data)
        try:
            self.server.update_value(SERVICE, uuid)
        except Exception:
            pass                         # nobody subscribed yet

    # --- commands --------------------------------------------------------------------
    def handle(self, text: str) -> str | None:
        """Apply one command to the shared Settings; returns a short log line."""
        s = self.engine.settings
        parts = text.split(maxsplit=1)
        if not parts:
            return None
        cmd, arg = parts[0].lower(), (parts[1] if len(parts) > 1 else "")
        if cmd in ("voices", "status"):
            return None
        if cmd == "obd":
            self._obd(arg)
            return None
        if cmd == "testdrive":                   # the native player's scripted drive (start / stop)
            native = getattr(self.engine, "native", None)
            if native is None:
                return "no test drive: the Pi isn't playing the sound"
            native.command(f"testdrive {'stop' if arg.strip() == 'stop' else 'start'}")
            return "ok"
        if cmd == "sweep":
            native = getattr(self.engine, "native", None)
            if native is None:
                return "no sweep: the Pi isn't playing the sound"
            native.command("sweep stop" if arg.strip() == "stop" else f"sweep {max(-48.0, min(-6.0, float(arg))):.1f}")
            return "ok"
        if cmd in ("gearshifts", "rev"):
            native = getattr(self.engine, "native", None)
            if native is None:
                return f"no {cmd}: the Pi isn't playing the sound"
            if cmd == "rev":                     # momentary, not saved
                a = arg.strip()
                native.command("rev off" if a == "off" else f"rev {max(0.0, min(1.0, float(a))):.2f}")
                return None
            s.native_gears = arg.strip() in ("1", "true", "on")
        elif cmd == "voice":
            if getattr(self.engine, "native", None) is not None:
                import native_sound
                arg = native_sound.ALIASES.get(arg, arg)     # an older app's "Flat-6": the V8 now
            if arg not in self.voices:
                return f"unknown voice {arg!r}"
            if getattr(self.engine, "native", None) is not None:
                s.native_sound = arg
            else:
                s.voice = arg
        elif cmd == "volume":
            s.volume = max(0.0, min(1.0, float(arg)))
        elif cmd == "set":
            key, _, val = arg.partition(" ")
            if key in BOOL_KEYS:
                setattr(s, key, val.strip() in ("1", "true", "on"))
            elif key in EQ_KEYS:
                db = float(val)
                if not math.isfinite(db):
                    return f"{key}: not a number of dB"
                setattr(s, key, max(-EQ_MAX_DB, min(EQ_MAX_DB, db)))
            elif key in FLOAT_KEYS:
                setattr(s, key, max(0.0, min(1.0, float(val))))
            else:
                return f"unknown setting {key!r}"
        else:
            return f"unknown command {cmd!r}"
        self.save(s)
        return "ok"

    _seq = 0

    def _telemetry(self, native=False) -> bytes:
        """The car's data as a 10-byte packet (layout in the module docstring)."""
        e = self.engine
        r = getattr(e, "reader", None)
        # the raw reading when there is one: the Pi's own smoothing is for its own sound
        raw_speed = getattr(r, "speed", None) if r else None
        raw_pedal = getattr(r, "pedal", None) if r else None
        live = bool(e.fresh) and raw_speed is not None and raw_pedal is not None
        speed = raw_speed if live else e.speed
        pedal = raw_pedal / 100.0 if live else getattr(e, "pedal_n", 0.0)
        rpm = getattr(r, "motor_rpm_signed", None) if r else None
        amps = getattr(r, "battery_current", None) if r else None
        events = getattr(e, "events", None)
        flags = (1 if e.fresh else 0) | (2 if events is not None and events.reverse else 0)
        # Only the Pi socket uses flag bits 2..7 for BMS sample age.
        # Zero means unavailable. The phone still gets the original protocol.
        if native and live and amps is not None:
            age = time.monotonic() - getattr(r, "rpm_at", 0)
            if 0 <= age < 1.5:
                flags |= (1 + int(age * 40)) << 2
        self._seq = (self._seq + 1) & 0xFF
        clamp = lambda v, lo, hi: max(lo, min(hi, int(round(v))))
        return struct.pack("<BBHBhhB", 1, flags,
                           clamp(speed * 100, 0, 65535),
                           clamp(pedal * 200, 0, 200),
                           clamp(rpm or 0, -32768, 32767),
                           clamp((amps or 0) * 10, -32768, 32767),
                           self._seq)

    def _status(self) -> bytes:
        e, s = self.engine, self.engine.settings
        info = (e.info or "").strip()
        native = getattr(e, "native", None)
        st = {"v": s.native_sound if native is not None else s.voice, "vol": round(s.volume, 2), "kmh": round(e.speed, 1),
              "info": info[:60], "car": bool(e.fresh), "sel": getattr(getattr(e, "reader", None), "gear", None) or "", "fx": s.effects,
              "vg": s.virtual_gears, "cq": s.cruise_quiet, "ih": round(s.idle_hum, 2),
              "msg": (self._notice() or getattr(e, "message", "") or "")[:90]}
        if not e.fresh and getattr(e, "link", None) is not None:
            from car_data import why_no_data
            why = why_no_data(e.link)
            if why:
                st["why"] = why
        if native is not None:
            st["info"] = ""                      # the player's state is in "nat"; one notification holds 512 bytes
            nat = {"eq": [round(getattr(s, k), 1) for k in EQ_KEYS], "gears": bool(s.native_gears), "real": s.realism,
                   "mix": [round(100 * getattr(s, k)) for k in MIX_KEYS]}
            p = native.status()
            if p:
                nat.update({k: p[k] for k in ("g", "rpm", "kmh", "lim", "td", "ur", "cpu", "live", "cs") if k in p})
            st["nat"] = nat
        return json.dumps(st, separators=(",", ":")).encode("utf-8")


class ControlBridge(ControlServer):
    """The engine's side when Bluetooth runs as its own service (ble_service.py,
    virtual-car-sound-ble): the same commands, telemetry and status, over local sockets
    instead of a GATT server here. So the phone stays connected while the engine restarts,
    updates or is stuck -- and can read its log."""

    _remotes: list[str] = []
    _looked = 0.0
    VOICES_EVERY_SEC = 5.0               # so a restarted Bluetooth service soon has the list

    def start(self):
        import socket as _socket
        self._in = _socket.socket(_socket.AF_UNIX, _socket.SOCK_DGRAM)
        try:
            os.unlink(MAIN_SOCKET)
        except FileNotFoundError:
            pass
        self._in.bind(MAIN_SOCKET)
        self._in.setblocking(False)
        self._out = _socket.socket(_socket.AF_UNIX, _socket.SOCK_DGRAM)
        self._out.setblocking(False)
        threading.Thread(target=self._bridge, name="ble-bridge", daemon=True).start()
        self.log("bluetooth: through the separate Bluetooth service")

    def stop(self):
        self._stop.set()

    def _send(self, kind: bytes, data: bytes):
        try:
            self._out.sendto(kind + data, BLE_SOCKET)
        except OSError:
            pass                          # the Bluetooth service isn't up (yet): the next one gets through
        now = time.monotonic()
        if now - self._looked >= 1.0:
            self._looked = now
            self._remotes = glob.glob(REMOTE_SOCKETS + "*.sock")
        for path in list(self._remotes):
            try:
                self._out.sendto(kind + data, path)
            except BlockingIOError:
                pass                      # a slow remote misses this one: never waited for
            except OSError:               # it's gone without tidying up
                self._remotes.remove(path)
                try:
                    os.unlink(path)
                except OSError:
                    pass

    def _notify(self, uuid, data: bytes):
        if uuid == TELEMETRY:
            self._send(b"T", data)
        elif uuid == STATUS:
            self._send(b"S", data)
        elif uuid == OBD:
            self._send(b"O", data)

    def _bridge(self):
        import time as _time
        last_status = last_voices = 0.0
        while not self._stop.is_set():
            _time.sleep(TELEMETRY_POLL_SEC)
            now = _time.monotonic()
            while True:                   # the phone's commands, relayed by the Bluetooth service
                try:
                    msg = self._in.recv(1024)
                except (BlockingIOError, OSError):
                    break
                text = msg.decode("utf-8", "replace").strip()
                if not text:
                    continue
                if text != "voices":
                    self.apply(text)
                if text.startswith("obd "):
                    continue
                self._send(b"V", json.dumps(self.voices).encode("utf-8"))
                self._send(b"S", self._status())
            self._pump(now)
            if now - last_status >= 1.0:
                last_status = now
                self._send(b"S", self._status())
            if now - last_voices >= self.VOICES_EVERY_SEC:
                last_voices = now
                self._send(b"V", json.dumps(self.voices).encode("utf-8"))
        try:
            os.unlink(MAIN_SOCKET)
        except OSError:
            pass


BLE_UNIT_FILE = "/etc/systemd/system/virtual-car-sound-ble.service"


def make_control(engine, voice_names, save, log=print):
    """The engine's Bluetooth: through the separate Bluetooth service when it's installed
    (install_service.sh), else a GATT server in this process, as before."""
    if os.path.exists(BLE_UNIT_FILE):
        return ControlBridge(engine, voice_names, save, log=log)
    return ControlServer(engine, voice_names, save, log=log)
