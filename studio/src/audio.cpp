#include "audio.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "miniaudio.h"

namespace {
constexpr int BLOCK = 256;   // the engine's block, as the car runs it

// the standard drive's stages (tools/drive.h's script)
const char* standardStage(float t) {
    static const struct { float end; const char* what; } stages[] = {
        {3, "idle"}, {11, "gentle pull"}, {17, "cruise"}, {25, "kickdown, hard pull"}, {27, "lift"}, {32, "braking"},
        {34, "stopped"}, {41, "hard launch"}, {44, "lift"}, {49, "braking"}, {52, "stopped"}};
    for (auto& s : stages) if (t < s.end) return s.what;
    return "stopped";
}

void callback(ma_device* d, void* out, const void*, ma_uint32 frames) {
    static_cast<AudioHost*>(d->pUserData)->process(static_cast<float*>(out), (int)frames);
}
}  // namespace

AudioHost::AudioHost() : engine(SR, STUDIO_EFFECTS_DIR) {
    for (auto& s : scope_) s.store(0.f, std::memory_order_relaxed);
    engine.skipChime();
    engine.setActive(false);   // silent until a patch is loaded
}

AudioHost::~AudioHost() { stop(); }

bool AudioHost::start(bool device, std::string* err) {
    if (!device) {
        running_ = true;
        fake_ = std::thread([this] {
            std::vector<float> buf(BLOCK * 2);
            auto due = std::chrono::steady_clock::now();
            while (running_) {
                process(buf.data(), BLOCK);
                due += std::chrono::microseconds(1000000LL * BLOCK / SR);
                std::this_thread::sleep_until(due);
            }
        });
        return true;
    }
    dev_ = new ma_device;
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate = SR;
    cfg.periodSizeInFrames = BLOCK * 2;   // ~10 ms
    cfg.dataCallback = callback;
    cfg.pUserData = this;
    if (ma_device_init(nullptr, &cfg, dev_) != MA_SUCCESS || ma_device_start(dev_) != MA_SUCCESS) {
        if (err) *err = "couldn't open the sound device";
        delete dev_;
        dev_ = nullptr;
        return false;
    }
    return true;
}

void AudioHost::stop() {
    if (dev_) { ma_device_uninit(dev_); delete dev_; dev_ = nullptr; }
    if (running_) { running_ = false; if (fake_.joinable()) fake_.join(); }
}

CarSnapshot AudioHost::snapshot() {
    std::lock_guard<std::mutex> g(mu);
    return snap_;
}

void AudioHost::scope(float* dst, int n) const {
    long long end = scopePos_.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) dst[i] = scope_[(size_t)((end - n + i) & (SCOPE - 1))].load(std::memory_order_relaxed);
}

