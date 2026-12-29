// Checks for the native sound core (the same behaviour Open Blue's DctTest / LayeredVoiceTest /
// TestDriveTest check on the Kotlin): the gearbox's shifting, limiter and idle; every sound plays
// cleanly, within the limiter's ceiling, louder pulling than cruising, comfortably in real time.
//
//   sc_tests [effects_dir]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../tools/drive.h"
#include "../tools/announcements.h"
#include "engine.h"
#include "json.h"
#include "loopset.h"
#include "patch.h"
#include "speedtracker.h"

using namespace sc;

static int failures = 0;
static std::string syntheticLoop(float rpm, const char* name);   // a made-up engine recording (below)
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); failures++; } } while (0)

static void gearboxGentleNeverHuntsOverAnyRevRange() {
    const float ranges[][2] = {{900, 6900}, {900, 7000}, {1000, 7000}, {2200, 7000}, {1000, 7500}, {900, 8500}, {1000, 9000}};
    for (auto& rr : ranges) for (float p : {0.15f, 0.25f, 0.4f, 0.6f}) {
        Dct box(rr[0], rr[1]);
        float v = 0, dt = 0.04f;
        std::vector<int> seq;
        for (float t = 0; t < 20; t += dt) {
            float push = std::pow(p, 0.8f) * std::fmin(3.9f, 160000.f / 2100.f / std::fmax(v, 1.f));
            v = std::fmax(0.f, v + (push - 0.15f - 0.0004f * v * v) * dt);
            int g = box.step(dt, v * 3.6f, p).gear;
            if (seq.empty() || seq.back() != g) seq.push_back(g);
        }
        bool monotone = true;
        for (size_t i = 1; i < seq.size(); ++i) monotone &= seq[i] > seq[i - 1];
        CHECK(monotone, "%.0f-%.0f rpm at %.0f %% pedal hunts", rr[0], rr[1], p * 100);
    }
}

static void gearboxFlooredBouncesOffTheLimiter() {
    Dct box(900, 7000);
    float v = 0, dt = 0.04f;
    int ups = 0, lastShifts = 0, cutsBeforeUp = 0, cuts = 0;
    bool wasCut = false;
    for (float t = 0; t < 14; t += dt) {
        float p = t < 1 ? 0.f : 1.f;
        float push = std::pow(p, 0.8f) * std::fmin(3.9f, 160000.f / 2100.f / std::fmax(v, 1.f));
        v = std::fmax(0.f, v + (push - 0.15f - 0.0004f * v * v) * dt);
        EngineState s = box.step(dt, v * 3.6f, p);
        if (s.cut && !wasCut) cuts++;
        wasCut = s.cut;
        if (s.shifts != lastShifts) { ups++; cutsBeforeUp += cuts; cuts = 0; lastShifts = s.shifts; }
    }
    CHECK(ups >= 2, "floored: only %d upshifts", ups);
    CHECK(cutsBeforeUp >= 3 * ups, "floored: %d limiter cuts over %d upshifts", cutsBeforeUp, ups);
}

static void gearboxColdIdleSettles() {
    Dct box(900, 7000);
    EngineState s;
    for (int i = 0; i < 50; ++i) s = box.step(0.04f, 0, 0);
    CHECK(s.rpm > 1100 && s.rpm < 1300, "cold idle %.0f", s.rpm);
    for (int i = 0; i < 2500; ++i) s = box.step(0.04f, 0, 0);
    CHECK(s.rpm > 860 && s.rpm < 950, "warm idle %.0f", s.rpm);
}

static void testDriveReaches100AndStops() {
    TestDrive d;
    float t = 0, top = 0, left = 0, right = 0;
    while (d.step(256.f / 48000)) { t += 256.f / 48000; top = std::fmax(top, d.kmh()); left = std::fmax(left, d.yawRate * d.speed); right = std::fmin(right, d.yawRate * d.speed); }
    CHECK(top >= 100 && top < 106, "test drive top %.0f km/h", top);
    CHECK(t > 15 && t < 40, "test drive %.1f s", t);
    CHECK(d.speed == 0.f, "test drive ends moving");
    CHECK(left > 1.5f && right < -3.f, "test drive corners %.1f / %.1f", left, right);
}

// renders the standard drive: the stereo samples, and how much faster than real time
static std::vector<float> renderDrive(Engine& e, double* realtime = nullptr) {
    DriveSim sim;
    const int frames = 256;
    float dt = frames / 48000.f;
    std::vector<float> l(frames), r(frames), all;
    double cpu = 0;
    for (float t = 0; t < 52; t += dt) {
        Inputs in = sim.step(t, dt);
        auto t0 = std::chrono::steady_clock::now();
        e.render(in, l.data(), r.data(), frames);
        cpu += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        for (int i = 0; i < frames; ++i) { all.push_back(l[i]); all.push_back(r[i]); }
    }
    if (realtime) *realtime = 52.0 / cpu;
    return all;
}

static double rmsDb(const std::vector<float>& all, float a, float b) {
    double en = 0; size_t i0 = (size_t)(a * 48000) * 2, i1 = std::min(all.size(), (size_t)(b * 48000) * 2);
    for (size_t i = i0; i < i1; ++i) en += all[i] * all[i];
    return 10 * std::log10(en / std::max<size_t>(1, i1 - i0) + 1e-12);
}

static void playsCleanly(Engine& e) {
    const char* name = e.soundInfo().name;
    double realtime;
    std::vector<float> all = renderDrive(e, &realtime);
    bool finite = true;
    float peak = 0;
    for (float v : all) { finite &= std::isfinite(v); peak = std::fmax(peak, std::fabs(v)); }
    double cruise = rmsDb(all, 12, 16), pull = rmsDb(all, 19, 24);
    std::printf("%-20s peak %.2f, cruise %.1f, hard pull %.1f dBFS, %.0fx real time\n", name, peak, cruise, pull, realtime);
    CHECK(finite, "%s: not finite", name);
    CHECK(peak > 0.05f && peak <= 0.891f, "%s: peak %.3f", name, peak);
    // (a sound made silent at speed -- a pedestrian warning, event sounds -- has no pull to be louder)
    CHECK(pull > cruise + 2 || (cruise < -90 && pull < -90), "%s: pull %.1f vs cruise %.1f", name, pull, cruise);
    // the player needs 1x; 4x leaves room for the rest of the Pi (a Pi 3B+ runs these ~6-15x)
    CHECK(realtime > 4, "%s: only %.1fx real time", name, realtime);
}

static void everySoundPlaysCleanly(const std::string& fx) {
    for (int k = 0; k < 4; ++k) {
        Engine e(48000, fx);
        e.setSound((Sound)k);
        playsCleanly(e);
    }
}

// every patch in patches/ (and the studio's templates, in patches/templates/) compiles and plays as
// cleanly as the built-in sounds
static void everyPatchPlaysCleanly(const std::string& fx) {
    int n = 0;
    std::vector<std::filesystem::path> files;
    for (const char* dir : {"", "/templates"})
        for (auto& f : std::filesystem::directory_iterator(std::string(SC_PATCH_DIR) + dir)) files.push_back(f.path());
    for (auto& path : files) {
        if (path.extension() != ".json") continue;
        Engine e(48000, fx);
        std::string err;
        bool ok = e.loadPatch(path.string(), &err);
        if (!ok && err.find("can't read") != std::string::npos && (err.find("sounds/extracted") != std::string::npos || err.find("sounds/elevenlabs") != std::string::npos)) {
            std::printf("skipped %s: its recordings aren't here (%s)\n", path.filename().c_str(), err.c_str());
            continue;
        }
        CHECK(ok, "%s", err.c_str());
        if (ok) { playsCleanly(e); n++; }
    }
    CHECK(n > 0, "no patches in %s", SC_PATCH_DIR);
}

// the Hypercar patch is the Hypercar voice, said as data: within a dB of it, moment by moment
static void hypercarPatchMatchesTheVoice() {
    Engine native(48000), patch(48000);
    native.setSound(Sound::HYPERCAR); native.skipChime();
    std::string err;
    bool ok = patch.loadPatch(std::string(SC_PATCH_DIR) + "/hypercar.json", &err);
    CHECK(ok, "%s", err.c_str());
    if (!ok) return;
    patch.skipChime();
    std::vector<float> a = renderDrive(native), b = renderDrive(patch);
    double worst = 0;
    for (float t = 0.5f; t < 51.5f; t += 0.5f) worst = std::fmax(worst, std::fabs(rmsDb(a, t, t + 0.5f) - rmsDb(b, t, t + 0.5f)));
    CHECK(worst < 1.0, "hypercar patch strays %.2f dB from the voice", worst);
}

