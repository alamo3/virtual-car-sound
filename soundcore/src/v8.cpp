// V8: a cross-plane V8 heard through its exhaust. Each cylinder firing is a pressure pulse (a
// quick rise and a slower blowdown, slightly different every time) into that cylinder's own
// header pipe; the four headers of each bank meet in a collector that feeds that bank's tailpipe.
// The pipes are waveguides (exhaust.h): each rings at resonances set by its length and the gas's
// temperature, so they shift as the engine works. The burble is the cross-plane crank's firing
// order (1-8-4-3-6-5-7-2: each bank fires unevenly) through the two pipes, which differ; nothing
// in it is noise. The tailpipes radiate (their highs come through more than their lows) into the
// exhaust's impulse response -- the muffler, the road, the car's body -- and the two banks are the
// two sides of a dual exhaust. An ignition cut on upshifts and the gearbox's fuel cuts on the rev
// limiter.
#include <algorithm>
#include <cmath>

#include "dsp.h"
#include "exhaust.h"
#include "voices.h"

namespace sc {

namespace {
constexpr int CYL = 8;
constexpr int FIRING_ORDER[CYL] = {1, 8, 4, 3, 6, 5, 7, 2};           // cross-plane; odd = left bank
// each cylinder's strength and a little of its timing (cylinders are never quite equal)
constexpr float PULSE_GAIN[CYL] = {1.f, 0.86f, 0.95f, 0.83f, 0.98f, 0.88f, 0.93f, 0.85f};
constexpr float PULSE_TIMING[CYL] = {0.f, 0.05f, -0.03f, 0.04f, 0.01f, -0.05f, 0.03f, -0.04f};
constexpr float ROUGHNESS = 0.3f;                 // firing-to-firing variation in strength
// Combustion is never quite the same twice: each firing lands a little early or late (JITTER, a
// fraction of the firing interval; more at idle), its pulse a little wider or narrower
// (SHAPE_JITTER), and the engine's strength wanders slowly (DRIFT, at a couple of hertz: the
// lumpiness of an idle). Without it the pulse train is perfectly regular -- a synthesizer.
constexpr float JITTER = 0.0f, SHAPE_JITTER = 0.0f, DRIFT = 0.0f, DRIFT_HZ = 2.5f;
// The blowdown is turbulent: a little rough texture inside each pulse, starting and stopping with
// it (never on its own between firings), through the same pipes. A fraction of the pulse.
constexpr float TURBULENCE = 0.0f, TURB_HZ = 1400.f;
// the pulse: rises smoothly in TAU, blows down over a few; TAU as a fraction of the firing interval
// (shorter under load: a sharper, brighter bark), within limits in seconds
constexpr float TAU_IDLE = 0.2f, TAU_LOAD = 0.065f, TAU_MIN = 0.0003f, TAU_MAX = 0.0018f;
// the pipes, by cylinder number (1..8): headers (m), and the two tailpipes
constexpr float HEADER_M[CYL] = {0.82f, 0.90f, 0.77f, 0.87f, 0.86f, 0.95f, 0.80f, 0.92f};
constexpr float TAIL_M[2] = {2.35f, 2.62f};
constexpr float GAS_C_COLD = 470.f, GAS_C_HOT = 610.f;  // speed of sound in the gas (m/s)
constexpr float HEADER_FEEDBACK = -0.34f, HEADER_DAMP_HZ = 3000.f;
// the tailpipe reflects back only weakly (the muffler absorbs): stronger, its echoes hung on
// like a room
constexpr float TAIL_FEEDBACK = -0.2f, TAIL_DAMP_HZ = 1200.f;
constexpr float CROSSOVER = 0.12f;                // an H-pipe: a little of each bank in the other
constexpr float RADIATION = 0.5f;                 // the open end radiates highs better than lows
constexpr float SPREAD = 0.45f;                   // how much of each side's exhaust reaches the other
constexpr float PIPE_GAIN = 1.5f;                 // the pipes' output into the drive stage
constexpr float DRIVE_IN = 0.03f, OUT_LEVEL = 0.15f;
constexpr float TRIM = 5.4f;
}  // namespace

class V8Voice : public LayeredVoice {
public:
    static constexpr float IDLE = 700.f, REDLINE = 6800.f;

    explicit V8Voice(int sr)
        : LayeredVoice(sr), noise_(7), turbNoise_(11), smooth_(1.f - std::exp(-1.f / (sr * 0.015f))),
          driftK_(1.f - std::exp(-2.f * kPi * DRIFT_HZ / sr)),
          headers_(CYL, Pipe(sr, 1.2f / GAS_C_COLD)), tails_(2, Pipe(sr, 3.f / GAS_C_COLD)),
          conv_(exhaustResponse(sr)) {
        turbBp_.bandPass(TURB_HZ, 0.6f, sr);
    }

