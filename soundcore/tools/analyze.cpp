// What the `loops` node finds in a recording: its true revs, its engine cycles and their orders,
// and how close the oscillator resynthesis comes. With --ab, a WAV to hear them against each other.
//
//   sc_analyze <loop.wav> <rpm> [--cylinders N] [--orders N] [--ab out.wav] [--at rpm] [--formant f] [--exact]
//   sc_analyze <loop.wav> --clean amount out.wav       the loops node's "clean" on its own (made seamless, as played)
//
// --ab writes, 4 s each: the recording; resynthesised (orders); one average cycle (orders, steady 1);
// grains. --at plays the last three at other revs (the recording stays as it is).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "effects.h"
#include "loopset.h"
#include "patch.h"

using namespace sc;

static void writeWav(const char* path, const std::vector<float>& x, int sr) {
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto u16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    f.write("RIFF", 4); u32(36 + x.size() * 2); f.write("WAVEfmt ", 8);
    u32(16); u16(1); u16(1); u32(sr); u32(sr * 2); u16(2); u16(16);
    f.write("data", 4); u32(x.size() * 2);
    for (float s : x) { int16_t v = (int16_t)std::lround(std::fmax(-1.f, std::fmin(1.f, s)) * 32767); f.write((const char*)&v, 2); }
}

static float gFormant = 1.f;
static std::vector<float> play(const std::string& file, float rpm, float at, const char* mode, float steady, int cyl, int orders, float seconds) {
    char text[2048];
    std::snprintf(text, sizeof text,
                  R"({"nodes": [{"id": "x", "type": "loops", "mode": "%s", "steady": %g, "formant": %g, "cylinders": %d, "orders": %d, "life": 0,
                      "loops": [{"file": "%s", "rpm": %g}]}, {"id": "o", "type": "output", "in": "x"}], "highpass": 0})",
                  mode, steady, gFormant, cyl, orders, file.c_str(), rpm);
    std::string err;
    auto v = compilePatch(text, 48000, "", &err);
    if (!v) { std::fprintf(stderr, "%s\n", err.c_str()); return {}; }
    v->volume = 1.f;
    EngineState s;
    s.rpm = at;
    s.load = 1;
    std::vector<float> out, l(256), r(256);
    for (int i = 0; i < seconds * 48000 / 256; ++i) {
        v->set(s, 1, 0, 0);
        v->render(l.data(), r.data(), 256);
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: %s <loop.wav> <rpm> [--cylinders N] [--orders N] [--ab out.wav] [--at rpm]\n", argv[0]); return 2; }
    std::string file = std::filesystem::absolute(argv[1]).string();
    if (argc >= 5 && !std::strcmp(argv[2], "--clean")) {
        LoopOptions opt;
        opt.findRevs = false;
        opt.clean = std::stof(argv[3]);
        std::string err;
        auto a = analyseLoop(file, 1000, opt, &err);
        if (!a) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
        std::vector<float> x = a->data;
        if (a->rate != 48000) std::fprintf(stderr, "note: written at %d Hz as 48000\n", a->rate);
        writeWav(argv[4], x, 48000);
        std::printf("wrote %s: cleaned %.2f, %.1f s\n", argv[4], opt.clean, (double)x.size() / a->rate);
        return 0;
    }
    float rpm = std::stof(argv[2]), at = 0;
    int cyl = 2, orders = 512;
    bool exact = false;
    const char* ab = nullptr;
    for (int i = 3; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--exact")) { exact = true; continue; }   // the one without a value
        if (i + 1 >= argc) break;
        if (!std::strcmp(argv[i], "--cylinders")) cyl = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--orders")) orders = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--ab")) ab = argv[++i];
        else if (!std::strcmp(argv[i], "--at")) at = std::stof(argv[++i]);
        else if (!std::strcmp(argv[i], "--formant")) gFormant = std::stof(argv[++i]);
    }
    std::string err;
    LoopOptions opt;
    opt.cylinders = cyl;
    if (exact) opt.near = 0.015f;
    opt.maxOrders = orders;
    opt.measureError = true;
    auto a = analyseLoop(file, rpm, opt, &err);
    if (!a) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
    const double secs = (double)a->data.size() / a->rate;
    std::printf("%s\n  %.1f s at %d Hz; labelled %.0f rpm, measured %.0f rpm (%.1f %% off)\n", argv[1], secs, a->rate, a->labelRpm, a->rpm,
                100.0 * (a->rpm - a->labelRpm) / a->labelRpm);
    std::printf("  firing period %.2f ms (grains snap to it); engine cycle %.2f ms = %.2f Hz\n", 1000.0 * a->firing / a->rate,
                1000.0 * a->cycle / a->rate, a->cycleHz());
    std::printf("  %d cycles followed, %d orders each (up to %.0f Hz)\n", a->nCycles, a->K, a->K * a->cycleHz());
    std::printf("  resynthesis, cycle by cycle: %.1f dB from the recording (residual / total)\n", a->errorDb);

    // how much of it is steady (the same every cycle) and how much changes from cycle to cycle
    double steady = 0, total = 0, halfE = 0;
    std::vector<std::pair<double, int>> lv;
    for (int k = 0; k < a->K; ++k) {
        double p = 0;
        for (int c = 0; c < a->nCycles; ++c) p += std::norm(a->coef[(size_t)c * a->K + k]);
        p /= a->nCycles;
        total += p;
        steady += std::norm(a->mean[k]);
        if ((k & 1) == 0) halfE += p;
        lv.push_back({p, k + 1});
    }
    std::printf("  steady part (one average cycle): %.1f dB of it; the rest changes cycle to cycle\n", 10 * std::log10(steady / total));
    std::printf("  half orders: %.1f dB of it\n", 10 * std::log10(halfE / total + 1e-20));
    std::sort(lv.rbegin(), lv.rend());
    std::printf("  strongest orders (of the crank; .5 = half orders):\n");
    for (int i = 0; i < std::min(12, (int)lv.size()); ++i)
        std::printf("    %5.1f  %6.0f Hz  %6.1f dB\n", lv[i].second / 2.0, lv[i].second * a->cycleHz(), 10 * std::log10(lv[i].first / lv[0].first));

    if (ab) {
        if (at <= 0) at = a->rpm;
        std::vector<float> x, l, r;
        int rate = 48000;
        readWavStereo(file, l, r, &rate);
        const float seg = 4.f;
        for (size_t i = 0; i < (size_t)(seg * 48000); ++i) {   // the recording, resampled to 48 kHz
            double p = i * (double)rate / 48000;
            size_t j = (size_t)p;
            if (j + 1 >= l.size()) break;
            float f = (float)(p - j);
            x.push_back(0.5f * ((l[j] + r[j]) * (1 - f) + (l[j + 1] + r[j + 1]) * f));
        }
        x.resize((size_t)(seg * 48000), 0.f);
        for (auto [mode, st] : {std::pair<const char*, float>{"orders", 0.f}, {"orders", 1.f}, {"grains", 0.f}}) {
            auto y = play(file, rpm, at, mode, st, cyl, orders, seg);
            for (size_t i = 0; i < 2400 && i < y.size(); ++i) y[i] *= i / 2400.f;
            x.insert(x.end(), y.begin(), y.end());
        }
        writeWav(ab, x, 48000);
        std::printf("  wrote %s: recording | orders | one average cycle | grains (4 s each, at %.0f rpm)\n", ab, at);
    }
    return 0;
}