// a patch that doesn't compile says where and why
static void patchErrorsSayWhy() {
    auto err = [](const std::string& text) {
        std::string e;
        auto v = compilePatch(text, 48000, "", &e);
        return v ? std::string("(compiled)") : e;
    };
    auto has = [](const std::string& e, const char* what) { return e.find(what) != std::string::npos; };
    const std::string ok = R"({"nodes": [{"id": "o", "type": "osc", "freq": "rpmHz"}, {"id": "out", "type": "output", "in": "o"}]})";
    CHECK(err(ok) == "(compiled)", "minimal patch: %s", err(ok).c_str());
    std::string e = err(R"({"nodes": [{"id": "o", "type": "osc", "frq": 100}, {"id": "out", "type": "output", "in": "o"}]})");
    CHECK(has(e, "node 'o'") && has(e, "'frq'"), "typo'd field: %s", e.c_str());
    e = err(R"({"nodes": [{"id": "o", "type": "osc", "freq": "rmp"}, {"id": "out", "type": "output", "in": "o"}]})");
    CHECK(has(e, "unknown source 'rmp'"), "typo'd source: %s", e.c_str());
    e = err(R"({"nodes": [{"id": "a", "type": "filter", "in": "b"}, {"id": "b", "type": "filter", "in": "a"}, {"id": "out", "type": "output", "in": "a"}]})");
    CHECK(has(e, "feeds back"), "loop: %s", e.c_str());
    e = err(R"({"nodes": [{"id": "o", "type": "osc"}]})");
    CHECK(has(e, "no output"), "no output: %s", e.c_str());
    e = err(R"({"nodes": [{"id": "out", "type": "output", "in": "nope"}]})");
    CHECK(has(e, "no node 'nope'"), "missing input: %s", e.c_str());
    e = err(R"({"nodes": [{"id": "o", "type": "osc"}, {"id": "out", "type": "output", "in": "o"},)");
    CHECK(has(e, "line 1"), "bad JSON: %s", e.c_str());
}

// the catalogue the studio builds its editors from says what the compiler takes: every field of
// every type compiles at its listed default, and the writer's JSON reads back the same
static void patchCatalogueMatchesTheCompiler() {
    auto fieldJson = [](const PatchField& f) -> std::string {
        char b[64];
        switch (f.kind) {
            case PatchField::CHOICE: { std::string c = f.choices; return "\"" + c.substr(0, c.find('|')) + "\""; }
            case PatchField::FLAG: return f.def != 0 ? "true" : "false";
            case PatchField::NUMBERS: return std::string("[") + f.choices + "]";
            case PatchField::EVENTS: return "\"shift\"";
            case PatchField::TEXT: return "\"x\"";
            case PatchField::LOOPS: return "[{\"file\": \"" + syntheticLoop(3000, "sc_test_loop_3000.wav") + "\", \"rpm\": 3000}]";
            default:
                if (f.kind == PatchField::EXPR && f.choices) return std::string("\"") + f.choices + "\"";
                std::snprintf(b, sizeof b, "%g", f.def); return b;
        }
    };
    auto withAll = [&](const PatchType& t) {
        std::string o = std::string("{\"id\": \"x\", \"type\": \"") + t.type + "\"";
        for (auto& f : t.fields) o += std::string(", \"") + f.name + "\": " + fieldJson(f);
        return o + "}";
    };
    for (auto& t : patchNodeTypes()) {
        if (std::string(t.type) == "sample" || std::string(t.type) == "sweep") continue;    // need real files (sweep: below)
        std::string text = "{\"nodes\": [" + withAll(t) + (t.hasOutput ? ", {\"id\": \"out\", \"type\": \"output\", \"in\": \"x\"}" : "") + "]}";
        std::string e;
        CHECK(compilePatch(text, 48000, "", &e) != nullptr, "node type %s at its defaults: %s", t.type, e.c_str());
        json::Value v;
        CHECK(json::parse(text, v) && json::write(v) == json::write([&] { json::Value w; json::parse(json::write(v), w); return w; }()),
              "%s: JSON doesn't round-trip", t.type);
    }
    for (auto& t : patchControlTypes()) {
        std::string text = "{\"controls\": [" + withAll(t) + "], \"nodes\": [{\"id\": \"o\", \"type\": \"osc\", \"gain\": \"x\"}, {\"id\": \"out\", \"type\": \"output\", \"in\": \"o\"}]}";
        std::string e;
        CHECK(compilePatch(text, 48000, "", &e) != nullptr, "control type %s at its defaults: %s", t.type, e.c_str());
    }
    std::string e;
    auto v = compilePatch(R"({"nodes": [{"id": "o", "type": "osc", "freq": 300, "gain": "load"}, {"id": "out", "type": "output", "in": "o"}]})", 48000, "", &e);
    CHECK(v && v->setConstant("node:o.freq", 400) && v->setConstant("node:o.detune", 5) && !v->setConstant("node:o.gain", 1),
          "setConstant: plain numbers (and defaults) only");
}

// knobs turn live; an envelope fires on the gearbox's shifts
static void patchKnobsAndEvents() {
    const std::string text = R"({
      "knobs": {"level": {"value": 0, "min": 0, "max": 1}},
      "controls": [{"id": "kick", "type": "env", "on": "shift", "attack": 0, "decay": 0.2}],
      "nodes": [{"id": "o", "type": "osc", "freq": 200}, {"id": "out", "type": "output", "in": "o", "gain": "level"}]})";
    std::string err;
    std::unique_ptr<PatchVoice> v = compilePatch(text, 48000, "", &err);
    CHECK(v != nullptr, "%s", err.c_str());
    if (!v) return;
    std::vector<float> l(256), r(256);
    EngineState s;
    s.rpm = 2000;
    auto loud = [&]() { v->set(s, 0, 0, 0); v->render(l.data(), r.data(), 256); v->render(l.data(), r.data(), 256);
        float p = 0; for (float x : l) p = std::fmax(p, std::fabs(x)); return p; };
    CHECK(loud() < 1e-6f, "knob at 0 still sounds");
    CHECK(v->setKnob("level", 2.f) && !v->setKnob("nope", 1.f), "knobs by name");
    CHECK(loud() > 0.3f, "knob turned up: silent");
    CHECK(v->probe("level") == 1.f, "knob not held to its range: %.2f", v->probe("level"));
    CHECK(v->probe("kick") == 0.f, "envelope fired before a shift");
    s.shifts = 1;
    loud();
    CHECK(v->probe("kick") > 0.6f && v->probe("kick") < 1.f, "envelope didn't fire on the shift: %.2f", v->probe("kick"));
}

// hosts resend their settings: the same sound again must not reset its gearbox
static void sameSoundAgainKeepsTheGearbox() {
    Engine e(48000);
    e.setSound(Sound::HYPERCAR);
    std::vector<float> l(256), r(256);
    Inputs in;
    in.pedal = 0.3f;
    for (int b = 0; b < 2000; ++b) { in.speedMs = std::fmin(20.f, b * 0.02f); e.render(in, l.data(), r.data(), 256); }
    int gear = e.readout().gear;
    e.setSound(Sound::HYPERCAR);
    e.render(in, l.data(), r.data(), 256);
    CHECK(gear > 1 && e.readout().gear == gear, "same sound reset the gearbox (%d -> %d)", gear, e.readout().gear);
}

// the tires: silent driving straight, at a parking-lot crawl and in an ordinary bend; scrub and
// then a squeal as the cornering force nears the limit at speed, loudest on the outside of the turn
static void tiresSquealOnlyHardAndFast() {
    auto measure = [](float kmh, float lateral, double& outL, double& outR) {
        Tires t(48000);
        std::vector<float> l(256), r(256);
        double el = 0, er = 0;
        for (int b = 0; b < 400; ++b) {
            std::fill(l.begin(), l.end(), 0.f); std::fill(r.begin(), r.end(), 0.f);
            t.render(l.data(), r.data(), 256, lateral, kmh / 3.6f, 0.8f);
            if (b >= 200) for (int i = 0; i < 256; ++i) { el += l[i] * l[i]; er += r[i] * r[i]; }
        }
        outL = 10 * std::log10(el / (200 * 256) + 1e-12); outR = 10 * std::log10(er / (200 * 256) + 1e-12);
        return t.squeal();
    };
    double l, r;
    measure(80, 0, l, r);          CHECK(l < -100 && r < -100, "tires straight: %.0f dB", l);
    measure(10, 7, l, r);          CHECK(l < -100, "tires at a crawl: %.0f dB", l);
    measure(60, 2.5f, l, r);       CHECK(l < -100, "tires in an ordinary bend (0.25 g): %.0f dB", l);
    float sq = measure(60, 3.9f, l, r);
    std::printf("tires 0.4 g at 60: squeal %.2f, %.1f / %.1f dB\n", sq, l, r);
    sq = measure(80, 7.f, l, r);
    std::printf("tires 0.7 g at 80 left: squeal %.2f, %.1f / %.1f dB\n", sq, l, r);
    CHECK(sq > 0.9f, "tires at 0.7 g: squeal only %.2f", sq);
    CHECK(r > l + 3, "cornering left, the outside (right) tires should be louder: %.1f / %.1f", l, r);
    CHECK(r > -16 && r < -8, "tire squeal level %.1f dB", r);
}

// the speed tracker: whole-km/h readings 30 a second in, a smooth speed out (as SpeedTrackerTest.kt)
static void speedTrackerIsSmooth() {
    auto truth = [](float t) { if (t < 1) return 0.f; float v = 3.6f * 3.f * 6.f * (1.f - std::exp(-(t - 1.f) / 6.f));
                               if (t > 10) v -= 3.6f * 1.5f * (t - 10.f); return std::max(0.f, v); };
    SpeedTracker tr;
    float blk = 256.f / 48000, t = 0, next = 0, prev = 0, prevTrue = 0, worst = 0, err = 0, last = -1; int n = 0;
    while (t < 28) {
        if (t >= next) { tr.reading(std::round(truth(t)), t); next += 0.035f; }
        float s = tr.next(t, blk), tv = truth(t);
        if (t > 2 && t < 13) { worst = std::max(worst, std::fabs((s - prev) - (tv - prevTrue))); err += s - tv; n++; }
        prev = s; prevTrue = tv; last = s; t += blk;
    }
    std::printf("speed tracker: worst step %.3f km/h, mean error %+.2f km/h\n", worst, err / n);
    CHECK(worst < 0.06f, "speed tracker steps %.3f km/h", worst);
    CHECK(std::fabs(err / n) < 0.4f, "speed tracker error %.2f", err / n);
    CHECK(last == 0.f, "speed tracker doesn't stop at zero (%.2f)", last);
}

