#include "listen.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdarg>
#include <cstdio>
#include <memory>

#include "drive.h"
#include "engine.h"
#include "patch.h"

namespace listen {

namespace {

constexpr int SR = 48000;
constexpr int B = 256;

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}
std::string text(const Value* v) { return v && v->isStr() ? v->str : ""; }
double number(const Value* v, double def) { return v && v->isNum() ? v->num : def; }
float db(double p) { return 10.f * (float)std::log10(p + 1e-20); }

void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -2.f * (float)M_PI / (float)len;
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

// power spectrum of x[at..at+N) (Hann), N a power of two
std::vector<float> spectrum(const std::vector<float>& x, size_t at, int N) {
    std::vector<std::complex<float>> a(N);
    for (int i = 0; i < N; ++i) a[i] = (at + i < x.size() ? x[at + i] : 0.f) * (0.5f - 0.5f * std::cos(2.f * (float)M_PI * i / (N - 1)));
    fft(a);
    std::vector<float> p(N / 2);
    for (int i = 0; i < N / 2; ++i) p[i] = std::norm(a[i]);
    return p;
}

struct Opts {
    std::string solo, tap;
    std::vector<std::string> mute;
};

Opts opts(const Value& args) {
    Opts o;
    o.solo = text(args.get("solo"));
    if (const Value* l = args.get("solo"); l && l->isArr() && !l->arr.empty()) o.solo = text(&l->arr[0]);   // ["id"] as well as "id"
    if (const Value* m = args.get("mute"); m && m->isArr()) for (auto& v : m->arr) if (v.isStr()) o.mute.push_back(v.str);
    return o;
}

// a fresh engine playing the patch, solo / mute / tap set
std::unique_ptr<sc::Engine> engine(const std::string& text, const std::string& dir, const Opts& o, sc::PatchInfo* info, std::string* err) {
    auto v = sc::compilePatch(text, SR, dir, err);
    if (!v) { *err = "The patch doesn't compile: " + *err; return nullptr; }
    if (!o.solo.empty() && !v->setSolo(o.solo)) { *err = "Can't solo '" + o.solo + "': no such node, or it doesn't reach an output."; return nullptr; }
    for (auto& m : o.mute) if (!v->setMute(m, true)) { *err = "Can't mute '" + m + "': no such node."; return nullptr; }
    if (!o.tap.empty() && !v->setTap(o.tap)) { *err = "No node '" + o.tap + "' to listen to."; return nullptr; }
    if (info) *info = v->info();
    auto e = std::make_unique<sc::Engine>(SR);
    e->skipChime();
    e->setCruiseSettle(false);
    e->setPatch(std::move(v));
    return e;
}

struct Frame { float t, rpm, load, kmh; int gear; std::vector<float> traced; };

struct Course {
    bool drive = true;
    float fromRpm = 1000, toRpm = 7000, load = 1, secs = 10;
};

Course course(const Value& args, const sc::PatchInfo& info) {
    Course c;
    const Value* v = args.get("course");
    if (v && v->isObj()) {
        c.drive = false;
        c.fromRpm = (float)number(v->get("from_rpm"), info.idle);
        c.toRpm = (float)number(v->get("to_rpm"), info.redline);
        c.load = (float)number(v->get("load"), 1);
        c.secs = std::clamp((float)number(v->get("seconds"), 10), 1.f, 60.f);
    }
    return c;
}

// the course rendered: the sound (mono) and a frame every `every` seconds
bool renderCourse(const std::string& text, const std::string& dir, const Value& args, float every, std::vector<std::string> traces,
                  std::vector<float>* out, std::vector<Frame>* frames, sc::PatchInfo* info, Course* used, std::string* err) {
    auto e = engine(text, dir, opts(args), info, err);
    if (!e) return false;
    Course c = course(args, *info);
    *used = c;
    const float len = c.drive ? 52.f : c.secs;
    const float dt = (float)B / SR;
    sc::DriveSim sim;
    float l[B], r[B], next = 0;
    out->clear();
    out->reserve((size_t)(len * SR) + B);
    for (float t = 0; t < len; t += dt) {
        sc::Inputs in;
        if (c.drive) {
            in = sim.step(t, dt);
        } else {
            const float k = t / len;
            in.holdRpm = std::clamp(c.fromRpm + (c.toRpm - c.fromRpm) * k, info->idle, info->redline);
            in.pedal = std::clamp(c.load, 0.f, 1.f);
            in.speedMs = (30.f + 120.f * (in.holdRpm - info->idle) / std::max(1.f, info->redline - info->idle)) / 3.6f;
            in.motorRpm = (int)(in.speedMs * 3.6f * 77.5f);
        }
        e->render(in, l, r, B);
        for (int k = 0; k < B; ++k) out->push_back(0.5f * (l[k] + r[k]));
        if (t >= next) {
            auto ro = e->readout();
            Frame f{t, ro.rpm, ro.load, ro.kmh, ro.gear, {}};
            for (auto& p : traces) f.traced.push_back(e->patch()->trace(p));
            frames->push_back(f);
            next += every;
        }
    }
    return true;
}

const double OCT[] = {63, 125, 250, 500, 1000, 2000, 4000, 8000};

}  // namespace

