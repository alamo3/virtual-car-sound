// Turbofan: road speed carries the electric drive tone. A softer turbine
// rises behind it under power and winds down independently on lift.
#include <algorithm>
#include <cmath>

#include "dsp.h"
#include "voices.h"

namespace sc {

class JetVoice : public LayeredVoice {
public:
    explicit JetVoice(int sr)
        : LayeredVoice(sr), road_(0.085f, sr), pressure_(0.022f, sr), breath_(71) {
        air_.bandPass(990.f, 1.25f, sr);
    }

    void render(float* out, float* outR, int frames) override {
        if (!has_) {
            std::fill_n(out, frames, 0.f);
            std::fill_n(outR, frames, 0.f);
            return;
        }
        const float gain = volume * 1.41254f;  // +3 dB for Turbofan only
        const float pedal = clamp01(st_.gear == 0 ? st_.throttle : pedal_);
        const float speed = speedNorm(st_.speedKmh);
        const float target = 0.76f * pedal + 0.24f * speed;
        const float tau = target > spool_ ? 0.48f : 1.05f;
        const float follow = 1.f - std::exp(-1.f / (tau * sr_));

        for (int i = 0; i < frames; ++i) {
            float road = road_.next(speed);
            float push = pressure_.next(pedal);
            spool_ += (target - spool_) * follow;
            float transient = 0.76f * push + 0.24f * road - spool_;
            float surge = std::max(0.f, transient);
            float lift = std::max(0.f, -transient);
            float swell = smoothstep((push - 0.55f) / 0.45f) * spool_;

            // Keep the body centered. Its quiet fifth opens into a wider
            // interval on tip-in and settles back as the turbine catches up.
            float hz = 97.f + 76.f * road + 22.f * spool_;
            motor_ += hz / sr_;
            field_ += hz * (1.5f + 0.085f * surge) / sr_;
            float body = sin1(motor_) + 0.31f * sin1(field_) + 0.14f * sin1(2 * motor_);
            body *= 0.035f + 0.032f * road + 0.28f * push + 0.14f * spool_ + 0.19f * swell;

            // The paired intake tones sweep up on acceleration. Pull them
            // back at steady speed so there is no sustained high whistle.
            float fanHz = 286.f + 385.f * spool_ + 115.f * road;
            fan_ += fanHz / sr_;
            twin_ += (fanHz + 1.4f + 2.1f * spool_) / sr_;
            float intake = 0.012f * road + 0.043f * push + 0.115f * surge + 0.095f * lift;
            float ring = sin1(1.5 * fan_) * (0.043f * swell + 0.045f * lift);
            float air = air_.process(breath_.white()) * (0.12f * surge + 0.085f * lift);
            // A softer winding tone tied to road speed under regeneration.
            recovery_ += (152.f + 190.f * road) / sr_;
            float recovery = std::max(0.f, st_.recovery) * 0.13f * sin1(recovery_);
            float center = body + ring + air + recovery;
            float a = sin1(fan_), b = sin1(twin_);
            out[i] = gain * (center + intake * (a + 0.25f * b));
            outR[i] = gain * (center + intake * (0.82f * a + 0.43f * b));
        }
    }

private:
    Smooth road_, pressure_;
    Noise breath_;
    Biq air_;
    float spool_ = 0;
    double recovery_ = 0, motor_ = 0, field_ = 0, fan_ = 0, twin_ = 0;
};

std::unique_ptr<LayeredVoice> makeJet(int sr) { return std::make_unique<JetVoice>(sr); }

}  // namespace sc
