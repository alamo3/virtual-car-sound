#!/usr/bin/env python3
"""A game's engine loop sets -> 16-bit WAVs and a soundcore `loops` patch, one or more layers.

For sets laid out as Forza-style EngineSynth archives (a zip, or the folder it unpacks to): loops
named <Acc|Dec>_<n>_<Acc|Dec>_<rpm>_*.wav (on and off the throttle, each at its rpm) and
Idle_*_<rpm>_*.wav. Sweeps and grain-marker files are left out. The WAVs (often ADPCM) are decoded
to 16-bit PCM mono at 48 kHz, which the loops node reads.

Each layer (exhaust, engine, intake) becomes an on and an off node, crossfaded by load. When the set
has its settings file beside it (<set>.xml), its volume curves are carried over: by throttle (load
here) and by revs. Each loop gets a gain that puts it on a smooth level curve (recordings are rarely
level-matched), and the loops are played as grains with formant 0 and a full-width blend: with
formant above 0, grains between two recordings overlap out of step and partly cancel (hollow).

  import_loop_set.py <outdir> --patch <patch.json> --layer exh=<set.zip> [--layer eng=<set.zip> ...]
                     [--name "..."] [--from-zip outer.zip]
  import_loop_set.py <outdir> --patch <patch.json> --car <Car-Engine.xml> --sets <dir of sets> [--set-xml <dir>]

--car: a game car's engine file names its sets (engine, exhaust, intake) and its rev scale; the layers
are taken from it, each set found in --sets (a folder or zip named as the set) and its settings file in
--set-xml (default: beside the set). With every set's settings file there, the patch is put together the
way the game does it rather than by ear:
  - the recordings play at their own levels (no level-matching), each layer at its MasterVolume
  - the loops at steady revs and the rev sweep while the revs move: none of the sweep under the set's
    LoopRPMRate (rpm/s), all its GranularBalanceMaxCurve allows over GranularRPMRate, the rate smoothed
    over 1/RPMSmoothing s; no sweep within RPMBufferZone of its ends; the two share it at equal power
  - the loops as tape, each at its exact revs (the engine cycles the set's map gives it, over its length)
  - the sweep's crossfade and walk are the set's GranuleXFade and GranularHoldWalkHalfLength
  - volume by throttle and by revs (NormEngineRPM: taken as 0 at idle, 1 at the redline) from its curves
  - on the throttle the Acc recordings, off it the Dec ones: a straight crossfade from 3 to 10 % of pedal
  - the revs times the car's RPMScalar
  - which loops play on and off the throttle from the set's map, not the file names (the idle loop is a Dec one)
  - electric sets (ControlParameter ElectricMotorRPM) by the motor's revs, taken as the speed times
    --motor-per-kmh, times the set's ControlValueFactor; their volume by NormTransmissionRPM, taken as
    the speed over --top-speed; the car's InternalL / InternalR sets go left and right
  - from the game's sound bank (the FMOD event the sets play in), as heard from the chase view: the
    exhaust up 6 dB at idle and 3 dB on engine braking; an electric car's pedestrian tone down 15 dB;
    engine, exhaust and intake are one point each, dead ahead or behind, so centred in stereo -- only the
    cabin's left and right sets are panned (hard, each to its side)
  - nothing added but a small room either side for width (--mono for none; in the game the width outside the
    car is its reflections and reverb): no exciter, whine or turbo unless asked for (--edge, --whine, --turbo)

--from-zip: take the sets out of a bigger archive (a mod pack) without unpacking the rest; each
<set.zip> is then its path inside it. Personal use: the recordings are someone else's.
"""
import argparse, json, os, re, shutil, subprocess, sys, tempfile, zipfile
import xml.etree.ElementTree as ET

import numpy as np
import scipy.io.wavfile as wavfile

PAT = re.compile(r"^(Acc|Dec)_\d+_(?:Acc|Dec)_(\d+)_.*\.wav$", re.I)
IDLE = re.compile(r"^Idle_(?:Acc|Dec)_(\d+)_.*\.wav$", re.I)


def unpack_set(path, outer, work, xmldir=None):
    """The set's WAVs in a folder; and its settings file's text, if there is one."""
    xml = None
    if outer:
        with zipfile.ZipFile(outer) as z:
            names = set(z.namelist())
            src = z.extract(path, work)
            x = path.rsplit(".", 1)[0] + ".xml"
            if x in names:
                xml = z.read(x).decode("utf-8", "replace")
    else:
        src = path
        base = path[:-4] if path.lower().endswith(".zip") else path.rstrip("/")
        for x in ([os.path.join(xmldir, os.path.basename(base) + ".xml")] if xmldir else []) + [base + ".xml"]:
            if os.path.exists(x):
                xml = open(x, encoding="utf-8-sig", errors="replace").read()
                break
    if src.lower().endswith(".zip"):
        d = tempfile.mkdtemp(dir=work)
        with zipfile.ZipFile(src) as z:
            for m in z.namelist():
                b = os.path.basename(m)
                if b and (b.lower().endswith(".wav") or b.lower().endswith(".dat")):
                    with z.open(m) as i, open(os.path.join(d, b), "wb") as o:
                        shutil.copyfileobj(i, o)
        src = d
    return src, xml


