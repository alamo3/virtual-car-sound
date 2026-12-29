#!/usr/bin/env python3
"""Makes "from inside" versions of the game loop-set patches: the car heard from the driver's seat.

    tools/from_inside.py --render <sc_render> soundcore/patches/lfa_game.json ...     writes lfa_inside.json beside each

The recordings are mostly made outside the car. This turns down what a car's body keeps out (more, the
higher it is), drops the patch's own echo (the real cabin has one), and lifts the recordings' own low
end into something to feel. How much to lift is worked out per car: it's rendered at steady revs
(speeds, for an electric car) until 32-75 Hz holds the wanted share, within limits: a recording with
nothing down there gives only hiss. Last, it's matched in loudness (ffmpeg) to the patch it came from.
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
import wave
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import packs  # noqa: E402

LOW = (32.0, 75.0)              # Hz: what's felt
LAYERS = ("loops", "sweep")
MAX_LIFT = 24.0                 # dB on the shelf, before the deep one
DEEP_DB = 6.0
# and this much more by load, where it is felt and the speakers (to ~40 Hz in the car) still play it:
# most in everyday driving; floored, the low end is already near what they play cleanly
FELT_HZ, FELT = 50, [[0.02, 6], [0.14, 9], [0.4, 8], [1, 3.5]]
CRUISE = 1.0                    # of the lift, on a light throttle
# how much of the muffling is left as the pedal goes down: working hard, an engine gets through the bodywork
OPEN = [[0.14, 1], [0.4, 0.55], [1, 0.15]]
OPEN_TOP = [[0.14, -2], [0.3, 3], [0.5, 6.5], [1, 10]]      # dB above 550 Hz by load: heard to open up as it pulls
INSIDE = [[0, 0.35], [0.3, 0.75], [1, 1]]      # the cabin recordings' level by load (the game has them silent at none)
# the share of the sound (dB) the low end should have: bigger engines more, or they'd all sound like one V8
BIG, SIX, SMALL, EV = -5.0, -7.0, -9.0, -9.0
SHARE = {**dict.fromkeys(("370z", "911turbo", "gt3rs", "gtr", "sagaris", "supra"), SIX),
         **dict.fromkeys(("787b", "focusrs", "i20n", "mx5", "rx7", "wrxsti", "yarisgr"), SMALL)}


def build(patch, points, lifts, trim, cruise=CRUISE, body=1.0):
    d = json.loads(json.dumps(patch))
    ev = not d.get("engine")
    nodes = d["nodes"]
    by_id = {n["id"]: n for n in nodes}
    layers = [n["id"] for n in nodes if n["type"] in LAYERS]
    outside = [i for i in layers if i.startswith(("exh", "eng"))]
    inside = [i for i in layers if i.startswith("int")]
    has = {c["id"] for c in d.get("controls", [])}
    src = "kmh" if ev else "setRpm" if "setRpm" in has else "rpm"
    d["name"] = re.sub(r" \(game.*\)$", "", d["name"]).split(",")[0] + " from inside"
    d["trim"] = round(trim, 4)
    d["controls"] = d.get("controls", []) + [{
        "id": "lift", "type": "value",
        "value": {"mul": [{"src": "rumble"}, {"src": src, "curve": [[p, round(v, 1)] for p, v in zip(points, lifts)], "smooth": 0.08},
                          {"src": "load", "curve": [[0.1, cruise], [0.55, 1]], "smooth": 0.15}]},
        "comment": "dB: how far the recordings' own rumble is lifted; less on a light throttle, so a cruise doesn't drone"}]
    d["controls"].append({"id": "shut", "type": "value", "value": {"mul": [{"src": "body"}, {"src": "load", "curve": OPEN, "smooth": 0.12}]},
                          "comment": "how much the body keeps out: less the harder the engine works"})
    d["controls"].append({"id": "opening", "type": "value", "value": {"mul": [{"src": "open"}, {"src": "load", "curve": OPEN_TOP, "smooth": 0.12}]},
                          "comment": "dB: the top coming up as the engine works"})
    muffle = lambda db: {"mul": ["shut", db]}
    for i in inside:
        gain = by_id[i].get("gain")
        for part in gain.get("mul", []) if isinstance(gain, dict) else []:
            if isinstance(part, dict) and part.get("src") == "load" and part.get("curve", [[1, 1]])[0][1] == 0:
                part["curve"] = INSIDE
    full = max(6.0, max(lifts))
    def low(name, ins):
        return [{"id": name, "type": "filter", "mode": "lowshelf", "in": ins, "freq": 95, "q": 0.8, "gain": "lift"},
                {"id": name + "Deep", "type": "filter", "mode": "lowshelf", "in": name, "freq": 50, "q": 0.8,
                 "gain": {"mul": ["lift", round(DEEP_DB / full, 3)]}, "comment": "the part that's felt"},
                {"id": name + "Floor", "type": "filter", "mode": "highpass", "in": name + "Deep", "freq": 30,
                 "comment": "what the speakers can't play"},
                {"id": name + "Felt", "type": "filter", "mode": "peak", "in": name + "Floor", "freq": FELT_HZ, "q": 0.7,
                 "gain": {"mul": [{"src": "rumble"}, {"src": "load", "curve": FELT, "smooth": 0.3}]}, "comment": "more of what shakes the seat"},
                {"id": name + "Open", "type": "filter", "mode": "highshelf", "in": name + "Felt", "freq": 550, "q": 0.6, "gain": "opening"}]
    new = [{"id": "body1", "type": "filter", "mode": "highshelf", "in": outside, "freq": 450, "q": 0.6, "gain": muffle(-9),
            "comment": "what the car's body keeps out: more, the higher it is"},
           {"id": "body2", "type": "filter", "mode": "highshelf", "in": "body1", "freq": 1800, "q": 0.6, "gain": muffle(-10)},
           {"id": "cabinTop", "type": "filter", "mode": "highshelf", "in": inside, "freq": 2500, "q": 0.6, "gain": muffle(-6),
            "comment": "the cabin recordings: inside already, only their whine eased"}]
    new += low("low", ["body2", "cabinTop"])
    nodes = [n for n in nodes if not n["id"].startswith("room") and n["id"] not in ("left", "right")]
    if "mids" in by_id:
        by_id["mids"]["in"] = ["lowOpen"]
    else:
        by_id["engine"]["in"] = ["lowOpen"]
    for side in ("cabinL", "cabinR"):                       # an electric car's own cabin recordings, left and right
        if side in by_id:
            new += low("low" + side[-1], by_id[side]["in"])
            by_id[side]["in"] = ["low" + side[-1] + "Open"]
    at = next(i for i, n in enumerate(nodes) if n["type"] not in LAYERS)
    nodes[at:at] = new
    d["nodes"] = nodes
    d["knobs"] = {k: v for k, v in d["knobs"].items() if k != "space"}
    d["knobs"]["rumble"] = {"value": 1, "min": 0, "max": 1.5}
    d["knobs"]["open"] = {"value": 1, "min": 0, "max": 1.5}
    d["knobs"]["body"] = {"value": body, "min": 0, "max": 1.5}
    return d


def read(path):
    with wave.open(str(path)) as w:
        return np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2).mean(1) / 32768, w.getframerate()


def low_share(x, sr):
    p, f = np.abs(np.fft.rfft(x * np.hanning(len(x)))) ** 2, np.fft.rfftfreq(len(x), 1 / sr)
    if p[f > 20].sum() < 1e-6:
        return np.nan                                        # silent there (an electric car standing still)
    return 10 * np.log10(p[(f >= LOW[0]) & (f < LOW[1])].sum() / p[f > 20].sum() + 1e-12)


class Car:
    def __init__(self, path, render, effects):
        self.path, self.render, self.effects = Path(path), render, effects
        self.key = self.path.stem.replace("_game", "")
        self.patch = packs.load_patch(self.path)
        self.out = self.path.with_name(self.key + "_inside.json")
        self.ev = not self.patch.get("engine")
        if self.ev:
            self.points, self.want = [0, 10, 30, 60, 100, 140], EV
        else:
            idle, red = self.patch["idle"], self.patch["redline"]
            self.points = [idle] + [r for r in (1500, 2200, 3000, 4000, 5500, 7000) if idle + 300 < r < 0.88 * red] + [round(0.93 * red)]
            self.want = SHARE.get(self.key, BIG)
        self.cruise, self.body = CRUISE, 1.0
        self.tmp = tempfile.TemporaryDirectory()

    def sc(self, patch_file, *args):
        wav = Path(self.tmp.name) / "o.wav"
        r = subprocess.run([self.render, str(patch_file), str(wav), self.effects, *args], capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"{patch_file}: {r.stderr[-300:]}")
        return wav

    def shares(self, patch_file):
        x, sr = read(self.sc(patch_file, "--hold", ("kmh:" if self.ev else "rpm:") + ",".join(map(str, self.points))))
        return np.array([low_share(part, sr) for part in np.array_split(x, len(self.points))])

    def loudness(self, patch_file):
        r = subprocess.run(["ffmpeg", "-hide_banner", "-i", str(self.sc(patch_file, "--testdrive", "--realism")), "-af", "ebur128",
                            "-f", "null", "-"], capture_output=True, text=True)
        return float(re.findall(r"I:\s*([-\d.]+) LUFS", r.stderr)[-1])

    def write(self, lifts, trim, felt=False):
        d = build(self.patch, self.points, lifts, trim, self.cruise, self.body)
        for n in d["nodes"]:
            if n["id"].endswith("Felt"):
                n["gain"] = {"mul": [*n["gain"]["mul"], self.felt]} if felt and self.felt else 0
        self.out.write_text(json.dumps(d, indent=1) + "\n")

    def pull_over_cruise(self, patch_file):
        """dB: a hard pull over a steady cruise, in the standard drive. Rumble that fills in the cruise drones."""
        with wave.open(str(self.sc(patch_file))) as w:
            x, sr = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2) / 32768, w.getframerate()
        level = lambda a, b: 10 * np.log10(np.mean(x[a * sr:b * sr] ** 2) + 1e-12)
        return level(19, 24) - level(12, 16)

    def make(self):
        for self.felt, self.cruise, less, self.body in ((1, CRUISE, 0, 1), (0.6, CRUISE, 0, 1), (0.3, CRUISE, 0, 1), (0.3, 0.6, 0, 1),
                                                        (0, 0.3, 0, 1), (0, 0.3, 3, 1), (0, 0.3, 3, 0.6), (0, 0.1, 6, 0.4)):
            line = self.fit(self.want - less)
            over = self.pull_over_cruise(self.out)
            if over >= 2.5:
                break
        return f"{line} | pull over cruise {over:.1f} dB (extra x{self.felt}, cruise lift x{self.cruise}, share -{less}, body x{self.body})"

    def fit(self, want):
        trim = self.patch["trim"]
        before = self.shares(self.path)
        lifts = np.clip(np.nan_to_num(want - before), 0, MAX_LIFT)
        cap = np.full(len(self.points), 14.0 if self.ev else MAX_LIFT)
        cap[0] = 0 if self.ev else 6                         # standing still: an electric car has nothing to lift; idle is low already
        for _ in range(5):
            self.write(np.clip(lifts, 0, cap), trim)
            lifts = np.clip(lifts + 0.8 * np.nan_to_num(want - self.shares(self.out)), 0, cap)
        smooth = lifts.copy()
        smooth[1:-1] = 0.25 * lifts[:-2] + 0.5 * lifts[1:-1] + 0.25 * lifts[2:]      # no lurches between neighbours
        lifts = np.minimum(smooth, cap)
        target = self.loudness(self.path)
        for _ in range(2):
            self.write(lifts, trim, True)
            trim *= 10 ** ((target - self.loudness(self.out)) / 20)
        self.write(lifts, trim, True)
        after = self.shares(self.out)
        show = lambda v: ["-" if np.isnan(x) else round(float(x)) for x in v]
        return (f"{self.key:12} want {want:.0f} | at {self.points} | before {show(before)} "
                f"after {show(after)} | lift {show(lifts)} | "
                f"LUFS {target} -> {self.loudness(self.out)} trim {trim:.2f}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("patches", nargs="+")
    ap.add_argument("--render", default="soundcore/build/sc_render")
    ap.add_argument("--effects", default=str(Path(__file__).resolve().parent.parent / "soundcore/effects"))
    ap.add_argument("--jobs", type=int, default=5)
    a = ap.parse_args()
    with ThreadPoolExecutor(a.jobs) as pool:
        for line in pool.map(lambda p: Car(p, a.render, a.effects).make(), a.patches):
            print(line, flush=True)


if __name__ == "__main__":
    main()
