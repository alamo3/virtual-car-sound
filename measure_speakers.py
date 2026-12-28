"""Measure the speakers with a measurement mic: frequency response and distortion, left and right.

    .venv/bin/python measure_speakers.py devices
    .venv/bin/python measure_speakers.py run seat --in <source> [--level -30] [--mic 1]      the Pi plays
    .venv/bin/python measure_speakers.py run desk --in <source> --out <sink>                 this computer plays
    .venv/bin/python measure_speakers.py analyse measurements/seat_-30dB.wav

A tone rises from 25 Hz to 20 kHz (8 s) on the left, then the right, and is recorded here. The Pi is
asked over Bluetooth (close the desktop and phone apps), and only plays it while parked. Start quiet
and go up 6 dB at a time; Ctrl-C stops it. A log sweep puts each harmonic at its own time after
deconvolution (Farina), so one recording gives the response and the distortion. Levels are relative, not SPL.
"""
import argparse
import json
import queue
import subprocess
import time
import wave
from pathlib import Path

import numpy as np

SR = 48000
F1, F2, SWEEP = 25.0, 20000.0, 8.0
LEAD, GAP = 1.5, 2.0                    # silence before the first sweep (the noise floor), and after each
RATE = np.log(F2 / F1)
BANDS = [31.5, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000, 1250, 1600, 2000, 2500,
         3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000]
OUT = Path("measurements")


def sweep():
    t = np.arange(int(SWEEP * SR)) / SR
    x = np.sin(2 * np.pi * F1 * SWEEP / RATE * (np.exp(t / SWEEP * RATE) - 1))
    a, b = int(0.1 * SR), int(0.01 * SR)
    x[:a] *= np.sin(np.linspace(0, np.pi / 2, a)) ** 2
    x[-b:] *= np.cos(np.linspace(0, np.pi / 2, b)) ** 2
    return x


def signal(level_db):
    x = sweep() * 10 ** (level_db / 20)
    gap, none = np.zeros(int(GAP * SR)), np.zeros(len(x))
    lead = np.zeros(int(LEAD * SR))
    return np.stack([np.concatenate([lead, x, gap, none, gap]), np.concatenate([lead, none, gap, x, gap])], 1)


def write(path, x):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(x.shape[1]); w.setsampwidth(2); w.setframerate(SR)
        w.writeframes((np.clip(x, -1, 1) * 32767).astype("<i2").tobytes())


def read(path):
    with wave.open(str(path), "rb") as w:
        assert w.getframerate() == SR, "record at 48 kHz"
        raw, n, width = w.readframes(w.getnframes()), w.getnchannels(), w.getsampwidth()
    if width == 3:
        b = np.frombuffer(raw, np.uint8).reshape(-1, 3)
        x = ((b[:, 0].astype(np.int32) << 8) | (b[:, 1].astype(np.int32) << 16) | (b[:, 2].astype(np.int32) << 24)) / 2 ** 31
    else:
        x = np.frombuffer(raw, {2: "<i2", 4: "<i4"}[width]) / 2.0 ** (8 * width - 1)
    return x.reshape(-1, n)


def deconvolve(rec):
    """The impulse response; harmonic k sits SWEEP*ln(k)/RATE seconds before the main peak."""
    x, n = sweep(), 1 << int(np.ceil(np.log2(len(rec) + SWEEP * SR)))
    X = np.fft.rfft(x, n)
    f = np.fft.rfftfreq(n, 1 / SR)
    power = np.abs(X) ** 2
    floor = np.where((f > F1) & (f < F2), 1e-6, 1.0) * power.max()
    return np.fft.irfft(np.fft.rfft(rec, n) * np.conj(X) / (power + floor), n)


def third_octaves(ir):
    f, p = np.fft.rfftfreq(len(ir), 1 / SR), np.abs(np.fft.rfft(ir)) ** 2
    return np.array([p[(f >= c / 2 ** (1 / 6)) & (f < c * 2 ** (1 / 6))].mean() for c in BANDS])


def at(ir, start, length):
    return np.take(ir, np.arange(start, start + length), mode="wrap")