    void render(float* out, float* outR, int frames) override {
        if (!has_) { std::fill(out, out + frames, 0.f); std::fill(outR, outR + frames, 0.f); return; }
        const EngineState& s = st_;
        const float targetRpm = std::max(s.rpm, IDLE * 0.9f), targetLoad = clamp01(s.load);
        if (shiftsSeen_ >= 0 && s.shifts > shiftsSeen_) cut_ = 0.05f;      // ignition cut, upshift
        shiftsSeen_ = s.shifts;
        const float dt = 1.f / sr_;

        for (int i = 0; i < frames; ++i) {
            rpm_ += (targetRpm - rpm_) * smooth_;
            load_ += (targetLoad - load_) * smooth_;
            if ((counter_++ & 31) == 0) tune();

            // turn the crank; fire the next cylinder in the firing order when its turn comes
            const float firingHz = rpm_ / 60.f * CYL / 2.f;
            crank_ += firingHz / sr_;
            if (crank_ >= nextFire_) {
                const int c = FIRING_ORDER[fired_ % CYL] - 1;
                fired_++;
                nextFire_ = (double)fired_ + 1.0 + PULSE_TIMING[fired_ % CYL] * (1.f - 0.6f * load_)
                          + noise_.gauss() * 0.577f * JITTER * (1.f - 0.5f * load_);
                float a = PULSE_GAIN[c] * (1.f + noise_.white() * 0.5f * ROUGHNESS * (0.6f + load_));
                a *= 1.f + drift_ * DRIFT * (1.f - 0.5f * load_);
                a *= 0.2f + 0.8f * load_;
                if (cut_ > 0.f) a *= 0.35f;
                if (s.cut) a *= 0.05f;                                   // the rev limiter's fuel cut
                const float tau = clampf(lerp(TAU_IDLE, TAU_LOAD, load_) / firingHz, TAU_MIN, TAU_MAX)
                                * (1.f + noise_.white() * SHAPE_JITTER);
                pulse_[c] = {0.f, tau, a};
            }

            // the slow wander: smoothed noise, about unit spread
            driftLp_ += (noise_.gauss() - driftLp_) * driftK_;
            drift_ += (driftLp_ * 120.f - drift_) * driftK_;
            const float turb = TURBULENCE > 0.f ? turbBp_.process(turbNoise_.white()) : 0.f;

            // each header gets its own cylinder's pulse; the collectors sum each bank's
            float bank[2] = {0.f, 0.f};
            for (int c = 0; c < CYL; ++c) {
                Pulse& p = pulse_[c];
                float x = 0.f;
                if (p.t < p.tau * 7.f) {                                 // (t/tau * e^(1 - t/tau))^2
                    const float u = p.t / p.tau, e = u * std::exp(1.f - u);
                    x = p.amp * e * e * (1.f + TURBULENCE * turb);
                    p.t += dt;
                }
                bank[(c & 1) ? 1 : 0] += headers_[c].process(x);        // cylinders 1,3,5,7: left
            }
            float side[2];
            for (int b = 0; b < 2; ++b) {
                const float t = tails_[b].process(bank[b] + CROSSOVER * bank[1 - b]);
                const float radiated = t - RADIATION * radPrev_[b];
                radPrev_[b] = t;
                const float drive = 1.4f + 2.6f * load_;                 // pushed harder, a little rounder
                const float y = std::tanh(radiated * PIPE_GAIN * DRIVE_IN * drive) / (DRIVE_IN * std::tanh(drive));
                const float dc = y - dcX_[b] + 0.995f * dcY_[b];         // no DC offset
                dcX_[b] = y;
                dcY_[b] = dc;
                side[b] = dc;
            }
            conv_.process(side[0], side[1], side[0], side[1]);          // the muffler, road, body
            if (cut_ > 0.f) cut_ -= dt;

            const float g = OUT_LEVEL * volume * (0.75f + 0.25f * load_) * 1.2f / (1.f + SPREAD);
            out[i] = safeClip((side[0] + SPREAD * side[1]) * g, 1.f) * TRIM;
            outR[i] = safeClip((side[1] + SPREAD * side[0]) * g, 1.f) * TRIM;
        }
    }

private:
    struct Pulse { float t = 1.f, tau = 0.001f, amp = 0.f; };

    // the pipes' lengths in samples follow the gas's temperature (hotter under load: faster)
    void tune() {
        const float heat = clamp01(0.35f * (rpm_ - IDLE) / (REDLINE - IDLE) + 0.65f * load_);
        const float c = lerp(GAS_C_COLD, GAS_C_HOT, heat);
        for (int k = 0; k < CYL; ++k) headers_[k].set(HEADER_M[k] / c * sr_, HEADER_FEEDBACK, HEADER_DAMP_HZ, sr_);
        for (int b = 0; b < 2; ++b) tails_[b].set(TAIL_M[b] / c * sr_, TAIL_FEEDBACK, TAIL_DAMP_HZ, sr_);
    }

    Noise noise_, turbNoise_;
    float smooth_, driftK_;
    float driftLp_ = 0.f, drift_ = 0.f;
    Biq turbBp_;
    std::vector<Pipe> headers_, tails_;
    Convolver conv_;
    Pulse pulse_[CYL];
    float rpm_ = IDLE, load_ = 0.f;
    double crank_ = 0.0, nextFire_ = 1.0;
    long long fired_ = 0;
    int shiftsSeen_ = -1;
    float cut_ = 0.f;
    float radPrev_[2] = {0.f, 0.f}, dcX_[2] = {0.f, 0.f}, dcY_[2] = {0.f, 0.f};
    unsigned counter_ = 0;
};

std::unique_ptr<LayeredVoice> makeV8(int sr) { return std::make_unique<V8Voice>(sr); }

}  // namespace sc
