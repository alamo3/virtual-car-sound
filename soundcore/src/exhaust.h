// Exhaust acoustics for the piston voices: pipes as waveguides (a pressure wave travels down a
// pipe, part of it reflects at each end and comes back, so the pipe rings at resonances that move
// with the gas's temperature), the way a tailpipe radiates, and a convolver that plays the result
// through an impulse response -- the muffler, the ground under the car and the body around it.
// Together they're what makes a train of firing pulses sound like a physical engine rather than an
// oscillator. Header-only, allocation only at construction, real-time safe.
#pragma once

#include <cmath>
#include <vector>

#include "dsp.h"

namespace sc {

// A delay line read at a fractional delay (linear interpolation), for pipes whose length in
// samples changes smoothly with the gas temperature.
class Delay {
public:
    explicit Delay(int maxSamples) {
        int n = 1;
        while (n < maxSamples + 2) n <<= 1;
        b_.assign(n, 0.f);
        mask_ = n - 1;
    }
    // the sample written d samples ago (d >= 1)
    float read(float d) const {
        const int i = (int)d;
        const float f = d - i;
        const float a = b_[(w_ - i) & mask_], b = b_[(w_ - i - 1) & mask_];
        return a + (b - a) * f;
    }
    void write(float x) { w_ = (w_ + 1) & mask_; b_[w_] = x; }
private:
    std::vector<float> b_;
    int mask_ = 0, w_ = 0;
};

// A pipe: what enters at one end comes out of the other after its length; at the far end part of
// it reflects, travels back, reflects again at the near end and follows. `feedback` is the product
// of the two reflections (negative when one end opens out: an open end reflects inverted); higher
// frequencies are lost on the way round (`damp`, a one-pole low-pass in the loop).
class Pipe {
public:
    Pipe(int sr, float maxSec) : d_((int)(2.f * maxSec * sr) + 4) {}
    void set(float oneWaySamples, float feedback, float dampHz, int sr) {
        len_ = oneWaySamples < 1.f ? 1.f : oneWaySamples;
        fb_ = feedback;
        k_ = 1.f - std::exp(-2.f * kPi * dampHz / sr);
    }
    float process(float x) {
        lp_ += (d_.read(2.f * len_) - lp_) * k_;
        const float out = d_.read(len_);
        d_.write(x + fb_ * lp_);
        return out;
    }
private:
    Delay d_;
    float len_ = 1.f, fb_ = 0.f, k_ = 1.f, lp_ = 0.f;
};

// In-place radix-2 FFT (size a power of two) on separate real and imaginary arrays; inverse
// without the 1/n. Plain float arithmetic (std::complex's multiply is slow without fast-math).
class Fft {
public:
    explicit Fft(int n) : n_(n), cos_(n / 2), sin_(n / 2), rev_(n) {
        for (int i = 0; i < n / 2; ++i) {
            cos_[i] = (float)std::cos(2.0 * M_PI * i / n);
            sin_[i] = (float)-std::sin(2.0 * M_PI * i / n);
        }
        int bits = 0;
        while ((1 << bits) < n) ++bits;
        for (int i = 0; i < n; ++i) {
            int r = 0;
            for (int b = 0; b < bits; ++b) r |= ((i >> b) & 1) << (bits - 1 - b);
            rev_[i] = r;
        }
    }
    void run(float* re, float* im, bool inverse) const {
        for (int i = 0; i < n_; ++i)
            if (i < rev_[i]) { std::swap(re[i], re[rev_[i]]); std::swap(im[i], im[rev_[i]]); }
        const float sg = inverse ? -1.f : 1.f;
        for (int len = 2; len <= n_; len <<= 1) {
            const int half = len / 2, step = n_ / len;
            for (int i = 0; i < n_; i += len) {
                for (int j = 0; j < half; ++j) {
                    const float wr = cos_[j * step], wi = sg * sin_[j * step];
                    const int a = i + j, b = a + half;
                    const float vr = re[b] * wr - im[b] * wi, vi = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - vr; im[b] = im[a] - vi;
                    re[a] += vr; im[a] += vi;
                }
            }
        }
    }
private:
    int n_;
    std::vector<float> cos_, sin_;
    std::vector<int> rev_;
};

// Stereo convolution with one impulse response, a sample at a time: uniformly partitioned
// overlap-save (blocks of B, FFTs of 2B), so a 40 ms response costs a few FFTs per block. The two
// channels share each FFT -- left as the real part, right as the imaginary: the response is real,
// so they come back apart the same way. Latency: B samples.
class Convolver {
public:
    static constexpr int B = 128, N = 2 * B;