std::string timeline(const std::string& patchText, const std::string& baseDir, const Value& args) {
    const float every = std::clamp((float)number(args.get("every"), 2), 0.5f, 10.f);
    std::vector<std::string> traces;
    if (const Value* t = args.get("trace"); t && t->isArr()) for (auto& v : t->arr) if (v.isStr()) traces.push_back(v.str);
    if (traces.size() > 6) traces.resize(6);
    std::vector<float> x;
    std::vector<Frame> frames;
    sc::PatchInfo info;
    Course c;
    std::string err;
    if (!renderCourse(patchText, baseDir, args, every, traces, &x, &frames, &info, &c, &err)) return err;

    std::string out = c.drive ? "The standard drive (52 s: idle, pull away, cruise, kickdown, lift off, brake, launch)"
                              : fmt("A sweep from %.0f to %.0f rpm at load %.2f over %.0f s", c.fromRpm, c.toRpm, c.load, c.secs);
    if (!text(args.get("solo")).empty()) out += ", soloing " + text(args.get("solo"));
    out += fmt(". Each row: the %.1f s from its time. Level dBFS; then the share of the energy in each octave band (dB); "
               "the strongest tone (Hz).\n", every);
    out += "  t |  rpm | load | km/h | gear | level |   63  125  250  500   1k   2k   4k   8k | tone";
    for (auto& p : traces) out += " | " + p;
    out += "\n";
    const int N = 8192;
    for (auto& f : frames) {
        const size_t at = (size_t)(f.t * SR), n = std::min(x.size() - std::min(x.size(), at), (size_t)(every * SR));
        double ms = 0;
        for (size_t i = at; i < at + n; ++i) ms += (double)x[i] * x[i];
        ms /= std::max<size_t>(n, 1);
        out += fmt("%3.0f | %4.0f | %4.2f | %4.0f | %4d | %5.1f |", f.t, f.rpm, f.load, f.kmh, f.gear, db(ms));
        if (ms < 1e-12 || n < (size_t)N) {
            out += "                 (silent or too short)                |  -";
        } else {
            std::vector<double> pw(N / 2, 0.0);
            for (size_t s = at; s + N <= at + n; s += N / 2) {
                auto p = spectrum(x, s, N);
                for (int i = 0; i < N / 2; ++i) pw[i] += p[i];
            }
            double total = 0;
            for (double p : pw) total += p;
            const double hz = (double)SR / N;
            for (double oc : OCT) {
                double e = 0;
                for (int i = std::max(1, (int)(oc / std::sqrt(2.0) / hz)); i < std::min(N / 2, (int)(oc * std::sqrt(2.0) / hz)); ++i) e += pw[i];
                out += fmt(" %4.0f", db(e / total));
            }
            int best = 1;
            for (int i = (int)(30 / hz); i < (int)(12000 / hz); ++i) if (pw[i] > pw[best]) best = i;
            double l = db(pw[best - 1]), m = db(pw[best]), r = db(pw[best + 1]), den = l - 2 * m + r;
            out += fmt(" | %4.0f", (best + (den != 0 ? 0.5 * (l - r) / den : 0)) * hz);
        }
        for (float v : f.traced) out += std::isnan(v) ? " | n/a" : fmt(" | %.4g", v);
        out += "\n";
    }
    return out;
}

