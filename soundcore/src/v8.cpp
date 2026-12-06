// V8: a cross-plane V8, ported from Open Blue's piston engine (EngineVoice.kt, "V8 burble") so the
// phone and the Raspberry Pi play the same one. Each cylinder firing is a smooth pressure pulse (a
// half-sine half the firing interval wide), uneven in timing and strength from cylinder to
// cylinder like a cross-plane crank; any roughness and turbulence is mixed into the pulse BEFORE
// the exhaust -- a low-pass body that opens with load and revs, an exhaust and a pipe resonance --
// so it comes out as part of the engine (breath, burble), not as a hiss over it. Driven harder
// with load; an ignition cut on upshifts, pops when lifting off high in the revs, and the
// gearbox's fuel cuts on the rev limiter.
#include <algorithm>
#include <cmath>

#include "dsp.h"
#include "voices.h"

namespace sc {

namespace {
constexpr int CYL = 8;
constexpr float EXHAUST_HZ = 82.f, PIPE_HZ = 290.f;
constexpr float PULSE_GAIN[CYL] = {1.f, 0.74f, 0.92f, 0.7f, 0.97f, 0.76f, 0.9f, 0.72f};
constexpr float PULSE_TIMING[CYL] = {0.f, 0.16f, -0.1f, 0.13f, 0.02f, -0.15f, 0.1f, -0.12f};
constexpr float ROUGHNESS = 0.35f;
constexpr float TRIM = 1.3f;              // level with the other native sounds (the phone's own V8 ran ~4 dB louder)
// The phone's V8 ran its pulses far into its 'drive' saturation (several times past the knee,
// even at a cruise -- nearly a hard clip) and its output into a tanh: heard as distortion at
// high revs. DRIVE_IN feeds the drive stage a fraction of that (it still warms and thickens under
// load), OUT_LEVEL keeps the output stage clear of its knee; the level is made up after.
constexpr float DRIVE_IN = 0.03f, OUT_LEVEL = 0.15f;
constexpr float TURBULENCE = 0.12f;
}  // namespace

class V8Voice : public LayeredVoice {
public:
    static constexpr float IDLE = 700.f, REDLINE = 6800.f;

    explicit V8Voice(int sr) : LayeredVoice(sr), noise_(7),
        smooth_(1.f - std::exp(-1.f / (sr * 0.015f))), noiseDecay_(std::pow(0.993f, 48000.f / sr)),
        popDecay_(std::pow(0.9965f, 48000.f / sr)) {
        exhaust_.bandPass(EXHAUST_HZ, 0.9f, sr);
        pipe_.bandPass(PIPE_HZ, 2.2f, sr);
        popTone_.bandPass(1100.f, 1.4f, sr);
    }

    void render(float* out, float* outR, int frames) override {
        if (!has_) { std::fill(out, out + frames, 0.f); std::fill(outR, outR + frames, 0.f); return; }
        const EngineState& s = st_;
        const float targetRpm = std::max(s.rpm, IDLE * 0.9f), targetLoad = clamp01(s.load);
        // ignition cut on the upshift (no pop with it: a burst of noise on every upshift; the shift
        // sound marks the hard ones)
        if (shiftsSeen_ >= 0 && s.shifts > shiftsSeen_) cut_ = 0.05f;
        shiftsSeen_ = s.shifts;
        if (liftOffsSeen_ >= 0 && s.liftOffs > liftOffsSeen_) crackleFor_ = 1.1f;            // pops after a hard lift
        liftOffsSeen_ = s.liftOffs;
        const float dt = 1.f / sr_;

        for (int i = 0; i < frames; ++i) {
            rpm_ += (targetRpm - rpm_) * smooth_;
            load_ += (targetLoad - load_) * smooth_;
            if ((counter_++ & 31) == 0) body_.lowPass(350.f + 2600.f * load_ + rpm_ * 0.25f, 0.7f, sr_);

            // turn the crank; fire each cylinder when its turn comes round (unevenly: cross-plane)
            const float firingHz = rpm_ / 60.f * CYL / 2.f;
            crank_ += firingHz / sr_;
            if (crank_ >= nextFire_) {
                int c = (int)(fired_ % CYL);
                fired_++;
                nextFire_ = (double)fired_ + 1.0 + PULSE_TIMING[fired_ % CYL];
                float a = PULSE_GAIN[c] * (1.f + noise_.white() * 0.5f * ROUGHNESS * (0.6f + load_));
                a *= 0.32f + 0.68f * load_;
                if (cut_ > 0.f) a *= 0.35f;
                if (s.cut) a *= 0.05f;                                   // the rev limiter's fuel cut
                pulseAmp_ = a;
                pulseT_ = 0.f;
                pulseW_ = clampf(0.5f / firingHz, 0.0012f, 0.006f);      // wide and soft at low revs
                noiseEnv_ = a * (0.25f + 0.75f * load_);
            }
            float e = pulseT_ < pulseW_ ? pulseAmp_ * std::sin(kPi * pulseT_ / pulseW_) : 0.f;
            pulseT_ += dt;
            const float white = noise_.white();
            noiseEnv_ *= noiseDecay_;
            // turbulence: into the exhaust, not over it -- and a touch of it (the phone's 0.35 was heard
            // as broadband noise under load)
            const float x = e + white * noiseEnv_ * TURBULENCE;

            float y = body_.process(x) * 1.1f + exhaust_.process(x) * 6.f + pipe_.process(x) * 2.2f;

            // pops: short bursts through a mid resonance, plus a thump
            if (crackleFor_ > 0.f) {
                crackleFor_ -= dt;
                if (noise_.white() * 0.5f + 0.5f < 22.f * crackleFor_ / sr_) popEnv_ = 0.4f + (noise_.white() * 0.5f + 0.5f) * 0.6f;
            }
            if (popEnv_ > 0.001f) {
                y += popTone_.process(white * popEnv_) * 5.f;            // (no raw white noise: heard as a hiss burst)
                popEnv_ *= popDecay_;
            } else {
                popTone_.process(0.f);
            }

            const float drive = 1.4f + 2.6f * load_;                     // pushed harder, sounds harsher
            y = std::tanh(y * DRIVE_IN * drive) / (DRIVE_IN * std::tanh(drive));
            const float dc = y - dcX_ + 0.995f * dcY_;                   // no DC offset
            dcX_ = y;
            dcY_ = dc;
            if (cut_ > 0.f) cut_ -= dt;

            // louder with load, but less steeply than the phone's (its saturation used to hold the
            // top back; without it, a hard pull would jump ~16 dB over a cruise)
            const float v = safeClip(dc * OUT_LEVEL * volume * (0.75f + 0.25f * load_) * 1.2f, 1.f) * TRIM;
            out[i] = v;
            outR[i] = v;
        }
    }

private:
    Noise noise_;
    Biq body_, exhaust_, pipe_, popTone_;
    float smooth_, noiseDecay_, popDecay_;
    float rpm_ = IDLE, load_ = 0.f;
    double crank_ = 0.0, nextFire_ = 1.0;
    long long fired_ = 0;
    float pulseT_ = 1.f, pulseW_ = 0.002f, pulseAmp_ = 0.f, noiseEnv_ = 0.f;
    int shiftsSeen_ = -1, liftOffsSeen_ = -1;
    float cut_ = 0.f, crackleFor_ = 0.f, popEnv_ = 0.f;
    float dcX_ = 0.f, dcY_ = 0.f;
    unsigned counter_ = 0;
};

std::unique_ptr<LayeredVoice> makeV8(int sr) { return std::make_unique<V8Voice>(sr); }

}  // namespace sc
