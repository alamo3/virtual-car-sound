// A sound's character in a few qualities you'd say out loud -- loudness, depth, brightness,
// roughness, whine, crackle -- measured from audio (the patch's or a recording's), and which of a
// patch's controls move each one (measured too: the patch rendered through the standard drive with
// each control nudged). No UI here: tested.
#pragma once

#include <array>
#include <atomic>
#include <string>
#include <vector>

#include "document.h"

namespace character {

enum Q { LOUD, DEPTH, BRIGHT, ROUGH, WHINE, CRACKLE, NQ };
struct Quality {
    const char* name;      // "brightness"
    const char* what;      // what's measured
    const char* more;      // "brighter"
    const char* less;      // "darker"
    float notable;         // a difference this big (dB) is worth saying
};
const Quality& quality(int q);

// all in dB: LOUD the level; DEPTH below 200 Hz and BRIGHT above 3 kHz, each against the whole;
// ROUGH how much one firing differs from the next (20 log10 of the spread); WHINE how far the
// strongest single tone stands above what's around it; CRACKLE the peaks against the level
struct Measure { std::array<float, NQ> v{}; bool valid = false; };
Measure measure(const float* x, size_t n, int sr);
std::string roughPercent(float roughDb);   // "12 %"

// the standard drive's stretches the patch is measured over
enum Window { CRUISE, PULL, OFF, NWIN };
const char* windowName(int w);              // "cruising", "pulling hard", "off the pedal"
using DriveMeasure = std::array<Measure, NWIN>;
// the patch (JSON text) through the standard drive, measured over each window
bool measureDrive(const std::string& text, const std::string& baseDir, DriveMeasure* out, std::string* err);

// a control that can be nudged: a knob, or a field of a node or control
struct Candidate {
    std::string label;     // "knob depth", "fire.decay"
    std::string knob;      // a knob's name, or
    std::string obj, field;   // "node:fire" / "control:crackle", "decay"
};
std::vector<Candidate> candidates(const Value& root);
// nudges it one step up (dir 1) or down (-1): a knob 15 % of its range, a field x1.25 / 1.25
// (an expression wrapped {"mul": [it, 1.25]}, or its wrapper's factor changed). False if it can't be.
bool nudge(Value& root, const Candidate& c, int dir);

struct Effect { Candidate c; std::array<std::array<float, NQ>, NWIN> delta{}; };   // one step up
// every candidate's effect on every quality in every window (cancel: stop early). Runs a render a
// candidate, in parallel.
bool measureEffects(const Value& root, const std::string& baseDir, DriveMeasure* base,
                    std::vector<Effect>* out, std::string* err, std::atomic<bool>* cancel = nullptr, std::atomic<int>* done = nullptr);

}  // namespace character