// lifting off and slowing down from a settled cruise never gets louder than the cruise was -- the
// settle holds, and regen tones stay under it -- on every sound the Pi lists, with its drive mix;
// a press while slowing brings the sound back
static void slowingDownIsNeverLouder() {
    struct Case { const char* name; Sound s; const char* patch; };
    const Case cases[] = {{"V8", Sound::V8, nullptr}, {"Hypercar", Sound::HYPERCAR, nullptr}, {"Turbofan", Sound::TURBOFAN, nullptr},
                          {"Warp bubble", Sound::WARP, nullptr}, {"", Sound::PATCH, "flux"}, {"", Sound::PATCH, "aurora"},
                          {"", Sound::PATCH, "vortex"}, {"", Sound::PATCH, "solstice"}, {"", Sound::PATCH, "ion"}, {"", Sound::PATCH, "jetsons"}};
    for (const Case& c : cases) {
        Engine e(48000);
        e.skipChime(); e.setDriveMix(DriveMix{});
        std::string err;
        if (c.patch) { bool ok = e.loadPatch(std::string(SC_PATCH_DIR) + "/" + c.patch + ".json", &err); CHECK(ok, "%s", err.c_str()); if (!ok) continue; }
        else e.setSound(c.s);
        std::vector<float> l(256), r(256);
        float v = 80 / 3.6f, pedal = 0.15f;
        const float dt = 256.f / 48000;
        double en[4] = {}; int n[4] = {};                   // cruise, slowing, just before the press, after it
        for (float t = 0; t < 26; t += dt) {                // 14 s cruise, 9 s lift, then a press
            float want = t < 14 ? 0.15f : t < 23 ? 0.f : 0.6f;
            pedal += std::clamp(want - pedal, -0.8f * dt, 4.f * dt);
            float a = t < 14 ? 0.f : t < 23 ? -1.7f * std::min(1.f, (t - 14) / 0.5f) : 2.f;
            v = std::max(0.f, v + a * dt);
            Inputs in; in.hasPedal = true; in.pedal = pedal; in.speedMs = v; in.accel = a; in.motorRpm = (int)(v * 3.6f * 77.5f);
            in.batteryAmps = t < 14 ? 25.f : t < 23 ? -60.f : 150.f; in.batteryAge = 0.05f;
            e.render(in, l.data(), r.data(), 256);
            int k = t > 11 && t < 14 ? 0 : t > 14.5f && t < 23 ? 1 : t > 23.5f ? 3 : -1;
            auto add = [&](int i) { for (float x : l) en[i] += x * x; for (float x : r) en[i] += x * x; n[i] += 512; };
            if (k >= 0) add(k);
            if (t > 21 && t < 23) add(2);
        }
        double db[4]; for (int i = 0; i < 4; ++i) db[i] = 10 * std::log10(en[i] / n[i] + 1e-7);   // floor -70 dB
        std::printf("slowing down %-12s cruise %.1f, slowing %+.1f dB, a press after it %+.1f dB\n", e.soundInfo().name, db[0], db[1] - db[0], db[3] - db[2]);
        CHECK(db[1] < db[0] + 0.5, "%s: %.1f dB louder slowing down than cruising", e.soundInfo().name, db[1] - db[0]);
        CHECK(db[3] > db[2] + 3, "%s: a press only brings it up %.1f dB", e.soundInfo().name, db[3] - db[2]);
    }
}

// cruise settle: a steady cruise eases the engine down ~6 dB; a press brings it straight back
static void cruiseSettles() {
    auto run = [](bool on, std::vector<float>& level) {
        Engine e(48000); e.setSound(Sound::V8); e.skipChime(); e.setCruiseSettle(on);
        std::vector<float> l(256), r(256);
        float v = 25.f;                                     // 90 km/h
        for (int b = 0; b < 3300; ++b) {                    // 16 s cruise, then a press at 16 s
            Inputs in; float t = b * 256.f / 48000;
            in.pedal = t < 16.f ? 0.25f : 0.6f; in.speedMs = v; in.accel = t < 16.f ? 0.f : 1.5f;
            e.render(in, l.data(), r.data(), 256);
            double en = 0; for (int i = 0; i < 256; ++i) en += l[i] * l[i] + r[i] * r[i];
            level.push_back((float)(10 * std::log10(en / 512 + 1e-12)));
        }
        return e.readout().settled;
    };
    std::vector<float> on, off;
    run(true, on); run(false, off);
    auto avg = [](const std::vector<float>& x, float a, float b) { double s = 0; int n = 0;
        for (size_t i = (size_t)(a * 187.5f); i < (size_t)(b * 187.5f) && i < x.size(); ++i) { s += x[i]; n++; } return s / n; };
    double settled = avg(on, 12, 16) - avg(off, 12, 16), early = avg(on, 1, 3) - avg(off, 1, 3), back = avg(on, 16.4f, 16.8f) - avg(off, 16.4f, 16.8f);
    std::printf("cruise settle: %+.1f dB at a steady cruise, %+.1f dB in the first seconds, %+.1f dB 0.4 s after a press\n", settled, early, back);
    CHECK(settled < -6.5 && settled > -9.5, "cruise settle %.1f dB", settled);
    CHECK(std::fabs(early) < 0.5, "settled too early (%.1f dB)", early);
    CHECK(back > -1.0, "not back after a press (%.1f dB)", back);
}

// idle settle: stopped off the pedal, the engine eases ~9 dB down; touching the pedal brings it back
static void idleSettles() {
    auto run = [](bool on, std::vector<float>& level) {
        Engine e(48000); e.setSound(Sound::HYPERCAR); e.skipChime(); e.setCruiseSettle(on);
        std::vector<float> l(256), r(256);
        for (int b = 0; b < 2500; ++b) {                    // 12 s stopped, then the pedal at 12 s
            Inputs in; float t = b * 256.f / 48000;
            in.pedal = t < 12.f ? 0.f : 0.3f; in.speedMs = 0.f;
            e.render(in, l.data(), r.data(), 256);
            double en = 0; for (int i = 0; i < 256; ++i) en += l[i] * l[i] + r[i] * r[i];
            level.push_back((float)(10 * std::log10(en / 512 + 1e-12)));
        }
    };
    std::vector<float> on, off;
    run(true, on); run(false, off);
    auto avg = [](const std::vector<float>& x, float a, float b) { double s = 0; int n = 0;
        for (size_t i = (size_t)(a * 187.5f); i < (size_t)(b * 187.5f) && i < x.size(); ++i) { s += x[i]; n++; } return s / n; };
    double settled = avg(on, 9, 12) - avg(off, 9, 12), early = avg(on, 0.5f, 2.5f) - avg(off, 0.5f, 2.5f), back = avg(on, 12.3f, 12.6f) - avg(off, 12.3f, 12.6f);
    std::printf("idle settle: %+.1f dB stopped, %+.1f dB in the first seconds, %+.1f dB 0.3 s after the pedal\n", settled, early, back);
    CHECK(settled < -7.5 && settled > -10.5, "idle settle %.1f dB", settled);
    CHECK(std::fabs(early) < 0.5, "idle settled too early (%.1f dB)", early);
    CHECK(back > -1.0, "not back after the pedal (%.1f dB)", back);
}

// --- loop sets ---------------------------------------------------------------------------------

// a made-up engine recording: an engine cycle (two turns) at `rpm` drifting 0.3 %, its 2nd crank
// order strong, the 4th and the 1.5th weaker, each cycle a little louder or softer than the last
static std::string syntheticLoop(float rpm, const char* name) {
    const int rate = 44100;
    const double secs = 5;
    std::string path = (std::filesystem::temp_directory_path() / name).string();
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto u16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    size_t n = (size_t)(secs * rate);
    f.write("RIFF", 4); u32(36 + n * 2); f.write("WAVEfmt ", 8);
    u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
    f.write("data", 4); u32(n * 2);
    double ph = 0, amp = 1;
    uint32_t seed = 12345;
    for (size_t i = 0; i < n; ++i) {
        double t = (double)i / rate;
        double fc = rpm / 120.0 * (1 + 0.003 * std::sin(2 * M_PI * 0.4 * t));   // cycles a second
        double before = ph;
        ph += fc / rate;
        if (std::floor(ph) != std::floor(before)) { seed = seed * 1664525u + 1013904223u; amp = 0.85 + 0.3 * (seed >> 8) / 16777216.0; }
        double c = 2 * M_PI * ph;
        double y = amp * (0.30 * std::sin(4 * c) + 0.12 * std::sin(8 * c + 1.0) + 0.06 * std::sin(3 * c + 2.0));
        int16_t v = (int16_t)std::lround(y * 32767);
        f.write((const char*)&v, 2);
    }
    return path;
}

