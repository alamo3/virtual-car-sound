// V8: a cross-plane V8, ported from Open Blue's piston engine (EngineVoice.kt, "V8 burble") so the
// phone and the Raspberry Pi play the same one. Each cylinder firing is a smooth pressure pulse (a
// half-sine half the firing interval wide), uneven in timing and strength from cylinder to
// cylinder like a cross-plane crank, through the exhaust -- a low-pass body that opens with load
// and revs, an exhaust and a pipe resonance. Its texture is that unevenness, in the tone itself:
// no noise layers (turbulence and noise-burst pops were heard as static). Driven a little
// harder with load; an ignition cut on upshifts and the gearbox's fuel cuts on the rev limiter.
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
constexpr float TRIM = 1.6f;              // level with the other native sounds (the phone's own V8 ran ~4 dB louder)
// The phone's V8 ran its pulses far into its 'drive' saturation (several times past the knee,
// even at a cruise -- nearly a hard clip) and its output into a tanh: heard as distortion at
// high revs. DRIVE_IN feeds the drive stage a fraction of that (it still warms and thickens under
// load), OUT_LEVEL keeps the output stage clear of its knee; the level is made up after.
constexpr float DRIVE_IN = 0.03f, OUT_LEVEL = 0.15f;
// Its brightness, now that the saturation and turbulence that used to make it are gone (without
// them it sounded muffled): the body opens further, the pulses are a little narrower (more of the
// engine's own upper harmonics), and a presence lift around 2.8 kHz that grows with load.
constexpr float BODY_OPEN = 1.6f, PULSE_WIDTH = 0.3f, PRESENCE_HZ = 2800.f, PRESENCE_DB = 4.f, PRESENCE_LOAD_DB = 5.f;
}  // namespace

class V8Voice : public LayeredVoice {
public:
    static constexpr float IDLE = 700.f, REDLINE = 6800.f;

    explicit V8Voice(int sr) : LayeredVoice(sr), noise_(7),
        smooth_(1.f - std::exp(-1.f / (sr * 0.015f))) {
        exhaust_.bandPass(EXHAUST_HZ, 0.9f, sr);
        pipe_.bandPass(PIPE_HZ, 2.2f, sr);
    }

    void render(float* out, float* outR, int frames) override {
        if (!has_) { std::fill(out, out + frames, 0.f); std::fill(outR, outR + frames, 0.f); return; }
        const EngineState& s = st_;
        const float targetRpm = std::max(s.rpm, IDLE * 0.9f), targetLoad = clamp01(s.load);
        // ignition cut on the upshift (no pop with it: a burst of noise on every upshift; the shift
        // sound marks the hard ones)
        if (shiftsSeen_ >= 0 && s.shifts > shiftsSeen_) cut_ = 0.05f;
        shiftsSeen_ = s.shifts;
        const float dt = 1.f / sr_;

        for (int i = 0; i < frames; ++i) {
            rpm_ += (targetRpm - rpm_) * smooth_;
            load_ += (targetLoad - load_) * smooth_;
            if ((counter_++ & 31) == 0) {
                body_.lowPass((350.f + 2600.f * load_ + rpm_ * 0.25f) * BODY_OPEN, 0.7f, sr_);
                presence_.peak(PRESENCE_HZ, 0.8f, PRESENCE_DB + PRESENCE_LOAD_DB * load_, sr_);
            }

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
                pulseW_ = clampf(PULSE_WIDTH / firingHz, 0.0009f, 0.0045f);  // wide and soft at low revs
            }
            float e = pulseT_ < pulseW_ ? pulseAmp_ * std::sin(kPi * pulseT_ / pulseW_) : 0.f;
            pulseT_ += dt;
            const float x = e;

            float y = body_.process(x) * 1.1f + exhaust_.process(x) * 6.f + pipe_.process(x) * 2.2f;

            const float drive = 1.4f + 2.6f * load_;                     // pushed harder, sounds harsher
            y = std::tanh(y * DRIVE_IN * drive) / (DRIVE_IN * std::tanh(drive));
            const float dc = y - dcX_ + 0.995f * dcY_;                   // no DC offset
            dcX_ = y;
            dcY_ = dc;
            const float bright = presence_.process(dc);
            if (cut_ > 0.f) cut_ -= dt;

            // louder with load, but less steeply than the phone's (its saturation used to hold the
            // top back; without it, a hard pull would jump ~16 dB over a cruise)
            const float v = safeClip(bright * OUT_LEVEL * volume * (0.75f + 0.25f * load_) * 1.2f, 1.f) * TRIM;
            out[i] = v;
            outR[i] = v;
        }
    }

private:
    Noise noise_;
    Biq body_, exhaust_, pipe_, presence_;
    float smooth_;
    float rpm_ = IDLE, load_ = 0.f;
    double crank_ = 0.0, nextFire_ = 1.0;
    long long fired_ = 0;
    float pulseT_ = 1.f, pulseW_ = 0.002f, pulseAmp_ = 0.f;
    int shiftsSeen_ = -1;
    float cut_ = 0.f;
    float dcX_ = 0.f, dcY_ = 0.f;
    unsigned counter_ = 0;
};

std::unique_ptr<LayeredVoice> makeV8(int sr) { return std::make_unique<V8Voice>(sr); }

}  // namespace sc
