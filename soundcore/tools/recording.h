#pragma once

#include "effects.h"
#include <algorithm>
#include <string>
#include <vector>

namespace sc {

// A real recording played as it is, in the engine's place: no voice, drive mix or cabin on it, only
// the volume and the EQ. The yardstick for the synthesized V8 through the same speakers in the same car (the
// "V8 vs real recording" sound's test drive: this first, then the V8's own).
class Recording {
    std::vector<float> l_, r_;
    double pos_ = 0, step_ = 1;
    float gain_ = 0;                    // glides, so starting and stopping don't click
    bool playing_ = false;
    int sr_;

public:
    float volume = 0.8f;
    float gain = 1;                     // for where in the chain it's mixed in (Engine::MIX_IN_GAIN)
    Recording(int sr, const std::string& path) : sr_(sr) {
        int rate = 0;
        if (!readWavStereo(path, l_, r_, &rate) || rate <= 0 || l_.size() < 2) { l_.clear(); r_.clear(); return; }
        if (r_.size() != l_.size()) r_ = l_;         // mono
        step_ = double(rate) / sr;
    }
    bool loaded() const { return !l_.empty(); }
    bool playing() const { return playing_; }
    float seconds() const { return float(pos_ / (step_ * sr_)); }
    bool start() { if (!loaded()) return false; pos_ = 0; playing_ = true; return true; }
    void stop() { playing_ = false; }                // fades out over a few ms

    // Replaces what's in l and r while it plays; true on the block it reaches its end.
    bool mix(float* l, float* r, int frames) {
        if (!playing_ && gain_ < 1e-4f) { gain_ = 0; return false; }
        bool ended = false;
        for (int i = 0; i < frames; ++i) {
            gain_ += ((playing_ ? 1.f : 0.f) - gain_) / (sr_ * 0.01f);
            float a = 0, b = 0;
            size_t j = (size_t)pos_;
            if (j + 1 < l_.size()) {
                float f = float(pos_ - j);
                a = l_[j] + (l_[j + 1] - l_[j]) * f;
                b = r_[j] + (r_[j + 1] - r_[j]) * f;
                pos_ += step_;
            } else if (playing_) {
                playing_ = false;
                ended = true;
            }
            l[i] = l[i] * (1.f - gain_) + a * gain_ * volume * gain;
            r[i] = r[i] * (1.f - gain_) + b * gain_ * volume * gain;
        }
        return ended;
    }
};
}  // namespace sc