// how strong frequency hz is in x[a..b), dB of its amplitude / 2 (Goertzel over 0.2 s windows, averaged:
// wide enough a bin to hold a recording's slow drift in the revs)
static double toneDb(const std::vector<float>& x, size_t a, size_t b, double hz, int sr) {
    const size_t win = (size_t)(0.2 * sr);
    double w = 2 * M_PI * hz / sr, c = 2 * std::cos(w), sum = 0;
    int n = 0;
    for (size_t s = a; s + win <= b; s += win, ++n) {
        double s1 = 0, s2 = 0;
        for (size_t i = s; i < s + win; ++i) { double s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
        sum += (s1 * s1 + s2 * s2 - c * s1 * s2) / ((double)win * win);
    }
    return 10 * std::log10(sum / std::max(1, n) + 1e-20);
}

static std::vector<float> playLoops(const std::string& path, const char* mode, float labelRpm, float rpm, std::string* err, float formant = 0.6f,
                                    float seconds = 3) {
    char text[1024];
    std::snprintf(text, sizeof text, R"({"highpass": 0, "nodes": [{"id": "e", "type": "loops", "mode": "%s", "life": 0, "formant": %g,
        "loops": [{"file": "%s", "rpm": %g}]}, {"id": "out", "type": "output", "in": "e"}]})", mode, formant, path.c_str(), labelRpm);
    auto v = compilePatch(text, 48000, "", err);
    std::vector<float> out;
    if (!v) return out;
    v->volume = 1.f;
    EngineState s;
    s.rpm = rpm;
    s.load = 1;
    std::vector<float> l(256), r(256);
    for (int i = 0; i < 48000 * seconds / 256; ++i) {
        v->set(s, 1, 0, 0);
        v->render(l.data(), r.data(), 256);
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

// the analysis finds the true revs (not the label's) and every cycle's orders
static void loopAnalysisFindsTheRevsAndOrders() {
    std::string path = syntheticLoop(3000, "sc_test_loop_3000.wav");
    std::string err;
    LoopOptions opt;
    opt.maxOrders = 256;
    opt.measureError = true;
    auto a = analyseLoop(path, 3150, opt, &err);   // labelled 5 % high
    CHECK(a != nullptr, "%s", err.c_str());
    if (!a) return;
    CHECK(std::fabs(a->rpm - 3000) < 6, "measured %.0f rpm, not 3000", a->rpm);
    CHECK(a->nCycles > 100, "only %d cycles followed", a->nCycles);
    auto level = [&](int k) {   // its power over the cycles
        double p = 0;
        for (int c = 0; c < a->nCycles; ++c) p += std::norm(a->coef[(size_t)c * a->K + k - 1]);
        return 10 * std::log10(p / a->nCycles + 1e-20);
    };
    CHECK(std::fabs(level(4) - 20 * std::log10(0.30)) < 0.5, "order 2: %.1f dB", level(4));
    CHECK(std::fabs(level(8) - level(4) - 20 * std::log10(0.4)) < 0.5, "order 4 against 2: %.1f dB", level(8) - level(4));
    CHECK(std::fabs(level(3) - level(4) - 20 * std::log10(0.2)) < 0.5, "order 1.5 against 2: %.1f dB", level(3) - level(4));
    CHECK(level(5) - level(4) < -30, "order 2.5 isn't there, yet it's %.1f dB", level(5) - level(4));
    CHECK(a->errorDb < -25, "resynthesis only %.1f dB from it", a->errorDb);
    // the cycles differ (that's the life in it) and the analysis keeps that
    double lo = 1e9, hi = 0;
    for (int c = 0; c < a->nCycles; ++c) { double m = std::abs(a->coef[(size_t)c * a->K + 3]); lo = std::fmin(lo, m); hi = std::fmax(hi, m); }
    CHECK(hi / lo > 1.15, "every cycle came out the same (%.2f)", hi / lo);
}

// every mode plays the recording at the engine's revs: the 2nd order moves with them (at 4400 rpm,
// where none of the recording's orders lands on 100 Hz). Orders with formant 0: kept resonances
// would move a lone order into the gap below its neighbours (real recordings have no such gaps).
// Grains as they are, at 3450 rpm: halfway to a loop recorded 1.3 x higher, as far as a loop
// set stretches them (further, they keep some of a strong order where it was).
static void loopsFollowTheRevs() {
    std::string path = syntheticLoop(3000, "sc_test_loop_3000.wav");
    for (const char* mode : {"grains", "orders", "tape", "wavetable"}) {
        std::string err;
        auto same = playLoops(path, mode, 3000, 3000, &err);
        CHECK(!same.empty(), "%s: %s", mode, err.c_str());
        if (same.empty()) continue;
        const bool grains = std::string(mode) == "grains";
        const float to = grains ? 3450.f : 4400.f;
        auto up = playLoops(path, mode, 3000, to, &err, grains ? 0.6f : 0.f);
        size_t a = 24000, b = same.size();
        double at100 = toneDb(same, a, b, 100, 48000), moved = toneDb(up, a, b, to / 30.0, 48000), stay = toneDb(up, a, b, 100, 48000);
        CHECK(std::fabs(at100 - 20 * std::log10(0.30 / 2)) < 1.0, "%s: the 2nd order at its own revs: %.1f dB", mode, at100);
        CHECK(std::fabs(moved - at100) < 2.0, "%s at %.0f rpm: the 2nd order %.1f dB from where it was", mode, to, moved - at100);
        CHECK(stay < moved - 15, "%s at %.0f rpm: still %.1f dB at 100 Hz", mode, to, stay - moved);
        float peak = 0;
        for (float x : up) peak = std::fmax(peak, std::fabs(x));
        CHECK(peak < 0.8f, "%s: peak %.2f", mode, peak);
        std::printf("loops %-6s at its revs %+.1f dB, at %.0f rpm the 2nd order %+.1f dB (100 Hz %+.1f dB)\n", mode, at100 - 20 * std::log10(0.15), to, moved - at100, stay - moved);
    }
    // resynthesised, the cycles come round again with no click (once the sequence of cycles began with
    // one whose window was cut off by the start of the recording: a click every time round)
    {
        std::string err;
        auto x = playLoops(path, "orders", 3000, 3000, &err, 0.6f, 12);
        std::vector<double> worst;
        for (size_t a = 2; a + 24000 <= x.size(); a += 24000) {
            double m = 0, s = 0;
            for (size_t i = a; i < a + 24000; ++i) { double d = std::fabs(x[i] - 2 * x[i - 1] + x[i - 2]); m = std::fmax(m, d); s += d; }
            worst.push_back(m / (s / 24000));
        }
        std::vector<double> sorted = worst;
        std::sort(sorted.begin(), sorted.end());
        CHECK(!worst.empty() && sorted.back() < 1.5 * sorted[sorted.size() / 2], "orders: a click as the cycles come round (%.1f against %.1f)",
              sorted.empty() ? 0 : sorted.back(), sorted.empty() ? 0 : sorted[sorted.size() / 2]);
    }
    std::string err;
    CHECK(playLoops("/nonexistent/x.wav", "grains", 3000, 3000, &err).empty() && err.find("loops[0]") != std::string::npos &&
          err.find("x.wav") != std::string::npos, "a missing recording says which: %s", err.c_str());
}

// the cleaner: steady tones through hiss -- the hiss goes, the tones stay as they were
static void cleanTonesKeepsTheTones() {
    const int sr = 48000;
    std::vector<float> x(sr * 4);
    uint32_t seed = 99;
    for (size_t i = 0; i < x.size(); ++i) {
        double t = (double)i / sr;
        seed = seed * 1664525u + 1013904223u;
        double hiss = ((seed >> 8) / 16777216.0 - 0.5) * 0.06;
        x[i] = (float)(0.2 * std::sin(2 * M_PI * 220 * t) + 0.1 * std::sin(2 * M_PI * 1330 * t + 0.4 * std::sin(2 * M_PI * 3 * t)) + hiss);
    }
    std::vector<float> y = x;
    cleanTones(y, sr, 1.f);
    size_t a = sr / 2, b = x.size() - sr / 2;
    double t220 = toneDb(y, a, b, 220, sr) - toneDb(x, a, b, 220, sr), t1330 = toneDb(y, a, b, 1330, sr) - toneDb(x, a, b, 1330, sr);
    double hissX = toneDb(x, a, b, 5000, sr), hissY = toneDb(y, a, b, 5000, sr);
    std::printf("clean: tones %+.1f / %+.1f dB, hiss at 5 kHz %+.1f dB\n", t220, t1330, hissY - hissX);
    CHECK(std::fabs(t220) < 0.5 && std::fabs(t1330) < 1.0, "clean moved the tones: %+.1f, %+.1f dB", t220, t1330);
    CHECK(hissY - hissX < -20, "clean left the hiss: %+.1f dB", hissY - hissX);
}

// the studio's monitoring: a node alone, a node muted, a node tapped
static void patchSoloMuteTap() {
    const std::string text = R"({"highpass": 0, "clip": 0, "nodes": [
      {"id": "a", "type": "osc", "freq": 200, "gain": 0.5}, {"id": "b", "type": "osc", "freq": 3000, "gain": 0.25},
      {"id": "lo", "type": "output", "in": "a", "pan": -1}, {"id": "hi", "type": "output", "in": "b", "gain": 2},
      {"id": "orphan", "type": "osc"}]})";
    std::string err;
    auto v = compilePatch(text, 48000, "", &err);
    CHECK(v != nullptr, "%s", err.c_str());
    if (!v) return;
    v->volume = 1.f;
    const int N = 24000;   // half a second: toneDb looks at 0.2 s at a time
    std::vector<float> l(N), r(N);
    EngineState s;
    auto at = [&](double hz, const std::vector<float>& x) { return toneDb(x, 0, x.size(), hz, 48000); };
    auto run = [&] { v->set(s, 0, 0, 0); v->render(l.data(), r.data(), N); v->render(l.data(), r.data(), N); };
    run();
    double a0 = at(200, l), b0 = at(3000, l);
    CHECK(std::fabs(a0 - 20 * std::log10(0.25)) < 0.5 && std::fabs(b0 - 20 * std::log10(0.5 / 2 * 2 / 2)) < 0.5, "as patched: a %.1f, b %.1f dB", a0, b0);
    CHECK(v->setSolo("a"), "solo a");
    run();
    CHECK(at(3000, l) < -80 && std::fabs(at(200, l) - a0) < 0.5 && std::fabs(at(200, r) - a0) < 0.5, "solo a: b %.1f, a %.1f / %.1f (was %.1f)", at(3000, l), at(200, l), at(200, r), a0);
    CHECK(v->setSolo("hi"), "solo an output");
    run();
    CHECK(at(200, l) < -80 && std::fabs(at(3000, l) - b0) < 0.5, "solo hi: lo %.1f, hi %.1f", at(200, l), at(3000, l));
    CHECK(!v->setSolo("orphan") && !v->setSolo("nope") && v->setSolo(""), "solo: only nodes that are heard");
    CHECK(v->setMute("a", true), "mute a");
    run();
    CHECK(at(200, l) < -80 && std::fabs(at(3000, l) - b0) < 0.5, "mute a: a %.1f, b %.1f", at(200, l), at(3000, l));
    v->setMute("a", false);
    CHECK(v->setTap("b"), "tap b");
    run();
    int n = 0;
    const float* t = v->tapped(&n);
    std::vector<float> tv(t, t + n);
    CHECK(n == N && std::fabs(at(3000, tv) - 20 * std::log10(0.25 / 2)) < 0.5 && at(200, tv) < -80, "tap b: %d frames, %.1f dB", n, n ? at(3000, tv) : 0.0);
    CHECK(std::fabs(at(200, l) - a0) < 0.5, "tapping changed what's heard");
}

