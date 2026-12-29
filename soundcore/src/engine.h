// The sound engine: everything between the car's data and the speaker, shared by every host
// (the Pi's player, Open Blue through JNI, the offline renderer). Per block: the car's inputs in,
// stereo out. Inside: the gearbox (or revving in place), hill effort, the chosen layered voice,
// the drive effects, the limiter stutter, the tires in corners, a speed-aware mix, the cornering lean, and a
// look-ahead limiter. A test drive can stand in for the car.
#pragma once

#include <functional>
#include <memory>
#include <vector>
#include <string>

#include "dct.h"
#include "dsp.h"
#include "effects.h"
#include "drive_mix.h"
#include "eq.h"
#include "patch.h"
#include "tires.h"
#include "voices.h"

namespace sc {

struct Inputs {
    float pedal = 0;            // accelerator 0..1 (the car's own)
    bool hasPedal = true;       // false: only the phone's estimate (accel stands in)
    float speedMs = 0;          // road speed, m/s
    float accel = 0;            // forward acceleration, m/s^2
    int motorRpm = 0;           // the car's motor rpm (0: unknown)
    bool reversing = false;
    float yawRate = 0;          // rad/s, + = turning left (the cornering lean, the tires)
    float revThrottle = -1;     // >= 0: revving in place (the "Rev it" slider), the gearbox set aside
    float batteryAmps = 0, batteryAge = -1;  // seconds since BMS update, -1 when missing
    float holdRpm = 0;          // > 0: the revs held there (a test bench: load from the pedal, speed as given),
                                // the gearbox set aside
};

struct Readout {
    float rpm = 0, kmh = 0, load = 0;
    float recovery = 0, loadScale = 1;
    float tires = 0;            // 0..1: how hard the tires are squealing
    bool settled = false;       // eased down for a steady cruise
    int gear = 0;
    bool limiter = false;
    const char* testDrive = nullptr;   // the test drive's stage while one runs
    int testDriveStage = -1;           // ...and its number (0..TestDrive::STAGES-1), -1 when none runs
    float testDriveT = 0;              // seconds into it
};

// how hard the car is working beyond the pedal: uphill it pulls less for the same pedal (port of Effort.kt)
class Effort {
public:
    float step(float dt, float pedal, float speedMs, float accel);
    float strain() const { return strain_; }
    static float expectedPush(float pedal, float speedMs);
    static float drag(float speedMs);
private:
    float strain_ = 0, usual_ = 1, now_ = 1, learned_ = 0;
};

// a scripted drive for trying a sound while parked (port of TestDrive.kt)
class TestDrive {
public:
    bool step(float dt);                 // false once it's over
    float speed = 0, pedal = 0, accel = 0, yawRate = 0;
    float kmh() const { return speed * 3.6f; }
    int motorRpm() const { return (int)(kmh() * 77.5f); }
    const char* stage() const;
    int stageIndex() const { return stage_; }
    static constexpr int STAGES = 6;     // the stages it drives through (then "done")
    static const char* stageName(int i);
    float t = 0;                         // seconds into it
private:
    int stage_ = 0;                      // idle, pulling away, hard to 100, off the pedal, braking, idle, done
    float inStage_ = 0;
};

class Engine {
public:
    Engine(int sampleRate, const std::string& effectsDir = "");
    ~Engine();

