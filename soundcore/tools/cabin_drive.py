"""Build short cabin transients and offline spoken status clips for the Pi."""
import argparse
from pathlib import Path
import subprocess
import wave

import numpy as np

DIR = Path(__file__).resolve().parents[1] / "effects"
RATE = 48000
MESSAGES = {
    "update": "Update downloaded.",
    "build": "Preparing your sound update.",
    "ready": "Your update is ready for the next start.",
    "problem": "The sound update failed.",
}


def speech(model):
    for key, phrase in MESSAGES.items():
        # The player ducks the drive mix under speech. Keep the voice centered.
        raw = subprocess.check_output(
            ["piper", "-m", str(model), "-f", "-", "--length-scale", "1.02"],
            input=(phrase + "\n").encode())
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", "pipe:0", "-af",
                        "highpass=f=85,adelay=100:all=1,apad=pad_dur=0.16,"
                        "loudnorm=I=-20:TP=-4:LRA=7", "-ar", str(RATE), "-ac", "1",
                        str(DIR / f"say_{key}.wav")], input=raw, check=True)


def drive(name, duration, peak, seed):
    rng = np.random.default_rng(seed)
    t = np.arange(round(duration * RATE)) / RATE
    channels = np.zeros((len(t), 2))

    def strike(start, attack, decay, strength, hz, end, air=0, pan=0):
        x = np.maximum(0, t - start)
        env = (1 - np.exp(-x / attack)) ** 2 * np.exp(-x / decay)
        if air:
            f = np.fft.rfftfreq(len(t), 1 / RATE)
            spectrum = np.fft.rfft(rng.normal(size=len(t)))
            band = np.exp(-0.5 * ((f - hz) / air) ** 2) * np.minimum(1, f / 170)
            y = np.fft.irfft(spectrum * band, n=len(t))
            y /= y.std()
        else:
            tau = decay * 0.42
            cycles = end * x + (hz - end) * tau * (1 - np.exp(-x / tau))
            y = np.sin(2 * np.pi * cycles)
        channels[:] += (strength * env * y)[:, None] * np.sqrt([1 - pan, 1 + pan])

    if name == "up":
        # Short actuator tick, unload, then the clutch catches near the end of the cut.
        strike(0, .001, .012, .25, 1620, 0, 620, -.12)
        strike(.006, .002, .027, .48, 386, 206)
        strike(.041, .002, .055, 1, 156, 79)
        strike(.044, .001, .024, .24, 820, 0, 350, .1)
        strike(.052, .004, .043, .32, 249, 152)
    elif name == "down":
        # Rising rev-match breath before the softer engagement.
        strike(0, .009, .049, .17, 1030, 0, 440)
        strike(.003, .012, .066, .6, 126, 307)
        strike(.081, .002, .021, .26, 1240, 0, 480, .1)
        strike(.088, .003, .058, .84, 172, 95)
        strike(.094, .002, .035, .28, 442, 245)
    elif name == "build":
        strike(0, .09, .29, .8, 138, 582)
        strike(.055, .11, .25, .39, 206, 873)
        strike(.05, .12, .31, .32, 1220, 0, 575)
    else:
        strike(0, .003, .09, 1, 196, 78)
        strike(.01, .003, .046, .32, 377, 142)
        strike(.005, .009, .075, .29, 960, 0, 470)
        if name == "boom":
            strike(.048, .025, .15, .52, 127, 69)
            strike(.04, .04, .14, .18, 530, 0, 245, -.15)
    channels *= np.minimum(1, (t[-1] - t) / .03)[:, None] ** 2
    channels *= peak / np.max(np.abs(channels))
    with wave.open(str(DIR / f"cabin_{name}.wav"), "wb") as w:
        w.setparams((2, 2, RATE, 0, "NONE", "NONE"))
        w.writeframes(np.rint(channels * 32767).astype("<i2").tobytes())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--voice", type=Path, help="Piper ONNX model. Omit to keep the existing speech.")
    args = parser.parse_args()
    if args.voice:
        speech(args.voice)
    drive("up", .231, .64, 111)
    drive("down", .298, .59, 112)
    drive("build", .53, .43, 113)
    drive("bang", .36, .61, 114)
    drive("boom", .68, .66, 115)
