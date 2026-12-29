#pragma once

#include <algorithm>
#include <cmath>
#include <vector>
#include "dsp.h"

namespace sc {

// Each control blends from the original engine at zero. The Pi and renderer
// explicitly opt in so hosts using the shared library can migrate separately.
struct DriveMix {
    float load = 0.8f, pedal = 0.65f, cabin = 0.6f, cruise = 1.f;
    float regen = 0.85f, level = 1.f, detail = 0.45f;
    // off the pedal the sound stays itself, softer, as on a very light throttle (0: it goes to
    // whatever it has for that, often another recording). Not a control of its own: on with the rest.
    float coast = 1.f;
};

class DriveResponse {
public:
    float loadScale = 1, attack = 0, release = 0, recovery = 0, ease = 0;
    float impact = 0;
    float coasting = 0;         // 0..1: rolling off the pedal

    void step(float dt, float pedal, float kmh, float accel, float amps, float age,
              bool driving, bool cruising, const DriveMix& mix,
              bool easing = false, bool idling = false) {
        // Positive battery current means discharge. Age is relative to the
        // BMS sample, not the much faster packets that repeat its value.
        const float valid = driving && age >= 0 && std::isfinite(amps)
                          ? 1.f - smoothstep((age - 1.f) / 0.5f) : 0.f;
        const float current = valid > 0 ? amps : 0.f;
        const float moving = smoothstep((kmh - 2.f) / 7.f);
        // A bounded correction to the sound only. Never let accessory current
        // open the throttle, or a slow battery sample change when the DCT shifts.
        const float draw = clamp01((current - 5.f) / 200.f);
        const float weight = valid * moving * smoothstep(pedal / 0.15f);
        float correction = std::clamp((draw - pedal) * 0.45f, -0.18f, 0.22f);
        glide(loadScale, 1.f + mix.load * weight * correction, dt, 0.22f);
        if (!driving || !initialized_) lag_ = pedal;
        glide(lag_, pedal, dt, 0.135f);
        attack = mix.pedal * clamp01((pedal - lag_ - 0.025f) * 1.65f);
        release = mix.pedal * clamp01((lag_ - pedal - 0.025f) * 1.5f);

        // With no current sample, use the existing deceleration estimate.
        float estimate = kmh > 3 ? clamp01((-accel - 0.3f) / 2.7f) * (1 - clamp01(pedal / 0.08f)) : 0;
        float measured = clamp01((-current - 4.f) / 76.f) * moving * (1.f - smoothstep(pedal / 0.20f));
        float regen = lerp(estimate, measured, valid * mix.regen);
        glide(recovery, driving ? regen : 0.f, dt, 0.11f);

        // Gradual, frequency-dependent cruise relief. A pedal stab reopens
        // the top end quickly, a small press more slowly.
        float steadiness = (1.f - smoothstep(std::fabs(accel) / 0.8f))
                          * (1.f - smoothstep(std::fabs(lag_ - pedal) / 0.07f));
        float calm = driving && cruising ? smoothstep((kmh - 16.f) / 12.f) * steadiness
                                        * (1.f - smoothstep((pedal - 0.3f) / 0.35f)) : 0;
        // Lifting off or slowing down keeps the relief there is; once stopped it
        // hands over slowly to the idle's own settling.
        if (easing && !idling) calm = std::max(calm, ease);
        glide(ease, calm, dt, calm > ease || (easing && idling) ? 4.5f : lerp(0.65f, 0.09f, attack));

        // A single soft engagement, torque reversal or settling pulse. Hysteresis
        // keeps quantized low-speed data from retriggering it on every packet.
        impact = 0;
        if (!driving) {
            rolling_ = loaded_ = false;
            initialized_ = false;
            return;
        }
        if (!initialized_) {
            rolling_ = kmh > 1.f;
            loaded_ = pedal > 0.12f;
            initialized_ = true;
        }
        if (!rolling_ && kmh > 2.f) {
            rolling_ = true;
            impact = std::min(1.f, pedal * 2.f);
        } else if (rolling_ && kmh < 0.5f) {
            rolling_ = false;
            impact = 0.45f;
        }
        if (pedal > 0.2f) loaded_ = true;
        if (loaded_ && recovery > 0.17f && pedal < 0.08f && kmh > 8.f) {
            loaded_ = false;
            impact = 0.55f;
        }
    }