def convert(src, outdir):
    os.makedirs(outdir, exist_ok=True)
    loops = []
    # the set's map: "Loop,<revs>,<file>,<engine cycles in the loop>". The game plays a loop as tape, one
    # engine cycle (two turns) of it per cycle of the engine: its true revs are cycles / length.
    # The map also says which loops are played and when ("ThrottleLevel,Acc" / "Dec" before them): the
    # file names don't always (an electric set's Acc loops include files named Dec_...), and the idle
    # loop belongs to the Dec ones only.
    cycles, mapped = {}, {}
    for f in sorted(os.listdir(src)):
        if f.lower().endswith(".txt"):
            level = None
            for line in open(os.path.join(src, f), encoding="utf-8-sig", errors="replace"):
                q = [x.strip() for x in line.split(",")]
                if len(q) >= 2 and q[0].lower() == "throttlelevel":
                    level = {"acc": "on", "dec": "off"}.get(q[1].lower())
                if len(q) >= 4 and q[0].lower() == "loop" and q[3].isdigit():
                    cycles[q[2].lower()] = int(q[3])
                    if level and q[1].replace(".", "", 1).isdigit():
                        mapped[q[2].lower()] = (level, int(float(q[1])))
    for f in sorted(os.listdir(src)):
        m, mi = PAT.match(f), IDLE.match(f)
        if mapped:
            if f.lower() not in mapped:
                continue
            kind, rpm = mapped[f.lower()]
        elif not (m or mi):
            continue
        else:
            kind, rpm = ("on" if m.group(1).lower() == "acc" else "off", int(m.group(2))) if m else ("idle", int(mi.group(1)))
        out = f"{kind}_{rpm}.wav"
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", os.path.join(src, f), "-ac", "1", "-ar", "48000",
                        "-c:a", "pcm_s16le", os.path.join(outdir, out)], check=True)
        sr, x = wavfile.read(os.path.join(outdir, out))
        n = cycles.get(f.lower())
        loops.append({"kind": kind, "rpm": rpm, "file": out,
                      **({"exact": round(5_760_000.0 * n / len(x) * sr / 48000, 1)} if n and len(x) else {}),
                      "level": float(10 * np.log10(np.mean((x.astype(float) / 32768) ** 2) + 1e-12))})
    return loops


SILENT_DB = -90.0   # a recording under this is empty (many sets ship an all-zero Dec intake)


SWEEP = re.compile(r"^.*_(Acc|Dec)_Sweep_GS\.dat$", re.I)


def convert_sweeps(src, outdir):
    """The set's rev sweeps and their cycle markers: {"on"|"off": {"file", "cycles", "lo", "hi"}}."""
    out = {}
    for f in sorted(os.listdir(src)):
        m = SWEEP.match(f)
        if not m:
            continue
        wav = next((w for w in os.listdir(src) if w.startswith(f) and w.lower().endswith(".wav")), None)
        if not wav:
            continue
        kind = "on" if m.group(1).lower() == "acc" else "off"
        rate = int(subprocess.run(["ffprobe", "-v", "error", "-select_streams", "a:0", "-show_entries", "stream=sample_rate",
                                   "-of", "csv=p=0", os.path.join(src, wav)], capture_output=True, text=True, check=True).stdout.strip())
        name = f"sweep_{kind}.wav"
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", os.path.join(src, wav), "-ac", "1", "-ar", "48000",
                        "-c:a", "pcm_s16le", os.path.join(outdir, name)], check=True)
        marks = [float(v) * 48000 / rate for v in open(os.path.join(src, f)).read().split() if v.strip()]
        with open(os.path.join(outdir, f"sweep_{kind}_cycles.txt"), "w") as o:
            o.write("\n".join(f"{v:.1f}" for v in marks) + "\n")
        sr, x = wavfile.read(os.path.join(outdir, name))
        if 10 * np.log10(np.mean((x.astype(float) / 32768) ** 2) + 1e-14) < SILENT_DB:
            os.remove(os.path.join(outdir, name)); os.remove(os.path.join(outdir, f"sweep_{kind}_cycles.txt"))
            continue
        lens = np.diff(marks)
        rpms = 48000 * 120 / np.convolve(lens, np.ones(5) / 5, "valid")
        out[kind] = {"file": name, "cycles": f"sweep_{kind}_cycles.txt", "lo": float(rpms.min()), "hi": float(rpms.max())}
    return out


def level_match(loops):
    """Each loop's gain: onto a straight line of level against log rpm (on and off fitted apart)."""
    for kind in ("on", "off"):
        ls = [l for l in loops if l["kind"] == kind]
        if len(ls) >= 3:
            k, c = np.polyfit(np.log([l["rpm"] for l in ls]), [l["level"] for l in ls], 1)
            for l in ls:
                l["gain"] = round(float(10 ** ((k * np.log(l["rpm"]) + c - l["level"]) / 20)), 3)
    ons = sorted([m for m in loops if m["kind"] == "on"], key=lambda m: m["rpm"])
    for l in loops:
        if l["kind"] == "idle" and ons:   # idle: where the lowest on loop sits, less 3 dB
            l["gain"] = round(float(10 ** ((ons[0]["level"] + 20 * np.log10(ons[0].get("gain", 1)) - 3 - l["level"]) / 20)), 3)