def noise_floor(noise, window):
    """What the room's own noise leaves in a `window`-long stretch of the impulse response, per frequency."""
    n = 1 << 14
    hann = np.hanning(n)
    power = np.mean([np.abs(np.fft.rfft(noise[i:i + n] * hann)) ** 2 for i in range(0, len(noise) - n, n // 2)], 0)
    X = np.abs(np.fft.rfft(sweep(), 1 << 19)) ** 2
    f, fx = np.fft.rfftfreq(n, 1 / SR), np.fft.rfftfreq(1 << 19, 1 / SR)
    X = np.interp(f, fx, np.convolve(X, np.ones(65) / 65, "same"))
    return f, window * power / (hann ** 2).sum() / np.maximum(X, 1e-9)


def one_side(ir, peak, noise):
    pre, length, short = int(0.02 * SR), int(0.4 * SR), int(0.2 * SR)
    band = lambda f, p, c: p[(f >= c / 2 ** (1 / 6)) & (f < c * 2 ** (1 / 6))].mean()
    main = third_octaves(at(ir, peak - pre, length))
    f, quiet = noise_floor(noise, 1)
    floor = np.array([band(f, quiet, c) for c in BANDS]) * length
    harmonics, fake = np.zeros(len(BANDS)), np.zeros(len(BANDS))
    fl = np.fft.rfftfreq(length, 1 / SR)
    for k in (2, 3, 4, 5):
        p = np.abs(np.fft.rfft(at(ir, peak - int(SWEEP * np.log(k) / RATE * SR) - pre, short), length)) ** 2
        for i, c in enumerate(BANDS):
            if c * k < 16000:
                harmonics[i] += band(fl, p, c * k)
                fake[i] += band(f, quiet, c * k) * short        # the room's noise passing for a harmonic
    return main, floor, np.sqrt(np.maximum(harmonics - fake, 0) / main) * 100, harmonics > 3 * fake


def find(ir):
    """Where the left sweep starts: the two sides' peaks are SWEEP + GAP apart, whenever the Pi began."""
    apart, near = int((SWEEP + GAP) * SR), int(0.1 * SR)
    a = np.abs(ir)
    first = int(np.argmax(a))
    best = lambda c: max(((a[i % len(a)], i) for i in [int(np.argmax(np.take(a, np.arange(c - near, c + near), mode="wrap"))) + c - near]))
    after, before = best(first + apart), best(first - apart)
    left, right = (first, after[1]) if after[0] >= before[0] else (before[1], first)
    for peak in (left, right):                  # a real one towers over what follows it; noise doesn't
        after = np.take(ir, np.arange(peak + int(0.3 * SR), peak + int(0.6 * SR)), mode="wrap")
        if a[peak % len(a)] < 10 * np.sqrt(np.mean(after ** 2)):
            return None
    return left, right % len(a)


def analyse(path, mic):
    rec = read(path)
    x = rec[:, min(mic, rec.shape[1]) - 1]
    if np.abs(x).max() > 0.98:
        print("!! The mic input clipped: turn the interface's gain down and run it again.")
    if np.abs(x).max() < 0.003:
        print("!! Very little was recorded: check the mic, its phantom power, the gain and --mic.")
    ir = deconvolve(x)
    where = find(ir)
    if where is None or where[0] < int(1.1 * SR):
        print(f"!! Can't find both sweeps in {path} (peak {20 * np.log10(np.abs(x).max() + 1e-9):.0f} dBFS): "
              "too quiet, a speaker not playing, or it started before the recording.")
        return None
    noise = x[where[0] - int(1.1 * SR):where[0] - int(0.1 * SR)]
    sides = [one_side(ir, peak, noise) for peak in where]
    ref = np.mean([10 * np.log10(s[0][(np.array(BANDS) >= 400) & (np.array(BANDS) <= 4000)].mean()) for s in sides])
    result = {"file": str(path), "bands": BANDS}
    print(f"\n{path}   recorded peak {20 * np.log10(np.abs(x).max() + 1e-9):.0f} dBFS")
    print("level relative to 400 Hz-4 kHz; ~ = lost in noise; distortion in %, - = too small to see\n")
    print("    Hz    left  right     left%  right%")
    for name, s in zip(("left", "right"), sides):
        result[name] = {"db": (10 * np.log10(s[0]) - ref).round(1).tolist(), "in_noise": (s[0] < 4 * s[1]).tolist(),
                        "distortion": [round(float(d), 2) if c else None for d, c in zip(s[2], s[3])]}
    for i, c in enumerate(BANDS):
        level = [f"{result[s]['db'][i]:6.1f}{'~' if result[s]['in_noise'][i] else ' '}" for s in ("left", "right")]
        dist = ["     -" if result[s]["distortion"][i] is None or result[s]["in_noise"][i]
                else f"{result[s]['distortion'][i]:6.1f}" for s in ("left", "right")]
        print(f"{c:6g} {level[0]}{level[1]}   {dist[0]}  {dist[1]}")
    Path(path).with_suffix(".json").write_text(json.dumps(result))
    return result


class Pi:
    """The Pi over Bluetooth, through the desktop remote's own link."""

    def __init__(self):
        import remote
        self.events, self.status, self.moving, self.ready = queue.Queue(), {}, False, False
        self.link = remote.BleLink(self.events)

    def pump(self, seconds, until=lambda: False):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            try:
                kind, data = self.events.get(timeout=0.1)
            except queue.Empty:
                continue
            if kind == "link":
                print(data, flush=True)
            elif kind in ("connected", "disconnected"):
                self.ready = kind == "connected"
            elif kind == "status":
                self.status = json.loads(data)
            elif kind == "telemetry":
                self.moving = bool(data[1] & 1) and int.from_bytes(data[2:4], "little") > 100
        return until()

    def stage(self):
        return str(self.status.get("nat", {}).get("td", ""))

    def play(self, level):
        if not self.pump(40, lambda: self.ready and self.status):
            raise SystemExit("Can't reach the Pi over Bluetooth. Is it on, and the desktop and phone apps closed?")
        if self.moving:
            raise SystemExit("The car is moving: only while parked.")
        dry = self.status.get("nat", {}).get("ur", 0)
        print(f"The Pi plays at {level:g} dB: left, then right (22 s). Keep still and quiet.", flush=True)
        try:
            self.link.send(f"sweep {level:g}")
            if not self.pump(5, lambda: "sweep" in self.stage()):
                raise SystemExit("The Pi didn't start the sweep: its software is probably older than this. Update it.")
            self.pump(30, lambda: "sweep" not in self.stage())
        except BaseException:
            self.link.send("sweep stop")
            self.pump(1)
            raise
        if self.status.get("nat", {}).get("ur", 0) != dry:
            print("!! The Pi's sound had a gap during the sweep: run it again.")


def run(a):
    OUT.mkdir(exist_ok=True)
    out = OUT / f"{a.name}_{a.level:g}dB.wav"
    pi = None if a.output else Pi()
    rec = None
    try:
        if pi and not pi.pump(40, lambda: pi.ready and pi.status):
            raise SystemExit("Can't reach the Pi over Bluetooth. Is it on, and the desktop and phone apps closed?")
        rec = subprocess.Popen(["pw-record", "--target", a.input, "--rate", str(SR), "--channels", str(a.channels),
                                "--format", "s32", str(out)])
        time.sleep(1)
        if pi:
            pi.play(a.level)
        else:
            played = OUT / "sweep.wav"
            write(played, signal(a.level))
            print(f"Playing at {a.level:g} dB: left, then right (22 s). Keep still and quiet.", flush=True)
            subprocess.run(["pw-play", "--target", a.output, str(played)], check=True)
        time.sleep(0.5)
    finally:
        if rec:
            rec.terminate(); rec.wait()
        if pi:
            pi.link.close()
    analyse(out, a.mic)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = p.add_subparsers(dest="do", required=True)
    s.add_parser("devices")
    r = s.add_parser("run")
    r.add_argument("name")
    r.add_argument("--out", dest="output", help="play it from this computer instead of the Pi")
    r.add_argument("--in", dest="input", required=True)
    r.add_argument("--level", type=float, default=-30, help="dB re full scale, -48 to -6 (default -30)")
    r.add_argument("--channels", type=int, default=2)
    r.add_argument("--mic", type=int, default=1, help="the interface input the mic is on (default 1)")
    n = s.add_parser("analyse")
    n.add_argument("file")
    n.add_argument("--mic", type=int, default=1)
    a = p.parse_args()
    if a.do == "devices":
        for kind in ("sinks", "sources"):
            print(kind)
            for line in subprocess.run(["pactl", "list", "short", kind], capture_output=True, text=True).stdout.splitlines():
                if ".monitor" not in line:
                    print("  ", line.split("\t")[1])
    elif a.do == "run":
        run(a)
    else:
        analyse(a.file, a.mic)


if __name__ == "__main__":
    main()