std::string waveform(const std::string& patchText, const std::string& baseDir, const Value& args) {
    Opts o;
    o.tap = text(args.get("node"));
    sc::PatchInfo info;
    std::string err;
    auto e = engine(patchText, baseDir, o, &info, &err);
    if (!e) return err;
    sc::Inputs in;
    in.holdRpm = std::clamp((float)number(args.get("rpm"), 3000), info.idle, info.redline);
    in.pedal = std::clamp((float)number(args.get("load"), 0.3), 0.f, 1.f);
    in.speedMs = (float)number(args.get("kmh"), 60) / 3.6f;
    in.motorRpm = (int)(in.speedMs * 3.6f * 77.5f);
    const int cycles = std::clamp((int)number(args.get("cycles"), 1), 1, 4);
    // an engine cycle: two turns (every cylinder fires once)
    const int per = (int)std::lround(SR * 120.0 / in.holdRpm);
    std::vector<float> x;
    float l[B], r[B];
    for (int i = 0; i < SR * 2 / B; ++i) e->render(in, l, r, B);   // settle
    while ((int)x.size() < per * cycles) {
        e->render(in, l, r, B);
        int n = 0;
        const float* t = o.tap.empty() ? nullptr : e->patch()->tapped(&n);
        if (!o.tap.empty() && !t) return "Couldn't listen to '" + o.tap + "' (it isn't heard, so it isn't run).";
        for (int k = 0; k < B; ++k) x.push_back(t ? t[k] : 0.5f * (l[k] + r[k]));
    }
    x.resize((size_t)per * cycles);
    float pk = 0, pp = 0, pn = 0;
    double ms = 0, dc = 0;
    int zc = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        pk = std::max(pk, std::fabs(x[i]));
        pp = std::max(pp, x[i]);
        pn = std::min(pn, x[i]);
        ms += (double)x[i] * x[i];
        dc += x[i];
        if (i && (x[i - 1] < 0) != (x[i] < 0)) zc++;
    }
    ms /= x.size();
    dc /= x.size();
    std::string out = fmt("%s at %.0f rpm, load %.2f: %d engine cycle%s (%.1f ms, two turns: every cylinder fires once).\n",
                          o.tap.empty() ? "What's heard" : ("Block '" + o.tap + "'").c_str(), in.holdRpm, in.pedal, cycles,
                          cycles == 1 ? "" : "s", 1000.0 * x.size() / SR);
    if (pk < 1e-7f) return out + "Silent.\n";
    out += fmt("peak +%.3f / %.3f (asymmetry %.2f), rms %.3f, crest factor %.1f dB, DC offset %.3f, %d zero crossings\n", pp, pn,
               pn < 0 ? pp / -pn : 0.f, std::sqrt(ms), 20 * std::log10(pk / std::sqrt(ms)), dc, zc);
    const int P = 128;
    out += fmt("the shape, %d points (each the strongest sample of its stretch, scaled to the peak = 100):\n", P);
    for (int i = 0; i < P; ++i) {
        size_t a = x.size() * i / P, b = x.size() * (i + 1) / P;
        float v = 0;
        for (size_t k = a; k < b; ++k) if (std::fabs(x[k]) > std::fabs(v)) v = x[k];
        out += fmt("%d%s", (int)std::lround(100 * v / pk), i + 1 < P ? (i % 32 == 31 ? "\n" : " ") : "\n");
    }
    return out;
}

// ---- a clip to hear ------------------------------------------------------------------------------