// the simulated car: the same model as the test drives (push from the pedal, drag, regen, brakes)
sc::Inputs AudioHost::carStep(float dt) {
    sc::Inputs in;
    CarMode mode = (CarMode)car.mode.load();
    bool restart = car.restart.exchange(false);
    if ((int)mode != lastMode_ || restart) {
        if (mode == CarMode::STANDARD) { sim_ = sc::DriveSim(); driveT_ = 0; }
        if (mode != CarMode::DRIVE) v_ = 0;
        lastMode_ = (int)mode;
    }
    // the test drive: the engine's own script stands in for the car while it runs
    // stopped part-way: driving yourself, you take the car over at the speed it's at; the standard
    // drive starts again from the top (stopped, as the test drive ends)
    auto handBack = [&](float speedMs) {
        testing_ = false;
        v_ = speedMs;
        accel_ = 0;
        pedal_ = std::min(pedal_, car.pedal.load());
        if (mode == CarMode::STANDARD) { sim_ = sc::DriveSim(); driveT_ = 0; }
    };
    if (car.testStop.exchange(false) && testing_) { engine.stopTestDrive(); handBack(engine.readout().kmh / 3.6f); }
    if (car.testStart.exchange(false)) { engine.startTestDrive(); testing_ = true; }
    if (testing_ && !engine.testDriving()) {
        if (car.testRepeat) engine.startTestDrive();
        else handBack(0.f);
    }
    if (testing_) return in;        // the drive underneath waits (the standard drive where it was)
    switch (mode) {
        case CarMode::STANDARD:
            in = sim_.step(driveT_, dt);
            driveT_ += dt;
            if (driveT_ >= 52.f) { sim_ = sc::DriveSim(); driveT_ = 0; }   // round again
            v_ = in.speedMs;
            break;
        case CarMode::REV:
            in.revThrottle = std::clamp(car.rev.load(), 0.f, 1.f);
            v_ = 0;
            break;
        case CarMode::HOLD:
            in.pedal = std::clamp(car.holdLoad.load(), 0.f, 1.f);
            in.speedMs = std::max(0.f, car.holdKmh.load()) / 3.6f;
            in.accel = 0;
            in.motorRpm = (int)(in.speedMs * 3.6f * 77.5f);
            in.yawRate = car.yaw.load();
            in.reversing = car.reverse.load();
            if (!car.holdAutoRpm) in.holdRpm = std::max(1.f, car.holdRpm.load());
            v_ = in.speedMs;
            break;
        case CarMode::DRIVE: {
            float want = std::clamp(car.pedal.load(), 0.f, 1.f);
            pedal_ += std::clamp(want - pedal_, -5.f * dt, 5.f * dt);
            float push = std::pow(pedal_, 0.8f) * std::min(3.9f, 160000.f / 2100.f / std::max(v_, 1.f));
            float regen = v_ > 0.5f ? 1.7f * std::max(0.f, 1.f - pedal_ / 0.06f) : 0.f;
            float drag = (v_ > 0.f || push > 0.15f) ? 0.15f + 0.0004f * v_ * v_ : 0.f;
            float brake = 8.f * std::clamp(car.brake.load(), 0.f, 1.f);
            float before = v_;
            v_ = std::max(0.f, v_ + (push - drag - regen - brake) * dt);
            accel_ = (v_ - before) / dt;
            in.pedal = pedal_;
            in.speedMs = v_;
            in.accel = accel_;
            in.motorRpm = (int)(v_ * 3.6f * 77.5f);
            in.yawRate = car.yaw.load();
            in.reversing = car.reverse.load();
            break;
        }
    }
    return in;
}

