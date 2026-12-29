#include "engine.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "dsp.h"
#include "voice_levels.h"

namespace sc {

namespace {
// output stage (as Open Blue's SoundVoice)
// OUTPUT_TRIM leaves headroom: at full volume the loudest moments (a hard pull at speed) peak
// around -1 to -5 dBFS, so the limiter only catches the odd extreme. (At 0.5 they overshot by
// 4-5 dB and the limiter clamped down on every exhaust pulse -- heard as a distorted crackle --
// and left nothing for the amp or the car after it.) Turn the car / amp up to make up the level.
constexpr float OUTPUT_TRIM = 1.f / Engine::MIX_IN_GAIN, CEILING = 0.89f, LOOKAHEAD_SEC = 0.003f, LIMIT_RELEASE_SEC = 0.25f;
constexpr float LIMITER_CUT_LEVEL = 0.35f, LIMITER_EASE_SEC = 0.004f;
constexpr float CORNER_LEAN = 0.45f, CORNER_FULL_MS2 = 3.9f;   // the lean: this far over by 0.4 g
constexpr float SPEED_FROM_KMH = 30.f, SPEED_FULL_KMH = 120.f, SPEED_GAIN_DB = 3.f, SPEED_BRIGHT_DB = 2.f;
// settle: a steady sound is a drone, so the engine eases down when nothing is happening --
//  - cruising: steady (above CRUISE_MIN_KMH, acceleration under CRUISE_ACCEL, the pedal within
//    CRUISE_PEDAL of its 2 s average, no shift) for CRUISE_AFTER_SEC -> CRUISE_DB
//  - idling: stopped (under IDLE_MAX_KMH, off the pedal) for IDLE_AFTER_SEC -> IDLE_DB
// eased down over ~CRUISE_DOWN_SEC. Only asking for more brings it back (within ~CRUISE_UP_SEC): the
// pedal PRESS over the lowest it has been lately, or real acceleration. Lifting off or slowing down
// keeps whatever quiet there is, all the way into the idle: an engine swelling as the car slows is
// the wrong way round.
constexpr float CRUISE_MIN_KMH = 20.f, CRUISE_ACCEL = 0.35f, CRUISE_PEDAL = 0.06f, CRUISE_AFTER_SEC = 4.f;
constexpr float CRUISE_DB = -8.f, CRUISE_DOWN_SEC = 2.5f, CRUISE_UP_SEC = 0.12f;
constexpr float IDLE_MAX_KMH = 2.f, IDLE_PEDAL = 0.03f, IDLE_AFTER_SEC = 3.f, IDLE_DB = -9.f;
constexpr float PRESS = 0.08f, PRESS_ACCEL = 0.5f, WORKING_PEDAL = 0.35f;   // held at more pedal than that: working (a hill)
constexpr float CRUISE_LIFE_LOAD = 0.06f, CRUISE_LIFE_RPM = 0.004f;   // the life in it: slow load / rev drift
// hill effort (as Effort.kt)
constexpr float EF_MIN_KMH = 18.f, EF_MIN_PEDAL = 0.15f, EF_LEARN_SEC = 90.f, EF_NOW_SEC = 3.f, EF_GAIN = 0.5f, EF_MAX = 0.8f;
// test drive (as TestDrive.kt)
constexpr float TD_GENTLE_PEDAL = 0.35f, TD_GENTLE_TO_KMH = 40.f, TD_HARD_PEDAL = 1.f, TD_TOP_KMH = 100.f;
constexpr float TD_IDLE_SEC = 1.5f, TD_LIFT_SEC = 2.5f, TD_BRAKE_MS2 = 3.f, TD_SETTLE_SEC = 2.f, TD_PEDAL_PER_SEC = 5.f;
constexpr float TD_BEND_LEFT_M = 25.f, TD_BEND_RIGHT_M = 100.f;   // a brisk left, then a right that has the tires squealing
const char* TD_STAGES[] = {"idle", "pulling away", "hard to 100 km/h", "off the pedal", "braking to a stop", "idle", "done"};
}  // namespace

// --- Effort ----------------------------------------------------------------------------------
float Effort::expectedPush(float pedal, float speedMs) { return std::pow(pedal, 0.8f) * std::min(3.9f, 160000.f / 2100.f / std::max(speedMs, 1.f)); }
float Effort::drag(float speedMs) { return 0.15f + 0.0004f * speedMs * speedMs; }

float Effort::step(float dt, float pedal, float speedMs, float accel) {
    float p = clamp01(pedal);
    bool usable = p >= EF_MIN_PEDAL && speedMs * 3.6f >= EF_MIN_KMH;
    if (usable) {
        float achieved = clampf((accel + drag(speedMs)) / expectedPush(p, speedMs), 0.f, 2.f);
        now_ += (achieved - now_) * (1.f - std::exp(-dt / EF_NOW_SEC));
        usual_ += (achieved - usual_) * (1.f - std::exp(-dt / EF_LEARN_SEC));
        learned_ += dt;
    }
    float confidence = std::min(1.f, learned_ / 20.f);
    float target = usable ? clampf((usual_ - now_) / std::max(usual_, 0.2f), -1.f, EF_MAX) * confidence : 0.f;
    strain_ += (target - strain_) * (1.f - std::exp(-dt / 1.f));
    return clamp01(p * (1.f + EF_GAIN * strain_));
}

// --- TestDrive ---------------------------------------------------------------------------------
const char* TestDrive::stage() const { return TD_STAGES[stage_]; }
const char* TestDrive::stageName(int i) { return TD_STAGES[std::clamp(i, 0, STAGES)]; }

bool TestDrive::step(float dt) {
    if (stage_ == 6) return false;
    inStage_ += dt;
    t += dt;
    float want = stage_ == 1 ? TD_GENTLE_PEDAL : stage_ == 2 ? TD_HARD_PEDAL : 0.f;
    float brake = stage_ == 4 ? TD_BRAKE_MS2 : 0.f;
    pedal += clampf(want - pedal, -TD_PEDAL_PER_SEC * dt, TD_PEDAL_PER_SEC * dt);
    float push = std::pow(pedal, 0.8f) * std::min(3.9f, 160000.f / 2100.f / std::max(speed, 1.f));
    float regen = speed > 0.5f ? 1.7f * std::max(0.f, 1.f - pedal / 0.06f) : 0.f;
    float drag = (speed > 0.f || push > 0.15f) ? 0.15f + 0.0004f * speed * speed : 0.f;
    float before = speed;
    speed = std::max(0.f, speed + (push - drag - regen - brake) * dt);
    accel = dt > 0.f ? (speed - before) / dt : 0.f;
    float radius = (stage_ == 1 && kmh() >= 20.f && kmh() <= 35.f) ? TD_BEND_LEFT_M : (stage_ == 3 ? -TD_BEND_RIGHT_M : 0.f);
    float wantYaw = radius == 0.f ? 0.f : speed / radius;
    yawRate += (wantYaw - yawRate) * std::min(1.f, dt / 0.5f);
    bool next = (stage_ == 0 && inStage_ >= TD_IDLE_SEC) || (stage_ == 1 && kmh() >= TD_GENTLE_TO_KMH) ||
                (stage_ == 2 && kmh() >= TD_TOP_KMH) || (stage_ == 3 && inStage_ >= TD_LIFT_SEC) ||
                (stage_ == 4 && speed <= 0.f) || (stage_ == 5 && inStage_ >= TD_SETTLE_SEC);
    if (next) { stage_++; inStage_ = 0.f; }
    return stage_ != 6;
}

// --- Engine ----------------------------------------------------------------------------------
Engine::Engine(int sampleRate, const std::string& effectsDir)
    : sr_(sampleRate), cabin_(sampleRate), effects_(sampleRate, effectsDir), tires_(sampleRate), eq_(sampleRate), la_(std::max(2, (int)(LOOKAHEAD_SEC * sampleRate))),
      lifeLoad_(0.25f, sampleRate, 0x4C1F), lifeRpm_(0.4f, sampleRate, 0x4C20) {
    for (int s = 0; s < 4; ++s) voices_[s] = makeVoice((Sound)s, sampleRate);
    delayL_.reset(new float[la_ - 1]()); delayR_.reset(new float[la_ - 1]());
    minVal_.reset(new float[la_]()); minIdx_.reset(new long long[la_]());
    avgBuf_.reset(new float[la_]); std::fill(avgBuf_.get(), avgBuf_.get() + la_, 1.f);
    avgSum_ = la_;
    setSound(Sound::V8);
}

Engine::~Engine() = default;

const SoundInfo& Engine::soundInfo() const { return sound_ == Sound::PATCH ? patchInfo_ : info(sound_); }

bool Engine::loadPatch(const std::string& path, std::string* err) {
    auto p = sc::loadPatch(path, sr_, err);
    if (!p) return false;
    setPatch(std::move(p));
    return true;
}

void Engine::setPatch(std::unique_ptr<PatchVoice> p) {
    if (!p) return;
    const PatchInfo& pi = p->info();
    // the same rev range (a patch reloaded as it's edited): keep the gearbox where it is
    bool sameRange = sound_ == Sound::PATCH && patch_ && patchInfo_.idle == pi.idle && patchInfo_.redline == pi.redline;
    if (sameRange && haveLast_) {
        // warm the new one up where the car is, then fade it in over the old
        p->volume = patch_->volume;
        constexpr int B = 256;
        float l[B], r[B];
        for (int n = 0; n < (int)(WARMUP_SEC * sr_ / B); ++n) {
            p->set(lastSt_, lastPedal_, lastAccel_, lastMotor_, lastRev_, lastYaw_);
            p->render(l, r, B);
        }
        // already fading from an older one: the newest fades in from where that fade is (the
        // older one is dropped, at its level then -- rare: edits come slower than XFADE_SEC)
        oldPatch_ = std::move(patch_);
        xfade_ = 0;
    } else {
        oldPatch_.reset();
        xfade_ = 1;
    }
    patch_ = std::move(p);
    patchInfo_ = SoundInfo{patch_->info().name.c_str(), pi.idle, pi.redline, pi.isEngine, pi.hasGears};
    if (sameRange) { voiceDb_ = voiceTrimDb(patchInfo_.name); return; }
    sound_ = Sound::V8;                // so setSound sees a change
    setSound(Sound::PATCH);
}

void Engine::setSound(Sound s) {
    if (s == Sound::PATCH && !patch_) return;
    if (dct_ && s == sound_) return;   // the same sound again (hosts resend settings): keep its gearbox as it is
    sound_ = s;
    const SoundInfo& in = soundInfo();
    voiceDb_ = voiceTrimDb(in.name);
    dct_ = std::make_unique<Dct>(in.idle, in.redline);
    shiftsSeen_ = downSeen_ = -1;      // a different sound's gearbox: don't hear its count change as a shift
}

void Engine::startTestDrive() { testDrive_ = std::make_unique<TestDrive>(); }
void Engine::stopTestDrive() { testDrive_.reset(); }

void Engine::render(const Inputs& inRaw, float* l, float* r, int frames) {
    NoDenormals ftz;
    const float dt = (float)frames / sr_;
    const SoundInfo& si = soundInfo();
    Inputs in = inRaw;
    // a test drive stands in for the car while it runs
    if (testDrive_) {
        if (testDrive_->step(dt)) {
            in.pedal = testDrive_->pedal; in.hasPedal = true; in.speedMs = testDrive_->speed; in.accel = testDrive_->accel;
            in.motorRpm = testDrive_->motorRpm(); in.reversing = false; in.yawRate = testDrive_->yawRate;
        } else {
            testDrive_.reset();
        }
    }
    const float kmh = in.speedMs * 3.6f;
    // the pedal as the gearbox and the sound feel it: heavier uphill, lighter downhill
    float pedal = in.hasPedal ? (in.reversing ? 0.f : in.pedal) : clamp01(in.accel / 3.f);
    float effortPedal = in.hasPedal ? effort_.step(dt, pedal, in.speedMs, in.accel) : pedal;

    EngineState st;
    if (in.revThrottle >= 0.f) {
        st = neutral_.step(dt, in.revThrottle, si.idle, si.redline);
    } else if (in.holdRpm > 0.f) {
        // held steady: glide to the set revs and load (quick, so dragging them sounds smooth)
        if (directRpm_ <= 0.f) directRpm_ = si.idle;
        directRpm_ += (std::min(in.holdRpm, si.redline) - directRpm_) * std::min(1.f, dt / 0.08f);
        directLoad_ += (clamp01(pedal) - directLoad_) * std::min(1.f, dt / 0.05f);
        st.rpm = directRpm_; st.load = directLoad_; st.gear = 0; st.engaged = directLoad_ > 0.02f;
        st.speedKmh = kmh; st.throttle = directLoad_;
        st.overrun = st.engaged ? 0.f : std::min(1.f, clamp01((directRpm_ - si.idle) / (si.redline - si.idle)) + 0.2f);
    } else if (gearshifts_ && si.hasGears) {   // a patch without gears: one fixed gear, as an electric car
        st = dct_->step(dt, kmh, effortPedal, in.motorRpm);
    } else {
        // one fixed gear: revs follow speed, pushing harder adds revs on top
        directLoad_ += (effortPedal - directLoad_) * std::min(1.f, dt / 0.04f);
        float target = std::min(si.redline, si.idle + kmh * 24.f + 2400.f * directLoad_);
        if (directRpm_ <= 0.f) directRpm_ = si.idle;
        directRpm_ += (target - directRpm_) * std::min(1.f, dt / 0.06f);
        st.rpm = directRpm_; st.load = directLoad_; st.gear = -1; st.engaged = directLoad_ > 0.04f || kmh < 6.f;
        st.speedKmh = kmh; st.throttle = directLoad_;
        st.overrun = st.engaged ? 0.f : std::min(1.f, clamp01((directRpm_ - si.idle) / (si.redline - si.idle)) + 0.2f);
    }

    bool driving = active_ && !in.reversing && in.revThrottle < 0.f && in.holdRpm <= 0.f;
    const bool lifting = pedal < lastPressPedal_ - 1e-5f;
    lastPressPedal_ = pedal;
    pressFrom_ = pedal < pressFrom_ ? pedal : pressFrom_ + (pedal - pressFrom_) * (1.f - std::exp(-dt / 2.f));
    const bool easing = driving && cruiseSettle_ && !testDrive_ && in.accel < PRESS_ACCEL &&
                        pedal < pressFrom_ + PRESS && (pedal < WORKING_PEDAL || lifting);
    response_.step(dt, pedal, kmh, in.accel, in.batteryAmps, testDrive_ ? -1.f : in.batteryAge,
                   driving, cruiseSettle_ && !testDrive_, mix_, easing, idleT_ > IDLE_AFTER_SEC);
    st.load = clamp01(st.load * response_.loadScale);
    if (mix_.regen > 0.f && driving)
        st.recovery = response_.recovery * (sound_ == Sound::TURBOFAN ? mix_.regen : 1.f);
    readout_.recovery = response_.recovery;
    readout_.loadScale = response_.loadScale;

    // fade in at the start and out at the end, so there's no click
    float target = active_ ? 1.f : 0.f;
    fade_ = fade_ < target ? std::min(target, fade_ + dt * 3.f) : std::max(target, fade_ - dt * 5.f);
    const float vol = volume_ * fade_;

    // The Pi renders silence while waiting for the car. Save the greeting for
    // the first active block and skip it on a restart while already driving.
    if (!chimed_ && active_) {
        chimed_ = true;
        if (!in.reversing && kmh < 2.f && pedal < 0.03f) effects_.chime();
    }
    Effects::Launch launch = sound_ == Sound::HYPERCAR ? Effects::Launch::EV : Effects::Launch::NONE;
    if (sound_ == Sound::PATCH) {
        const std::string& pl = patch_->info().launch;
        launch = pl == "boom" ? Effects::Launch::BOOM : pl == "ev" ? Effects::Launch::EV : Effects::Launch::NONE;
    }
    effects_.step(dt, kmh, in.hasPedal ? pedal : st.load, in.reversing, launch);
    // Layer engagement over the gearbox torque cut or rev match.
    if (st.gear >= 1 && si.hasGears) {
        float effortNow = in.hasPedal ? pedal : st.throttle;
        if (shiftsSeen_ >= 0 && st.shifts != shiftsSeen_) effects_.shift(true, effortNow, !si.isEngine, st.gear);
        if (downSeen_ >= 0 && st.downshifts != downSeen_) effects_.shift(false, effortNow, false, st.gear);
    }
    shiftsSeen_ = st.shifts;
    downSeen_ = st.downshifts;

    // cruise settle: a steady cruise eases the engine down; pressing brings it straight back, slowing doesn't
    cruisePedal_ += (pedal - cruisePedal_) * (1.f - std::exp(-dt / 2.f));
    const bool steady = cruiseSettle_ && !testDrive_ && in.revThrottle < 0.f && in.holdRpm <= 0.f && !in.reversing && kmh > CRUISE_MIN_KMH &&
                        std::fabs(in.accel) < CRUISE_ACCEL && std::fabs(pedal - cruisePedal_) < CRUISE_PEDAL && st.shifting <= 0.f;
    steadyT_ = steady ? steadyT_ + dt : 0.f;
    const bool idling = cruiseSettle_ && !testDrive_ && in.revThrottle < 0.f && in.holdRpm <= 0.f && !in.reversing &&
                        kmh < IDLE_MAX_KMH && pedal < IDLE_PEDAL;
    idleT_ = idling ? idleT_ + dt : 0.f;
    float settleTo = idleT_ > IDLE_AFTER_SEC ? std::pow(10.f, IDLE_DB / 20.f)
                         : steadyT_ > CRUISE_AFTER_SEC ? std::pow(10.f, CRUISE_DB * (1.f - mix_.cruise) / 20.f) : 1.f;
    if (easing) settleTo = std::min(settleTo, cruiseGain_);
    cruiseGain_ += (settleTo - cruiseGain_) * (1.f - std::exp(-dt / (settleTo < cruiseGain_ ? CRUISE_DOWN_SEC : CRUISE_UP_SEC)));
    // ...with a little life in it: a slow drift in load and revs, eased in and out
    life_ += (clamp01((steadyT_ - 1.f) / 2.f) - life_) * (1.f - std::exp(-dt / 0.3f));
    const float driftLoad = lifeLoad_.next(frames), driftRpm = lifeRpm_.next(frames);
    if (life_ > 1e-3f) {
        st.load = clamp01(st.load * (1.f + CRUISE_LIFE_LOAD * life_ * driftLoad));
        st.rpm *= 1.f + CRUISE_LIFE_RPM * life_ * driftRpm;
    }

    LayeredVoice& v = sound_ == Sound::PATCH ? *patch_ : *voices_[(int)sound_];
    v.volume = vol;
    lastPedal_ = in.hasPedal ? clamp01(pedal * response_.loadScale) : st.throttle;
    response_.coast(dt, pedal, kmh, st.shifting, driving, mix_.coast, st.load, lastPedal_);
    st.overrun *= 1.f - 0.6f * response_.coasting;
    lastSt_ = st; lastAccel_ = in.accel; lastMotor_ = (float)std::abs(in.motorRpm);
    lastRev_ = in.reversing; lastYaw_ = in.yawRate;
    haveLast_ = true;
    v.set(st, lastPedal_, lastAccel_, lastMotor_, lastRev_, lastYaw_);
    v.render(l, r, frames);
    // a patch replaced by an edit: the old one fades out under the new (equal power: the two are
    // as good as uncorrelated, their oscillators' phases being where each happens to be)
    if (oldPatch_ && sound_ == Sound::PATCH) {
        if ((int)xl_.size() < frames) { xl_.resize(frames); xr_.resize(frames); }
        oldPatch_->volume = vol;
        oldPatch_->set(st, lastPedal_, lastAccel_, lastMotor_, lastRev_, lastYaw_);
        oldPatch_->render(xl_.data(), xr_.data(), frames);
        const float step = 1.f / (XFADE_SEC * sr_);
        for (int n = 0; n < frames; ++n) {
            xfade_ = std::min(1.f, xfade_ + step);
            float a = std::sin(0.5f * kPi * xfade_), b = std::cos(0.5f * kPi * xfade_);
            l[n] = l[n] * a + xl_[n] * b;
            r[n] = r[n] * a + xr_[n] * b;
        }
        if (xfade_ >= 1.f) oldPatch_.reset();
    } else if (oldPatch_) {
        oldPatch_.reset();
        xfade_ = 1;
    }
    // the settle after the voice, not through its volume: a voice that saturates on its way out
    // (the V8) would squash a lower volume back up. Glided across the block.
    if (cruiseGain_ < 0.9999f || settlePrev_ < 0.9999f) {
        for (int n = 0; n < frames; ++n) {
            float g = settlePrev_ + (cruiseGain_ - settlePrev_) * (n + 1) / frames;
            l[n] *= g; r[n] *= g;
        }
    }
    settlePrev_ = cruiseGain_;

    cabin_.process(l, r, frames, mix_, response_, voiceDb_, vol);

    // the rev limiter: engines chop on its fuel cuts themselves; the others stutter with it
    float cutTarget = (!si.isEngine && si.hasGears && st.cut) ? LIMITER_CUT_LEVEL : 1.f;
    if (cutTarget < 1.f || cutGain_ < 1.f) {
        float k = 1.f / (LIMITER_EASE_SEC * sr_);
        for (int n = 0; n < frames; ++n) { cutGain_ += (cutTarget - cutGain_) * k; l[n] *= cutGain_; r[n] *= cutGain_; }
        if (cutTarget == 1.f && cutGain_ > 0.999f) cutGain_ = 1.f;
    }
    // the tires: the cornering force (speed x yaw rate) has them scrubbing, then squealing
    tires_.render(l, r, frames, in.reversing ? 0.f : in.speedMs * in.yawRate, in.speedMs, vol);
    effects_.mix(l, r, frames, vol);
    speedMix(l, r, frames, kmh);
    lean(l, r, frames, in.speedMs * in.yawRate);
    if (mixIn) mixIn(l, r, frames);
    eq_.process(l, r, frames);
    limit(l, r, frames);

    readout_.rpm = st.rpm; readout_.kmh = kmh; readout_.load = st.load; readout_.gear = st.gear; readout_.limiter = st.limiter;
    readout_.tires = tires_.squeal();
    readout_.settled = cruiseGain_ < 0.9f || response_.ease * mix_.cruise > 0.4f;
    readout_.testDrive = testDrive_ ? testDrive_->stage() : nullptr;
    readout_.testDriveStage = testDrive_ ? testDrive_->stageIndex() : -1;
    readout_.testDriveT = testDrive_ ? testDrive_->t : 0.f;
}

// at speed the sound comes up a little to stay present over road and wind noise
void Engine::speedMix(float* l, float* r, int frames, float kmh) {
    float target = clamp01((kmh - SPEED_FROM_KMH) / (SPEED_FULL_KMH - SPEED_FROM_KMH));
    speedMix_ += (target - speedMix_) * std::min(1.f, frames / (1.f * sr_));
    if (speedMix_ < 1e-3f) return;
    tiltL_.highShelf(3000.f, 0.707f, SPEED_BRIGHT_DB * speedMix_, sr_);
    tiltR_.highShelf(3000.f, 0.707f, SPEED_BRIGHT_DB * speedMix_, sr_);
    float g = std::pow(10.f, SPEED_GAIN_DB * speedMix_ / 20.f);
    for (int n = 0; n < frames; ++n) { l[n] = tiltL_.process(l[n]) * g; r[n] = tiltR_.process(r[n]) * g; }
}

// leans the sound toward the outside of a corner, equal-power (+ lateral = cornering left -> leans right)
void Engine::lean(float* l, float* r, int frames, float lateral) {
    float target = clampf(lateral / CORNER_FULL_MS2, -1.f, 1.f) * CORNER_LEAN;
    float dt = (float)frames / sr_;
    float l0 = lean_;
    lean_ += (target - lean_) * std::min(1.f, dt / 0.2f);
    if (std::fabs(l0) < 1e-4f && std::fabs(lean_) < 1e-4f) return;
    const float sq2 = std::sqrt(2.f);
    for (int n = 0; n < frames; ++n) {
        float p = l0 + (lean_ - l0) * n / frames;
        float a = kPi / 4 * (1 + p);
        l[n] *= sq2 * std::cos(a);
        r[n] *= sq2 * std::sin(a);
    }
}

// look-ahead peak limiter, linked across both channels: the output runs ~3 ms late so the gain
// glides down before a peak instead of snapping on it; peaks never pass CEILING
void Engine::limit(float* l, float* r, int frames) {
    float rel = 1.f / (LIMIT_RELEASE_SEC * sr_);
    float g = limitGain_;
    const int dl = la_ - 1;
    for (int n = 0; n < frames; ++n) {
        float x = l[n] * OUTPUT_TRIM, y = r[n] * OUTPUT_TRIM;
        float peak = std::max(std::fabs(x), std::fabs(y));
        float need = peak > CEILING ? CEILING / peak : 1.f;
        if (minCount_ > 0 && minIdx_[minHead_] <= sampleIdx_ - la_) { minHead_ = (minHead_ + 1) % la_; minCount_--; }
        while (minCount_ > 0 && minVal_[(minHead_ + minCount_ - 1) % la_] >= need) minCount_--;
        minVal_[(minHead_ + minCount_) % la_] = need;
        minIdx_[(minHead_ + minCount_) % la_] = sampleIdx_;
        minCount_++;
        float m = minVal_[minHead_];
        avgSum_ += m - avgBuf_[avgPos_];
        avgBuf_[avgPos_] = m;
        avgPos_ = (avgPos_ + 1) % la_;
        float s = (float)(avgSum_ / la_);
        g = s < g ? s : g + (s - g) * rel;
        l[n] = delayL_[delayPos_] * g;
        r[n] = delayR_[delayPos_] * g;
        delayL_[delayPos_] = x;
        delayR_[delayPos_] = y;
        delayPos_ = (delayPos_ + 1) % dl;
        sampleIdx_++;
    }
    limitGain_ = g;
    if ((sampleIdx_ & 0xFFFF) < frames) avgSum_ = std::accumulate(avgBuf_.get(), avgBuf_.get() + la_, 0.0);
}

}  // namespace sc