def settings(xml):
    """A set's settings file: {"thr", "norm": volume curves by throttle and by NormEngineRPM (or None),
    "master", "xfade", "walk", "min": the set's lowest revs, "balMin", "balMax": the balance curves over the revs (None: 0 and 1
    throughout), "loopRate", "granRate", "smoothing", "zone", "xrange", "cross": (lo, hi) revs over which the loops
    give way to the sweep, "all" (the sweep throughout) or "none" (loops only)}. None without a file."""
    if not xml:
        return None
    root = ET.fromstring(xml.lstrip("\ufeff"))
    ch = root.find("Channel")
    g = (lambda k, d: float(ch.get(k, d))) if ch is not None else (lambda k, d: d)
    s = {"thr": None, "norm": None, "master": g("MasterVolume", 1.0), "xfade": g("GranuleXFade", 0.05),
         "walk": g("GranularHoldWalkHalfLength", 2), "min": g("MinRPM", 0.0), "cross": "all",
         # the sweep is heard while the revs move: none under loopRate rpm/s, all of it over granRate
         # (the rate smoothed over 1/smoothing s), and never within `zone` rpm of the sweep's ends
         "loopRate": g("LoopRPMRate", 200.0), "granRate": g("GranularRPMRate", 400.0),
         "smoothing": g("RPMSmoothing", 8.0), "zone": g("RPMBufferZone", 350.0),
         "xrange": g("MaxXFadeRPMRange", 10000.0), "balMin": None, "balMax": None,
         # what the set is played by (EngineRPM, ElectricMotorRPM, ...), times this; volume by NormTransmissionRPM
         "control": ch.get("ControlParameter", "EngineRPM") if ch is not None else "EngineRPM",
         "factor": g("ControlValueFactor", 1.0), "trans": None}
    for vc in root.iter("VolumeCurve"):
        pts = [[float(p.get("Key")), float(p.get("Value"))] for p in vc.findall("Point")]
        if not pts or all(abs(v - 1) < 1e-6 for _, v in pts):
            continue
        if vc.get("InputType") == "Throttle":
            s["thr"] = [[k, round(v, 3)] for k, v in pts]
        elif vc.get("InputType") == "NormEngineRPM":
            s["norm"] = [[round(k, 4), round(v, 3)] for k, v in pts]
        elif vc.get("InputType") == "NormTransmissionRPM":
            s["trans"] = [[round(k, 4), round(v, 3)] for k, v in pts]
    bmin = root.find("GranularBalanceMinCurve")
    if bmin is not None:
        pts = [[float(p.get("Key")), float(p.get("Value"))] for p in bmin.findall("Point")]
        if any(v > 0 for _, v in pts):
            s["balMin"] = [[round(k, 1), round(v, 3)] for k, v in pts]
    bal = root.find("GranularBalanceMaxCurve")
    if bal is not None:
        pts = [[float(p.get("Key")), float(p.get("Value"))] for p in bal.findall("Point")]
        if pts and not all(v >= 1 for _, v in pts):
            s["balMax"] = [[round(k, 1), round(v, 3)] for k, v in pts]
        if pts and all(v <= 0 for _, v in pts) and not s["balMin"]:
            s["cross"] = "none"
        else:
            # where it leaves 0 and where it first reaches 1 (the sets' curves are one step up)
            lo = next((pts[i][0] for i in range(len(pts) - 1) if pts[i][1] <= 0 < pts[i + 1][1]), None)
            hi = next((k for k, v in pts if v >= 1), None)
            if lo is not None and hi is not None and hi > lo:
                s["cross"] = (lo, hi)
    return s


def car_layers(car, sets, tier):
    """A game car's engine file: its layers ([(name, set path)]) and its rev scale."""
    root = ET.fromstring(open(car, encoding="utf-8-sig", errors="replace").read())
    names = {"Exhaust": "exh", "Engine": "eng", "Intake": "int", "InternalL": "inl", "InternalR": "inr"}
    out = []
    for ch in root.iter("Channel"):
        st = ch.get(tier) or ch.get("Stock")
        if ch.get("Name") in names and st:
            path = next((p for p in (os.path.join(sets, st), os.path.join(sets, st + ".zip")) if os.path.exists(p)), None)
            if not path:
                sys.exit(f"{ch.get('Name')}: no set '{st}' in {sets}")
            out.append((names[ch.get("Name")], path))
    out.sort(key=lambda l: ["exh", "eng", "int", "inl", "inr"].index(l[0]))
    rp = next((p for p in root.iter("Parameter") if p.get("Name") == "RPMScalar"), None)
    return out, float(rp.get(tier) or rp.get("Stock") or 1.0) if rp is not None else 1.0