std::string wav16k(const std::vector<float>& x, float* gainDb) {
    // down to 16 kHz: a windowed-sinc lowpass at 7 kHz, every third sample
    const int T = 63, M = T / 2;
    std::vector<float> h(T);
    double sum = 0;
    for (int i = 0; i < T; ++i) {
        double n = i - M, fc = 7000.0 / SR;
        double s = n == 0 ? 2 * fc : std::sin(2 * M_PI * fc * n) / (M_PI * n);
        double w = 0.42 - 0.5 * std::cos(2 * M_PI * i / (T - 1)) + 0.08 * std::cos(4 * M_PI * i / (T - 1));
        h[i] = (float)(s * w);
        sum += h[i];
    }
    for (auto& v : h) v = (float)(v / sum);
    std::vector<float> y;
    y.reserve(x.size() / 3 + 1);
    float pk = 0;
    for (size_t at = 0; at < x.size(); at += 3) {
        double a = 0;
        for (int k = 0; k < T; ++k) {
            long j = (long)at + k - M;
            if (j >= 0 && j < (long)x.size()) a += h[k] * x[j];
        }
        y.push_back((float)a);
        pk = std::max(pk, std::fabs((float)a));
    }
    const float g = pk > 1e-6f ? 0.891f / pk : 1.f;
    if (gainDb) *gainDb = 20.f * std::log10(g);
    auto le = [](std::string& o, uint32_t v, int n) { for (int i = 0; i < n; ++i) o += (char)((v >> (8 * i)) & 0xFF); };
    std::string o = "RIFF";
    le(o, (uint32_t)(36 + y.size() * 2), 4);
    o += "WAVEfmt ";
    le(o, 16, 4); le(o, 1, 2); le(o, 1, 2); le(o, 16000, 4); le(o, 32000, 4); le(o, 2, 2); le(o, 16, 2);
    o += "data";
    le(o, (uint32_t)(y.size() * 2), 4);
    for (float v : y) le(o, (uint32_t)(uint16_t)(int16_t)std::lround(std::clamp(v * g, -1.f, 1.f) * 32767.f), 2);
    return o;
}

bool clip(const std::string& patchText, const std::string& baseDir, const Value& args, std::string* wav, std::string* caption,
          std::string* err) {
    const std::string what = text(args.get("what")).empty() ? "held" : text(args.get("what"));
    Opts o = opts(args);
    sc::PatchInfo info;
    std::vector<float> x;
    if (what == "held") {
        auto e = engine(patchText, baseDir, o, &info, err);
        if (!e) return false;
        sc::Inputs in;
        in.holdRpm = std::clamp((float)number(args.get("rpm"), 3000), info.idle, info.redline);
        in.pedal = std::clamp((float)number(args.get("load"), 0.3), 0.f, 1.f);
        in.speedMs = (float)number(args.get("kmh"), 60) / 3.6f;
        in.motorRpm = (int)(in.speedMs * 3.6f * 77.5f);
        const float secs = std::clamp((float)number(args.get("seconds"), 4), 1.f, 15.f);
        float l[B], r[B];
        for (int i = 0; i < SR * 2 / B; ++i) e->render(in, l, r, B);
        while (x.size() < (size_t)(secs * SR)) { e->render(in, l, r, B); for (int k = 0; k < B; ++k) x.push_back(0.5f * (l[k] + r[k])); }
        *caption = fmt("the patch held at %.0f rpm, load %.2f, %.0f km/h, %.0f s", in.holdRpm, in.pedal, in.speedMs * 3.6f, secs);
    } else {
        Value a = args;
        if (what == "sweep") {
            Value c;
            c.type = Value::Object;
            for (const char* k : {"from_rpm", "to_rpm", "load", "seconds"})
                if (const Value* v = args.get(k)) c.obj.emplace_back(k, *v);
            bool had = false;
            for (auto& kv : a.obj) if (kv.first == "course") { kv.second = c; had = true; }
            if (!had) a.obj.emplace_back("course", c);
        } else {
            for (auto& kv : a.obj) if (kv.first == "course") kv.second = Value{};
        }
        std::vector<Frame> frames;
        Course c;
        if (!renderCourse(patchText, baseDir, a, 1.f, {}, &x, &frames, &info, &c, err)) return false;
        if (c.drive) {
            float from = std::clamp((float)number(args.get("from"), 17), 0.f, 52.f);
            float to = std::clamp((float)number(args.get("to"), from + 8), from + 0.5f, std::min(52.f, from + 15));
            x = std::vector<float>(x.begin() + (long)(from * SR), x.begin() + (long)std::min((double)x.size(), (double)to * SR));
            *caption = fmt("the patch through the standard drive from %.1f to %.1f s", from, to);
            std::string revs;
            for (auto& f : frames) if (f.t >= from - 0.01f && f.t <= to) revs += fmt(" %.0fs %.0f rpm load %.2f;", f.t, f.rpm, f.load);
            *caption += " (" + revs.substr(1, revs.size() > 1 ? revs.size() - 2 : 0) + ")";
        } else {
            if (x.size() > (size_t)(15 * SR)) x.resize(15 * SR);
            *caption = fmt("the patch through a sweep from %.0f to %.0f rpm at load %.2f over %.0f s", c.fromRpm, c.toRpm, c.load,
                           std::min(15.f, c.secs));
        }
    }
    if (!o.solo.empty()) *caption += ", " + o.solo + " alone";
    float g = 0;
    *wav = wav16k(x, &g);
    *caption += fmt(" (mono, 16 kHz; raised %.1f dB so its peak is at -1 dBFS: judge the sound, not its loudness)", g);
    return true;
}

