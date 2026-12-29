"""Reading the car and passing it on, with no audio in Python.

Everything main.py --native-sound needs: the car link, the settings the phone changes, the
background updates and the loop that feeds the native player and the phone. Kept apart from
main.py so that start doesn't load numpy, signalflow and every Python voice first (seconds
on a Pi). Don't import those here.
"""
import json
import math
import os
import signal
import threading
import time
import traceback
from dataclasses import dataclass
from pathlib import Path

from drive_events import DriveEvents

MAX_PEDAL = 1.0
TICK_ERRORS_RESTART = 500        # ~10 s: give up and let systemd restart the program
REGEN_FADE = 0.35            # pedal travel over which regen fades out
# Pedal and speed arrive together at ~30 Hz from the VCU (obd.IoniqReader). Speed is whole
# km/h, so it is smoothed into a glide before becoming pitch; the pedal gets a lighter touch
# so tip-ins still register as fast presses.
CAR_RPM_MAX = 10000          # pitch-range top in car mode (~130 km/h at the ratio below)
RPM_PER_KMH = 77.0           # starting guess: 10.65:1 reduction, ~2.29 m tyre circumference.
                             # Refined live from the battery module's motor rpm.
RATIO_LEARN = 0.1            # how far each rpm sample moves the ratio estimate
RATIO_MIN_KMH = 15.0         # below this, whole-km/h rounding makes the ratio too noisy
CAR_SPEED_SMOOTH_SEC = 0.15
CAR_PEDAL_SMOOTH_SEC = 0.05
DEFAULT_VOICE = "Jetsons i3 (recording)"
DATA_ONLY_CRUISE_EVERY = 30      # battery-block reads above 15 km/h with --data-only (~1 s)
PI_BUFFER_FRAMES = 512


def device_output_volume_alsa(card, log=print):
    """Set a selected ALSA card's playback volume to 90%; return whether it worked.

    card is an ALSA card number or ID (for example, 1 or "Audio"), not a PCM
    device string such as "plughw:CARD=Audio".
    """
    import subprocess

    for control in ("Headphone", "Speaker", "Master"):
        try:
            result = subprocess.run(
                ["amixer", "-c", str(card), "sget", control],
                capture_output=True, text=True, check=False,
            )
            capabilities = next((line.split(":", 1)[1].split()
                                 for line in result.stdout.splitlines()
                                 if line.strip().startswith("Capabilities:")), [])
            if result.returncode or "pvolume" not in capabilities:
                continue
            # Use alsamixer's perceptual mapping so its display also reads 90%.
            command = ["amixer", "-M", "-c", str(card), "sset", control, "90%"]
            if "pswitch" in capabilities:
                command.append("unmute")
            result = subprocess.run(command, capture_output=True, text=True, check=False)
        except OSError as exc:
            log(f"audio: could not run amixer: {exc}")
            return False
        if result.returncode:
            log(f"audio: could not set {control} on ALSA card {card}: "
                f"{result.stderr.strip() or 'amixer failed'}")
            return False
        levels = [line.strip() for line in result.stdout.splitlines()
                  if "Playback" in line and "[" in line]
        log(f"audio: requested 90% mapped volume on ALSA card {card} {control}"
            + (f"; {'; '.join(levels)}" if levels else ""))
        return True

    log(f"audio: no supported playback volume control found on ALSA card {card}")
    return False


def set_usb_output_volume(device, log=print):
    """Resolve a selected output to a USB ALSA card and set its playback volume."""
    import re

    if not device or device.lower() == "default":
        log("audio: cannot identify an ALSA card for the default output; volume unchanged")
        return
    try:
        lines = Path("/proc/asound/cards").read_text().splitlines()
    except OSError as exc:
        log(f"audio: cannot read ALSA cards; volume unchanged: {exc}")
        return

    cards = []
    for line in lines:
        match = re.match(r"\s*(\d+)\s+\[([^]]+)\]\s*:\s*(.*)", line)
        if match and "usb-audio" in match.group(3).lower():
            number, card_id, description = match.groups()
            cards.append((number, card_id.strip(), description.split(" - ", 1)[-1].strip()))

    card_match = re.search(r"(?:^|[:,])CARD=([^,\s]+)", device, re.IGNORECASE)
    hw_match = re.search(r"\b(?:plug)?hw:([^,()\s]+)(?:[,)]|$)", device, re.IGNORECASE)
    if card_match or hw_match:
        identifier = (card_match or hw_match).group(1).lower()
        matches = [card for card in cards if identifier in (card[0].lower(), card[1].lower())]
    else:
        name = device.lower()
        matches = [card for card in cards if card[2] and card[2].lower() in name]

    if len(matches) == 1:
        device_output_volume_alsa(matches[0][1], log=log)
    else:
        log(f"audio: could not uniquely match output {device!r} to a USB ALSA card; "
            "volume unchanged")


