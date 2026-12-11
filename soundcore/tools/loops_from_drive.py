#!/usr/bin/env python3
"""Loops for the `loops` node, cut from a recording of a car being driven (gameplay, an onboard video).

A drive rarely holds its revs, so the loops are made from the sweeps: the revs are followed through
the whole recording (the engine's firing rate, a harmonic sum followed by a Viterbi path so it
doesn't jump octaves), each stretch is sorted into on the throttle (revs climbing, or steady and
loud) or off it (revs falling slowly: engine braking; a shift's sudden drop is neither), and for
each target rpm the passes through it are resampled to hold exactly that rpm (time-varying
resampling: the sweep "flattened") and joined with crossfades into one loop. The cleanest passes are
chosen: strongly tonal (the engine), no sudden noise (screech, a hit), not quiet.

  loops_from_drive.py drive.mp3 outdir --cylinders 8 [--from 124 --to 570] [--step 500] [--plot track.png]

Writes outdir/on_<rpm>.wav, outdir/off_<rpm>.wav (mono 48 kHz 16-bit), outdir/loops.json (what
was found), and with --patch, a soundcore patch that crossfades them.
"""
import argparse, json, os, subprocess, sys
import numpy as np
import scipy.io.wavfile as wavfile
import scipy.signal as sg

SR = 48000


def decode(path, sr):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-ac", "1", "-ar", str(sr), "-f", "f32le", "-"],
                         check=True, capture_output=True).stdout
    return np.frombuffer(raw, dtype=np.float32).astype(np.float64)


