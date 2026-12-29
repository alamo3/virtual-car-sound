// Renders a sound over the standard test drive (or the in-app test drive) to a 16-bit WAV and
// reports its levels and how much faster than real time it ran.
//
//   sc_render <v8|hypercar|turbofan|warp|patch.json> out.wav [effects_dir] [--testdrive] [--realism|--calibrate] [--eq bass,mids,treble] [--knob name=value ...]
//             [--hold rpm:1500,2500 | --hold kmh:20,60] [--pedal 0..1]   steady instead of a drive: 2 s of each, after 1 s to settle
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "drive.h"
#include "engine.h"

using namespace sc;

static void writeWav(const char* path, const std::vector<float>& x, int sr) {
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto u16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    f.write("RIFF", 4); u32(36 + x.size() * 2); f.write("WAVEfmt ", 8);
    u32(16); u16(1); u16(2); u32(sr); u32(sr * 4); u16(4); u16(16);
    f.write("data", 4); u32(x.size() * 2);
    for (float s : x) { int16_t v = (int16_t)std::lround(std::fmax(-1.f, std::fmin(1.f, s)) * 32767); f.write((const char*)&v, 2); }
}

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: %s <v8|hypercar|turbofan|warp|patch.json> out.wav [effects_dir] [--testdrive] [--realism|--calibrate] [--eq bass,mids,treble] [--knob name=value ...]\n", argv[0]); return 2; }
    std::string name = argv[1];
    bool isPatch = name.size() > 5 && name.compare(name.size() - 5, 5, ".json") == 0;
    Sound s = name == "hypercar" ? Sound::HYPERCAR : name == "turbofan" ? Sound::TURBOFAN : name == "warp" ? Sound::WARP : Sound::V8;
    std::string fx = argc > 3 && argv[3][0] != '-' ? argv[3] : "";
    float eq[3] = {};
    bool testDrive = false, realism = false, calibrate = false;
    std::vector<std::pair<std::string, float>> knobs;
    std::vector<float> holds;
    bool holdSpeed = false;
    float holdPedal = 0.6f;
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--testdrive") == 0) testDrive = true;
        else if (std::strcmp(argv[i], "--realism") == 0) realism = true;
        else if (std::strcmp(argv[i], "--calibrate") == 0) calibrate = true;
        else if (std::strcmp(argv[i], "--eq") == 0 && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%f,%f,%f", &eq[0], &eq[1], &eq[2]) != 3) { std::fprintf(stderr, "--eq bass,mids,treble (dB)\n"); return 2; }
        }
        else if (std::strcmp(argv[i], "--pedal") == 0 && i + 1 < argc) holdPedal = std::stof(argv[++i]);
        else if (std::strcmp(argv[i], "--hold") == 0 && i + 1 < argc) {
            std::string v = argv[++i];
            holdSpeed = v.rfind("kmh:", 0) == 0;
            if (!holdSpeed && v.rfind("rpm:", 0) != 0) { std::fprintf(stderr, "--hold rpm:1500,2500 or kmh:20,60\n"); return 2; }
            for (size_t at = 3; at != std::string::npos; at = v.find(',', at + 1)) holds.push_back(std::stof(v.substr(at + 1)));
        }
        else if (std::strcmp(argv[i], "--knob") == 0 && i + 1 < argc) {
            std::string kv = argv[++i];
            size_t eq = kv.find('=');
            if (eq == std::string::npos) { std::fprintf(stderr, "--knob name=value\n"); return 2; }
            knobs.emplace_back(kv.substr(0, eq), std::stof(kv.substr(eq + 1)));
        }
    }
    const int sr = 48000, frames = 256;
    Engine e(sr, fx);
    if (realism || calibrate) {
        DriveMix mix;
        if (calibrate) mix.level = 0;
        e.setDriveMix(mix);
    }
    if (isPatch) {
        std::string err;
        if (!e.loadPatch(name, &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
        for (auto& k : knobs) if (!e.patch()->setKnob(k.first, k.second)) { std::fprintf(stderr, "no knob '%s'\n", k.first.c_str()); return 1; }
    } else {
        e.setSound(s);
    }
    e.setEq(eq[0], eq[1], eq[2]);
    if (testDrive) e.startTestDrive();
    DriveSim sim;
    const float dt = (float)frames / sr, seconds = !holds.empty() ? 3.f * holds.size() : testDrive ? 30.f : 52.f;
    if (!holds.empty()) { e.skipChime(); e.setCruiseSettle(false); }
    std::vector<float> out;
    std::vector<float> l(frames), r(frames);
    double cpu = 0;
    for (float t = 0; t < seconds; t += dt) {
        Inputs in = sim.step(t, dt);
        const size_t held = size_t(t / 3.f);
        if (!holds.empty()) {
            if (held >= holds.size()) break;
            in = Inputs{};
            in.hasPedal = true;
            in.pedal = holdPedal;
            if (holdSpeed) in.speedMs = holds[held] / 3.6f; else in.holdRpm = holds[held];
        }
        auto t0 = std::chrono::steady_clock::now();
        e.render(in, l.data(), r.data(), frames);
        cpu += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (!holds.empty() && t - 3.f * held < 1.f) continue;
        for (int i = 0; i < frames; ++i) { out.push_back(l[i]); out.push_back(r[i]); }
        if (testDrive && !e.testDriving() && t > 2) break;
    }
    writeWav(argv[2], out, sr);
    auto rms = [&](float a, float b) {
        size_t i0 = (size_t)(a * sr) * 2, i1 = std::min(out.size(), (size_t)(b * sr) * 2); double en = 0;
        for (size_t i = i0; i < i1; ++i) en += out[i] * out[i];
        return 10 * std::log10(en / std::max<size_t>(1, i1 - i0) + 1e-12);
    };
    float peak = 0;
    for (float v : out) peak = std::fmax(peak, std::fabs(v));
    std::printf("%s: peak %.2f | idle %.1f, cruise %.1f, hard pull %.1f dBFS | %.0fx real time\n", e.soundInfo().name, peak,
                rms(0.5f, 2.5f), rms(12, 16), rms(19, 24), (out.size() / 2.0 / sr) / cpu);
    return 0;
}