class CarInput:
    """Turns the reader's latest samples into smooth (rpm, pedal) for the sound.

    Pitch comes from speed x rpm-per-km/h rather than from the battery module's rpm
    directly: speed updates ~6x more often. The rpm samples only calibrate the ratio.
    If the link goes quiet, the pedal falls to 0 so the sound coasts instead of sticking.
    """

    def __init__(self, reader, ratio=RPM_PER_KMH):
        self.reader = reader
        self.ratio = ratio
        self.speed = 0.0
        self.pedal = 0.0
        self._rpm_seen = 0.0

    def step(self, dt):
        r = self.reader
        fresh = r.fresh and r.speed is not None and r.pedal is not None
        target_speed = r.speed if fresh else self.speed
        target_pedal = (r.pedal / 100.0) * MAX_PEDAL if fresh else 0.0
        if dt > 0:
            self.speed += (target_speed - self.speed) * (1.0 - math.exp(-dt / CAR_SPEED_SMOOTH_SEC))
            self.pedal += (target_pedal - self.pedal) * (1.0 - math.exp(-dt / CAR_PEDAL_SMOOTH_SEC))

        # New motor-rpm sample taken while moving with fresh speed -> nudge the ratio
        if (r.rpm_at != self._rpm_seen and r.motor_rpm and fresh
                and r.speed >= RATIO_MIN_KMH and abs(r.rpm_at - r.updated_at) < 0.15):
            self.ratio += RATIO_LEARN * (r.motor_rpm / r.speed - self.ratio)
        self._rpm_seen = r.rpm_at
        return self.speed * self.ratio, self.pedal, fresh


class CarLink:
    """Owns the OBD adapter: connects in the background, and reconnects if it goes away.

    Nothing here blocks the caller, so audio can start (and the chime play) while the
    adapter is still being found and initialised. `reader` is None until connected.
    """
    RETRY_SEC = 2.0          # between connection attempts
    DEAD_AFTER_SEC = 10.0    # connected but no fresh data this long -> reopen the adapter

    def __init__(self, port=None, rpm_every=4, log=print, cruise_every=None):
        self.port = port
        self.rpm_every = rpm_every
        self.cruise_every = cruise_every
        self.log = log
        self.reader = None
        self.elm = None
        self.state = "connecting"
        self.problem = ""        # why not, in a few words
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, name="car-link", daemon=True)

    def start(self):
        self._thread.start()
        return self

    def _connect(self):
        import obd
        elm = obd.Elm327(self.port).open()
        try:
            elm.init(fast=True, protocol=6)
        except Exception:
            elm.close()
            raise
        reader = obd.IoniqReader(elm, rpm_every=self.rpm_every, cruise_every=self.cruise_every)
        reader.start()
        self.elm, self.reader = elm, reader
        self.log(f"car: adapter on {elm.port}, low-latency USB "
                 f"{'on' if elm.low_latency else 'OFF'}")

    def _drop(self):
        reader, elm = self.reader, self.elm
        self.reader = self.elm = None
        if reader:
            reader.stop()
            reader.join(timeout=1.0)
        if elm:
            try:
                elm.close()
            except Exception:
                pass

    def _run(self):
        while not self._stop.is_set():
            try:
                self._run_once()
            except Exception as e:          # a bug here must not end reconnecting for good
                self.log(f"car: link thread error {e!r}; restarting the link")
                self._drop()
                self._stop.wait(self.RETRY_SEC)
        self._drop()

    def _run_once(self):
        last_err = None
        while not self._stop.is_set():
            if self.reader is None:
                try:
                    self._connect()
                    self.state, self.problem, last_err = "connected", "", None
                    seen = time.monotonic()
                except Exception as e:      # no adapter yet, permissions, car asleep...
                    self.state, self.problem = "connecting", (str(e).splitlines() or [repr(e)])[0][:90]
                    if str(e) != last_err:  # log each distinct problem once
                        self.log(f"car: {e}; retrying every {self.RETRY_SEC:.0f} s")
                        last_err = str(e)
                    self._stop.wait(self.RETRY_SEC)
                    continue
            if self.reader.fresh:
                seen = time.monotonic()
                self.state = "live"
            else:
                self.state = "no data"
                if time.monotonic() - seen > self.DEAD_AFTER_SEC:
                    self.log(f"car: no data for {self.DEAD_AFTER_SEC:.0f} s "
                             f"({self.reader.last_error or 'no reply'}); reopening the adapter")
                    self._drop()
                    continue
            self._stop.wait(0.25)

    def stop(self):
        self._stop.set()
        if self._thread.is_alive():
            self._thread.join(timeout=2.0)