def track(x16, t0, t1, fmax=78.0, fmin=12.0, hop_s=0.02):
    """The engine's cycle rate every hop (the spacing of its harmonics): times (s), Hz, tonality (dB).

    Each moment, every candidate spacing is scored by its harmonics less the points halfway between
    them (twice the truth finds true harmonics halfway: it loses; half of it finds gaps on its own:
    it loses). A Viterbi path then joins the moments: moving costs a little (a shift's fast drop
    still fits), a jump of near an octave costs a lot. fmax: the limiter's cycle rate, a little over
    (nothing above it can be the engine)."""
    sr = 16000
    n = 2048
    hop = int(hop_s * sr)
    win = np.hanning(n)
    per_oct = 96
    cands = fmin * 2 ** (np.arange(0, np.log2(fmax / fmin) * per_oct) / per_oct)
    K = 60
    bins = np.arange(n // 2 + 1)
    fr = bins * sr / n
    starts = np.arange(int(t0 * sr), int(t1 * sr) - n, hop)
    S = np.empty((len(starts), len(cands)))
    ton = np.empty(len(starts))
    for i, s in enumerate(starts):
        L = 20 * np.log10(np.abs(np.fft.rfft(x16[s:s + n] * win)) + 1e-9)
        L -= np.median(L[(fr > 40) & (fr < 4000)])
        # only harmonics from 90 Hz to 2.5 kHz count: below, the road's rumble fills the gaps and an
        # octave too low scores as well as the truth
        acc = np.zeros(len(cands))
        wsum = np.zeros(len(cands))
        for k in range(1, K + 1):
            use = (k * cands > 90) & (k * cands < 2500)
            d = np.interp(k * cands * n / sr, bins, L) - np.interp((k - 0.5) * cands * n / sr, bins, L)
            acc += np.where(use, d, 0)
            wsum += use
        S[i] = acc / np.maximum(wsum, 1)
        ton[i] = S[i].max()
    nC = len(cands)
    D = 40                                     # up to 5/12 octave a hop (a shift's drop)
    steps = np.arange(-D, D + 1)
    cost = 0.08 * np.abs(steps) + 0.004 * steps ** 2
    V = S[0].copy()
    back = np.zeros((len(starts), nC), dtype=np.int32)
    idx = np.arange(nC)
    for i in range(1, len(starts)):
        best = np.full(nC, -1e9)
        arg = np.zeros(nC, dtype=np.int32)
        for d, c in zip(steps, cost):
            src = np.roll(V, d) - c
            if d > 0: src[:d] = -1e9
            elif d < 0: src[d:] = -1e9
            better = src > best
            best[better] = src[better]
            arg[better] = (idx - d)[better]
        V = best + S[i]
        back[i] = arg
    path = np.zeros(len(starts), dtype=np.int32)
    path[-1] = int(np.argmax(V))
    for i in range(len(starts) - 1, 0, -1):
        path[i - 1] = back[i, path[i]]
    return (starts + n / 2) / sr, cands[path], ton


def classify(t, rpm, limiter):
    """Each hop: 1 on the throttle, -1 off it (engine braking), 0 neither (a shift, a blip, the limiter, unsure)."""
    hop = t[1] - t[0]
    k = max(1, int(round(0.1 / hop)))
    sm = np.convolve(rpm, np.ones(2 * k + 1) / (2 * k + 1), "same")
    slope = np.gradient(sm, hop)                      # rpm per second
    cls = np.zeros(len(t), dtype=int)
    cls[(slope > 250) & (slope < 6000)] = 1
    cls[(slope < -250) & (slope > -2500)] = -1
    # a shift: a drop of 7 % or more within a quarter second; nothing near it counts
    q = int(round(0.25 / hop))
    bad = np.zeros(len(t), dtype=bool)
    for i in range(len(t) - q):
        if rpm[i + q] < 0.93 * rpm[i]:
            bad[max(0, i - int(0.1 / hop)):i + q + int(0.2 / hop)] = True
    bad |= rpm > 0.985 * limiter
    cls[bad] = 0
    # off the throttle must last: half a second at least, or it's the dip of a shift
    out = cls.copy()
    i = 0
    while i < len(t):
        j = i
        while j < len(t) and cls[j] == cls[i]: j += 1
        if cls[i] == -1 and (j - i) * hop < 0.5: out[i:j] = 0
        if cls[i] == 1 and (j - i) * hop < 0.25: out[i:j] = 0
        i = j
    return out, slope


def flatten(x, sr, t, rpm, i0, i1, target):
    """The audio of hops i0..i1, resampled as it goes so it holds exactly target rpm."""
    a, b = t[i0], t[i1]
    p = a * sr
    out = []
    while p < b * sr - 2:
        r = target / np.interp(p / sr, t, rpm)           # read faster while the revs are low
        j = int(p); fr = p - j
        y0, y1, y2, y3 = x[j - 1], x[j], x[j + 1], x[j + 2]   # cubic (Catmull-Rom)
        out.append(y1 + 0.5 * fr * (y2 - y0 + fr * (2 * y0 - 5 * y1 + 4 * y2 - y3 + fr * (3 * (y1 - y2) + y3 - y0))))
        p += r
    return np.array(out)


def join(pieces, sr, fade=0.03):
    n = int(fade * sr)
    y = pieces[0]
    for q in pieces[1:]:
        if len(y) < n or len(q) < n:
            y = np.concatenate([y, q]); continue
        ramp = np.linspace(0, 1, n)
        y = np.concatenate([y[:-n], y[-n:] * np.cos(ramp * np.pi / 2) + q[:n] * np.sin(ramp * np.pi / 2), q[n:]])
    return y


def write_patch(a, found, limiter):
    """On-throttle and off-throttle loop sets, crossfaded by load; each as firing-synced grains and as
    resynthesised orders (the knob synth: 0 grains, 1 orders), like ioniq5n_loops.json."""
    rel = os.path.relpath(os.path.abspath(a.outdir), os.path.dirname(os.path.abspath(a.patch)))
    hold = [l for l in found if l["kind"] == "hold"]
    def loopset(kind):
        ls = sorted([l for l in found if l["kind"] == kind] + hold, key=lambda l: l["rpm"])
        return [{"file": rel + "/" + l["file"], "rpm": l["rpm"]} for l in ls]
    on, off = loopset("on"), loopset("off")
    def node(id_, mode, loops, gain):
        n = {"id": id_, "type": "loops", "mode": mode, "loops": loops, "gain": gain}
        if mode == "orders": n["clean"] = 0.3
        return n
    patch = {
        "name": a.name,
        "idle": int(a.idle), "redline": int(round(limiter / 100) * 100), "engine": True, "gears": True,
        "trim": 2.0, "clip": 1.3, "highpass": 30,
        "knobs": {"synth": {"value": 0, "min": 0, "max": 1}},
        "controls": [
            {"id": "on", "type": "value", "value": {"src": "load", "smooth": [0.04, 0.15]}},
            {"id": "onGain", "type": "value", "value": {"mul": [{"src": "on", "curve": [[0, 0.1], [0.3, 0.7], [1, 1]]},
                                                               {"src": "shifting", "scale": -0.3, "offset": 1}]}},
            {"id": "offGain", "type": "value", "value": {"src": "on", "curve": [[0, 1], [0.3, 0.35], [0.6, 0]]}}
        ],
        "nodes": [
            node("onGrains", "grains", on, {"mul": ["onGain", {"src": "synth", "scale": -1, "offset": 1}]}),
            node("onOrders", "orders", on, {"mul": ["onGain", "synth"]}),
            node("offGrains", "grains", off, {"mul": ["offGain", {"src": "synth", "scale": -1, "offset": 1}]}),
            node("offOrders", "orders", off, {"mul": ["offGain", "synth"]}),
            {"id": "engine", "type": "output", "in": ["onGrains", "onOrders", "offGrains", "offOrders"]}
        ]
    }
    head = (f"// {a.name}: loops cut from {os.path.basename(a.recording)} by tools/loops_from_drive.py (personal use only:\n"
            f"// the recording isn't ours). On the throttle the on loops play, off it the off ones, crossfaded by load;\n"
            f"// each loop flattened from the sweeps to hold its rpm. Knob synth: 0 grains, 1 resynthesised orders.\n"
            f"// The recording covers {min(l['rpm'] for l in found)}..{int(limiter)} rpm: below that the lowest loop is pitched down.\n")
    body = json.dumps(patch, indent=1)
    with open(a.patch, "w") as o:
        o.write(head + body + "\n")
    print("patch:", a.patch)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("recording")
    ap.add_argument("outdir")
    ap.add_argument("--per-cycle", type=float, default=120,
                    help="rpm per Hz of the tracked rate: 120 when it's the engine cycle (two turns), 60 a turn")
    ap.add_argument("--from", dest="t0", type=float, default=0)
    ap.add_argument("--to", dest="t1", type=float, default=0)
    ap.add_argument("--step", type=float, default=500)
    ap.add_argument("--seconds", type=float, default=2.0, help="each loop's length")
    ap.add_argument("--plot")
    ap.add_argument("--retrack", action="store_true")
    ap.add_argument("--hold", nargs=3, type=float, metavar=("FROM", "TO", "RPM"),
                    help="a stretch where the revs are held (a launch hold, idle) at a known rpm: cut as hold_<rpm>.wav")
    ap.add_argument("--patch", help="write a soundcore patch that crossfades the loops (its paths relative to it)")
    ap.add_argument("--name", default="Recorded engine")
    ap.add_argument("--idle", type=float, default=1000)
    a = ap.parse_args()
    os.makedirs(a.outdir, exist_ok=True)
    tp = os.path.join(a.outdir, "track.npy")
    if a.retrack or not os.path.exists(tp):
        x16 = decode(a.recording, 16000)
        t1 = a.t1 or len(x16) / 16000
        t, f, ton = track(x16, a.t0, t1)
        np.save(tp, np.c_[t, f, ton])
    t, f, ton = np.load(tp).T
    rpm = f * a.per_cycle
    limiter = np.percentile(rpm, 99.8)
    cls, slope = classify(t, rpm, limiter)
    print(f"revs {np.percentile(rpm, 1):.0f}..{limiter:.0f} (the limiter); on the throttle {np.mean(cls == 1) * 100:.0f} % of the time, "
          f"off it {np.mean(cls == -1) * 100:.0f} %")

    x = decode(a.recording, SR)
    # how clean each hop is: tonal (the engine) and no sudden noise above 3 kHz (screech, hits)
    hopS = int((t[1] - t[0]) * SR)
    hi = np.array([np.sqrt(np.mean(x[int(tt * SR) - hopS:int(tt * SR) + hopS] ** 2) + 1e-12) for tt in t])
    b, aa = sg.butter(4, 3000 / (SR / 2), "high")
    xh = sg.filtfilt(b, aa, x[int(t[0] * SR):int(t[-1] * SR) + SR])
    hh = np.array([np.sqrt(np.mean(xh[max(0, int((tt - t[0]) * SR) - hopS):int((tt - t[0]) * SR) + hopS] ** 2) + 1e-12) for tt in t])
    level = 20 * np.log10(hi)
    bright = 20 * np.log10(hh) - level
    flux = np.abs(np.gradient(bright)) + np.abs(np.gradient(level))
    quality = ton - 2.0 * np.convolve(flux, np.ones(9) / 9, "same") - 0.5 * np.maximum(bright - np.median(bright), 0)

    found = []
    lo = np.ceil(np.percentile(rpm[cls != 0], 0.2) / a.step) * a.step
    targets = np.arange(lo, limiter - 0.02 * limiter, a.step)
    for kind, c in (("on", 1), ("off", -1)):
        for R in targets:
            near = (cls == c) & (np.abs(rpm - R) < 0.06 * R)
            runs = []
            i = 0
            while i < len(t):
                if near[i]:
                    j = i
                    while j < len(t) and near[j]: j += 1
                    if (j - i) * (t[1] - t[0]) >= 0.12:
                        runs.append((float(np.mean(quality[i:j])), i, j - 1))
                    i = j
                else:
                    i += 1
            if not runs:
                continue
            runs.sort(reverse=True)
            pieces, used, total = [], [], 0.0
            for qv, i0, i1 in runs:
                y = flatten(x, SR, t, rpm, i0, i1, R)
                pieces.append(y); used.append((round(float(t[i0]), 2), round(float(t[i1]), 2), round(qv, 1)))
                total += len(y) / SR
                if total >= a.seconds: break
            y = join(pieces, SR)
            name = f"{kind}_{int(R)}.wav"
            wavfile.write(os.path.join(a.outdir, name), SR, (np.clip(y, -1, 1) * 32767).astype(np.int16))
            found.append({"file": name, "kind": kind, "rpm": int(R), "seconds": round(len(y) / SR, 2), "passes": used,
                          "level": round(float(20 * np.log10(np.sqrt(np.mean(y ** 2)) + 1e-12)), 1)})
            print(f"  {name:14s} {len(y) / SR:4.1f} s from {len(used)} passes, level {found[-1]['level']:6.1f} dBFS, "
                  f"quality {np.mean([u[2] for u in used]):.1f}")
    if a.hold:
        h0, h1, hr = a.hold
        # the steadiest, cleanest seconds of it: the stretch's own audio, already at its revs
        best, bs = -1e9, h0
        for st in np.arange(h0, h1 - a.seconds, 0.25):
            m = (t >= st) & (t < st + a.seconds)
            if m.any() and np.mean(quality[m]) > best: best, bs = float(np.mean(quality[m])), st
        y = x[int(bs * SR):int((bs + a.seconds) * SR)]
        name = f"hold_{int(hr)}.wav"
        wavfile.write(os.path.join(a.outdir, name), SR, (np.clip(y, -1, 1) * 32767).astype(np.int16))
        found.append({"file": name, "kind": "hold", "rpm": int(hr), "seconds": a.seconds, "passes": [[round(bs, 2), round(bs + a.seconds, 2), round(best, 1)]],
                      "level": round(float(20 * np.log10(np.sqrt(np.mean(y ** 2)) + 1e-12)), 1)})
        print(f"  {name:14s} {a.seconds:4.1f} s held, from {bs:.1f} s, level {found[-1]['level']:6.1f} dBFS")
    if a.patch:
        write_patch(a, found, limiter)
    with open(os.path.join(a.outdir, "loops.json"), "w") as o:
        json.dump({"recording": os.path.basename(a.recording), "limiter": round(float(limiter)), "loops": found}, o, indent=1)

    if a.plot:
        import matplotlib; matplotlib.use("Agg"); import matplotlib.pyplot as plt
        x16 = decode(a.recording, 16000)
        t0, t1 = t[0], t[-1]
        rows = int(np.ceil((t1 - t0) / 120))
        fig, axs = plt.subplots(rows, 1, figsize=(18, 3.2 * rows))
        for r, ax in enumerate(np.atleast_1d(axs)):
            s0, s1 = t0 + r * 120, min(t1, t0 + (r + 1) * 120)
            seg = x16[int(s0 * 16000):int(s1 * 16000)]
            ff, tt, P = sg.spectrogram(seg, 16000, nperseg=2048, noverlap=1792)
            ax.pcolormesh(tt + s0, ff, 10 * np.log10(P + 1e-12), vmin=-110, vmax=-35, shading="auto", cmap="gray_r")
            m = (t >= s0) & (t < s1)
            ax.scatter(t[m], rpm[m] / 10, c=np.where(cls[m] == 1, "red", np.where(cls[m] == -1, "blue", "#bbb")), s=2)
            ax.set_ylim(0, 1200); ax.set_xlim(s0, s1)
            ax.set_ylabel("Hz  /  rpm / 10")
        plt.tight_layout(); plt.savefig(a.plot, dpi=55)


if __name__ == "__main__":
    main()
