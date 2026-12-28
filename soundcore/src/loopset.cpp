// Measuring engine recordings for the `loops` node: see loopset.h.
#include "loopset.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <sys/stat.h>

#include "effects.h"

namespace sc {
namespace {

constexpr double kTau = 6.283185307179586;

// normalised autocorrelation of x[0..n) at a lag, over the first `win` samples
double corr(const std::vector<float>& x, size_t a, size_t b, size_t win) {
    double s = 0, ea = 0, eb = 0;
    for (size_t i = 0; i < win; ++i) { s += (double)x[a + i] * x[b + i]; ea += (double)x[a + i] * x[a + i]; eb += (double)x[b + i] * x[b + i]; }
    return s / (std::sqrt(ea * eb) + 1e-20);
}

// the lag (with a parabolic fraction) of the strongest peak of x's correlation with itself
// (from a) between lo and hi, over win samples
double bestLag(const std::vector<float>& x, size_t a, double lo, double hi, size_t win, double* score = nullptr) {
    long l0 = std::max(1L, (long)std::floor(lo)) - 1, l1 = (long)std::ceil(hi) + 1;
    std::vector<double> c;
    for (long l = l0; l <= l1; ++l) c.push_back(a + l + win <= x.size() ? corr(x, a, a + l, win) : -1);
    size_t k = 1;
    for (size_t i = 1; i + 1 < c.size(); ++i) if (c[i] > c[k]) k = i;
    if (score) *score = c[k];
    double al = c[k - 1], be = c[k], ga = c[k + 1], den = al - 2 * be + ga;
    // the parabola's fraction only between true neighbours of a peak (at the range's edge, with no
    // peak, it divides by almost nothing and lands anywhere)
    double frac = den < 0 ? std::clamp(0.5 * (al - ga) / den, -0.5, 0.5) : 0.0;
    return (double)(l0 + (long)k) + frac;
}

// in-place radix-2 FFT (n a power of two); inverse unscaled
void fft(std::vector<std::complex<float>>& a, bool inverse) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double ang = (inverse ? 2 : -2) * M_PI / (double)len;
        std::complex<float> wl((float)std::cos(ang), (float)std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.f, 0.f);
            for (size_t j = 0; j < len / 2; ++j) {
                std::complex<float> u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

void makeSeamless(std::vector<float>& x, int rate) {
    size_t n = (size_t)(0.08 * rate);
    if (x.size() < (size_t)rate / 2 || x.size() < 3 * n) return;
    size_t L = x.size() - n;
    for (size_t i = 0; i < n; ++i) {
        float t = (float)std::sin(0.5 * M_PI * (i + 0.5) / n);
        t *= t;
        x[i] = x[i] * t + x[L + i] * (1.f - t);
    }
    x.resize(L);
}

// one cycle after another: each next start where the following stretch best matches the last cycle
std::vector<double> trackCycles(const std::vector<float>& x, double cyc, size_t limit) {
    std::vector<double> st{0.0};
    size_t L = (size_t)cyc;
    while (st.back() + 2.2 * cyc < (double)limit) {
        size_t s = (size_t)st.back();
        // match the cycle against the stretch one cycle on (near-integer lags; the fraction from the parabola)
        std::vector<double> c;
        long lo = (long)std::floor(cyc * 0.97) - 1, hi = (long)std::ceil(cyc * 1.03) + 1;
        for (long l = lo; l <= hi; ++l) {
            double d = 0;
            const float* a = &x[s];
            const float* b = &x[s + l];
            for (size_t i = 0; i < L; ++i) d += (double)a[i] * b[i];
            c.push_back(d);
        }
        size_t k = 1;
        for (size_t i = 1; i + 1 < c.size(); ++i) if (c[i] > c[k]) k = i;
        double al = c[k - 1], be = c[k], ga = c[k + 1], den = al - 2 * be + ga;
        double next = (double)s + (double)(lo + (long)k) + (den != 0 ? 0.5 * (al - ga) / den : 0.0);
        if (next <= st.back() + 0.5 * cyc) break;
        st.push_back(next);
    }
    return st;
}

}  // namespace

void CycleTable::build(const LoopAnalysis& a) {
    // The takes start at arbitrary crank angles. Give each order a fixed phase
    // across all RPMs and loads so shared partials add during a crossfade.
    std::vector<std::complex<float>> spectrum(size), scatter(size);
    for (int h = 1; h <= std::min(orders, a.K); ++h) {
        double power = 0;
        for (int c = 0; c < a.nCycles; ++c)
            power += std::norm(a.coef[c * a.K + h - 1]);
        power /= a.nCycles;
        double variance = std::max(0., power - std::norm(a.mean[h - 1]));
        double angle = kTau * std::fmod(h * h * 0.38196601125, 1.);
        spectrum[h] = std::polar((float)std::sqrt(power), (float)angle);
        scatter[h] = std::polar((float)std::sqrt(variance), (float)(angle + h * 2.4));
    }
    for (int b = 0; b < 3; ++b) {
        auto bake = [&](auto bins, std::vector<float>& dst) {
            // fft() is unnormalised. Positive frequencies alone give the real cosine sum.
            std::fill(bins.begin() + (orders >> b) + 1, bins.end(), 0.f);
            fft(bins, true);
            dst.resize(size + 1);
            for (int i = 0; i < size; ++i) dst[i] = bins[i].real();
            dst[size] = dst[0];
        };
        bake(spectrum, bands[b].base);
        bake(scatter, bands[b].variation);
    }
}

float CycleTable::read(double phase, float step, float variation) const {
    double pos = phase * size;
    int i = (int)pos;
    float u = (float)(pos - i);
    auto sample = [&](const std::vector<float>& v) { return v[i] + u * (v[i+1] - v[i]); };
    auto band = [&](int b) { return sample(bands[b].base) + variation * sample(bands[b].variation); };
    float edge = step * orders;
    int b = edge < .5f ? 0 : edge < 1.f ? 1 : 2;
    float mix = std::clamp((edge / (1 << b) - .36f) / .12f, 0.f, 1.f);
    float y = band(b);
    return mix > 0 ? y + mix * ((b == 2 ? 0.f : band(b+1)) - y) : y;
}

void cleanTones(std::vector<float>& x, int rate, float amount) {
    amount = std::fmax(0.f, std::fmin(1.f, amount));
    if (amount <= 0.f || x.size() < 8192) return;
    // ~85 ms frames at 48 kHz (a bin every ~12 Hz), hopped a quarter: Hann in and out, which with
    // that overlap adds up to a constant 1.5
    const int N = rate > 64000 ? 8192 : 4096, H = N / 4, B = N / 2 + 1, L = 20;
    std::vector<float> win(N);
    for (int i = 0; i < N; ++i) win[i] = 0.5f - 0.5f * std::cos(2 * (float)M_PI * i / N);
    const size_t pad = N;
    std::vector<float> y(x.size() + 2 * pad, 0.f);
    std::copy(x.begin(), x.end(), y.begin() + pad);
    const int F = (int)((y.size() - N) / H) + 1;
    std::vector<std::vector<std::complex<float>>> S(F, std::vector<std::complex<float>>(N));
    std::vector<std::vector<uint8_t>> peak(F, std::vector<uint8_t>(B, 0));
    std::vector<float> pw(B), lg(B), pre(B + 1);
    for (int f = 0; f < F; ++f) {
        auto& X = S[f];
        for (int i = 0; i < N; ++i) X[i] = std::complex<float>(y[(size_t)f * H + i] * win[i], 0.f);
        fft(X, false);
        for (int b = 0; b < B; ++b) { pw[b] = std::norm(X[b]) + 1e-20f; lg[b] = std::log(pw[b]); }
        pre[0] = 0;
        for (int b = 0; b < B; ++b) pre[b + 1] = pre[b] + lg[b];
        for (int b = 1; b + 1 < B; ++b) {
            int lo = std::max(0, b - L), hi = std::min(B - 1, b + L);
            float local = std::exp((pre[hi + 1] - pre[lo]) / (hi - lo + 1));   // the neighbourhood (geometric mean)
            if (pw[b] > 4.f * local && pw[b] >= pw[b - 1] && pw[b] >= pw[b + 1]) peak[f][b] = 1;
        }
    }
    // a tone: a peak within a bin of one in each of the two frames either side
    auto near = [&](int f, int b) { return peak[f][b] || (b > 0 && peak[f][b - 1]) || (b + 1 < B && peak[f][b + 1]); };
    std::vector<float> keep(B);
    std::vector<float> out(y.size(), 0.f);
    const float floorGain = 1.f - amount;
    for (int f = 0; f < F; ++f) {
        std::fill(keep.begin(), keep.end(), floorGain);
        for (int b = 1; b + 1 < B; ++b) {
            if (!peak[f][b]) continue;
            bool steady = true;
            for (int d = -2; d <= 2 && steady; ++d) {
                int g = f + d;
                if (g < 0 || g >= F) continue;
                steady = near(g, b);
            }
            if (!steady) continue;
            for (int k = -3; k <= 3; ++k) {   // a Hann window's main lobe is +-2 bins; one more for drift
                int c = b + k;
                if (c < 0 || c >= B) continue;
                float g = std::abs(k) <= 2 ? 1.f : 0.5f * (1.f + floorGain);
                keep[c] = std::fmax(keep[c], g);
            }
        }
        auto& X = S[f];
        for (int b = 0; b < B; ++b) X[b] *= keep[b];
        for (int b = 1; b < N / 2; ++b) X[N - b] = std::conj(X[b]);
        fft(X, true);
        for (int i = 0; i < N; ++i) out[(size_t)f * H + i] += X[i].real() / N * win[i] / 1.5f;
    }
    std::copy(out.begin() + pad, out.begin() + pad + x.size(), x.begin());
}

namespace {

std::shared_ptr<LoopAnalysis> measure(const std::string& path, float labelRpm, const LoopOptions& o, std::string* err) {
    const int cylinders = o.cylinders, maxOrders = o.maxOrders;
    const bool measureError = o.measureError;
    auto fail = [&](const std::string& m) { if (err) *err = m; return nullptr; };
    std::vector<float> l, r;
    int rate = 48000;
    if (!readWavStereo(path, l, r, &rate) || l.size() < 4096) return fail("can't read '" + path + "' (a 16-bit PCM WAV, long enough to loop)");
    auto a = std::make_shared<LoopAnalysis>();
    a->path = path;
    a->rate = rate;
    a->labelRpm = labelRpm;
    std::vector<float> x(l.size());
    double dc = 0;
    for (size_t i = 0; i < l.size(); ++i) { x[i] = 0.5f * (l[i] + r[i]); dc += x[i]; }
    dc /= (double)x.size();
    for (float& v : x) v -= (float)dc;
    cleanTones(x, rate, o.clean);
    if (!o.findRevs) {   // played like tape: the label is all it needs
        a->rpm = labelRpm;
        a->firing = rate * 60.0 / std::max(1.f, labelRpm);
        if (o.seam) makeSeamless(x, rate);
        a->data = std::move(x);
        return a;
    }

    // the crank's turn: the autocorrelation's peak near the labelled revs (labels are round numbers)
    double rev0 = rate * 60.0 / std::max(100.f, labelRpm);
    size_t win = std::min(x.size() - (size_t)(rev0 * 2.3) - 4, (size_t)(2.0 * rate));
    if (rev0 * 2.3 + 4096 > (double)x.size()) return fail("'" + path + "' is too short for " + std::to_string((int)labelRpm) + " rpm");
    double score = 0;
    const double nr = std::clamp((double)o.near, 0.003, 0.2);
    // the engine cycle (two turns) is what every engine repeats at; a single turn need not be (a V12's
    // two banks: one turn on, it doesn't look alike at all)
    double cyc = bestLag(x, 0, 2 * rev0 * (1 - nr), 2 * rev0 * (1 + nr), win, &score);
    if (std::fabs(cyc / (2 * rev0) - 1) > 0.9 * nr) cyc = 2 * rev0;   // the best at the search's edge: no repeat in it; the label
    double rev = cyc / 2;
    a->rpm = (float)(rate * 60.0 / rev);
    int cyl = std::max(1, cylinders);
    a->firing = cyl <= 2 ? rev * 2.0 / cyl : bestLag(x, 0, cyc / cyl * 0.97, cyc / cyl * 1.03, win);

    if (maxOrders > 0) {
        size_t limit = std::min(x.size(), (size_t)(6.0 * rate));
        std::vector<double> st = trackCycles(x, cyc, limit);
        // the first cycle's window would start before the recording does (a cut-off window: a
        // click every time the sequence comes round to it); the last one's always fits
        if (!st.empty()) st.erase(st.begin());
        int nc = (int)st.size() - 1;
        if (nc < 4) return fail("'" + path + "': couldn't follow its engine cycles");
        a->cycle = (st.back() - st.front()) / nc;
        int K = std::max(1, std::min(maxOrders, (int)(0.45 * a->cycle)));
        a->K = K;
        a->nCycles = nc;
        a->coef.assign((size_t)nc * K, {0.f, 0.f});
        // each cycle's orders, from a Hann window two cycles long centred on it: its zeros fall on
        // the neighbouring orders, so they don't leak into each other, and it doesn't see the jump
        // from one cycle's end to the next one's start (a rectangular cycle-long window puts that
        // jump into every order: a click at every cycle when they're played back).
        // Each order turns by a fixed step a sample, so it's one complex multiply per order per
        // sample, across all the orders at once (vectorised).
        std::vector<float> ar(K), ai(K), zr(K), zi(K), rr(K), ri(K);
        for (int c = 0; c < nc; ++c) {
            double s0 = st[c], P = st[c + 1] - st[c], mid = s0 + 0.5 * P;
            long n0 = std::max(0L, (long)std::ceil(mid - P)), n1 = std::min((long)x.size() - 1, (long)std::floor(mid + P));
            double u0 = ((double)n0 - s0) / P;
            for (int k = 0; k < K; ++k) {
                std::complex<double> z = std::polar(1.0, -kTau * (k + 1) * u0), r = std::polar(1.0, -kTau * (k + 1) / P);
                zr[k] = (float)z.real(); zi[k] = (float)z.imag(); rr[k] = (float)r.real(); ri[k] = (float)r.imag();
                ar[k] = ai[k] = 0.f;
            }
            double wsum = 0;
            for (long n = n0; n <= n1; ++n) {
                float w = (float)(0.5 + 0.5 * std::cos(M_PI * ((double)n - mid) / P));
                float xv = x[n] * w;
                wsum += w;
                for (int k = 0; k < K; ++k) {
                    ar[k] += xv * zr[k];
                    ai[k] += xv * zi[k];
                    float nr = zr[k] * rr[k] - zi[k] * ri[k];
                    zi[k] = zr[k] * ri[k] + zi[k] * rr[k];
                    zr[k] = nr;
                }
            }
            float g = (float)(2.0 / std::max(1e-9, wsum));
            for (int k = 0; k < K; ++k) a->coef[(size_t)c * K + k] = std::complex<float>(ar[k] * g, ai[k] * g);
        }
        // the steady average and the envelope
        a->mean.assign(K, {0.f, 0.f});
        std::vector<double> mag(K + 2, 0.0);
        for (int k = 0; k < K; ++k) {
            std::complex<double> m = 0;
            double p = 0;
            for (int c = 0; c < nc; ++c) { auto v = a->coef[(size_t)c * K + k]; m += std::complex<double>(v); p += std::norm(v); }
            a->mean[k] = std::complex<float>(m / (double)nc);
            mag[k + 1] = std::sqrt(p / nc);
        }
        // the envelope: the orders' levels, averaged (in dB) over a sixth of an octave either side
        // (at least the neighbours): the recording's resonances, which formant keeps in place
        std::vector<double> pre(K + 2, 0.0);
        for (int k = 1; k <= K; ++k) pre[k] = pre[k - 1] + std::log(mag[k] + 1e-9);
        a->env.assign(K + 2, 0.f);
        for (int k = 1; k <= K; ++k) {
            int lo = std::max(1, std::min(k - 1, (int)std::floor(k * 0.891))), hi = std::min(K, std::max(k + 1, (int)std::ceil(k * 1.122)));
            a->env[k] = (float)std::exp((pre[hi] - pre[lo - 1]) / (hi - lo + 1));
        }
        a->env[0] = a->env[1];
        a->env[K + 1] = a->env[K];

        // how close it is: resynthesise the measured stretch, cycle by cycle (coefficients glide
        // from one cycle's middle to the next, as they play), and compare
        double eTot = 0, eRes = 0;
        size_t n0 = (size_t)std::ceil(st.front() + 0.5 * a->cycle), n1 = (size_t)std::floor(st.back() - 0.5 * a->cycle);
        int c = 0;
        for (size_t n = n0; measureError && n < n1; n += 3) {
            while (c + 1 < nc && (double)n >= st[c + 1]) ++c;
            double u = ((double)n - st[c]) / (st[c + 1] - st[c]);
            int c0 = u < 0.5 ? c - 1 : c, c1 = c0 + 1;
            if (c0 < 0 || c1 >= nc) continue;
            double w = u < 0.5 ? u + 0.5 : u - 0.5;
            std::complex<double> e1 = std::polar(1.0, kTau * u), z = 1.0;
            double y = 0;
            for (int k = 0; k < K; ++k) {
                z *= e1;
                std::complex<double> cv = std::complex<double>(a->coef[(size_t)c0 * K + k]) * (1 - w) + std::complex<double>(a->coef[(size_t)c1 * K + k]) * w;
                y += (cv * z).real();
            }
            eTot += (double)x[n] * x[n];
            eRes += (x[n] - y) * (x[n] - y);
        }
        a->errorDb = measureError ? (float)(10 * std::log10((eRes + 1e-20) / (eTot + 1e-20))) : 0.f;
    }
    makeSeamless(x, rate);
    a->data = std::move(x);
    return a;
}

}  // namespace

std::shared_ptr<const LoopAnalysis> analyseLoop(const std::string& path, float labelRpm, const LoopOptions& o, std::string* err) {
    static std::mutex m;
    static std::map<std::string, std::shared_ptr<const LoopAnalysis>> cache;
    struct stat sb {};
    long long mtime = stat(path.c_str(), &sb) == 0 ? (long long)sb.st_mtime * 1000000000LL + sb.st_mtim.tv_nsec : -1;
    char opts[160];
    std::snprintf(opts, sizeof opts, "|%g|%d|%d|%d|%g|%g|%d|%d|%lld", labelRpm, o.cylinders, o.maxOrders, (int)o.findRevs, o.near, o.clean, (int)o.measureError, (int)o.seam, mtime);
    std::string key = path + opts;
    {
        std::lock_guard<std::mutex> g(m);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    std::shared_ptr<const LoopAnalysis> a = measure(path, labelRpm, o, err);
    if (a) {
        std::lock_guard<std::mutex> g(m);
        if (cache.size() > 64) cache.clear();
        cache[key] = a;
    }
    return a;
}

}  // namespace sc