class _NoData:
    """Stands in for the reader while the adapter is (re)connecting."""
    fresh = False
    speed = pedal = motor_rpm = motor_rpm_signed = battery_current = soc = None
    gear = None
    rpm_at = updated_at = 0.0


class _LinkReader:
    """Lets CarInput read whichever reader the link currently has."""

    def __init__(self, link):
        self.link = link

    def __getattr__(self, name):
        return getattr(self.link.reader or _NoData, name)


@dataclass
class Settings:
    """What a user can change while it runs (GUI today, a phone app later)."""
    voice: str = DEFAULT_VOICE
    effects: bool = True
    cruise_quiet: bool = True
    virtual_gears: bool = True
    reverse_test: bool = False
    idle_hum: float = 0.0          # level kept at a standstill after the fade (0 = silent)
    volume: float = 1.0            # master volume (the phone app's slider)
    # --native-sound: the native engine's own sound and gearbox (not the Python voices')
    native_sound: str = "V8"
    native_gears: bool = True
    realism: bool = True
    mix_load: float = 0.8
    mix_pedal: float = 0.65
    mix_cabin: float = 0.6
    mix_cruise: float = 1.0
    mix_regen: float = 0.85
    mix_level: float = 1.0
    mix_detail: float = 0.45
    # the native engine's bass / mids / treble, dB (-12..12)
    eq_bass: float = 0.0
    eq_mid: float = 0.0
    eq_treble: float = 0.0


# Settings the phone changes are saved here and restored at the next start, so the car
# comes up the way it was left. Only the fields below are stored.
SETTINGS_FILE = Path.home() / ".config" / "virtual-car-sound" / "settings.json"
SAVED_FIELDS = ("voice", "volume", "effects", "virtual_gears", "cruise_quiet",
                "idle_hum", "native_sound", "native_gears", "realism", "mix_load", "mix_pedal",
                "mix_cabin", "mix_cruise", "mix_regen", "mix_level", "mix_detail",
                "eq_bass", "eq_mid", "eq_treble")


def sd_notify(message: str):
    """Tell systemd how we are (READY=1, WATCHDOG=1, STATUS=...). No-op outside systemd."""
    addr = os.environ.get("NOTIFY_SOCKET")
    if not addr:
        return
    import socket
    if addr.startswith("@"):
        addr = "\0" + addr[1:]
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s:
            s.connect(addr)
            s.sendall(message.encode())
    except OSError:
        pass


def save_settings(settings, path=None):
    path = Path(path or SETTINGS_FILE)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".tmp")
    with open(tmp, "w") as f:
        f.write(json.dumps({k: getattr(settings, k) for k in SAVED_FIELDS}, indent=1))
        f.flush()
        os.fsync(f.fileno())               # on the card before the swap (power cuts)
    tmp.replace(path)                      # atomic: a power cut never leaves half a file