void AudioHost::process(float* out, int frames) {
    std::lock_guard<std::mutex> g(mu);
    if (car.paused) { std::fill(out, out + frames * 2, 0.f); return; }
    auto t0 = std::chrono::steady_clock::now();
    int listen = car.listen.load();
    if (listen != lastListen_) {
        if (listen != (int)sc::Sound::PATCH || engine.patch()) engine.setSound((sc::Sound)listen);
        lastListen_ = listen;
    }
    engine.setGearshifts(car.gearshifts);
    engine.setCruiseSettle(car.settle);
    engine.setVolume(car.volume);
    float l[BLOCK], r[BLOCK];
    const double kLevel = 1.0 / (4.0 * SR);                 // the patch's loudness: a 4 s mean square
    if (float seek = refSeek.exchange(-1.f); seek >= 0.f && ref_) refAt_ = std::min((double)seek * SR, (double)ref_->l.size() - 1);
    for (int off = 0; off < frames; off += BLOCK) {
        int n = std::min(BLOCK, frames - off);
        sc::Inputs in = carStep((float)n / SR);
        engine.render(in, l, r, n);
        for (int i = 0; i < n; ++i) { recent_[recentAt_] = 0.5f * (l[i] + r[i]); recentAt_ = (recentAt_ + 1) % RECENT; }
        recentN_ += n;
        if (!plotPaths_.empty()) {
            sc::PatchVoice* pv = car.listen.load() == (int)sc::Sound::PATCH ? engine.patch() : nullptr;
            for (size_t k = 0; k < plotPaths_.size(); ++k) plotHist_[k][plotAt_] = pv ? pv->trace(plotPaths_[k]) : NAN;
            plotAt_ = (plotAt_ + 1) % PLOT;
        }
        for (int i = 0; i < n; ++i) { double m = 0.5 * (l[i] + r[i]); patchMs_ += (m * m - patchMs_) * kLevel; }
        // what the scope shows: what's heard, or a node tapped inside the patch
        const float* tap = nullptr;
        int tn = 0;
        if (scopeTap && engine.patch() && car.listen.load() == (int)sc::Sound::PATCH) tap = engine.patch()->tapped(&tn);
        if (tn != n) tap = nullptr;
        // A/B: the reference, levelled, crossfaded in
        const bool want = refListen && ref_;
        if (ref_) {
            double g = refMatch ? std::sqrt((patchMs_ + 1e-12) / (ref_->meanSq + 1e-12)) : (double)car.volume.load();
            g = std::clamp(g * std::pow(10.0, refTrimDb.load() / 20.0), 1e-3, 100.0);
            refG_ += ((float)g - refG_) * (1.f - std::exp(-(float)n / (0.3f * SR)));
        }
        const float step = 1.f / (0.015f * SR);
        long long pos = scopePos_.load(std::memory_order_relaxed);
        for (int i = 0; i < n; ++i) {
            mix_ = std::clamp(mix_ + (want ? step : -step), 0.f, 1.f);
            float a = l[i], b = r[i];
            if (mix_ > 0.f && ref_) {
                size_t k = (size_t)refAt_;
                float rl = ref_->l[k] * refG_, rr = ref_->r[k] * refG_;
                a = a * (1.f - mix_) + rl * mix_;
                b = b * (1.f - mix_) + rr * mix_;
                refAt_ += 1.0;
                if (refAt_ >= (double)ref_->l.size()) refAt_ = 0;
            }
            out[(off + i) * 2] = a;
            out[(off + i) * 2 + 1] = b;
            scope_[(size_t)((pos + i) & (SCOPE - 1))].store(tap ? tap[i] : 0.5f * (a + b), std::memory_order_relaxed);
        }
        scopePos_.store(pos + n, std::memory_order_release);
        snap_.pedal = in.revThrottle >= 0 ? in.revThrottle : in.pedal;
        snap_.accel = in.accel;
    }
    double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    snap_.cpu += ((float)(took / ((double)frames / SR)) - snap_.cpu) * 0.05f;
    snap_.ro = engine.readout();
    refGainDb.store(20.f * std::log10(refG_ + 1e-9f));
    refPos.store(ref_ ? (float)(refAt_ / SR) : 0.f);
    patchDb.store(10.f * (float)std::log10(patchMs_ + 1e-12));
    snap_.driveT = driveT_;
    CarMode mode = (CarMode)car.mode.load();
    snap_.testDriving = testing_;
    snap_.stage = testing_ ? (snap_.ro.testDrive ? snap_.ro.testDrive : "")
                : mode == CarMode::STANDARD ? standardStage(driveT_)
                : mode == CarMode::REV ? "revving in place" : mode == CarMode::HOLD ? "held steady" : "";
}

void AudioHost::setReference(std::shared_ptr<const Reference> r) {
    std::lock_guard<std::mutex> g(mu);
    ref_ = std::move(r);
    refAt_ = 0;
    if (!ref_) { refListen = false; mix_ = 0; }
}

std::shared_ptr<const Reference> AudioHost::reference() {
    std::lock_guard<std::mutex> g(mu);
    return ref_;
}

void AudioHost::setPlots(const std::vector<std::string>& paths) {
    std::lock_guard<std::mutex> g(mu);
    std::vector<std::vector<float>> hist;
    for (auto& p : paths) {
        auto it = std::find(plotPaths_.begin(), plotPaths_.end(), p);
        hist.push_back(it != plotPaths_.end() ? plotHist_[it - plotPaths_.begin()] : std::vector<float>(PLOT, NAN));
    }
    plotPaths_ = paths;
    plotHist_ = std::move(hist);
}

AudioHost::Plots AudioHost::plots() {
    std::lock_guard<std::mutex> g(mu);
    return {plotPaths_, plotHist_, plotAt_};
}

std::vector<float> AudioHost::recent(int n) {
    std::lock_guard<std::mutex> g(mu);
    n = (int)std::min<long long>(std::min(n, RECENT), recentN_);
    std::vector<float> out(n);
    for (int i = 0; i < n; ++i) out[i] = recent_[(recentAt_ - n + i + RECENT) % RECENT];
    return out;
}
