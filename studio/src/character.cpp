#include "character.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <future>
#include <thread>

#include "drive.h"
#include "engine.h"
#include "patch.h"

namespace character {

const Quality& quality(int q) {
    static const Quality Q[NQ] = {
        {"loudness", "how loud it is (dB)", "louder", "quieter", 1.5f},
        {"depth", "how much of it is below 200 Hz, against the whole (dB)", "deeper", "thinner", 2.f},
        {"brightness", "how much of it is above 3 kHz, against the whole (dB)", "brighter", "darker", 2.f},
        {"roughness", "how much each firing differs from the next (a steady tone has none)", "rougher", "smoother", 2.f},
        {"whine", "how far the strongest single tone stands above what's around it (dB)", "whinier", "less whiny", 3.f},
        {"crackle", "how far its sharpest peaks stand above its level (dB): pops, cracks, clicks", "crisper, more crackle", "softer, less crackle", 1.5f},
    };
    return Q[q];
}

std::string roughPercent(float db) {
    char b[32];
    std::snprintf(b, sizeof b, "%.0f %%", 100.0 * std::pow(10.0, db / 20.0));
    return b;
}

namespace {

void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -2.f * 3.14159265f / (float)len;
        const std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1);
            for (size_t k = 0; k < len / 2; ++k) {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// how much one firing differs from the next: the level's period found by autocorrelation (3-60 ms),
// the energy of each period, their spread. Without a rhythm, how much the level wanders (50 ms).
float roughness(const float* x, size_t n, int sr) {
    const int hop = sr / 1000;                       // 1 ms frames
    std::vector<float> e;
    for (size_t i = 0; i + hop <= n; i += hop) {
        double s = 0;
        for (int k = 0; k < hop; ++k) s += x[i + k] * x[i + k];
        e.push_back((float)s);
    }
    std::vector<float> spreads;
    const size_t W = 500;                            // half a second at a time (the revs may move)
    for (size_t s0 = 0; s0 + W <= e.size(); s0 += W) {
        const float* w = e.data() + s0;
        double mean = 0;
        for (size_t i = 0; i < W; ++i) mean += w[i];
        mean /= W;
        if (mean <= 1e-12) continue;
        int best = 0;
        double bestR = 0, r0 = 0;
        for (size_t i = 0; i < W; ++i) r0 += (w[i] - mean) * (w[i] - mean);
        for (int lag = 3; lag <= 60; ++lag) {
            double r = 0;
            for (size_t i = 0; i + lag < W; ++i) r += (w[i] - mean) * (w[i + lag] - mean);
            r /= std::max(1e-30, r0) * (double)(W - lag) / W;
            if (r > bestR) { bestR = r; best = lag; }
        }
        std::vector<double> chunks;
        if (best > 0 && bestR > 0.3) {
            for (size_t c = 0; (c + 1) * best <= W; ++c) {
                double s = 0;
                for (int k = 0; k < best; ++k) s += w[c * best + k];
                chunks.push_back(s);
            }
        } else {
            for (size_t c = 0; (c + 1) * 50 <= W; ++c) {
                double s = 0;
                for (int k = 0; k < 50; ++k) s += w[c * 50 + k];
                chunks.push_back(s);
            }
        }
        if (chunks.size() < 3) continue;
        double m = 0, v = 0;
        for (double c : chunks) m += c;
        m /= chunks.size();
        for (double c : chunks) v += (c - m) * (c - m);
        v /= chunks.size();
        if (m > 0) spreads.push_back((float)(std::sqrt(v) / m));
    }
    if (spreads.empty()) return -60.f;
    std::sort(spreads.begin(), spreads.end());
    return 20.f * std::log10(std::max(1e-3f, spreads[spreads.size() / 2]));
}

}  // namespace

Measure measure(const float* x, size_t n, int sr) {
    Measure m;
    if (n < 8192) return m;
    double ms = 0;
    for (size_t i = 0; i < n; ++i) ms += (double)x[i] * x[i];
    ms /= n;
    if (ms < 1e-12) return m;
    m.v[LOUD] = (float)(10 * std::log10(ms));
    // the average spectrum (Hann, 4096, half overlapped)
    const int N = 4096;
    std::vector<double> P(N / 2, 0.0);
    std::vector<std::complex<float>> a(N);
    int frames = 0;
    for (size_t s = 0; s + N <= n; s += N / 2, ++frames) {
        for (int i = 0; i < N; ++i) a[i] = x[s + i] * (0.5f - 0.5f * std::cos(2 * 3.14159265f * i / (N - 1)));
        fft(a);
        for (int k = 0; k < N / 2; ++k) P[k] += std::norm(a[k]);
    }
    const double binHz = (double)sr / N;
    double all = 0, lo = 0, hi = 0;
    for (int k = 1; k < N / 2; ++k) {
        const double f = k * binHz;
        if (f < 20) continue;
        all += P[k];
        if (f < 200) lo += P[k];
        if (f >= 3000) hi += P[k];
    }
    m.v[DEPTH] = (float)(10 * std::log10(lo / all + 1e-12));
    m.v[BRIGHT] = (float)(10 * std::log10(hi / all + 1e-12));
    // whine: a line (3 bins) over the median of the half octave around it, 250 Hz - 6 kHz
    std::vector<float> S(N / 2);
    for (int k = 0; k < N / 2; ++k) S[k] = (float)(10 * std::log10(P[k] + 1e-20));
    float whine = 0;
    std::vector<float> win;
    for (int k = (int)(250 / binHz); k < (int)(6000 / binHz) && k + 1 < N / 2; ++k) {
        if (!(S[k] >= S[k - 1] && S[k] >= S[k + 1])) continue;
        const int lo2 = (int)(k / 1.19f), hi2 = std::min(N / 2 - 1, (int)(k * 1.19f));
        win.assign(S.begin() + lo2, S.begin() + hi2 + 1);
        std::nth_element(win.begin(), win.begin() + win.size() / 2, win.end());
        float line = (float)(10 * std::log10(P[k - 1] + P[k] + P[k + 1] + 1e-20)) - 4.77f;   // the 3 bins, per bin
        whine = std::max(whine, line - win[win.size() / 2]);
    }
    m.v[WHINE] = whine;
    m.v[ROUGH] = roughness(x, n, sr);
    // crackle: the peak of each 50 ms, the loudest tenth of them, over the level -- a few pops a
    // second show, where a percentile over every sample would miss them
    std::vector<float> peaks;
    for (size_t s0 = 0; s0 + sr / 20 <= n; s0 += sr / 20) {
        float p = 0;
        for (size_t i = s0; i < s0 + sr / 20; ++i) p = std::max(p, std::fabs(x[i]));
        peaks.push_back(p);
    }
    std::sort(peaks.begin(), peaks.end());
    m.v[CRACKLE] = (float)(20 * std::log10(peaks[(size_t)(peaks.size() * 0.9)] / std::sqrt(ms) + 1e-9));
    m.valid = true;
    return m;
}

const char* windowName(int w) {
    static const char* N[NWIN] = {"cruising", "pulling hard", "off the pedal"};
    return N[w];
}

bool measureDrive(const std::string& text, const std::string& baseDir, DriveMeasure* out, std::string* err) {
    auto v = sc::compilePatch(text, 48000, baseDir, err);
    if (!v) return false;
    sc::Engine e(48000);
    e.skipChime();
    e.setCruiseSettle(false);
    e.setPatch(std::move(v));
    // the standard drive's stretches (s): a steady cruise, the kickdown and hard pull, the lift
    static const float W[NWIN][2] = {{12, 16}, {19, 24}, {25.2f, 29}};
    std::vector<float> win[NWIN];
    sc::DriveSim sim;
    const int B = 256;
    const float dt = (float)B / 48000;
    float l[B], r[B];
    for (float t = 0; t < 29.f; t += dt) {
        e.render(sim.step(t, dt), l, r, B);
        for (int w = 0; w < NWIN; ++w)
            if (t >= W[w][0] && t < W[w][1]) for (int i = 0; i < B; ++i) win[w].push_back(0.5f * (l[i] + r[i]));
    }
    for (int w = 0; w < NWIN; ++w) (*out)[w] = measure(win[w].data(), win[w].size(), 48000);
    return true;
}

std::vector<Candidate> candidates(const Value& root) {
    std::vector<Candidate> out;
    if (const Value* knobs = root.get("knobs"); knobs && knobs->isObj())
        for (auto& kv : knobs->obj) if (kv.first[0] != '_') out.push_back({"knob " + kv.first, kv.first, "", ""});
    auto fields = [&](const Value* list, const std::vector<sc::PatchType>& types, const char* prefix) {
        if (!list || !list->isArr()) return;
        for (auto& o : list->arr) {
            const Value* id = o.get("id");
            const Value* ty = o.get("type");
            if (!id || !id->isStr() || !ty || !ty->isStr()) continue;
            if (std::string(prefix) == "control:" && ty->str == "value") continue;   // a named value: nudging it moves everything that uses it
            for (auto& t : types) {
                if (ty->str != t.type) continue;
                for (auto& f : t.fields) {
                    if (f.kind != sc::PatchField::EXPR) continue;
                    const std::string name = f.name;
                    if (name == "pan" || name == "gate" || name == "rpm" || (ty->str == "firings" && name == "freq")) continue;
                    const Value* v = o.get(name);
                    if (!v || (v->isNum() && v->num == 0) || v->isStr()) continue;   // absent, zero, or only a source's name
                    out.push_back({id->str + "." + name, "", prefix + id->str, name});
                }
            }
        }
    };
    fields(root.get("nodes"), sc::patchNodeTypes(), "node:");
    fields(root.get("controls"), sc::patchControlTypes(), "control:");
    return out;
}

namespace {
Value* findObj(Value& root, const std::string& obj) {
    const bool node = obj.rfind("node:", 0) == 0;
    Value* list = jget(root, node ? "nodes" : "controls");
    const std::string id = obj.substr(node ? 5 : 8);
    if (!list || !list->isArr()) return nullptr;
    for (auto& o : list->arr) if (const Value* i = o.get("id"); i && i->isStr() && i->str == id) return &o;
    return nullptr;
}
}  // namespace

bool nudge(Value& root, const Candidate& c, int dir) {
    if (!c.knob.empty()) {
        Value* knobs = jget(root, "knobs");
        Value* k = knobs ? jget(*knobs, c.knob) : nullptr;
        if (!k) return false;
        float lo = 0, hi = 1, v;
        if (k->isNum()) v = (float)k->num;
        else {
            const Value* x = k->get("value");
            v = x && x->isNum() ? (float)x->num : 0.f;
            if (const Value* a = k->get("min"); a && a->isNum()) lo = (float)a->num;
            if (const Value* b = k->get("max"); b && b->isNum()) hi = (float)b->num;
        }
        const float nv = std::clamp(v + dir * 0.15f * (hi - lo), lo, hi);
        if (nv == v) return false;
        if (k->isNum()) *k = jnum(nv); else jset(*k, "value", jnum(std::round(nv * 1000) / 1000));
        return true;
    }
    Value* o = findObj(root, c.obj);
    Value* v = o ? jget(*o, c.field) : nullptr;
    if (!v) return false;
    const double f = dir > 0 ? 1.25 : 0.8;
    if (v->isNum()) { *v = jnum(std::round(v->num * f * 100000) / 100000); return true; }
    // our own wrapper: {"mul": [expr, factor]} -- change its factor (back to the expression at 1)
    if (v->isObj() && v->obj.size() == 1) {
        Value* m = jget(*v, "mul");
        if (m && m->isArr() && m->arr.size() == 2 && m->arr[1].isNum()) {
            double nf = std::round(m->arr[1].num * f * 10000) / 10000;
            if (std::fabs(nf - 1) < 1e-3) { Value inner = m->arr[0]; *v = inner; }
            else m->arr[1] = jnum(nf);
            return true;
        }
    }
    Value w = jobj(), a = jarr();
    a.arr.push_back(*v);
    a.arr.push_back(jnum(f));
    jset(w, "mul", a);
    *v = w;
    return true;
}

bool measureEffects(const Value& root, const std::string& baseDir, DriveMeasure* base,
                    std::vector<Effect>* out, std::string* err, std::atomic<bool>* cancel, std::atomic<int>* done) {
    auto text = [&](const Value& r) { return sc::json::write(r); };
    if (!measureDrive(text(root), baseDir, base, err)) return false;
    const auto cands = candidates(root);
    out->assign(cands.size(), Effect{});
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next++) < cands.size();) {
            if (cancel && *cancel) return;
            Effect& ef = (*out)[i];
            ef.c = cands[i];
            Value r = root;
            DriveMeasure m;
            std::string e;
            if (nudge(r, cands[i], 1) && measureDrive(text(r), baseDir, &m, &e))
                for (int w = 0; w < NWIN; ++w)
                    for (int q = 0; q < NQ; ++q)
                        ef.delta[w][q] = (m[w].valid && (*base)[w].valid) ? m[w].v[q] - (*base)[w].v[q] : 0.f;
            if (done) ++*done;
        }
    };
    const unsigned T = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
    std::vector<std::thread> th;
    for (unsigned t = 0; t < T; ++t) th.emplace_back(work);
    for (auto& t : th) t.join();
    return !(cancel && *cancel);
}

}  // namespace character