// bypass: a node passes its input straight through (a lowpass that takes a tone away, bypassed,
// lets it be); only nodes with an input to pass can be
// the blocks that aren't an engine's: a stack's partials, a follower's envelope, a space's tail;
// the car's own sources (regen, reverse) and events (start, stop, pullaway, reverse, fired by hand)
static void patchGeneralBlocks() {
    std::string err;
    const int N = 24000;
    std::vector<float> l(N), r(N);
    EngineState st;
    auto make = [&](const std::string& nodes) {
        auto v = compilePatch(R"({"highpass": 0, "clip": 0, "nodes": [)" + nodes + "]}", 48000, "", &err);
        CHECK(v != nullptr, "%s", err.c_str());
        if (v) v->volume = 1.f;
        return v;
    };
    // a stack of 1 and 1.5 at 200 Hz: both partials there, nothing at 2x
    if (auto v = make(R"({"id": "s", "type": "stack", "freq": 200, "ratios": [1, 1.5]}, {"id": "o", "type": "output", "in": "s"})")) {
        v->set(st, 0, 0, 0); v->render(l.data(), r.data(), N); v->render(l.data(), r.data(), N);
        double a = toneDb(l, 0, N, 200, 48000), b = toneDb(l, 0, N, 300, 48000), c = toneDb(l, 0, N, 400, 48000);
        CHECK(a > -20 && b > -20 && c < a - 40, "stack: %.1f / %.1f dB at 200 / 300 Hz, %.1f at 400", a, b, c);
    }
    // a wire's own gain: two tones into one input, one at half level -- and turned live
    if (auto v = make(R"({"id": "a", "type": "osc", "freq": 300, "gain": 0.4}, {"id": "b", "type": "osc", "freq": 700, "gain": 0.4},
        {"id": "o", "type": "output", "in": [{"from": "a", "gain": 0.5}, "b"]})")) {
        v->set(st, 0, 0, 0); v->render(l.data(), r.data(), N); v->render(l.data(), r.data(), N);
        double a = toneDb(l, 0, N, 300, 48000), b = toneDb(l, 0, N, 700, 48000);
        CHECK(std::fabs((b - a) - 6.02) < 0.3, "wire gain: %.1f dB under the other", b - a);
        CHECK(v->setConstant("wire:o.in.a", 1.f) && !v->setConstant("wire:o.in.zz", 1.f), "wire gain: turned live");
        v->render(l.data(), r.data(), N); v->render(l.data(), r.data(), N);
        a = toneDb(l, 0, N, 300, 48000); b = toneDb(l, 0, N, 700, 48000);
        CHECK(std::fabs(b - a) < 0.3, "wire gain turned to 1: %.1f dB apart", b - a);
    }
    CHECK(!compilePatch(R"({"nodes": [{"id": "a", "type": "osc"}, {"id": "o", "type": "output", "in": [{"from": "a", "level": 2}]}]})", 48000, "", &err), "a wire's unknown key");
    err.clear();
    // a follower ducks a tone under a louder one: tone x (1 - level of the other)
    if (auto v = make(R"({"id": "t", "type": "osc", "freq": 1000, "gain": 0.5}, {"id": "k", "type": "osc", "freq": 100, "gain": 0.8},
        {"id": "f", "type": "follow", "in": "k", "gain": -1.2, "release": 0.05}, {"id": "d", "type": "amp", "in": "t", "mod": "f", "bias": 1},
        {"id": "o", "type": "output", "in": "d"})")) {
        v->set(st, 0, 0, 0); v->render(l.data(), r.data(), N); v->render(l.data(), r.data(), N);
        double ducked = toneDb(l, 0, N, 1000, 48000);
        CHECK(ducked < 20 * std::log10(0.5) - 6, "follow: the tone ducked to %.1f dB", ducked);
    }
    // a space keeps ringing after its input stops, and dies away over its decay
    err.clear();
    if (auto v = compilePatch(R"({"highpass": 0, "clip": 0, "controls": [{"id": "e", "type": "env", "on": "start", "attack": 0.001, "decay": 0.05}],
        "nodes": [{"id": "n", "type": "noise", "gain": "e"}, {"id": "sp", "type": "space", "in": "n", "mix": 1, "decay": 0.5, "size": 1},
        {"id": "o", "type": "output", "in": "sp"}]})", 48000, "", &err)) {
        v->volume = 1.f;
        float a[240], b[240];
        auto rms = [&](int) { double e = 0; for (int k = 0; k < 20; ++k) { v->set(st, 0, 0, 0); v->render(a, b, 240); for (float x : a) e += x * x; } return 10 * std::log10(e / 4800.0 + 1e-30); };
        double first = rms(1), later = rms(1);    // 0..0.1 s, 0.1..0.2 s
        for (int k = 0; k < 8; ++k) rms(1);
        double gone = rms(1);                     // 1.0..1.1 s: two decays on
        CHECK(later > first - 20 && later > -60 && gone < later - 40, "space: %.1f, %.1f, then %.1f dB", first, later, gone);
    } else CHECK(false, "%s", err.c_str());
    // an ADSR: up, down to its sustain level, held there while open, released after
    err.clear();
    if (auto v = compilePatch(R"({"controls": [{"id": "e", "type": "env", "on": "start", "attack": 0.01, "hold": 0.4, "decay": 0.15,
        "sustain": 0.5, "release": 0.1}], "nodes": [{"id": "n", "type": "noise", "gain": "e"}, {"id": "o", "type": "output", "in": "n"}]})", 48000, "", &err)) {
        float a[480], b[480];
        auto at = [&](float secs) { for (int k = 0; k < (int)(secs * 100); ++k) { v->set(st, 0, 0, 0); v->render(a, b, 480); } return v->probe("e"); };
        const float peak = at(0.01f), held = at(0.25f), released = at(0.4f);
        CHECK(peak > 0.8f && std::fabs(held - 0.5f) < 0.03f && released < 0.01f, "env: ADSR %.2f, %.2f, %.3f", peak, held, released);
    } else CHECK(false, "%s", err.c_str());
    // the car's sources and events
    err.clear();
    if (auto v = compilePatch(R"({"highpass": 0, "clip": 0, "controls": [
        {"id": "go", "type": "env", "on": "pullaway", "decay": 5}, {"id": "halt", "type": "env", "on": "stop", "decay": 5},
        {"id": "back", "type": "env", "on": "reverse", "decay": 5}, {"id": "hand", "type": "env", "on": "limiter", "decay": 5}],
        "nodes": [{"id": "x", "type": "osc", "gain": 0}, {"id": "o", "type": "output", "in": "x"}]})", 48000, "", &err)) {
        float a[256], b[256];
        auto at = [&](float kmh, float pedal, float accel, bool rev) {
            EngineState s; s.speedKmh = kmh;
            for (int k = 0; k < 40; ++k) { v->set(s, pedal, accel, 0, rev); v->render(a, b, 256); }
        };
        at(0, 0, 0, false);
        CHECK(v->probe("go") < 0.01f && v->probe("regen") < 0.01f && v->probe("moving") == 0.f, "at rest: nothing fired");
        at(20, 0.5f, 2, false);
        CHECK(v->probe("go") > 0.3f && v->probe("moving") == 1.f && v->probe("power") > -0.01f, "pulling away fires pullaway");
        at(40, 0, -3, false);
        CHECK(v->probe("regen") > 0.8f && v->probe("power") < -0.8f, "off the pedal and slowing: regen %.2f", v->probe("regen"));
        at(0, 0, 0, false);
        CHECK(v->probe("halt") > 0.3f, "coming to rest fires stop");
        at(3, 0, 0, true);
        CHECK(v->probe("back") > 0.3f && v->probe("reverse") == 1.f, "into reverse fires reverse");
        CHECK(v->probe("hand") < 0.01f && v->fire("limiter") && !v->fire("nope"), "fire: known events only");
        at(3, 0, 0, true);
        CHECK(v->probe("hand") > 0.3f, "an event fired by hand");
    } else CHECK(false, "%s", err.c_str());
}

