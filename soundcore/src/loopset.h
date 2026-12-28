// Engine recordings, measured for playback: the `loops` node's sample sets (patch.cpp).
//
// A loop is a recording of an engine held at one rpm (and load). It's measured once when a patch
// loads (and remembered, so a studio recompile doesn't measure it again):
//  - its true revs, from its autocorrelation near the rpm it's labelled with (labels are rounded:
//    an "idle 1000" loop may really be at 1064), and its firing period, which grains snap to
//  - for resynthesis, every engine cycle (two crank turns) found one after another (each next
//    cycle by cross-correlation with the last, so a slow drift in the revs is followed), and
//    each one's Fourier series: up to maxOrders orders of the cycle rate, amplitude and phase.
//    Played back cycle after cycle this is the recording as a bank of oscillators, the cycle-to-
//    cycle differences of real combustion included (the "steady" average alone sounds like an organ).
#pragma once

#include <complex>
#include <memory>
#include <string>
#include <vector>

namespace sc {

struct LoopAnalysis {
    std::string path;
    int rate = 48000;               // the recording's sample rate
    std::vector<float> data;        // mono; made seamless (its tail crossfaded into its head)
    float labelRpm = 0, rpm = 0;    // as labelled; as measured
    double firing = 0;              // firing period, in the recording's samples (grains snap to it)

    // resynthesis (when asked for)
    int K = 0, nCycles = 0;         // orders (of the cycle rate: k = 2 is the crank's rate); cycles measured
    double cycle = 0;               // mean engine-cycle length, in the recording's samples
    std::vector<std::complex<float>> coef;   // nCycles x K: cycle c's order k+1 at [c * K + k]
    std::vector<std::complex<float>> mean;   // K: the steady average over the cycles
    std::vector<float> env;         // K + 2: the spectral envelope by order (index 1..K), the power over +-1/3 octave
    float errorDb = 0;              // how far the resynthesis is from the recording (residual / total, dB; if measured)
    float cycleHz() const { return cycle > 0 ? (float)(rate / cycle) : rpm / 120.f; }
};

// Phase-coherent RMS spectrum and a signed variation derived from cycle scatter.
// The three bandwidths keep high orders below Nyquist as the revs rise.
struct CycleTable {
    static constexpr int size = 2048, orders = 224;
    struct Band { std::vector<float> base, variation; };
    Band bands[3];
    void build(const LoopAnalysis& a);
    float read(double phase, float step, float variation) const;
};

struct LoopOptions {
    int cylinders = 2;          // firings per two crank turns, for the grains' firing period (2: once a turn, which any engine repeats at)
    int maxOrders = 0;          // resynthesis: the most orders a cycle (0: none)
    bool findRevs = true;       // find the true revs near the label (false: take the label; tape needs nothing more)
    bool seam = true;           // tape: crossfade the tail into the head (false: the file already loops exactly)
    float near = 0.1f;          // how far from the label to look: 0.1 for rounded labels ("3000"); small for exact ones
    float clean = 0;            // 0..1: how far everything but the steady tones is turned down (cleanTones)
    bool measureError = false;  // also resynthesise it and compare (slow: sc_analyze does, patches don't)
};

// Remembered by path, mtime and options. nullptr (and *err) if the file can't be read, or (findRevs)
// has no steady revs near the label.
std::shared_ptr<const LoopAnalysis> analyseLoop(const std::string& path, float labelRpm, const LoopOptions& o, std::string* err);

// A spectral gate keyed to the tones: keeps the spectrum around every partial that holds still for
// ~100 ms (a peak 6 dB over its neighbourhood, in five frames running) and turns the rest -- hiss,
// crackle, smeared junk between the tones -- down by `amount` (1: out). The kept part is the
// recording itself (its own phases), so nothing is synthesised. For tonal sounds (EV whines, turbines);
// a combustion engine's roughness is between its tones and would go with the noise.
void cleanTones(std::vector<float>& x, int rate, float amount);

}  // namespace sc