    // The load and pedal the voice hears: they fall gently after a lift, and while the car rolls
    // no further than COAST_LOAD. The gearbox has already read the real pedal; a shift's torque cut stays.
    void coast(float dt, float pedal, float kmh, float shifting, bool driving, float amount, float& load, float& voicePedal) {
        const float rolling = driving ? smoothstep((kmh - 4.f) / 10.f) : 0.f;
        glide(coasting, amount * rolling * (1.f - smoothstep(pedal / 0.08f)), dt, 0.25f);
        const float floor = COAST_LOAD * rolling;
        if (voicePedal >= held_) held_ = voicePedal;
        else glide(held_, std::max(floor, voicePedal), dt, 0.18f);
        if (!driving) held_ = voicePedal;
        load = std::max(load, amount * held_ * (1.f - shifting));
        voicePedal = std::max(voicePedal, amount * held_);
    }
    static constexpr float COAST_LOAD = 0.14f;

private:
    static void glide(float& x, float target, float dt, float tau) {
        x += (target - x) * (1.f - std::exp(-dt / tau));
    }
    float lag_ = 0, held_ = 0;
    bool rolling_ = false, loaded_ = false, initialized_ = false;
};

// Only the drive voice goes through this stage. Chimes, reverse, speech and
// shift clips keep their own levels. Delay storage is allocated at startup.
class CabinMix {
public:
    explicit CabinMix(int sr) : sr_(sr), reflections_(std::max(2, int(0.011f * sr))) {
        sideBass_.lowPass(170.f, 0.7f, sr);
        send_.highPass(420.f, 0.7f, sr);
        for (auto& filter : warmth_) filter.peak(230.f, 0.85f, -2.4f, sr);
    }

    void process(float* l, float* r, int n, const DriveMix& mix, const DriveResponse& response,
                 float trimDb, float volume) {
        float dt = float(n) / sr_;
        // Avoid processing completely dry hosts (including the patch studio).
        if (mix.cabin == 0 && mix.detail == 0 && mix.pedal == 0 && mix.cruise == 0 &&
            mix.level == 0 && wet_ < 1e-5f && std::fabs(gain_ - 1.f) < 1e-5f && age_ >= 0.25f) return;
        float follow = 1.f - std::exp(-dt / 0.08f);
        wet_ += (mix.cabin - wet_) * follow;
        float ease = response.ease * mix.cruise;
        float target = std::pow(10.f, (mix.level * trimDb - 3.5f * ease
                                     + 1.3f * response.attack - 0.7f * response.release - 3.f * response.coasting) / 20.f);
        float next = gain_ + (target - gain_) * (1.f - std::exp(-dt / (response.attack > 0 ? 0.012f : 0.065f)));
        float brightness = 2.6f * response.attack - 1.5f * response.release - 4.5f * ease - 2.f * response.coasting;
        for (auto& f : presence_) f.highShelf(720.f, 0.71f, brightness, sr_);
        for (auto& f : top_) f.highShelf(4100.f, 0.71f, -1.6f * wet_, sr_);
        if (response.impact > 0 && age_ > 0.25f) {
            age_ = 0;
            strength_ = response.impact * mix.detail;
        }
        for (int i = 0; i < n; ++i) {
            float g = lerp(gain_, next, float(i + 1) / n);
            float hit = 0;
            if (age_ < 0.25f) {
                hit = volume * strength_ * 0.32f * sin1(112.0 * age_) * std::exp(-age_ * 31.f);
                age_ += 1.f / sr_;
            } else age_ = 1.f;
            float left = presence_[0].process(l[i]) * g + hit;
            float right = presence_[1].process(r[i]) * g + hit;
            float mid = (left + right) * 0.5f;
            float bass = sideBass_.process((left - right) * 0.5f);
            float early = reflections_[(pos_ + reflections_.size() / 3) % reflections_.size()];
            float late = reflections_[pos_];
            reflections_[pos_] = send_.process(mid);
            pos_ = (pos_ + 1) % reflections_.size();
            float a = left - bass + 0.062f * early;
            float b = right + bass + 0.057f * late;
            l[i] = top_[0].process(lerp(left, warmth_[0].process(a), wet_));
            r[i] = top_[1].process(lerp(right, warmth_[1].process(b), wet_));
        }
        gain_ = next;
    }

private:
    int sr_;
    Biq sideBass_, send_, warmth_[2], presence_[2], top_[2];
    std::vector<float> reflections_;
    size_t pos_ = 0;
    float gain_ = 1, wet_ = 0, age_ = 1, strength_ = 0;
};
}  // namespace sc