// ---- the picture ---------------------------------------------------------------------------------

std::string base64(const std::string& s) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    o.reserve((s.size() + 2) / 3 * 4);
    for (size_t i = 0; i < s.size(); i += 3) {
        uint32_t v = (uint8_t)s[i] << 16;
        if (i + 1 < s.size()) v |= (uint8_t)s[i + 1] << 8;
        if (i + 2 < s.size()) v |= (uint8_t)s[i + 2];
        o += T[(v >> 18) & 63];
        o += T[(v >> 12) & 63];
        o += i + 1 < s.size() ? T[(v >> 6) & 63] : '=';
        o += i + 2 < s.size() ? T[v & 63] : '=';
    }
    return o;
}

std::string encodePng(const std::vector<unsigned char>& rgb, int w, int h) {
    auto be32 = [](std::string& o, uint32_t v) { for (int s = 24; s >= 0; s -= 8) o += (char)(v >> s); };
    auto chunk = [&](std::string& o, const char* type, const std::string& data) {
        be32(o, (uint32_t)data.size());
        std::string td = std::string(type, 4) + data;
        o += td;
        be32(o, (uint32_t)crc32(0, (const Bytef*)td.data(), (uInt)td.size()));
    };
    std::string raw;
    raw.reserve((size_t)(w * 3 + 1) * h);
    for (int y = 0; y < h; ++y) { raw += '\0'; raw.append((const char*)&rgb[(size_t)y * w * 3], (size_t)w * 3); }
    uLongf zn = compressBound(raw.size());
    std::string z(zn, '\0');
    compress2((Bytef*)&z[0], &zn, (const Bytef*)raw.data(), raw.size(), 9);
    z.resize(zn);
    std::string o = "\x89PNG\r\n\x1a\n";
    std::string ihdr;
    be32(ihdr, (uint32_t)w);
    be32(ihdr, (uint32_t)h);
    ihdr += std::string("\x08\x02\x00\x00\x00", 5);
    chunk(o, "IHDR", ihdr);
    chunk(o, "IDAT", z);
    chunk(o, "IEND", "");
    return o;
}

