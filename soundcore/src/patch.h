// Patches: a voice described as data (a JSON graph) instead of code, so a sound can be designed
// in the studio and played unchanged by every host. A patch has
//  - sources: the car's state each block (rpm, load, pedal, kmh, accel, overrun, shifting, ...)
//  - knobs:   named macro controls of its own, turned live by the studio or the phone
//  - controls: block-rate modulators -- lfo, wander, envelopes and random values fired by the
//              gearbox's events (shift, downshift, liftoff, limiter, cut, gear)
//  - nodes:   the audio graph -- oscillators, noise, firing pulses, samples, filters, resonators,
//             shapers, delays, amps -- ending in one or more outputs (summed to stereo)
// Every parameter is an expression of the sources: a number, a source's name, or a mapping
// ({"src", "pow", "curve", "scale", "offset", "clamp", "smooth"}) or a combination of them
// ({"mul" | "add" | "min" | "max": [...]}). The format is documented in patches/README.md.
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "voices.h"

namespace sc {

struct PatchInfo {
    std::string name = "Patch";
    float idle = 900.f, redline = 7000.f;   // the gearbox's rev range
    bool isEngine = false;                  // makes its own fuel cuts (no stutter from the output stage)
    bool hasGears = true;                   // follows the gearbox (shift sound, limiter stutter)
    std::string launch;                     // "", "ev" or "boom": the launch effect it gets
};

struct PatchKnob {
    std::string name;
    float min = 0.f, max = 1.f, def = 0.f;
};

// what a patch can say, for editors (the studio) and docs: every node and control type, its
// inputs and its fields. tests/test_core.cpp checks the compiler takes every field listed here.
struct PatchField {
    enum Kind { EXPR, NUMBER, CHOICE, FLAG, NUMBERS, EVENTS, TEXT, LOOPS } kind;   // LOOPS: [{file, rpm, gain}]
    const char* name;
    float def;                 // EXPR / NUMBER / FLAG (0 / 1)
    const char* choices;       // CHOICE: "a|b|c" (the first is the default); NUMBERS: the default list, "1, 2"; EXPR: a default that isn't a number ("rpm")
    const char* help;
};
struct PatchType {
    const char* type;
    const char* help;
    std::vector<const char*> inputs;   // audio inputs (nodes); "in" first where there is one
    bool hasOutput;                    // feeds other nodes (all but output)
    std::vector<PatchField> fields;
};
struct PatchSource { const char* name; const char* help; };
const std::vector<PatchType>& patchNodeTypes();
const std::vector<PatchType>& patchControlTypes();
const std::vector<PatchSource>& patchSources();
const std::vector<const char*>& patchEvents();

class PatchGraph;   // the compiled graph (patch.cpp)

class PatchVoice : public LayeredVoice {
public:
    PatchVoice(int sr, std::unique_ptr<PatchGraph> g);
    ~PatchVoice() override;
    void render(float* l, float* r, int frames) override;

    const PatchInfo& info() const;
    const std::vector<PatchKnob>& knobs() const;
    // turns a knob (any thread; it takes effect from the next block). False if there's no such knob.
    bool setKnob(const std::string& name, float value);
    // the value of a source or control after the last block (for meters); NaN if unknown
    float probe(const std::string& name) const;
    // the value a field, or one of its terms or steps, gave in the last block (for plots):
    // "node:fire.attack", "node:fire.attack/1" (its second term; "/src" a nested expression),
    // "node:fire.attack#curve" (after its curve; #base before any step). A source's, knob's or
    // control's name works too. NaN if there's no such thing (or a node that isn't heard).
    float trace(const std::string& path) const;
    // every source, knob and control, in order (what probe() can read)
    const std::vector<std::string>& names() const;
    // changes a field that is a plain number while it plays, without recompiling (so no reset, no
    // click): "node:<id>.<field>" or "control:<id>.<field>". Any thread. False if that field
    // isn't a plain number in this patch (change the patch and recompile instead).
    bool setConstant(const std::string& key, float value);

    // monitoring, for the studio (any thread; from the next block):
    //  solo: hear only this node ("" for all) -- an output as it is panned, any other node centred,
    //        through the patch's own master stage (highpass, clip, trim). False if no such node
    //        reaches an output (nodes that don't aren't run).
    //  mute: this node gives silence (so does everything it feeds, as far as it's fed by it)
    //  tap:  copy this node's signal (before any output's gain) where tapped() can read it
    bool setSolo(const std::string& id);
    bool setMute(const std::string& id, bool muted);
    //  bypass: this node passes its input straight through, as if it weren't there (it keeps
    //          running underneath; crossfaded over ~10 ms). False for a node with no input to pass
    //          (a source) and for an output.
    bool setBypass(const std::string& id, bool on);
    bool canBypass(const std::string& id) const;
    bool setTap(const std::string& id);
    // fires an event (patchEvents()) in the next block, as if the car had made it: to hear a
    // shift's or a door's sound on demand. False if there's no such event.
    bool fire(const std::string& event);
    // the tapped node's signal over the last render() call (n frames), or nullptr if nothing's tapped
    const float* tapped(int* n) const;

private:
    std::unique_ptr<PatchGraph> g_;
    std::vector<float> tap_ = std::vector<float>(48000, 0.f);   // up to a second a render() call
    int tapN_ = 0;
};

// compiles a patch from its JSON text; baseDir is where its sample files are found.
// nullptr, with the reason in err (naming the node and parameter), if it doesn't compile.
std::unique_ptr<PatchVoice> compilePatch(const std::string& text, int sr, const std::string& baseDir, std::string* err);
// the same from a file (samples relative to the file)
std::unique_ptr<PatchVoice> loadPatch(const std::string& path, int sr, std::string* err);

}  // namespace sc