    void setSound(Sound s);              // PATCH only once a patch is loaded
    Sound sound() const { return sound_; }
    // loads a patch file and plays it (Sound::PATCH); false, with why in err, if it doesn't
    // compile -- the sound playing carries on. Call from the thread that renders.
    bool loadPatch(const std::string& path, std::string* err = nullptr);
    // plays an already compiled patch (the studio compiles off the audio thread, then hands it over).
    // Replacing a playing patch of the same rev range (an edit) crossfades from the old one to the
    // new over XFADE_SEC, the new one run for WARMUP_SEC first (in the state the car's in, its output
    // thrown away) so its filters, delays and glides have settled -- a structural edit doesn't click.
    void setPatch(std::unique_ptr<PatchVoice> p);
    static constexpr float XFADE_SEC = 0.06f, WARMUP_SEC = 0.25f;
    PatchVoice* patch() { return patch_.get(); }      // the loaded patch (its knobs), or null
    const SoundInfo& soundInfo() const;  // the playing sound's name, rev range, ...
    void setVolume(float v) { volume_ = v; }
    void setDriveMix(const DriveMix& mix) { mix_ = mix; }
    // bass, mids and treble, dB (-12..12, 0: flat)
    void setEq(float bass, float mid, float treble) { eq_.set(bass, mid, treble); }
    // something else to play through the same EQ and limiter (the player's real V8 recording); at
    // MIX_IN_GAIN it comes out at its own level, as the output is trimmed after it
    static constexpr float MIX_IN_GAIN = 4.f;
    std::function<void(float*, float*, int)> mixIn;
    void setGearshifts(bool on) { gearshifts_ = on; }
    void setActive(bool on) { active_ = on; }      // fades in / out (no clicks)
    void skipChime() { chimed_ = true; }           // e.g. a host that already chimed, or switched sound mid-drive
    // settle: at a steady cruise the engine eases ~8 dB down (with a little life in it), at idle
    // ~9 dB, and snaps back the moment the pedal moves -- as cars with synthetic engine sound do
    void setCruiseSettle(bool on) { cruiseSettle_ = on; }
    void startTestDrive();
    void stopTestDrive();
    bool testDriving() const { return testDrive_ != nullptr; }

    // one block: renders frames stereo samples into l / r
    void render(const Inputs& in, float* l, float* r, int frames);
    const Readout& readout() const { return readout_; }

private:
    void speedMix(float* l, float* r, int frames, float kmh);
    void lean(float* l, float* r, int frames, float lateral);
    void limit(float* l, float* r, int frames);

    int sr_;
    Sound sound_ = Sound::V8;
    std::unique_ptr<LayeredVoice> voices_[4];
    std::unique_ptr<PatchVoice> patch_;
    std::unique_ptr<PatchVoice> oldPatch_;   // fading out under patch_ (setPatch)
    float xfade_ = 1;                        // 0..1 into the crossfade
    std::vector<float> xl_, xr_;             // the old patch's block
    EngineState lastSt_;                     // what the voice was last given, for a new patch's warm-up
    float lastPedal_ = 0, lastAccel_ = 0, lastMotor_ = 0, lastYaw_ = 0;
    bool lastRev_ = false;
    bool haveLast_ = false;
    SoundInfo patchInfo_{};
    DriveMix mix_{0,0,0,0,0,0,0,0};
    DriveResponse response_;
    float pressFrom_ = 0, lastPressPedal_ = 0;   // the pedal a press is measured from
    CabinMix cabin_;
    Effects effects_;
    Tires tires_;
    Eq eq_;
    std::unique_ptr<Dct> dct_;
    NeutralRev neutral_;
    Effort effort_;
    std::unique_ptr<TestDrive> testDrive_;
    float volume_ = 0.8f, fade_ = 0;
    bool gearshifts_ = true, active_ = true, chimed_ = false;
    int shiftsSeen_ = -1, downSeen_ = -1;
    float directLoad_ = 0, directRpm_ = 0;
    float voiceDb_ = 0;
    float cutGain_ = 1, speedMix_ = 0, lean_ = 0;
    Biq tiltL_, tiltR_;
    // look-ahead limiter
    int la_;
    std::unique_ptr<float[]> delayL_, delayR_, minVal_, avgBuf_;
    std::unique_ptr<long long[]> minIdx_;
    int delayPos_ = 0, minHead_ = 0, minCount_ = 0, avgPos_ = 0;
    double avgSum_;
    long long sampleIdx_ = 0;
    float limitGain_ = 1;
    Readout readout_;
    // cruise settle
    bool cruiseSettle_ = true;
    float cruisePedal_ = 0, steadyT_ = 0, idleT_ = 0, cruiseGain_ = 1, settlePrev_ = 1, life_ = 0;
    Wander lifeLoad_, lifeRpm_;
};

}  // namespace sc
