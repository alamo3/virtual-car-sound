#pragma once

#include <algorithm>
#include <cmath>

namespace sc {

// The speaker test: a tone rising from 25 Hz to 20 kHz, on the left and then on the right, for a
// measurement mic to record (measure_speakers.py, whose numbers these must match). It takes the place
// of everything else at the very end of the chain: no volume, EQ or limiter, so the level is what's asked for.
class Sweep {
public:
    static constexpr double F1 = 25, F2 = 20000, SECONDS = 8, LEAD = 1.5, GAP = 2;
    static constexpr double TOTAL = LEAD + 2 * (SECONDS + GAP);
    static constexpr float MIN_DB = -48, MAX_DB = -6;

    explicit Sweep(int sr) : sr_(sr) {}
    void start(float peakDb) {
        level_ = std::pow(10.f, std::clamp(peakDb, MIN_DB, MAX_DB) / 20.f);
        n_ = 0;
        playing_ = true;
    }
    void stop() { playing_ = false; }                // over a few ms, without a click
    bool playing() const { return playing_; }
    const char* stage() const { return n_ < (LEAD + SECONDS + GAP) * sr_ ? "speaker sweep: left" : "speaker sweep: right"; }

    void mix(float* l, float* r, int frames) {
        if (!playing_ && gain_ < 1e-4f) { gain_ = 0; return; }
        for (int i = 0; i < frames; ++i) {
            gain_ += ((playing_ ? 1.f : 0.f) - gain_) / (sr_ * 0.01f);
            const double t = double(n_++) / sr_;
            const float a = level_ * at(t - LEAD), b = level_ * at(t - LEAD - SECONDS - GAP);
            l[i] = l[i] * (1.f - gain_) + a * gain_;
            r[i] = r[i] * (1.f - gain_) + b * gain_;
            if (t >= TOTAL) playing_ = false;
        }
    }

private:
    static float at(double t) {
        if (t < 0 || t >= SECONDS) return 0;
        const double rate = std::log(F2 / F1), pi = 3.14159265358979323846;
        double x = std::sin(2 * pi * F1 * SECONDS / rate * (std::exp(t / SECONDS * rate) - 1));
        const double in = std::min(1.0, t / 0.1), out = std::min(1.0, (SECONDS - t) / 0.01);
        x *= std::pow(std::sin(in * pi / 2), 2) * std::pow(std::sin(out * pi / 2), 2);
        return (float)x;
    }
    int sr_;
    long n_ = 0;
    float level_ = 0, gain_ = 0;
    bool playing_ = false;
};
}  // namespace sc
