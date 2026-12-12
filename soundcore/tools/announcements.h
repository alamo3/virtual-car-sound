#pragma once

#include "effects.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace sc {

// The Pi can receive several update milestones in one socket drain. Queue each
// phrase once, including the one in progress. No synthesis or file I/O in mix.
class Announcements {
    struct Phrase { std::vector<float> pcm; double step; };
    std::map<std::string, Phrase> phrases_;
    std::array<const Phrase*, 4> queue_{};
    size_t count_ = 0;
    double pos_ = 0;
    float duck_ = 0;
    int sr_;

public:
    float volume = 0.8f;
    Announcements(int sr, const std::string& dir) : sr_(sr) {
        for (std::string key : {"update", "build", "ready", "problem"}) {
            std::vector<float> mono, unused;
            int rate = 0;
            if (readWavStereo(dir + "/say_" + key + ".wav", mono, unused, &rate)
                && mono.size() > 1 && rate > 0)
                phrases_[key] = {std::move(mono), double(rate) / sr};
        }
    }
    bool start(const std::string& key) {
        auto it = phrases_.find(key);
        if (it == phrases_.end()) return false;
        for (size_t i = 0; i < count_; ++i) if (queue_[i] == &it->second) return true;
        if (count_ == queue_.size()) return false;
        queue_[count_++] = &it->second;
        return true;
    }
    void mix(float* l, float* r, int frames) {
        for (int i = 0; i < frames; ++i) {
            if (!count_ && duck_ < 1e-5f) return;
            float speech = 0;
            if (count_) {
                const auto& phrase = *queue_[0];
                size_t j = (size_t)pos_;
                if (j + 1 < phrase.pcm.size()) {
                    float a = phrase.pcm[j];
                    speech = (a + (phrase.pcm[j+1] - a) * float(pos_ - j)) * volume * 0.72f;
                }
                pos_ += phrase.step;
                if (pos_ >= phrase.pcm.size()) {
                    pos_ = 0;
                    --count_;
                    for (size_t k = 0; k < count_; ++k) queue_[k] = queue_[k+1];
                }
            }
            // The files have lead-in silence for the fade. Reserve peak room
            // even at full volume, and restore the drive gently after the line.
            float target = count_ && volume > 0 ? 0.65f : 0.f;
            duck_ += (target - duck_) / (sr_ * (target > duck_ ? 0.015f : 0.16f));
            float gain = std::min(1.f - duck_, 1.f - std::fabs(speech));
            l[i] = l[i] * gain + speech;
            r[i] = r[i] * gain + speech;
        }
    }
};
}  // namespace sc