// every field, term and step reports its value: load 0.5, rpm 3000
static void patchTraces() {
    std::string err;
    auto v = compilePatch(R"({"highpass": 0, "clip": 0, "controls": [{"id": "k", "type": "value", "value": {"src": "load", "scale": 2}}],
      "nodes": [{"id": "a", "type": "osc", "freq": {"mul": [{"src": "load", "range": [100, 300]}, {"src": "rpm", "scale": 0.001}], "offset": 5, "clamp": [0, 1000]}},
      {"id": "o", "type": "output", "in": "a"}]})", 48000, "", &err);
    CHECK(v != nullptr, "%s", err.c_str());
    if (!v) return;
    EngineState st;
    st.rpm = 3000; st.load = 0.5f;
    float l[256], r[256];
    v->set(st, 0.5f, 0, 0);
    v->render(l, r, 256);
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f * std::max(1.f, std::fabs(b)); };
    float t0 = v->trace("node:a.freq/0"), t0b = v->trace("node:a.freq/0#base"), t0c = v->trace("node:a.freq/0#curve");
    float t1 = v->trace("node:a.freq/1"), base = v->trace("node:a.freq#base"), off = v->trace("node:a.freq#offset"), all = v->trace("node:a.freq");
    CHECK(near(t0b, 0.5f) && near(t0c, 200) && near(t0, 200) && near(t1, 3) && near(base, 600) && near(off, 605) && near(all, 605),
          "traces: %g %g %g %g %g %g %g", t0b, t0c, t0, t1, base, off, all);
    CHECK(near(v->trace("control:k.value"), 1) && near(v->trace("k"), 1) && near(v->trace("load"), 0.5f), "traces: a control's field, a control, a source");
    CHECK(near(v->trace("node:a.gain"), 1) && std::isnan(v->trace("node:a.freq#pow")) && std::isnan(v->trace("nope")), "traces: defaults; steps it doesn't have");
}

static void patchBypass() {
    std::string err;
    auto v = compilePatch(R"({"highpass": 0, "clip": 0, "nodes": [{"id": "a", "type": "osc", "freq": 3000, "gain": 0.5},
      {"id": "lp", "type": "filter", "mode": "lowpass", "freq": 200, "stages": 4, "in": "a"}, {"id": "o", "type": "output", "in": "lp"}]})", 48000, "", &err);
    CHECK(v != nullptr, "%s", err.c_str());
    if (!v) return;
    v->volume = 1.f;
    const int N = 24000;
    std::vector<float> l(N), r(N);
    EngineState st;
    auto run = [&] { v->set(st, 0, 0, 0); v->render(l.data(), r.data(), N); v->render(l.data(), r.data(), N); return toneDb(l, 0, N, 3000, 48000); };
    double through = run();
    CHECK(v->setBypass("lp", true), "bypass lp");
    double bypassed = run();
    CHECK(through < -60 && std::fabs(bypassed - 20 * std::log10(0.25)) < 0.5, "bypass: %.1f dB through the lowpass, %.1f bypassed", through, bypassed);
    v->setBypass("lp", false);
    CHECK(run() < -60, "bypass off again");
    CHECK(!v->setBypass("a", true) && !v->setBypass("o", true) && !v->canBypass("a") && v->canBypass("lp"), "bypass: only nodes with an input");
}

// an edit that replaces the patch (a recompile) crossfades from the old one, so it doesn't click:
// two sines a quarter-cycle apart, switched mid-tone, change no faster than the tone itself does
static void patchSwapCrossfades() {
    auto make = [](const char* phaseNode) {
        std::string t = std::string(R"({"highpass": 0, "clip": 0, "nodes": [)") + phaseNode +
                        R"(, {"id": "out", "type": "output", "in": "x"}]})";
        std::string err;
        auto v = compilePatch(t, 48000, "", &err);
        CHECK(v != nullptr, "%s", err.c_str());
        return v;
    };
    // the same tone; the second through a delay of a quarter cycle (and different nodes: a rebuild)
    auto a = make(R"({"id": "x", "type": "osc", "freq": 200, "gain": 0.3})");
    auto b = make(R"({"id": "s", "type": "osc", "freq": 200, "gain": 0.3}, {"id": "x", "type": "delay", "in": "s", "time": 1.25, "mix": 1, "feedback": 0})");
    if (!a || !b) return;
    Engine e(48000);
    e.skipChime();
    e.setCruiseSettle(false);
    e.setPatch(std::move(a));
    Inputs in;
    in.revThrottle = 0;
    std::vector<float> out;
    float l[256], r[256];
    auto run = [&](float secs) { for (int i = 0; i < secs * 48000 / 256; ++i) { e.render(in, l, r, 256); out.insert(out.end(), l, l + 256); } };
    run(1.5f);
    size_t at = out.size();
    e.setPatch(std::move(b));
    run(0.5f);
    auto maxStep = [&](size_t from, size_t to) { float m = 0; for (size_t i = from + 1; i < to; ++i) m = std::max(m, std::fabs(out[i] - out[i - 1])); return m; };
    float steady = maxStep(at - 24000, at), swap = maxStep(at - 256, at + 48000 / 10);
    float level = 0;
    for (size_t i = at + 12000; i < at + 24000; ++i) level = std::max(level, std::fabs(out[i]));
    float before = 0;
    for (size_t i = at - 12000; i < at; ++i) before = std::max(before, std::fabs(out[i]));
    CHECK(steady > 1e-4f && swap < 1.5f * steady, "patch swap: steps of %.4f across it, %.4f before", swap, steady);
    CHECK(std::fabs(20 * std::log10(level / before)) < 0.5, "patch swap: the new one plays at %.2f against %.2f", level, before);
}

// the firing blocks, one step each: firings -> burst is what pulses is, with nothing random on;
// misfire drops firings, pops passes only its bangs
static void firingBlocks() {
    auto render = [](const std::string& nodes) {
        std::string err;
        auto v = compilePatch(R"({"highpass": 0, "clip": 0, "nodes": [)" + nodes + "]}", 48000, "", &err);
        CHECK(v != nullptr, "%s", err.c_str());
        std::vector<float> out;
        if (!v) return out;
        v->volume = 1.f;
        EngineState st;
        float l[256], r[256];
        for (int i = 0; i < 48000 / 256; ++i) { v->set(st, 0, 0, 0); v->render(l, r, 256); out.insert(out.end(), l, l + 256); }
        return out;
    };
    auto peak = [](const std::vector<float>& x) { float m = 0; for (float v : x) m = std::max(m, std::fabs(v)); return m; };
    const std::string shape = R"("decay": 0.002, "attack": 0.0003, "gain": 0.5)";
    auto one = render(R"({"id": "p", "type": "pulses", "freq": 100, "pattern": [1, 0.6], )" + shape + R"(}, {"id": "o", "type": "output", "in": "p"})");
    auto split = render(R"({"id": "f", "type": "firings", "freq": 100, "pattern": [1, 0.6]}, {"id": "b", "type": "burst", "in": "f", )" + shape +
                        R"(}, {"id": "o", "type": "output", "in": "b"})");
    float diff = 0;
    for (size_t i = 0; i < one.size() && i < split.size(); ++i) diff = std::max(diff, std::fabs(one[i] - split[i]));
    CHECK(peak(one) > 0.1f && diff < 1e-3f * peak(one), "firings -> burst against pulses (to a sample): %.2g apart (peak %.3f)", diff, peak(one));
    auto none = render(R"({"id": "f", "type": "firings", "freq": 100}, {"id": "m", "type": "misfire", "in": "f", "chance": 1},
                          {"id": "b", "type": "burst", "in": "m"}, {"id": "o", "type": "output", "in": "b"})");
    CHECK(peak(none) == 0.f, "misfire at chance 1: %.3g", peak(none));
    auto some = render(R"({"id": "f", "type": "firings", "freq": 100}, {"id": "m", "type": "misfire", "in": "f", "chance": 0.5},
                          {"id": "b", "type": "burst", "in": "m"}, {"id": "o", "type": "output", "in": "b"})");
    auto all = render(R"({"id": "f", "type": "firings", "freq": 100}, {"id": "b", "type": "burst", "in": "f"}, {"id": "o", "type": "output", "in": "b"})");
    auto energy = [](const std::vector<float>& x) { double e = 0; for (float v : x) e += v * v; return e; };
    double frac = energy(some) / energy(all);
    CHECK(frac > 0.35 && frac < 0.65, "misfire at chance 0.5 kept %.2f of the firings", frac);
    auto bangs = render(R"({"id": "f", "type": "firings", "freq": 100}, {"id": "p", "type": "pops", "in": "f", "chance": 1, "gain": 3},
                           {"id": "b", "type": "burst", "in": "p"}, {"id": "o", "type": "output", "in": "b"})");
    auto quiet = render(R"({"id": "f", "type": "firings", "freq": 100}, {"id": "p", "type": "pops", "in": "f", "chance": 0},
                           {"id": "b", "type": "burst", "in": "p"}, {"id": "o", "type": "output", "in": "b"})");
    CHECK(peak(quiet) == 0.f && peak(bangs) > 2.f * peak(all) && peak(bangs) <= 3.01f * peak(all), "pops: none at chance 0 (%.3g); at 1, %.2f x the firings",
          peak(quiet), peak(bangs) / peak(all));
}

