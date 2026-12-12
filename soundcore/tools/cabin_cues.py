"""Render the native player's cabin chime and repeating reverse cue at 48 kHz."""
from pathlib import Path
import wave

import numpy as np

RATE = 48000
EFFECTS = Path(__file__).resolve().parents[1] / "effects"


def render(name, duration, notes, peak):
    t = np.arange(round(RATE * duration)) / RATE
    stereo = np.zeros((len(t), 2))
    for start, hz, level, attack, decay, pan in notes:
        x = np.maximum(0, t - start)
        env = (1 - np.exp(-x / attack)) ** 2 * np.exp(-x / decay)
        # A rounded fundamental, with a little glass that fades before the body.
        phase = 2 * np.pi * hz * x
        tone = np.sin(phase) + np.exp(-3 * x / decay) * (
            0.24 * np.sin(2.003 * phase) + 0.09 * np.sin(3.012 * phase))
        stereo += (level * env * tone)[:, None] * np.sqrt([1 - pan, 1 + pan])
    # Leave both ends of the loop at zero, including after PCM quantization.
    stereo *= np.sin(np.minimum(1, (duration - t) / 0.22) * np.pi / 2)[:, None] ** 2
    stereo *= peak / np.max(np.abs(stereo))
    with wave.open(str(EFFECTS / f"{name}.wav"), "wb") as f:
        f.setparams((2, 2, RATE, 0, "NONE", "NONE"))
        f.writeframes(np.rint(32767 * stereo).astype("<i2").tobytes())


if __name__ == "__main__":
    # The voice fades in for the first third of a second. Let the top note
    # land as it finishes, then leave room for the first pedal press.
    render("chime", 1.65, [
        (0, 293.66, 0.66, 0.068, 0.40, 0),
        (0.09, 440, 0.84, 0.047, 0.39, -0.16),
        (0.27, 659.25, 0.62, 0.030, 0.29, 0.16),
        (0.31, 880, 0.17, 0.054, 0.23, 0.08),
    ], 0.46)
    # A falling fifth with a long quiet gap. Center both notes on the bar.
    render("reverse", 1.52, [
        (0, 493.88, 0.9, 0.026, 0.14, 0),
        (0.19, 329.63, 0.84, 0.033, 0.23, 0),
        (0.21, 659.25, 0.15, 0.044, 0.19, 0),
    ], 0.27)
