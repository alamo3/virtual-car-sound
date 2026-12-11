// The layered voices: several layers, each following its own control (gearbox revs and load,
// pedal, acceleration, speed, the car's own motor rpm). The V8 is Open Blue's piston V8
// (EngineVoice.kt); the others are ports of its HypercarVoice, JetVoice and WarpVoice.
#pragma once

#include <memory>

#include "dct.h"

namespace sc {

// V8 took the Flat-6's place (slot 0): hosts that still say "Flat-6" get the V8.
// PATCH: a voice loaded from a patch file (patch.h) -- Engine::loadPatch
enum class Sound { V8, HYPERCAR, TURBOFAN, WARP, PATCH };

struct SoundInfo {
    const char* name;
    float idle, redline;
    bool isEngine;     // makes its own fuel cuts / torque dips (no stutter from the output stage)
    bool hasGears;     // follows the gearbox (shift sound, limiter stutter)
};
const SoundInfo& info(Sound s);

class LayeredVoice {
public:
    explicit LayeredVoice(int sr) : sr_(sr) {}
    virtual ~LayeredVoice() = default;
    float volume = 0.8f;
    // once per block: the gearbox / engine state, the car's pedal, acceleration (m/s^2), motor rpm,
    // whether it's in reverse, and how fast it's turning (rad/s, + = left)
    void set(const EngineState& s, float pedal, float accel, float motorRpm, bool reversing = false, float yawRate = 0) {
        st_ = s; has_ = true; pedal_ = pedal; accel_ = accel; motorRpm_ = motorRpm; reversing_ = reversing; yaw_ = yawRate;
    }
    // renders frames stereo samples into l / r (overwriting them)
    virtual void render(float* l, float* r, int frames) = 0;
protected:
    static float speedNorm(float kmh) { return kmh / 160.f < 0 ? 0 : (kmh / 160.f > 1 ? 1 : kmh / 160.f); }
    int sr_;
    EngineState st_;
    bool has_ = false;
    float pedal_ = 0, accel_ = 0, motorRpm_ = 0, yaw_ = 0;
    bool reversing_ = false;
};

std::unique_ptr<LayeredVoice> makeVoice(Sound s, int sr);

}  // namespace sc