def load_settings(settings, path=None, log=print, voices=None):
    """Apply a saved settings file over `settings` (voices not in `voices`, if given, are
    ignored). Without the list a saved voice is kept as it is, for the Python audio mode."""
    path = Path(path or SETTINGS_FILE)
    if not path.exists():
        return settings
    try:
        saved = json.loads(path.read_text())
    except (OSError, ValueError) as e:
        log(f"settings: ignoring {path}: {e}")
        return settings
    for k in SAVED_FIELDS:
        if k in saved and (k != "voice" or voices is None or saved[k] in voices):
            setattr(settings, k, type(getattr(settings, k))(saved[k]))
    log(f"settings: restored from {path}")
    return settings


def why_no_data(link) -> str:
    """Why there's no car data, in a few words for the apps; "" when there is (or in desk mode)."""
    if link is None or (link.reader is not None and link.reader.fresh):
        return ""
    problem = getattr(link, "problem", "")
    if link.reader is not None:
        return "The OBD dongle works, but the car isn't answering. Is the car on?"
    if not problem:
        return "Connecting to the OBD dongle"
    if "no OBD adapter" in problem:
        return "OBD dongle not found on the Pi's USB"
    if "not readable" in problem:
        return "The Pi isn't allowed to use the OBD dongle"
    if "could not open" in problem:
        return "The OBD dongle is there, but won't open"
    return f"OBD dongle: {problem}"[:70]


def car_summary(self):
    """One line about the car link, or None in desk mode."""
    if not self.link:
        return None
    r = self.link.reader
    if r is None:
        why = getattr(self.link, "problem", "")
        return f"car: {self.link.state}" + (f" ({why})" if why else "")
    if r.fresh:
        amps = "?" if r.battery_current is None else f"{r.battery_current:+.0f}"
        rpm_s = "?" if r.motor_rpm_signed is None else f"{r.motor_rpm_signed:+.0f}"
        soc = "" if r.soc is None else f" | SOC {r.soc:.0f}%"
        return (f"car {r.rate_hz:4.1f} Hz | {r.speed:3.0f} km/h | pedal {r.pedal:5.1f} % "
                f"| {r.gear or 'gear ?'} | battery {amps} A | motor {rpm_s} rpm{soc}")
    return f"car: no data ({r.errors} errors) {r.last_error[:40]}"


class DataEngine:
    """Data-only stand-in for Engine: reads the car, plays nothing.

    For when the sound comes from the phone (Open Blue over Android Auto) and the Pi only
    relays the car's data -- so it runs on a board with no audio output at all (Pi Zero 2 W).
    Gives the Bluetooth server the same fields as Engine (speed, pedal_n, fresh, reader,
    events, settings, message, info), smoothed the same way, with no audio graph or voices.
    """
    current = None

    def __init__(self, settings, car_link, log=print):
        self.settings = settings
        self.log = log
        self.link = car_link
        self.reader = _LinkReader(car_link)
        self.car = CarInput(self.reader)
        self.events = DriveEvents()
        self.speed = 0.0
        self.pedal_n = 0.0
        self.fresh = False
        self.info = "data only: the sound plays on the phone"
        self.message = ""
        self._last = None

    def tick(self, now=None):
        now = time.monotonic() if now is None else now
        dt = 0.02 if self._last is None else now - self._last
        self._last = now
        _, pedal, fresh = self.car.step(dt)
        r = self.reader
        speed = self.car.speed
        pedal_n = max(0.0, min(1.0, pedal / MAX_PEDAL))
        # reverse (and regen) detection, the same as when the Pi plays the sound
        self.events.step(dt, speed, pedal_n, fresh, current=r.battery_current,
                         gear=r.gear, data_age=now - r.rpm_at,
                         reverse_test=self.settings.reverse_test, virtual_gears=False,
                         regen_fade=REGEN_FADE)
        self.speed, self.pedal_n, self.fresh = speed, pedal_n, fresh

    def status(self):
        return (f"{self.speed:5.1f} km/h   pedal {self.pedal_n * 100:3.0f} %"
                + ("   REVERSE" if self.events.reverse else ""))

    car_summary = car_summary


