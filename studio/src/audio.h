// The studio's sound: the car's engine (soundcore's Engine, exactly as the car runs it) on the
// computer's sound device, fed by a simulated car. The UI thread changes the engine only while
// holding `mu`; the audio callback holds it for each block.
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include <string>
#include <thread>

#include "drive.h"
#include "engine.h"

struct ma_device;

enum class CarMode { DRIVE, STANDARD, REV, HOLD };

// set by the UI, read by the audio thread
struct CarControls {
    std::atomic<int> mode{(int)CarMode::DRIVE};
    std::atomic<float> pedal{0}, brake{0}, rev{0}, yaw{0};   // the pedal 0..1, brakes 0..1, rev throttle 0..1, cornering rad/s
    // hold steady: a fixed speed, load and (unless the gearbox picks them) revs, to listen to one state at length
    std::atomic<float> holdKmh{60}, holdLoad{0.3f}, holdRpm{3000};
    std::atomic<bool> holdAutoRpm{false};
    std::atomic<bool> gearshifts{true}, settle{false}, paused{false}, reverse{false};
    std::atomic<float> volume{0.8f};
    std::atomic<int> listen{(int)sc::Sound::PATCH};          // the patch, or a built-in sound to compare with
    std::atomic<bool> restart{false};                         // the standard drive from the top
    // the app's test drive (pull away, hard to 100, lift, brake), run once over whichever drive is
    // on, which takes over again where it was when it's done (or stopped)
    std::atomic<bool> testStart{false}, testStop{false}, testRepeat{false};
};

// what the audio thread last saw, for the meters
struct CarSnapshot {
    sc::Readout ro;
    float pedal = 0, accel = 0, driveT = 0, cpu = 0;   // cpu: fraction of real time the engine took
    const char* stage = "";
    bool testDriving = false;
};

// a recording to compare the patch with (A/B), resampled to the studio's rate
struct Reference {
    std::vector<float> l, r;
    double meanSq = 0;      // over the whole file (mono)
    std::string path;
    double seconds() const { return (double)l.size() / 48000.0; }
};

class AudioHost {
public:
    static constexpr int SR = 48000;
    static constexpr int SCOPE = 1 << 15;

    AudioHost();
    ~AudioHost();
    // the sound device; with device false the engine still runs in real time, silently (screenshots, CI)
    bool start(bool device, std::string* err);
    void stop();

    std::mutex mu;
    sc::Engine engine;
    CarControls car;

    CarSnapshot snapshot();
    // the last n mono samples of the output (n <= SCOPE)
    void scope(float* dst, int n) const;
    long long written() const { return scopePos_.load(std::memory_order_relaxed); }

    void process(float* out, int frames);   // interleaved stereo (the device callback)

    // A/B: the reference plays (looped) instead of the patch while refListen is on, crossfaded over
    // 15 ms; the patch keeps running underneath. Matched: the reference is levelled to the patch's
    // loudness over the last few seconds (else it plays as it is, at the studio's volume), plus refTrimDb.
    void setReference(std::shared_ptr<const Reference> r);   // nullptr: none
    std::shared_ptr<const Reference> reference();
    std::atomic<bool> refListen{false}, refMatch{true};
    std::atomic<float> refTrimDb{0}, refSeek{-1};             // refSeek: seconds, taken by the next block
    std::atomic<float> refGainDb{0}, refPos{0}, patchDb{-120}; // readouts
    // the scope shows the tapped node (PatchVoice::setTap) instead of what's heard
    std::atomic<bool> scopeTap{false};

    // plots: the values (PatchVoice::trace paths) recorded every block, the last PLOT blocks (~11 s)
    static constexpr int PLOT = 2048;
    void setPlots(const std::vector<std::string>& paths);   // keeps the history of those still there
    struct Plots { std::vector<std::string> paths; std::vector<std::vector<float>> v; int at = 0; };   // v[k][(at + i) % PLOT], oldest first
    Plots plots();

    // the last n samples (mono, n <= RECENT) the engine played, before any A/B with the reference
    static constexpr int RECENT = 4 * SR;
    std::vector<float> recent(int n);

private:
    sc::Inputs carStep(float dt);
    ma_device* dev_ = nullptr;
    std::thread fake_;
    std::atomic<bool> running_{false};
    // the simulated car
    float v_ = 0, pedal_ = 0, accel_ = 0, driveT_ = 0;
    int lastMode_ = -1, lastListen_ = -1;
    bool testing_ = false;   // a test drive (started here) is running
    sc::DriveSim sim_;
    CarSnapshot snap_;
    std::atomic<float> scope_[SCOPE];
    std::shared_ptr<const Reference> ref_;
    double refAt_ = 0, patchMs_ = 0;
    float mix_ = 0, refG_ = 1;
    std::atomic<long long> scopePos_{0};
    std::vector<std::string> plotPaths_;
    std::vector<std::vector<float>> plotHist_;
    int plotAt_ = 0;
    std::vector<float> recent_ = std::vector<float>(RECENT, 0.f);
    int recentAt_ = 0;
    long long recentN_ = 0;
};