// a made-up rev sweep, 2000 -> 8000 rpm over 6 s, its cycle starts in a text file beside it; played
// held at 5000 rpm its strongest tone (order 4 of the cycle... the 2nd of the crank) is where it should be
static void sweepPlaysAtTheRevsAsked() {
    const int rate = 48000;
    const double secs = 6;
    std::string wav = (std::filesystem::temp_directory_path() / "sc_test_sweep.wav").string();
    std::string cyc = (std::filesystem::temp_directory_path() / "sc_test_sweep_cycles.txt").string();
    std::ofstream f(wav, std::ios::binary), c(cyc);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto u16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    size_t n = (size_t)(secs * rate);
    f.write("RIFF", 4); u32(36 + n * 2); f.write("WAVEfmt ", 8);
    u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
    f.write("data", 4); u32(n * 2);
    double ph = 0;
    c << 0 << "\n";
    for (size_t i = 0; i < n; ++i) {
        double rpm = 2000 + 6000 * (double)i / n, before = ph;
        ph += rpm / 120.0 / rate;
        if (std::floor(ph) != std::floor(before)) c << i << "\n";
        double y = 0.3 * std::sin(2 * M_PI * 4 * ph) + 0.1 * std::sin(2 * M_PI * 7 * ph + 1);
        int16_t v = (int16_t)std::lround(y * 32767);
        f.write((const char*)&v, 2);
    }
    f.close(); c.close();
    std::string err;
    auto v = compilePatch("{\"nodes\": [{\"id\": \"s\", \"type\": \"sweep\", \"file\": \"" + wav + "\", \"cycles\": \"" + cyc +
                          "\"}, {\"id\": \"out\", \"type\": \"output\", \"in\": \"s\"}]}", 48000, "", &err);
    CHECK(v != nullptr, "a sweep: %s", err.c_str());
    if (!v) return;
    Inputs in;
    in.holdRpm = 5000;
    in.pedal = 1;
    Engine e(48000);
    e.skipChime();
    e.setPatch(std::move(v));
    std::vector<float> x;
    float l[256], r[256];
    for (int b = 0; b < 48000 * 3 / 256; ++b) { e.render(in, l, r, 256); if (b > 100) x.insert(x.end(), l, l + 256); }
    // the strongest tone, by its zero crossings over the last second (order 4 at 5000 rpm: 166.7 Hz)
    size_t from = x.size() - 48000;
    int zc = 0;
    for (size_t i = from + 1; i < x.size(); ++i) zc += (x[i - 1] < 0) != (x[i] < 0);
    double hz = zc / 2.0;
    CHECK(std::fabs(hz - 4 * 5000 / 120.0) < 3, "a sweep held at 5000 rpm plays order 4 at %.1f Hz (wanted %.1f)", hz, 4 * 5000 / 120.0);
}

// Compare the same engine with and without effects so the voice itself
// cannot mask a greeting lost while waiting for the first telemetry packet.
static void cabinCues(const std::string& fx) {
    if (fx.empty()) return;
    Engine cabin(48000, fx), dry(48000);
    Inputs in;
    auto difference = [&](bool active, int blocks) {
        cabin.setActive(active);
        dry.setActive(active);
        float peak = 0, a[256], b[256], c[256], d[256];
        while (blocks-- > 0) {
            cabin.render(in, a, b, 256);
            dry.render(in, c, d, 256);
            for (int i = 0; i < 256; ++i) peak = std::max(peak, std::fabs(a[i] - c[i]));
        }
        return peak;
    };
    CHECK(difference(false, 400) < 1e-5f, "silent before connection");
    CHECK(difference(true, 400) > 0.02f, "greeting after late connection");
    difference(false, 100);
    CHECK(difference(true, 400) < 1e-5f, "no second greeting on reconnect");
    in.reversing = true;
    CHECK(difference(true, 285) > 0.02f, "reverse cue");
    CHECK(difference(true, 285) > 0.02f, "reverse repeats");
    in.reversing = false;
    difference(true, 120);
    CHECK(difference(true, 100) < 1e-5f, "reverse fades away");
}

static void realismControls() {
    DriveMix mix;
    DriveResponse light, heavy;
    for (int i = 0; i < 400; ++i) {
        light.step(.005f, .4f, 60, 0, 12, .3f, true, true, mix);
        heavy.step(.005f, .4f, 60, 0, 180, .3f, true, true, mix);
    }
    CHECK(light.loadScale < .95f && heavy.loadScale > 1.1f, "current changes sustained effort");
    CHECK(light.ease > .1f && light.ease < .6f, "cruise relief begins progressively");
    heavy.step(.005f, .95f, 60, 1, 180, .3f, true, true, mix);
    CHECK(heavy.attack > .4f && light.attack == 0, "pedal attack");
    for (int i = 0; i < 400; ++i) {
        light.step(.005f, 0, 60, -1, 0, .2f, true, true, mix);
        heavy.step(.005f, 0, 60, -1, -80, .2f, true, true, mix);
    }
    CHECK(heavy.recovery > .8f && light.recovery < .1f, "regen follows current");
    for (int i = 0; i < 400; ++i)
        heavy.step(.005f, 0, 60, -1, -80, 2.f, true, true, mix);
    CHECK(std::fabs(heavy.recovery - .7f / 2.7f) < .001f, "stale current uses deceleration");
    CHECK(std::fabs(heavy.loadScale - 1.f) < .001f, "no stale load correction");
    heavy.step(.005f, 0, 0, 0, 0, -1, true, true, mix);
    CHECK(heavy.impact > 0, "settling impulse");
    heavy.step(.005f, 0, 0, 0, 0, -1, true, true, mix);
    CHECK(heavy.impact == 0, "no repeated settling impulses");

    Engine a(48000), b(48000);
    a.setDriveMix({0,0,0,0,0,0,0,0});
    Inputs in;
    in.speedMs = 16; in.pedal = .42f; in.batteryAmps = 200; in.batteryAge = .25f;
    float l[256], r[256], x[256], y[256];
    bool identical = true, finite = true;
    for (int i = 0; i < 500; ++i) {
        if (i == 200) a.setDriveMix(mix);
        a.render(in, l, r, 256);
        b.render(in, x, y, 256);
        if (i < 200) identical &= std::equal(l, l + 256, x) && std::equal(r, r + 256, y);
        for (float sample : l) finite &= std::isfinite(sample) && std::fabs(sample) < .891f;
        CHECK(a.readout().gear == b.readout().gear, "sound load changed the gear");
    }
    CHECK(identical && finite && a.readout().loadScale > 1.1f, "bypass and live mix");
}

static void jetThrust() {
    Engine jet(48000);
    jet.setSound(Sound::TURBOFAN);
    jet.setGearshifts(true);
    Inputs in;
    in.speedMs = 18.f;
    auto power = [&](float pedal) {
        in.pedal = pedal;
        float l[256], r[256];
        double energy = 0, differences = 0;
        float previous = 0;
        for (int i = 0; i < 500; ++i) {
            jet.render(in, l, r, 256);
            for (float x : l) {
                if (i >= 400) {
                    energy += x * x;
                    differences += (x - previous) * (x - previous);
                }
                previous = x;
            }
        }
        // At steady pedal the low drive tones should dominate. A loud
        // broadband exhaust raises the energy in adjacent-sample differences.
        CHECK(differences < 0.005 * energy, "Turbofan steady high-frequency energy");
        return energy;
    };
    double dry = power(0.68f);
    double full = power(1.f);
    CHECK(jet.readout().gear == -1, "Turbofan should spool continuously");
    CHECK(full > 2 * dry, "progressive swell under full pedal at constant speed");
    CHECK(power(0.1f) < dry, "Turbofan winds down after lift");
}

static void driveAndSpeech(const std::string& fx) {
    if (fx.empty()) return;
    Effects effects(48000, fx);
    auto shiftPeak = [&](bool up, float pedal) {
        effects.shift(up, pedal, false, 3);
        float peak = 0;
        for (int block = 0; block < 100; ++block) {
            float l[256]{}, r[256]{};
            effects.mix(l, r, 256, 0.25f);
            for (float x : l) peak = std::max(peak, std::fabs(x));
        }
        return peak;
    };
    float light = shiftPeak(true, 0.35f), hard = shiftPeak(true, 1.f);
    CHECK(light > 0.01f && hard > light * 2 && hard < 0.4f, "shift follows load");
    CHECK(shiftPeak(false, 0.f) > 0.01f, "coasting downshift");
    effects.step(0.01f, 5, 0, true, Effects::Launch::NONE);
    // Compare against reverse alone, which still plays.
    Effects reverse(48000, fx);
    reverse.step(0.01f, 5, 0, true, Effects::Launch::NONE);
    effects.shift(true, 1.f, false, 2);
    float l[256]{}, r[256]{}, a[256]{}, b[256]{};
    effects.mix(l, r, 256, 1);
    reverse.mix(a, b, 256, 1);
    CHECK(std::equal(l, l + 256, a), "no shift in reverse");

    Announcements speech(44100, fx);
    CHECK(!speech.start("invalid"), "unknown announcement");
    for (auto key : {"update", "build", "ready", "problem"})
        CHECK(speech.start(key), "missing announcement %s", key);
    speech.volume = 1;
    int last = 0;
    for (int block = 0; block < 1800; ++block) {
        std::fill_n(l, 256, 0.f);
        std::fill_n(r, 256, 0.f);
        speech.mix(l, r, 256);
        for (float x : l) if (std::fabs(x) > 0.01f) last = block;
    }
    CHECK(last > 1100 && last < 1700, "speech queue played through at 44.1 kHz (%d)", last);
    speech.volume = 0;
    speech.start("update");
    float peak = 0;
    for (int block = 0; block < 300; ++block) {
        speech.mix(l, r, 256);
        for (float x : l) peak = std::max(peak, std::fabs(x));
    }
    CHECK(peak == 0, "muted speech");
}