class BackgroundUpdate:
    """Keeps trying to update from GitHub after the start, for a Pi whose Wi-Fi comes up late.

    Native and data-only start from disk. Wait until the engine is running
    before checking GitHub or building the player, then retry if Wi-Fi is late.
    An update or a rebuilt player applies at the next start -- straight away if the car isn't
    sending data (parked), never mid-drive.
    """
    FIRST_CHECK_SEC, RETRY_SEC, TRIES = 15.0, 60.0, 30

    def __init__(self, log, cue=None):
        self.log = log
        self.cue = cue or (lambda name: None)   # spoken status on the Pi's speakers (native sound)
        self.pending = False             # updated: a restart applies it
        self._stop = threading.Event()

    def start(self):
        threading.Thread(target=self._run, name="update", daemon=True).start()

    def stop(self):
        self._stop.set()

    def _run(self):
        import subprocess
        script = Path(__file__).resolve().parent / "update.sh"
        for attempt in range(self.TRIES):
            if self._stop.wait(self.RETRY_SEC if attempt else self.FIRST_CHECK_SEC):
                return
            # --build: the native player is rebuilt here, in the background, not at boot.
            # Its output line by line, as it happens, so each step can be heard (cues).
            out = ""
            try:
                proc = subprocess.Popen([str(script), "--build"], stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True)
                for line in proc.stdout:
                    out += line
                    line = line.rstrip()
                    if "offline" not in line:    # tried every minute while offline: not worth a line each
                        self.log(line)
                    if "update: updated" in line:
                        self.cue("update")
                    elif "building the native player (" in line:
                        self.cue("build")
                    elif "rebuilt the native player" in line:
                        self.cue("ready")
                    elif "failed" in line and "keeping the old one" in line:
                        self.cue("problem")
                proc.wait(timeout=4000)
            except (OSError, subprocess.TimeoutExpired) as e:
                self.log(f"update: couldn't run update.sh ({e})")
                return
            if "update: updated" in out or "rebuilt the native player" in out:
                self.pending = True
                self.log("update: applies at the next start (now, if the car is off)")
            if "offline" in out:
                continue                 # no network yet: try again later
            return


