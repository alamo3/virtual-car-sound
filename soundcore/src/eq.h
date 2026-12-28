// Bass, mids and treble for the speakers in use: a low shelf, a wide peak and a high shelf, each
// -12..+12 dB. All at 0 the sound passes untouched. A setting, not part of any voice.
#pragma once

#include <algorithm>
#include <cmath>

#include "dsp.h"

namespace sc {

class Eq {
public:
    static constexpr float MAX_DB = 12.f, BASS_HZ = 180.f, MID_HZ = 900.f, TREBLE_HZ = 4000.f;
    explicit Eq(int sr) : sr_(sr) {}
    void set(float bassDb, float midDb, float trebleDb) {
        const float db[3] = {bassDb, midDb, trebleDb};
        for (int b = 0; b < 3; ++b) to_[b] = std::isfinite(db[b]) ? clampf(db[b], -MAX_DB, MAX_DB) : 0.f;
    }
    void process(float* l, float* r, int n) {
        for (int at = 0; at < n; at += STEP) {
            const int end = std::min(n, at + STEP);
            for (int b = 0; b < 3; ++b) {
                if (now_[b] != to_[b]) {         // glides to a new setting, so moving a slider doesn't click
                    now_[b] += clampf(to_[b] - now_[b], -STEP_DB, STEP_DB);
                    for (auto& ch : f_) shape(ch[b], b);
                }
                if (now_[b] == 0.f) continue;
                for (int i = at; i < end; ++i) { l[i] = f_[0][b].process(l[i]); r[i] = f_[1][b].process(r[i]); }
            }
        }
    }
private:
    static constexpr int STEP = 64;              // samples between steps of a glide
    static constexpr float STEP_DB = 0.25f;      // 12 dB in ~65 ms
    void shape(Biq& f, int band) {
        if (now_[band] == 0.f) { f = Biq(); return; }      // flat: nothing left ringing for next time
        if (band == 0) f.lowShelf(BASS_HZ, 0.707f, now_[0], sr_);
        else if (band == 1) f.peak(MID_HZ, 0.6f, now_[1], sr_);
        else f.highShelf(TREBLE_HZ, 0.707f, now_[2], sr_);
    }
    int sr_;
    float now_[3] = {}, to_[3] = {};
    Biq f_[2][3];
};

}  // namespace sc