    explicit Convolver(const std::vector<float>& ir)
        : fft_(N), inL_(N, 0.f), inR_(N, 0.f), outL_(B, 0.f), outR_(B, 0.f), re_(N), im_(N) {
        parts_ = ((int)ir.size() + B - 1) / B;
        if (parts_ < 1) parts_ = 1;
        hRe_.assign(parts_ * N, 0.f); hIm_.assign(parts_ * N, 0.f);
        xRe_.assign(parts_ * N, 0.f); xIm_.assign(parts_ * N, 0.f);
        for (int p = 0; p < parts_; ++p) {
            float *hr = &hRe_[p * N], *hi = &hIm_[p * N];
            for (int i = 0; i < B && p * B + i < (int)ir.size(); ++i) hr[i] = ir[p * B + i];
            fft_.run(hr, hi, false);
        }
    }
    void process(float l, float r, float& yl, float& yr) {
        inL_[B + pos_] = l;
        inR_[B + pos_] = r;
        yl = outL_[pos_];
        yr = outR_[pos_];
        if (++pos_ == B) block();
    }
    static constexpr int latency() { return B; }
private:
    void block() {
        pos_ = 0;
        head_ = (head_ + parts_ - 1) % parts_;                      // the newest spectrum's slot
        float *xr = &xRe_[head_ * N], *xi = &xIm_[head_ * N];
        std::copy(inL_.begin(), inL_.end(), xr);
        std::copy(inR_.begin(), inR_.end(), xi);
        fft_.run(xr, xi, false);
        std::fill(re_.begin(), re_.end(), 0.f);
        std::fill(im_.begin(), im_.end(), 0.f);
        for (int p = 0; p < parts_; ++p) {                          // input p blocks ago x part p
            const int xo = ((head_ + p) % parts_) * N, ho = p * N;
            const float *ar = &xRe_[xo], *ai = &xIm_[xo], *hr = &hRe_[ho], *hi = &hIm_[ho];
            for (int k = 0; k < N; ++k) {
                re_[k] += ar[k] * hr[k] - ai[k] * hi[k];
                im_[k] += ar[k] * hi[k] + ai[k] * hr[k];
            }
        }
        fft_.run(re_.data(), im_.data(), true);
        for (int i = 0; i < B; ++i) { outL_[i] = re_[B + i] * (1.f / N); outR_[i] = im_[B + i] * (1.f / N); }
        std::copy(inL_.begin() + B, inL_.end(), inL_.begin());
        std::copy(inR_.begin() + B, inR_.end(), inR_.begin());
    }
    Fft fft_;
    std::vector<float> inL_, inR_, outL_, outR_, re_, im_, hRe_, hIm_, xRe_, xIm_;
    int parts_ = 1, head_ = 0, pos_ = 0;
};

// The impulse response of a car's exhaust heard from beside it: the sound straight from the
// tailpipe, the chambered muffler's internal echoes (alternating in sign, each weaker), the road
// under the car a couple of milliseconds later and the body panels' low, quickly damped
// resonances. Dry and short (16 ms): anything longer -- a scattering tail, slow panels -- was
// heard as reverb, and the car's own cabin adds its room. `tailLevel` adds a dark scattering tail
// (off by default). Deterministic (fixed seed).
inline std::vector<float> exhaustResponse(int sr, float tailLevel = 0.f) {
    const int n = (int)(0.016f * sr);
    std::vector<float> h(n, 0.f);
    auto at = [&](float sec, float a) {                             // a fractional-time impulse
        const float x = sec * sr;
        const int i = (int)x;
        const float f = x - i;
        if (i + 1 < n) { h[i] += a * (1.f - f); h[i + 1] += a * f; }
    };
    at(0.f, 1.f);
    const float muffler[] = {-0.25f, 0.07f};                        // chamber echoes every 3.1 ms
    for (int k = 0; k < 2; ++k) at(0.0031f * (k + 1), muffler[k]);
    // the road: a reflection 2.3 ms later, softened (a short smear: the ground isn't a mirror)
    for (int k = -2; k <= 2; ++k) at(0.0023f + k / (float)sr, 0.42f * (3 - std::abs(k)) / 9.f);
    // body panels: a few low, quickly damped resonances
    const float panelHz[] = {118.f, 196.f, 287.f}, panelA[] = {0.020f, 0.014f, 0.009f};
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < n; ++i) {
            const float t = (float)i / sr;
            h[i] += panelA[k] * std::sin(2.f * kPi * panelHz[k] * t) * std::exp(-t / 0.006f);
        }
    // scattering: decaying noise from 1.5 ms, darker as it dies (two low-passes, the second closing)
    Noise noise(0x5eed);
    Biq lp1, lp2;
    lp1.lowPass(3200.f, 0.7f, sr);
    for (int i = 0; i < n; ++i) {
        const float t = (float)i / sr;
        if ((i & 31) == 0) lp2.lowPass(3500.f * std::exp(-t / 0.02f) + 500.f, 0.7f, sr);
        const float onset = smoothstep((t - 0.0015f) / 0.002f);
        h[i] += lp2.process(lp1.process(noise.white())) * tailLevel * onset * std::exp(-t / 0.011f);
    }
    for (int i = n - 64; i < n; ++i) h[i] *= (float)(n - i) / 64.f; // no edge at the end
    return h;
}

}  // namespace sc