def run_data_only(args, settings, link, native=None, voices=()):
    """No sound in Python: read the car and send its data to the phone over Bluetooth LE --
    and, with native (--native-sound), to the native sound player on the Pi as well."""
    t0 = time.monotonic()



    def log(msg):
        print(f"[{time.monotonic() - t0:6.1f}s] {msg}", flush=True)

    log("starting car link")
    link.log = log
    link.start()
    engine = DataEngine(settings, link, log=log)
    voices = list(voices)
    if native is not None:
        import native_sound
        native.log = log
        engine.native = native
        native.start()               # first: opening the speaker needs none of what follows
        import packs
        packs_seen = packs.stamp()
        native.patches = native_sound.EV_PATCHES | packs.installed()
        voices = list(native_sound.SOUNDS) + list(native.patches)    # what the phone can pick from
        settings.native_sound = native_sound.ALIASES.get(settings.native_sound, settings.native_sound)
        if settings.native_sound not in voices:
            settings.native_sound = native_sound.DEFAULT_SOUND
        if native.patches:
            log(f"native sound: {len(native.patches)} bundled and installed patches")
    import ble_control
    control = ble_control.make_control(engine, voices, save_settings, log=log)
    control.start()

    stop = threading.Event()
    for sig in (signal.SIGTERM, signal.SIGINT):
        signal.signal(sig, lambda *_: stop.set())

    if native is not None:
        def watch_packs():
            # a sound pack dropped in the inbox or on a stick (packs.py): unpacked while running,
            # its sounds added to the phone's list (which is sent again every few seconds)
            # -- and one deleted by hand taken off it
            seen = packs_seen
            while not stop.wait(5.0):
                try:
                    added, now = packs.install_waiting(log), packs.stamp()
                    if not added and now == seen:
                        continue
                    if not added:
                        log("packs: the packs folder was changed by hand; reading it again")
                    seen = now
                    native.patches = native_sound.EV_PATCHES | packs.installed()
                    control.voices[:] = list(native_sound.SOUNDS) + list(native.patches)
                    native._sent.pop("sound", None)       # a pack replaced: its patch is loaded afresh
                    native.command("patch ")              # (the player forgets which one it has)
                    if settings.native_sound not in control.voices:
                        settings.native_sound = native_sound.DEFAULT_SOUND
                except Exception as e:                    # never the engine's problem
                    log(f"packs: {e}")
        threading.Thread(target=watch_packs, name="packs", daemon=True).start()

    log("running: car -> " + ("the native sound player and " if native else "") +
        "the phone over Bluetooth; Ctrl+C / SIGTERM to stop")
    period, next_t, last_log, last_ping, errors = 0.02, time.monotonic(), 0.0, 0.0, 0
    last_stamp = None
    if native is not None:
        period = 0.004               # look for new readings often: the player plays them at once
    restart_reason = None
    updater = BackgroundUpdate(log, cue=(lambda name: native.command(f"cue {name}")) if native is not None else None)
    updater.start()
    quiet_since = time.monotonic()      # since when the car has sent no data (for applying an update)
    sd_notify("READY=1")
    sd_notify("STATUS=native sound: playing on the Pi, sending car data to the phone" if native is not None
              else "STATUS=data only: sending car data to the phone")
    try:
        while not stop.is_set():
            now = time.monotonic()
            try:
                engine.tick(now)
                if native is not None:
                    # each new reading to the player as soon as it's here (as to the phone)
                    r = engine.reader
                    stamp = getattr(r, "updated_at", None) if r is not None else None
                    if stamp != last_stamp:
                        last_stamp = stamp
                        native.telemetry(control._telemetry(native=True))
                    native.settings(settings)
                errors = 0
            except Exception as e:      # one bad tick must not stop the data
                errors += 1
                if errors == 1 or errors % 250 == 0:
                    log(f"error ({errors} in a row): {e!r}\n{traceback.format_exc()}")
                if errors >= TICK_ERRORS_RESTART:
                    restart_reason = f"keeps failing ({e!r})"
                    break
            if now - last_ping >= 2.0:  # systemd kills and restarts us if these stop
                last_ping = now
                sd_notify("WATCHDOG=1")
            if args.log_every and now - last_log >= args.log_every:
                last_log = now
                log(f"{engine.status().strip()}   | {engine.car_summary()}")
            # an update came down while running: apply it once the car has been quiet a minute
            # (parked, not driving, no test drive) -- a restart, which takes a few seconds
            testing = native is not None and bool((native.status() or {}).get("td"))
            if engine.fresh or testing:
                quiet_since = now
            elif updater.pending and now - quiet_since > 60.0:
                restart_reason = "applying the update"
                break
            next_t += period
            delay = next_t - time.monotonic()
            if delay > 0:
                stop.wait(delay)
            else:
                next_t = time.monotonic()
    finally:
        log("stopping")
        sd_notify("STOPPING=1")
        updater.stop()
        control.stop()
        link.stop()
        if native is not None:
            native.stop()
    if restart_reason:
        log(f"{restart_reason}: restarting")
        raise SystemExit(75)


