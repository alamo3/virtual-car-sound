# The guide's figures, from the engine's own output (tapped node by node: see build.sh).
import csv, sys, os
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

here = os.path.dirname(os.path.abspath(__file__))
fig = os.path.join(here, "fig")
SR = 48000
plt.rcParams.update({"font.size": 9, "axes.spines.top": False, "axes.spines.right": False, "axes.titlesize": 9,
                     "axes.titleweight": "bold", "axes.titlelocation": "left", "figure.dpi": 200})
INK, BLUE, ORANGE, GREY = "#222831", "#2f6db5", "#d9822b", "#9aa0a6"

def load(name):
    with open(os.path.join(fig, name)) as f:
        r = csv.reader(f); head = next(r); rows = np.array([[float(v) for v in row] for row in r])
    return {h: rows[:, i] for i, h in enumerate(head)}

on, off, fixed = load("taps_on.csv"), load("taps_off.csv"), load("taps_fixed.csv")

# 1. the chain, stage by stage, on load at 3000 rpm
stages = [("firings", "firings: one sample per firing, at its level (the pattern)"),
          ("fire", "fire (burst): each firing a rise and fall"),
          ("body", "body (lowpass) + pipes (resonator): the exhaust's tone"),
          ("rasp", "rasp (asym shaper): harmonics, lopsided like a real exhaust"),
          ("exhaust", "tube (short delay, feedback) -> exhaust (output)")]
t0 = 4800; n = int(0.04 * SR)
t = np.arange(n) / SR * 1000
f1, axes = plt.subplots(len(stages), 1, figsize=(6.6, 6.2), sharex=True)
for ax, (k, title) in zip(axes, stages):
    y = on[k][t0:t0 + n]
    if k == "firings":
        idx = np.nonzero(y)[0]
        ax.vlines(t[idx], 0, y[idx], color=BLUE, lw=1.6); ax.set_ylim(0, max(1e-6, y.max()) * 1.15)
    else:
        ax.plot(t, y, color=BLUE, lw=0.9)
    ax.set_title(title, color=INK); ax.set_yticks([])
axes[-1].set_xlabel("milliseconds (3000 rpm, on the pedal: 125 firings a second)")
f1.tight_layout(); f1.savefig(os.path.join(fig, "chain.png")); plt.close(f1)

# 2. one firing's burst, off and on the pedal, and what its rise does to the spectrum
def burst(ta, td, N=4096):
    tt = np.arange(N) / SR
    y = np.exp(-tt / td) - (np.exp(-tt / ta) if ta > 1e-6 else 0)
    return tt, y / y.max()
fh = 3000 / 24.0
offA, offD = max(0.00002, 0.002 / fh), 0.15 / fh
onA, onD = min(0.0012, 0.05 / fh), 0.1 / fh
f2, (a, b) = plt.subplots(1, 2, figsize=(6.6, 2.5))
for (ta, td, c, lab) in [(offA, offD, ORANGE, "off the pedal: attack %.2f ms" % (offA * 1e3)), (onA, onD, BLUE, "on the pedal: attack %.2f ms" % (onA * 1e3))]:
    tt, y = burst(ta, td)
    a.plot(tt[:200] * 1e3, y[:200], color=c, lw=1.4, label=lab)
    Y = np.abs(np.fft.rfft(y, 65536)); fr = np.fft.rfftfreq(65536, 1 / SR)
    b.semilogx(fr[1:], 20 * np.log10(Y[1:] / Y[1:].max()), color=c, lw=1.4)
a.set_title("one firing's burst (fire, at 3000 rpm)"); a.set_xlabel("ms"); a.set_yticks([]); a.legend(frameon=False, fontsize=7)
b.set_title("its spectrum"); b.set_xlabel("Hz"); b.set_ylabel("dB"); b.set_xlim(50, 20000); b.set_ylim(-60, 3)
b.grid(alpha=0.25)
f2.tight_layout(); f2.savefig(os.path.join(fig, "burst.png")); plt.close(f2)

# 3. the whole exhaust on vs off the pedal, and on with the attack held at its off-pedal value
def spec(x):
    N = 1 << int(np.log2(len(x)))
    X = np.abs(np.fft.rfft(x[:N] * np.hanning(N))) ** 2
    fr = np.fft.rfftfreq(N, 1 / SR)
    cs = 2 ** np.arange(np.log2(60), np.log2(16000), 1 / 6)
    return cs, np.array([10 * np.log10(X[(fr >= c / 2 ** (1 / 12)) & (fr < c * 2 ** (1 / 12))].sum() + 1e-20) for c in cs])
f3, ax = plt.subplots(figsize=(6.6, 2.8))
ref = None
for x, c, lab, ls in [(off["exhaust"], ORANGE, "off the pedal", "-"), (on["exhaust"], BLUE, "on the pedal (as patched)", "-"),
                      (fixed["exhaust"], BLUE, "on the pedal, fire.attack held at its off-pedal value", "--")]:
    cs, s = spec(x)
    ref = s.max() if ref is None else ref
    ax.semilogx(cs, s - ref, color=c, ls=ls, lw=1.4, label=lab)
ax.set_title("the Inline-5's exhaust at 3000 rpm (third-octave bands)"); ax.set_xlabel("Hz"); ax.set_ylabel("dB")
ax.set_xlim(60, 16000); ax.grid(alpha=0.25); ax.legend(frameon=False, fontsize=7)
f3.tight_layout(); f3.savefig(os.path.join(fig, "onoff.png")); plt.close(f3)
print("figures written")
