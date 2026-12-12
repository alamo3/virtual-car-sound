#include "voices.h"

namespace sc {

std::unique_ptr<LayeredVoice> makeV8(int sr);
std::unique_ptr<LayeredVoice> makeHypercar(int sr);
std::unique_ptr<LayeredVoice> makeJet(int sr);
std::unique_ptr<LayeredVoice> makeWarp(int sr);

// name, idle, redline (the gearbox's rev range for the sound), engine?, gears?  -- as EngineSound
const SoundInfo& info(Sound s) {
    static const SoundInfo table[] = {
        {"V8", 700.f, 6800.f, true, true},
        {"Hypercar", 1000.f, 9000.f, false, true},
        {"Turbofan", 1000.f, 7000.f, false, false},
        {"Warp bubble", 900.f, 6900.f, false, false},
        {"Patch", 900.f, 7000.f, false, true},    // the loaded patch's own, through Engine::soundInfo()
    };
    return table[(int)s];
}

std::unique_ptr<LayeredVoice> makeVoice(Sound s, int sr) {
    switch (s) {
        case Sound::V8: return makeV8(sr);
        case Sound::HYPERCAR: return makeHypercar(sr);
        case Sound::TURBOFAN: return makeJet(sr);
        case Sound::WARP: return makeWarp(sr);
        case Sound::PATCH: return nullptr;      // from a file: loadPatch
    }
    return nullptr;
}

}  // namespace sc