def drivetrain(whine, turbo):
    """Controls, nodes and the knobs for a transmission whine and a turbo, all into a centre output."""
    controls, nodes, outs, knobs = [], [], [], {}
    if whine:
        knobs["whine"] = {"value": 0.3, "min": 0, "max": 1}
        # the gearbox's output side: its pitch follows road speed, steady through the shifts; loudest
        # with the gears loaded (pulling or engine braking), quieter in between
        nodes += [
            {"id": "whineTone", "type": "stack", "shape": "sine", "ratios": [1], "voices": 3,
             "spread": 20, "freq": {"src": "kmh", "scale": 3.5, "clamp": [30, 900]},
             "comment": "the gears' mesh, low and a few voices wide, not one pure tone"},
            {"id": "whineAir", "type": "noise", "color": "pink", "seed": 515},
            {"id": "whineBand", "type": "filter", "mode": "bandpass", "in": "whineAir", "q": 10, "stages": 2,
             "freq": {"src": "kmh", "scale": 3.5, "clamp": [30, 900]}, "comment": "most of it a narrow band of noise there"},
            {"id": "whine", "type": "amp", "in": [{"from": "whineTone", "gain": 0.35}, {"from": "whineBand", "gain": 3}],
             "gain": {"mul": [{"src": "whine"}, 0.07, {"src": "kmh", "curve": [[0, 0], [15, 0.25], [120, 0.9], [250, 1]]},
                              {"add": [0.25, {"src": "load", "scale": 0.6}, {"src": "overrun", "scale": 0.8}]}]},
             "comment": "with speed, louder pulling or engine braking"}]
        outs.append("whine")
    if turbo:
        knobs["turbo"] = {"value": 0.3, "min": 0, "max": 1}  # at 1 its air drowns the engine's upper mids
        controls.append({"id": "boost", "type": "value",
                         "value": {"mul": [{"src": "load"}, {"src": "rpm", "curve": [[1800, 0], [3200, 0.7], [4500, 1]]}],
                                   "smooth": [0.7, 0.25]},
                         "comment": "the boost: builds with load and revs, lagging (spool), falls fast on a lift"})
        controls.append({"id": "dump", "type": "env", "on": "liftoff", "attack": 0.004, "decay": 0.45, "sustain": 0,
                         "comment": "the blow-off valve opening on a lift"})
        nodes += [
            {"id": "turboAir", "type": "noise", "color": "pink", "comment": "air through the compressor"},
            {"id": "turboBand", "type": "filter", "mode": "bandpass", "in": "turboAir", "q": 2.5, "stages": 2,
             "freq": {"src": "boost", "curve": [[0, 700], [1, 1500]]}, "comment": "a whoosh, no whistle"},
            {"id": "spool", "type": "amp", "in": "turboBand",
             "gain": {"mul": [{"src": "turbo"}, 0.5, {"src": "boost", "pow": 2}]}, "comment": "rises with the boost"},
            {"id": "dumpAir", "type": "noise", "color": "white", "seed": 4242},
            {"id": "dumpBand", "type": "filter", "mode": "bandpass", "in": "dumpAir", "freq": 1900, "q": 0.8},
            {"id": "dumpTone", "type": "filter", "mode": "highpass", "in": "dumpBand", "freq": 600},
            {"id": "blowoff", "type": "amp", "in": "dumpTone",
             "gain": {"mul": [{"src": "turbo"}, 0.35, "dump", {"src": "boost", "clamp": [0, 1]}]},
             "comment": "the hiss of the boost let out on a lift (only if there was boost)"}]
        outs += ["spool", "blowoff"]
    return controls, nodes, outs, knobs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("outdir")
    ap.add_argument("--patch", required=True)
    ap.add_argument("--layer", action="append", default=[], help="name=<set.zip | folder>")
    ap.add_argument("--car", help="a game car's engine file (<Car>-Engine.xml): the layers and the rev scale from it")
    ap.add_argument("--sets", help="with --car: where the sets are (folders or zips named as the set)")
    ap.add_argument("--set-xml", help="where the sets' settings files are (default: beside each set)")
    ap.add_argument("--tier", default="Stock", help="with --car: which build's sets (Stock, Street, Sport, Race)")
    ap.add_argument("--rpm-scale", type=float, default=None, help="the revs times this for the recordings (--car: its RPMScalar)")
    ap.add_argument("--level-match", action="store_true",
                    help="level-match the loops even when the sets have their settings files (default: only without them)")
    ap.add_argument("--trim", type=float, default=None,
                    help="the patch's output gain (default 2; 3 put together the game's way: its recordings sit lower "
                         "than level-matched ones and nothing is added)")
    ap.add_argument("--game-filters", action="store_true",
                    help="the two filters read from the running game's engine channels whose settings are known: a "
                         "highpass at 95 Hz (Q 0.4) and a lowpass at 11 kHz (its three EQ peaks' gains aren't known)")
    ap.add_argument("--motor-per-kmh", type=float, default=67.0,
                    help="electric sets (played by the motor's revs): the motor's rpm per km/h (default 67: 13,400 at 200 km/h)")
    ap.add_argument("--top-speed", type=float, default=200.0,
                    help="electric sets: the km/h their NormTransmissionRPM curves take as 1 (default 200)")
    ap.add_argument("--sweep-at", type=float, default=0.4,
                    help="the game's way: its rev rates for loops / sweep times this (1: as the game; default 0.4, for a car slower than the game's)")
    ap.add_argument("--name", default="")
    ap.add_argument("--from-zip")
    ap.add_argument("--blend", type=float, default=1.0)
    ap.add_argument("--edge", type=float, default=None,
                    help="how much exciter brightness at the edge knob's middle (0: none; default 0.6, or none put "
                         "together the game's way); a dull set wants more")
    ap.add_argument("--mono", dest="stereo", action="store_false", default=None, help="no rooms either side: mono")
    ap.add_argument("--stereo", dest="stereo", action="store_true", help="a small room either side (the default; knob space, 0: dry)")
    ap.add_argument("--game-mix", type=float, default=None, metavar="TRIM_DB",
                    help="run the engine through the game's engine mix (compressor, EQ); TRIM_DB raises it into it")
    ap.add_argument("--whine", action="store_true", help="add a transmission whine (knob: whine)")
    ap.add_argument("--turbo", action="store_true", help="add a turbo: spool and blow-off (knob: turbo)")
    ap.add_argument("--level", action="append", default=[], metavar="LAYER=GAIN",
                    help="a layer's starting level (its knob: LAYERLevel); the sets come level-matched, so by default "
                         "the exhaust starts at 0.5 and the rest at 1")
    ap.add_argument("--no-sweeps", dest="sweeps", action="store_false",
                    help="loops only (by default a set's rev sweeps play above where they start, the loops below)")
    a = ap.parse_args()
    scale = a.rpm_scale
    if a.car:
        if not a.sets:
            sys.exit("--car needs --sets")
        found, carScale = car_layers(a.car, a.sets, a.tier)
        a.layer += [f"{n}={p}" for n, p in found]
        scale = carScale if scale is None else scale
    scale = 1.0 if scale is None else scale
    if not a.layer:
        sys.exit("give --layer name=<set> (one or more) or --car")

    rel = os.path.relpath(os.path.abspath(a.outdir), os.path.dirname(os.path.abspath(a.patch)))
    nodes, lows, tops, notes = [], [], [], []
    centre, sides, electric = [], {"inl": [], "inr": []}, []   # sides: the cabin's left and right sets
    levels, layerKnobs, layerControls = {}, {}, []
    given = {k: float(v) for k, v in (x.split("=", 1) for x in a.level)}
    work = tempfile.mkdtemp(prefix="loopset-")
    unpacked = []
    try:
        for spec in a.layer:
            lname, path = spec.split("=", 1)
            src, xml = unpack_set(path, a.from_zip, work, a.set_xml)
            unpacked.append((lname, src, settings(xml)))
        # the game's way: every set came with its settings
        game = all(s is not None for _, _, s in unpacked)
        if a.edge is None:
            a.edge = 0.0 if game else 0.6
        if a.stereo is None:
            a.stereo = True
        ev0 = game and all(S["control"] == "ElectricMotorRPM" for _, _, S in unpacked)   # an electric car
        if a.trim is None:
            # the game's way: an engine's hard pull just into the limiter; electric sets are far quieter
            # (MasterVolume 0.18-0.25) and get more
            a.trim = (16.0 if ev0 else 4.0) if game else 2.0
        rpmX = "rpm" if abs(scale - 1) < 1e-6 else "setRpm"   # the revs the recordings are played at
        for lname, src, S in unpacked:
            loops = convert(src, os.path.join(a.outdir, lname))
            for l in [l for l in loops if l["level"] < SILENT_DB]:
                os.remove(os.path.join(a.outdir, lname, l["file"]))
            silent = sum(l["level"] < SILENT_DB for l in loops)
            loops = [l for l in loops if l["level"] >= SILENT_DB]
            sweeps = convert_sweeps(src, os.path.join(a.outdir, lname)) if a.sweeps and not (S and S["cross"] == "none") else {}
            if not loops:
                sys.exit(f"{lname}: no loops found (expected Acc_*/Dec_*/Idle_* WAVs)")
            if a.level_match or S is None:
                level_match(loops)
            idle = [l for l in loops if l["kind"] == "idle"]
            lows.append(idle[0]["rpm"] if idle else min(l["rpm"] for l in loops))
            tops.append(max(l["rpm"] for l in loops))
            thr, norm = (S["thr"], S["norm"]) if S else (None, None)
            rx = rpmX
            if S and S["control"] == "ElectricMotorRPM":
                # played by the motor's revs (taken from the speed), times the set's ControlValueFactor
                rx = f"{lname}Rpm"
                layerControls.append({"id": rx, "type": "value", "value": {"src": "kmh", "scale": round(a.motor_per_kmh * S["factor"], 3)},
                                      "comment": f"the motor's revs ({a.motor_per_kmh:g} rpm per km/h) times the set's factor {S['factor']:g}"})
                electric.append(lname)
            levels[lname] = given.get(lname, round(S["master"], 3) if S else (0.5 if lname == "exh" else 1.0))
            fmod = []   # what the game's sound bank (its FMOD event) does to this channel's level, chase view
            if S and S["control"] == "ElectricMotorRPM" and lname == "int" and lname not in given:
                # the electric car event turns the pedestrian tone (its Intake channel) down 15 dB in the
                # chase view (5 dB on the bonnet, 25.6 dB in the cabin)
                levels[lname] = round(levels[lname] * 10 ** (-15 / 20), 3)
            if S and S["control"] == "EngineRPM" and lname == "exh":
                # the engine event lifts the exhaust 6 dB at idle, gone a tenth of the way up the revs, and
                # 3 dB on full engine braking
                fmod = [{"src": "rpmN", "curve": [[0, 1.995], [0.0996, 1]]}, {"src": "overrun", "curve": [[0, 1], [1, 1.413]]}]

            tape = S is not None and all("exact" in l for l in loops)   # the game's way: as tape, at their exact revs
            def setof(kind):
                ls = sorted([l for l in loops if l["kind"] == kind] + idle, key=lambda l: l["exact"] if tape else l["rpm"])
                return [dict({"file": f"{rel}/{lname}/{l['file']}", "rpm": l["exact"] if tape else l["rpm"]},
                             **({"gain": l["gain"]} if "gain" in l else {})) for l in ls]
            if S and sweeps:
                # how fast the revs are moving, 0 (loops) .. 1 (sweep): the revs less themselves a moment
                # ago is their rate times that moment
                tau = 1.0 / max(S["smoothing"], 0.1)
                layerControls.append({"id": f"{lname}Lag", "type": "value", "value": {"src": rx, "smooth": round(tau, 4)}})
                r0, r1 = S["loopRate"] * tau, max(S["granRate"], S["loopRate"] + 1) * tau
                layerControls.append({"id": f"{lname}Move", "type": "value", "value": {
                    "src": {"div": [{"max": [{"sub": [rx, f"{lname}Lag"]}, {"sub": [f"{lname}Lag", rx]}]}, "sweepAt"]},
                    "curve": [[round(r0, 2), 0], [round(r1, 2), 1]]},
                    "comment": f"0 under {S['loopRate']:g} rpm/s .. 1 over {S['granRate']:g} rpm/s, times the knob sweepAt"})
                # the game's rates suit its cars: a hypercar's revs climb past 1000 rpm/s through most of a
                # pull, so it is heard as the sweep. A slower car's don't, and the pull would be the steady
                # loops handed one to the next (heard as steps). sweepAt scales the rates: 1 the game's own.
                layerKnobs["sweepAt"] = {"value": a.sweep_at, "min": 0.1, "max": 1}
            layer = [{"src": "load", "curve": thr}] if thr else []
            # each layer's own level knob: every recording arrives level-matched, so the balance is set here
            layerKnobs[f"{lname}Level"] = {"value": levels.get(lname, 1.0), "min": 0, "max": 2}
            layer.append({"src": f"{lname}Level"})
            if norm:
                layer.append({"src": "rpmN", "curve": norm})
            layer += fmod
            if S and S["trans"]:
                layer.append({"src": "kmh", "curve": [[round(k * a.top_speed, 1), v] for k, v in S["trans"]]})
            def add(node):
                nodes.append(node); sides.get(lname, centre).append(node["id"])
            for kind, g in (("on", "onGain"), ("off", "offGain")):
                sw = sweeps.get(kind)
                if not sw and not any(l["kind"] == kind for l in loops):
                    continue                 # nothing recorded this way (a silent Dec intake): the game plays nothing
                extra = {} if rx == "rpm" else {"rpm": rx}
                if sw and S:
                    # the game's balance: min + move * max * (1 - min), by the sets' two curves over the revs;
                    # held under the sweep's ends; sweep and loops share it at equal power
                    bal = {"mul": [f"{lname}Move"] + ([{"src": rx, "curve": S["balMax"]}] if S["balMax"] else [])}
                    if len(bal["mul"]) == 1:
                        bal = f"{lname}Move"
                    if S["balMin"]:
                        mn = {"src": rx, "curve": S["balMin"]}
                        bal = {"add": [mn, {"mul": [bal, {"sub": [1, mn]}]}]}
                    if S["zone"] >= 1 and sw["hi"] - sw["lo"] > 2:
                        z = min(S["zone"], (sw["hi"] - sw["lo"]) / 2)
                        bal = {"min": [bal, {"src": rx, "curve": [[round(sw["lo"]), 0], [round(sw["lo"] + z), 1],
                                                                    [round(sw["hi"] - z), 1], [round(sw["hi"]), 0]]}]}
                    bid = f"{lname}{kind.capitalize()}Bal"
                    layerControls.append({"id": bid, "type": "value", "value": bal})
                    add(dict({"id": f"{lname}{kind.capitalize()}Sweep", "type": "sweep",
                              "file": f"{rel}/{lname}/{sw['file']}", "cycles": f"{rel}/{lname}/{sw['cycles']}",
                              "gain": {"mul": [g, {"src": bid, "pow": 0.5}] + layer}},
                             **extra, **{"xfade": S["xfade"], "walk": S["walk"]}))
                    loopGain = {"mul": [g, {"src": {"sub": [1, bid]}, "pow": 0.5}] + layer}
                elif sw:
                    # the sweep above where it starts (a little in, where its revs are sure), the loops below it
                    lo, hi = sw["lo"], sw["lo"] * 1.06
                    over = {"src": rx, "curve": [[round(lo), 0], [round(hi), 1]]}
                    under = {"src": rx, "curve": [[round(lo), 1], [round(hi), 0]]}
                    add(dict({"id": f"{lname}{kind.capitalize()}Sweep", "type": "sweep",
                              "file": f"{rel}/{lname}/{sw['file']}", "cycles": f"{rel}/{lname}/{sw['cycles']}",
                              "gain": {"mul": [g, over] + layer}}, **extra))
                    loopGain = {"mul": [g, under] + layer}
                else:
                    loopGain = {"mul": [g] + layer} if layer else g
                if not setof(kind):
                    continue                 # a sweep but every loop silent: nothing at steady revs, as the game
                if tape:
                    gaps = [b["rpm"] - c["rpm"] for c, b in zip(setof(kind), setof(kind)[1:])]
                    blend = min(1.0, S["xrange"] / max(gaps)) if gaps and max(gaps) > 0 else 1.0
                    add(dict({"id": f"{lname}{kind.capitalize()}", "type": "loops", "mode": "tape", "sync": True, "loops": setof(kind),
                              "life": 0, "blend": round(min(a.blend, blend), 3), "gain": loopGain}, **extra))
                else:
                    add(dict({"id": f"{lname}{kind.capitalize()}", "type": "loops", "mode": "grains", "loops": setof(kind),
                              "formant": 0, "life": 0, "blend": a.blend, "exact": True, "gain": loopGain}, **extra))
            notes.append(f"{lname}: {len(loops)} loops ({sum(l['kind'] == 'on' for l in loops)} on, "
                         f"{sum(l['kind'] == 'off' for l in loops)} off, {len(idle)} idle)"
                         + (f", {silent} silent left out" if silent else "")
                         + (", the set's settings" if S else "")
                         + "".join(f"; {k} sweep {v['lo']:.0f}..{v['hi']:.0f} rpm" for k, v in sweeps.items()))
    finally:
        shutil.rmtree(work, ignore_errors=True)

    xc, xn, xo, knobs = drivetrain(a.whine, a.turbo)
    knobs = {**layerKnobs, **knobs}
    # the engine in the middle (whole in mono too); stereo: the space around the car, a small room each
    # side, slightly different (decorrelated reflections), fed from above 220 Hz so the bass stays centred.
    # (Two copies of a layer, one each side, stay nearly identical: neighbouring cycles of a sweep are.)
    edge = []
    if a.edge > 0:
        # an exciter: the recordings are dull above 1 kHz (the game brightens them in its mix); the engine's
        # upper mids, saturated a little, grow new harmonics of its own pulses; only the highs of that are added
        knobs["edge"] = {"value": 0.5, "min": 0, "max": 1}
        xn += [{"id": "edgeIn", "type": "filter", "mode": "highpass", "in": centre, "freq": 700, "stages": 2,
                "comment": "the engine above 700 Hz"},
               {"id": "edgeSat", "type": "shaper", "mode": "asym", "in": "edgeIn", "drive": 6, "bias": 0.2,
                "comment": "saturated: new harmonics of the engine's own firing, no noise"},
               {"id": "edgeHigh", "type": "filter", "mode": "highpass", "in": "edgeSat", "freq": 1800, "stages": 2},
               {"id": "edge", "type": "amp", "in": "edgeHigh", "gain": {"src": "edge", "scale": round(2 * a.edge, 3)},
                "comment": "the rasp, added under the engine"}]
        edge = ["edge"]
    engineIn = centre + edge
    if a.game_filters:
        xn += [{"id": "chanHigh", "type": "filter", "mode": "highpass", "in": engineIn, "freq": 95, "q": 0.4,
                "comment": "the game's channel highpass"},
               {"id": "chanLow", "type": "filter", "mode": "lowpass", "in": "chanHigh", "freq": 11000, "q": 0.707,
                "comment": "and its lowpass"}]
        engineIn = ["chanLow"]
    if game and not ev0:
        # a broad lift of the mids, off unless turned up: the game's live mix held one EQ like this (a peak
        # at 700 Hz, Q 0.24, +9.2 dB), though which sound it sat on isn't known. At low revs the recordings
        # are nearly all firing fundamental (100-200 Hz), which sounds muted; this is the counterweight.
        knobs["mids"] = {"value": 0, "min": 0, "max": 9.2}
        xn += [{"id": "mids", "type": "filter", "mode": "peak", "in": engineIn, "freq": 700, "q": 0.24,
                "gain": {"src": "mids"}, "comment": "dB of broad lift about 700 Hz (knob mids; 0: none)"}]
        engineIn = ["mids"]
    if a.game_mix is not None:
        # the racing game's own engine mix, read from its sound banks: the engine event's compressor (fast:
        # inside each cycle) and air shelf, then the engine bus's EQ. Our level is raised by the trim into
        # it (its threshold is set for the game's levels) and lowered by as much after.
        t = a.game_mix
        eq = [("hs4k5", "highshelf", 4500, 0.707, 1.5), ("p80", "peak", 80, 2, 2), ("p220", "peak", 220, 8, -8),
              ("p374", "peak", 374, 2.1, -4), ("p620", "peak", 620, 2.8, 9), ("p1k", "peak", 1000, 0.6, 0.5),
              ("p2k", "peak", 2000, 3, 4), ("p5k", "peak", 5000, 1.6, 5)]
        xn.append({"id": "mixIn", "type": "amp", "in": engineIn + xo, "gain": round(10 ** (t / 20), 4),
                   "comment": f"raised {t:+g} dB to the game's levels (whine and turbo too: the game mixes them with the engine)"})
        xn.append({"id": "mixComp", "type": "compressor", "in": "mixIn", "threshold": -15.5, "ratio": 4, "attack": 0.1,
                   "release": 10, "comment": "the game's engine compressor"})
        prev = "mixComp"
        for name, mode, f, q, g in eq:
            xn.append({"id": "mix_" + name, "type": "filter", "mode": mode, "in": prev, "freq": f, "q": q, "gain": g})
            prev = "mix_" + name
        # the engine bus's light distortion comes before its EQ: put it in front of the EQ chain
        xn.insert(next(i for i, x in enumerate(xn) if x["id"] == "mix_p80"),
                  {"id": "mixDist", "type": "shaper", "mode": "soft", "in": "mix_hs4k5", "drive": 0.1, "comment": "the engine bus's distortion, level 0.1"})
        next(x for x in xn if x["id"] == "mix_p80")["in"] = "mixDist"
        # then the sound-effects bus everything leaves by: a slow compressor, a touch of EQ, the saturator
        xn += [{"id": "sfxComp", "type": "compressor", "in": prev, "threshold": -21, "ratio": 2.3, "attack": 46, "release": 90,
                "makeup": 1, "comment": "the effects bus's compressor (slow: evens out the phrases)"},
               {"id": "sfx_p120", "type": "filter", "mode": "peak", "in": "sfxComp", "freq": 120, "q": 1, "gain": -1},
               {"id": "sfx_hs8k", "type": "filter", "mode": "highshelf", "in": "sfx_p120", "freq": 8000, "q": 0.707, "gain": 1},
               {"id": "sfxSat", "type": "shaper", "mode": "tanh", "in": "sfx_hs8k", "drive": {"src": "saturate", "scale": 2},
                "mix": 0.505, "gain": 0.891,
                "comment": "the game's saturator (its settings 1, 0.505, -1 read as drive, mix, dB out: a guess)"}]
        knobs["saturate"] = {"value": 0.5, "min": 0, "max": 1}
        prev = "sfxSat"
        xn.append({"id": "gameMix", "type": "amp", "in": prev, "gain": {"src": "mix"},
                   "comment": "at the game's level (as loud as a game or a video); the mix knob trims it"})
        knobs["mix"] = {"value": 2, "min": 0, "max": 4}
        engineIn, xo = ["gameMix"], []
    outputs = [{"id": "engine", "type": "output", "in": engineIn + xo}]
    if a.stereo:
        knobs["space"] = {"value": 0.8 if game else 0.35, "min": 0, "max": 1}   # the game's way: set by ear, 0.8
        xn += [{"id": "roomSend", "type": "filter", "mode": "highpass", "in": centre, "freq": 220, "stages": 2,
                "comment": "what the rooms hear: the engine above 220 Hz"},
               {"id": "roomL", "type": "space", "in": "roomSend", "size": 0.33, "decay": 0.22, "damp": 8000, "mix": 1,
                "gain": {"src": "space"}, "comment": "reflections on the left"},
               {"id": "roomR", "type": "space", "in": "roomSend", "size": 0.47, "decay": 0.22, "damp": 8000, "mix": 1,
                "gain": {"src": "space"}, "comment": "and on the right, a slightly different space"}]
        outputs += [{"id": "left", "type": "output", "in": "roomL", "pan": -1},
                    {"id": "right", "type": "output", "in": "roomR", "pan": 1}]
    outputs += [{"id": f"cabin{k[-1].upper()}", "type": "output", "in": v, "pan": pan}
                for k, v, pan in (("inl", sides["inl"], -1), ("inr", sides["inr"], 1)) if v]
    name = a.name or "Imported loops"
    patch = {
        "name": name, "idle": int(round(min(lows) / scale)), "redline": int(round(max(tops) / scale / 100) * 100),
        "engine": not ev0, "gears": not ev0, "trim": a.trim, "clip": 1.3, "highpass": 25,
        "controls": ([] if rpmX == "rpm" else [
            {"id": "setRpm", "type": "value", "value": {"src": "rpm", "scale": round(scale, 4)},
             "comment": "the revs the recordings are played at: the car's times its RPMScalar"}]) + ([
            # the game's way: Dec under 3 % of pedal, Acc over 10 %, a straight (not equal-power) crossfade
            # between; how loud is the sets' throttle curves
            {"id": "on", "type": "value", "value": {"src": "load", "curve": [[0.03, 0], [0.10, 1]], "smooth": 0.03}},
            {"id": "onGain", "type": "value", "value": "on"},
            {"id": "offGain", "type": "value", "value": {"sub": [1, "on"]}}
        ] + layerControls if game else [
            {"id": "on", "type": "value", "value": {"src": "load", "smooth": [0.04, 0.15]}},
            {"id": "onGain", "type": "value", "value": {"mul": [{"src": "on", "curve": [[0, 0.1], [0.3, 0.7], [1, 1]]},
                                                               {"src": "shifting", "scale": -0.3, "offset": 1}]}},
            {"id": "offGain", "type": "value", "value": {"src": "on", "curve": [[0, 1], [0.3, 0.35], [0.6, 0]]}}
        ]),
        "nodes": nodes + xn + outputs
    }
    if knobs:
        patch["knobs"] = knobs
    patch["controls"] += xc
    head = (f"// {name}: a game's loop sets, imported by tools/import_loop_set.py. Personal use only: the\n"
            f"// recordings are someone else's and can't ship. Per layer, the on loops play on the throttle and the off\n"
            + (f"// ones off it; put together from the sets' own settings (levels, curves; loops at steady revs, the sweep while they move).\n" if game else
               f"// ones off it, crossfaded by load; each loop level-matched; grains with formant 0 (no hollow between loops).\n")
            + "".join(f"//   {n}\n" for n in notes))
    with open(a.patch, "w") as o:
        o.write(head + json.dumps(patch, indent=1) + "\n")
    print("\n".join(notes))
    print(f"{patch['idle']}..{patch['redline']} rpm -> {a.patch}")


if __name__ == "__main__":
    main()