bool look(const std::string& patchText, const std::string& baseDir, const Value& args, std::string* png, std::string* caption,
          std::string* err) {
    std::vector<float> x;
    std::vector<Frame> frames;
    sc::PatchInfo info;
    Course c;
    const float every = 0.05f;
    if (!renderCourse(patchText, baseDir, args, every, {}, &x, &frames, &info, &c, err)) return false;
    const int W = 720, SH = 300, LH = 70, H = SH + LH + 4;
    const int N = 4096;
    const double lo = std::log(30.0), hi = std::log(16000.0);
    std::vector<unsigned char> img((size_t)W * H * 3, 0);
    auto put = [&](int px, int py, int r, int g, int b) {
        if (px < 0 || py < 0 || px >= W || py >= H) return;
        unsigned char* p = &img[((size_t)py * W + px) * 3];
        p[0] = (unsigned char)r; p[1] = (unsigned char)g; p[2] = (unsigned char)b;
    };
    // the spectrogram: a column per slice of time, log frequency up, dB as colour (black, blue, red, yellow, white)
    std::vector<float> col(SH);
    float topDb = -1e9f;
    std::vector<std::vector<float>> cols(W);
    for (int px = 0; px < W; ++px) {
        size_t at = (size_t)((double)px / W * (x.size() - N));
        auto p = spectrum(x, at, N);
        cols[px].resize(SH);
        for (int py = 0; py < SH; ++py) {
            double f0 = std::exp(lo + (hi - lo) * (SH - 1 - py) / SH), f1 = std::exp(lo + (hi - lo) * (SH - py) / SH);
            int b0 = std::max(1, (int)(f0 * N / SR)), b1 = std::max(b0 + 1, (int)(f1 * N / SR));
            double e = 0;
            for (int b = b0; b < b1 && b < N / 2; ++b) e = std::max(e, (double)p[b]);
            cols[px][py] = db(e);
            topDb = std::max(topDb, cols[px][py]);
        }
    }
    for (int px = 0; px < W; ++px)
        for (int py = 0; py < SH; ++py) {
            float v = std::clamp((cols[px][py] - (topDb - 70.f)) / 70.f, 0.f, 1.f);
            int r = (int)(255 * std::clamp(v * 2.f - 0.4f, 0.f, 1.f)), g = (int)(255 * std::clamp(v * 2.f - 1.f, 0.f, 1.f)),
                b = (int)(255 * std::clamp(v < 0.5f ? v * 2.f : 2.f - v * 2.f, 0.f, 1.f) * 0.8f + 255 * std::clamp(v * 3.f - 2.f, 0.f, 1.f) * 0.2f);
            put(px, py, r, g, b);
        }
    // grid: 100 Hz, 1 kHz, 10 kHz; every 10 s
    for (double f : {100.0, 1000.0, 10000.0}) {
        int py = SH - 1 - (int)((std::log(f) - lo) / (hi - lo) * SH);
        for (int px = 0; px < W; px += 3) put(px, py, 90, 90, 90);
    }
    const float len = c.drive ? 52.f : c.secs;
    for (float t = 10; t < len; t += 10) {
        int px = (int)(t / len * W);
        for (int py = 0; py < H; py += 3) put(px, py, 90, 90, 90);
    }
    // the revs (white) over the spectrogram, idle at the bottom, redline at the top
    int prev = -1;
    for (int px = 0; px < W; ++px) {
        float t = (float)px / W * len;
        size_t fi = std::min(frames.size() - 1, (size_t)(t / every));
        float k = (frames[fi].rpm - info.idle) / std::max(1.f, info.redline - info.idle);
        int py = SH - 1 - (int)(std::clamp(k, 0.f, 1.f) * (SH - 1));
        for (int y = std::min(py, prev < 0 ? py : prev); y <= std::max(py, prev < 0 ? py : prev); ++y) put(px, y, 255, 255, 255);
        prev = py;
    }
    // the level (green) underneath, -60..0 dBFS
    for (int py = SH; py < SH + 4; ++py) for (int px = 0; px < W; ++px) put(px, py, 40, 40, 40);
    for (int px = 0; px < W; ++px) {
        size_t a = (size_t)((double)px / W * x.size()), b = (size_t)((double)(px + 1) / W * x.size());
        double ms = 0;
        for (size_t i = a; i < b; ++i) ms += (double)x[i] * x[i];
        float lvl = std::clamp((db(ms / std::max<size_t>(1, b - a)) + 60.f) / 60.f, 0.f, 1.f);
        for (int py = 0; py < (int)(lvl * LH); ++py) put(px, H - 1 - py, 60, 200, 90);
    }
    *png = encodePng(img, W, H);
    *caption = (c.drive ? std::string("A spectrogram of the standard drive (52 s: idle, pull away, cruise, kickdown, lift off, brake, launch)")
                        : fmt("A spectrogram of a sweep from %.0f to %.0f rpm at load %.2f over %.0f s", c.fromRpm, c.toRpm, c.load, c.secs)) +
               ". Time runs left to right (dotted lines every 10 s). The top part: frequency up a log scale from 30 Hz (bottom) to "
               "16 kHz (top), dotted lines at 100 Hz, 1 kHz and 10 kHz; colour is level (black quiet, blue, red, yellow loudest, a 70 dB range). "
               "The white line: the revs, idle at the bottom to the redline at the top. The green strip at the bottom: the level, -60 "
               "to 0 dBFS.";
    return true;
}

}  // namespace listen