def build_parser():
    import argparse

    ap = argparse.ArgumentParser(description="Jetson/EV motor sound synthesis")
    ap.add_argument("--rpm-max", type=float, default=None,
                    help="top of the pitch range in motor rpm (default %d, ~130 km/h). "
                         "A real EV motor spins far faster than the synthetic Jetson (an "
                         "E-GMP car is around 15000), and the pitch mapping stretches over "
                         "whatever you give it here" % CAR_RPM_MAX)
    ap.add_argument("--voice", default=DEFAULT_VOICE, metavar="NAME",
                    help="starting voice; a unique part of the name is enough, e.g. 'v8' "
                         "(see --list-voices)")
    ap.add_argument("--list-voices", action="store_true", help="print the voices and exit")
    # removed; still taken (and ignored) so an old VCS_ARGS doesn't stop the service starting
    ap.add_argument("--small-speaker", "--no-small-speaker", action="store_true", help=argparse.SUPPRESS)
    ap.add_argument("--effects", action=argparse.BooleanOptionalAction, default=True,
                    help="drive effects: launch, regen shimmer, reverse tone, power-on chime")
    ap.add_argument("--idle-hum", type=float, default=0.0, metavar="LEVEL",
                    help="at a standstill, fade to this level instead of silence (0-1, "
                         "default 0: idle for 3 s after stopping, then fade out)")
    ap.add_argument("--cruise-quiet", action=argparse.BooleanOptionalAction, default=True,
                    help="ease the voice down 6 dB once speed holds steady (+-5 km/h) for 4 s")
    ap.add_argument("--virtual-gears", action=argparse.BooleanOptionalAction, default=True,
                    help="virtual gear shifts: pitch climbs per gear, drops on upshift "
                         "(on by default; --no-virtual-gears for a smooth single gear)")
    ap.add_argument("--car", action="store_true",
                    help="drive pedal and pitch from the car over OBD (IONIQ 5 / E-GMP)")
    ap.add_argument("--port", default=None, help="OBD adapter port (default: autodetect)")
    ap.add_argument("--rpm-every", type=int, default=None,
                    help="with --car: read motor rpm every Nth cycle to calibrate the "
                         "rpm/km/h ratio (0 = never; pedal+speed then run at ~33 Hz). "
                         "Default 4, or 8 with --data-only: each rpm read holds up the "
                         "pedal ~95 ms, and the phone hardly needs it")
    hl = ap.add_argument_group("headless (Raspberry Pi)")
    hl.add_argument("--bluetooth", action="store_true",
                    help="accept control from the phone app over Bluetooth LE (ble_control.py)")
    hl.add_argument("--headless", action="store_true",
                    help="no window: chime at start-up, connect to the car in the background "
                         "and keep reconnecting; logs status lines to stdout")
    hl.add_argument("--data-only", action="store_true",
                    help="no sound: just read the car and send its data to the phone over "
                         "Bluetooth LE (Open Blue plays the sound). Implies --headless --car "
                         "--bluetooth; needs no speaker, so it runs on a Pi Zero 2 W")
    hl.add_argument("--native-sound", action="store_true",
                    help="the Pi plays the sound with the native engine (soundcore/: the same "
                         "sounds as Open Blue) to --output-device (default: the first USB sound "
                         "card), and still sends the car's data to the phone. Implies --headless "
                         "--car --bluetooth")
    hl.add_argument("--demo", action="store_true",
                    help="with --headless and no --car: loop a scripted 40 s drive")
    ap.add_argument("--output-device", default=None,
                    help="audio output: any unique part of a device name (see --list-devices). "
                         "Default: the first USB audio device, else the system default; "
                         "'default' forces the system default")
    ap.add_argument("--list-devices", action="store_true",
                    help="print the audio output devices and exit")
    ap.add_argument("--buffer-size", type=int, default=None,
                    help="audio buffer in frames (default 256, or %d on a Pi); raise it "
                         "(1024) if it crackles" % PI_BUFFER_FRAMES)
    hl.add_argument("--no-boot-chime", action="store_true",
                    help="headless: don't chime at start-up (it still chimes when car data "
                         "first appears)")
    hl.add_argument("--log-every", type=float, default=5.0,
                    help="headless: seconds between status lines (0 = quiet)")
    return ap


def make_link(args):
    # data only: the phone needs the battery block just to spot reverse, so at speed it is
    # read about once a second instead of holding up the pedal several times a second
    quiet = args.data_only or args.native_sound
    if args.rpm_every is None:
        args.rpm_every = 8 if quiet else 4
    return CarLink(args.port, args.rpm_every, cruise_every=DATA_ONLY_CRUISE_EVERY if quiet else None)


def make_settings(args, voice):
    return Settings(voice=voice, effects=args.effects, cruise_quiet=args.cruise_quiet,
                    idle_hum=max(0.0, min(1.0, args.idle_hum)),
                    virtual_gears=args.virtual_gears)


def run_native(args, settings, link):
    import native_sound
    run_data_only(args, settings, link,
                  native=native_sound.NativeSound(args.output_device, gearshifts=args.virtual_gears,
                                                  set_output_volume=set_usb_output_volume))


def native_only(argv):
    """Is this a plain --native-sound start, which needs none of main.py's Python audio?"""
    return "--native-sound" in argv and not {"--list-voices", "--list-devices", "-h", "--help"} & set(argv)


def main():
    """The --native-sound start (main.py hands over to it before loading the Python voices)."""
    args = build_parser().parse_args()
    args.headless = args.car = args.bluetooth = True
    settings = make_settings(args, args.voice)
    load_settings(settings)
    run_native(args, settings, make_link(args))