// Opposite input phases must not null out at the midpoint of an RPM crossfade.
static void cycleTableAlignment() {
    LoopAnalysis a;
    a.K = 200;
    a.nCycles = 1;
    a.mean.resize(a.K);
    a.mean.back() = 0.3f;
    a.coef = a.mean;
    CycleTable x, y;
    x.build(a);
    a.mean.back() = -0.3f;
    a.coef = a.mean;
    y.build(a);
    float peak = 0, folded = 0;
    for (int i = 0; i < 2048; ++i) {
        double p = i / 2048.;
        float v = .5f * (x.read(p, .001f, 0) + y.read(p, .001f, 0));
        peak = std::max(peak, std::fabs(v));
        folded = std::max(folded, std::fabs(x.read(p, .003f, 0)));
    }
    CHECK(std::fabs(peak - .3f) < .001f, "wavetable crossfade peak %.4f", peak);
    CHECK(folded < 1e-5f, "wavetable above Nyquist %.4f", folded);
}

// wavetable: with life 0 every cycle is the same; with life 1 they differ, as loud overall.
// mids at 0 takes the 170 Hz..1.15 kHz band down and leaves the low end.
static void wavetableLifeAndBands() {
    std::string path = syntheticLoop(3000, "sc_test_loop_fir.wav");
    auto play = [&](const std::string& more) {
        std::string err;
        auto v = compilePatch("{\"trim\":1,\"clip\":0,\"highpass\":0,\"nodes\":[{\"id\":\"e\",\"type\":\"loops\",\"mode\":\"wavetable\","
                              "\"rpm\":3000," + more + ",\"loops\":[{\"file\":\"" + path + "\",\"rpm\":3000}]},"
                              "{\"id\":\"o\",\"type\":\"output\",\"in\":\"e\"}]}", 48000, "", &err);
        CHECK(v != nullptr, "%s", err.c_str());
        std::vector<float> x;
        if (!v) return x;
        v->volume = 1;
        std::vector<float> l(256), r(256);
        EngineState st;
        st.rpm = 3000; st.load = 1;
        for (int b = 0; b < 750; ++b) { v->set(st, 1, 0, 0); v->render(l.data(), r.data(), 256); x.insert(x.end(), l.begin(), l.end()); }
        return x;
    };
    auto still = play("\"life\":0"), alive = play("\"life\":1"), thin = play("\"life\":0,\"mids\":0");
    if (still.empty() || alive.empty() || thin.empty()) return;
    const size_t cyc = 1920;                          // two turns at 3000 rpm
    auto change = [&](const std::vector<float>& x) {  // one cycle to the next, against the whole
        double d = 0, e = 0;
        for (size_t i = 48000; i + cyc < x.size(); ++i) { d += (x[i + cyc] - x[i]) * (x[i + cyc] - x[i]); e += x[i] * x[i]; }
        return std::sqrt(d / e);
    };
    auto db = [&](const std::vector<float>& x) { double e = 0; for (size_t i = 48000; i < x.size(); ++i) e += x[i] * x[i]; return 10 * std::log10(e); };
    CHECK(change(still) < 0.02, "life 0: the cycles differ by %.3f", change(still));
    CHECK(change(alive) > 0.03, "life 1: the cycles differ by only %.3f", change(alive));
    CHECK(std::fabs(db(alive) - db(still)) < 1.5, "life changes the level by %.1f dB", db(alive) - db(still));
    double low = toneDb(thin, 48000, thin.size(), 100, 48000) - toneDb(still, 48000, still.size(), 100, 48000);
    double up = toneDb(thin, 48000, thin.size(), 400, 48000) - toneDb(still, 48000, still.size(), 400, 48000);
    CHECK(up < low - 4, "mids 0: 400 Hz %+.1f dB, 100 Hz %+.1f dB", up, low);
}

// the EQ: flat it changes nothing; each control moves its own band; a big change glides in without a click
static void eqMovesItsOwnBand() {
    auto run = [](float b, float m, float t, float hz) {
        Eq e(48000);
        e.set(b, m, t);
        std::vector<float> l(96000), r(96000);
        for (size_t i = 0; i < l.size(); ++i) l[i] = r[i] = 0.1f * (float)std::sin(2 * M_PI * hz * i / 48000);
        for (size_t i = 0; i < l.size(); i += 256) e.process(&l[i], &r[i], 256);
        return l;
    };
    auto change = [&](float b, float m, float t, float hz) {
        return toneDb(run(b, m, t, hz), 48000, 96000, hz, 48000) - toneDb(run(0, 0, 0, hz), 48000, 96000, hz, 48000);
    };
    auto flat = run(0, 0, 0, 100);
    bool same = true;
    for (size_t i = 0; i < flat.size(); ++i) same &= flat[i] == 0.1f * (float)std::sin(2 * M_PI * 100.f * i / 48000);
    CHECK(same, "flat, the EQ changes the sound");
    for (float db : {-9.f, 9.f}) {
        CHECK(std::fabs(change(db, 0, 0, 50) - db) < 1, "bass %+.0f: %+.1f dB at 50 Hz", db, change(db, 0, 0, 50));
        CHECK(std::fabs(change(db, 0, 0, 3000)) < 0.5, "bass %+.0f: %+.1f dB at 3 kHz", db, change(db, 0, 0, 3000));
        CHECK(std::fabs(change(0, db, 0, 900) - db) < 0.5, "mids %+.0f: %+.1f dB at 900 Hz", db, change(0, db, 0, 900));
        CHECK(std::fabs(change(0, db, 0, 40)) < 1, "mids %+.0f: %+.1f dB at 40 Hz", db, change(0, db, 0, 40));
        CHECK(std::fabs(change(0, 0, db, 14000) - db) < 1, "treble %+.0f: %+.1f dB at 14 kHz", db, change(0, 0, db, 14000));
        CHECK(std::fabs(change(0, 0, db, 300)) < 0.5, "treble %+.0f: %+.1f dB at 300 Hz", db, change(0, 0, db, 300));
    }
    CHECK(std::fabs(change(99, 0, 0, 50) - 12) < 1, "not held to 12 dB");
    Eq e(48000);                                    // flat to full bass in the middle of a 100 Hz tone
    float last = 0, step = 0;
    for (int b = 0; b < 100; ++b) {
        float l[256], r[256];
        for (int i = 0; i < 256; ++i) l[i] = r[i] = 0.1f * (float)std::sin(2 * M_PI * 100.0 * (b * 256 + i) / 48000);
        if (b == 50) e.set(12, 0, 0);
        e.process(l, r, 256);
        for (float x : l) { step = std::max(step, std::fabs(x - last)); last = x; }
    }
    CHECK(step < 0.4f * 2 * (float)M_PI * 100 / 48000 * 1.5f, "a click when the bass moves (step %.4f)", step);
}

// what's mixed in goes through the engine's EQ too
static void mixInGetsTheEq() {
    auto level = [](float bass) {
        Engine e(48000);
        e.skipChime(); e.setActive(false); e.setEq(bass, 0, 0);
        int at = 0;
        e.mixIn = [&](float* l, float* r, int n) { for (int i = 0; i < n; ++i, ++at) l[i] = r[i] = 0.1f * (float)std::sin(2 * M_PI * 60.0 * at / 48000); };
        std::vector<float> x, l(256), r(256);
        for (int b = 0; b < 375; ++b) { e.render(Inputs{}, l.data(), r.data(), 256); x.insert(x.end(), l.begin(), l.end()); }
        return toneDb(x, 48000, x.size(), 60, 48000);
    };
    CHECK(std::fabs(level(0) - 20 * std::log10(0.1 / Engine::MIX_IN_GAIN / 2)) < 0.5, "mixed-in sound at %.1f dB", level(0));
    CHECK(std::fabs(level(-9) - level(0) + 9) < 1, "mixed-in sound: bass -9 gives %.1f dB", level(-9) - level(0));
}

int main(int argc, char** argv) {
    std::string fx = argc > 1 ? argv[1] : "";
    sweepPlaysAtTheRevsAsked();
    gearboxGentleNeverHuntsOverAnyRevRange();
    gearboxFlooredBouncesOffTheLimiter();
    gearboxColdIdleSettles();
    testDriveReaches100AndStops();
    sameSoundAgainKeepsTheGearbox();
    tiresSquealOnlyHardAndFast();
    speedTrackerIsSmooth();
    slowingDownIsNeverLouder();
    cruiseSettles();
    idleSettles();
    cabinCues(fx);
    driveAndSpeech(fx);
    jetThrust();
    realismControls();
    everySoundPlaysCleanly(fx);
    patchErrorsSayWhy();
    patchKnobsAndEvents();
    patchCatalogueMatchesTheCompiler();
    loopAnalysisFindsTheRevsAndOrders();
    loopsFollowTheRevs();
    cycleTableAlignment();
    wavetableLifeAndBands();
    eqMovesItsOwnBand();
    mixInGetsTheEq();
    cleanTonesKeepsTheTones();
    patchSoloMuteTap();
    patchSwapCrossfades();
    firingBlocks();
    patchBypass();
    patchTraces();
    patchGeneralBlocks();
    hypercarPatchMatchesTheVoice();
    everyPatchPlaysCleanly(fx);
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
