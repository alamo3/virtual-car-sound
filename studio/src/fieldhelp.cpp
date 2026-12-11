// (docs/guide/build.py reads this table too: keep each entry {"type", "field", "text" "text"...},)
#include "fieldhelp.h"

#include <cstring>
#include <set>

#include "patch.h"

namespace {

struct Help { const char* type; const char* field; const char* text; };

const Help HELP[] = {
    // ---- the patch -----------------------------------------------------------------------------
    {"patch", "name", "The patch's name, shown in the studio and on the phone."},
    {"patch", "idle", "The engine's idle speed in rpm. Where the revs sit at rest, and the bottom of the rev range that "
                      "curves over rpm are drawn across. 700-1000 for most engines."},
    {"patch", "redline", "The highest rpm. The gearbox shifts up near it and the limiter cuts in at it; the top of the rev "
                         "range for curves over rpm. 6000-8500 for most petrol engines; an electric 'engine' can use any."},
    {"patch", "engine", "On: this is a combustion engine's sound, which makes its own fuel cuts on the limiter (it chops by "
                        "itself). Off: a designed sound, which the car dips briefly on the limiter and under shifts instead."},
    {"patch", "gears", "On: the car shifts through gears, and the revs rise and drop with each one. Off: one fixed gear, like "
                       "an electric car: the revs (and motorRpm) just follow the speed."},
    {"patch", "launch", "A recorded effect when you launch hard from low speed: none; ev (a build-up as you press, then a "
                        "bang at its end if the pedal is still nearly floored); boom (a sonic boom when you stamp on the pedal)."},
    {"patch", "trim", "The whole patch's output level, after everything else. Use it to match the patch's loudness to "
                      "others; 1 leaves it as it is, 0.5 is about 6 dB quieter."},
    {"patch", "clip", "A safety soft-clipper on the final mix, so stray peaks are rounded off instead of distorting the "
                      "speaker. The value is its drive: higher starts rounding sooner and squashes more. 1.3 only touches "
                      "peaks well over full scale (from about 2.5x); 0 turns it off."},
    {"patch", "highpass", "Takes away everything below this frequency from the whole mix. Rumble below ~30 Hz is felt more "
                          "than heard and eats loudness: 25-40 Hz cleans it up without thinning the sound. 0 turns it off."},

    // ---- osc -----------------------------------------------------------------------------------
    {"osc", "shape", "The waveform, which decides the colour: sine (pure, round, a hum), triangle (soft, mellow), square "
                     "(hollow, woody), saw (bright, full, brassy: the best to filter), pulse (thin, nasal; set its width with pw)."},
    {"osc", "freq", "The pitch, in Hz (cycles a second). Fixed, it sounds pasted on; tie it to the car (rpmHz, motorHz...) "
                    "and it rises and falls with it. 55-440 Hz is the low-to-middle range most car tones live in."},
    {"osc", "ratio", "Multiplies the pitch: 2 is an octave up, 0.5 an octave down, 1.5 a fifth up, 3 an octave and a fifth. "
                     "Use it to stack tones at musical steps from the same freq."},
    {"osc", "detune", "Shifts the pitch a little, in cents (100 cents is a semitone). Two oscillators a few cents apart beat "
                      "slowly against each other, which sounds wider and more alive: 3-15 cents is a gentle thickening."},
    {"osc", "gain", "Its level: 1 is full scale, 0 silent. Halving it is about 6 dB quieter. Several layers each at 0.2-0.4 "
                    "leave room to mix."},
    {"osc", "pw", "Pulse width, only for the pulse shape: how much of each cycle is high. 0.5 is a square (hollow); smaller "
                  "is thinner and more nasal; under 0.1 it's a buzz of clicks. Slowly moving it (an LFO) sounds rich and chorus-like."},
    {"osc", "fmAmount", "How far the signal wired into fm bends this oscillator's pitch, sample by sample (phase modulation). "
                        "0 is off; small amounts add a metallic or gritty edge, large ones turn it bell-like or noisy."},
    {"osc", "phase", "Where in its cycle it starts, 0..1. Matters only when it's mixed with another oscillator at the same "
                     "pitch (it sets how they line up); otherwise leave it at 0."},

    // ---- noise ---------------------------------------------------------------------------------
    {"noise", "color", "Which noise: white (equal at every frequency: bright hiss), pink (highs turned down: like rain, the "
                       "most natural), brown (highs turned down further: a deep rumble). Filter it to place it."},
    {"noise", "gain", "Its level: 1 is full scale. Noise is loud for its level and tiring: keep it underneath tonal layers."},
    {"noise", "seed", "Which random sequence it plays (0: one from the block's id). Two noise blocks with different seeds "
                      "don't line up, so they sound like two sources rather than one."},

    // ---- firings / misfire / pops / burst / pulses --------------------------------------------
    {"firings", "freq", "How many times a second the engine fires: the revs per second times the cylinders, divided by 2 "
                        "(rpmHz x 2 for a four, x 2.5 for a five, x 4 for a V8). Low enough at idle to hear as a rhythm; a "
                        "buzz at high revs."},
    {"firings", "gain", "Every firing's strength, before it's made into a sound."},
    {"firings", "jitter", "How unevenly the firings are spaced, as a fraction of the gap between them. 0 is machine-perfect; "
                          "0.02-0.08 sounds like a real engine; more sounds rough or broken."},
    {"firings", "ampJitter", "How much each firing's strength varies from the last. 0 is perfectly even; 0.1-0.3 is the "
                             "organic, lumpy sound of a real engine; more sounds like misfiring."},
    {"firings", "pattern", "The firings' strengths in turn, repeating: 1, 1, 1, 1 is even; 1, 0.8, 1, 0.9 makes one cylinder "
                           "weaker; an uneven pattern is the lope of a V8 or the warble of a five."},
    {"firings", "seed", "Which random sequence the jitter uses (0: one from the block's id)."},
    {"misfire", "chance", "The chance each firing is dropped, 0..1. A little (0.05-0.2) on the overrun is the burble when you "
                          "lift off; on all the time it sounds broken. Usually tied to overrun."},
    {"misfire", "seed", "Which random sequence picks the dropped firings (0: one from the block's id)."},
    {"pops", "chance", "The chance each firing bangs (fuel lighting in the exhaust), 0..1. Only the bangs come out. "
                       "0.02-0.2 on the overrun is lift-off crackle; more is a race car's popping."},
    {"pops", "gain", "How much louder a bang is than an ordinary firing (each bang varies a little below it). 2-5."},
    {"pops", "seed", "Which random sequence picks the bangs (0: one from the block's id)."},
    {"burst", "gain", "The level of each firing's sound."},
    {"burst", "decay", "How long each firing's sound lasts, in seconds. Very short (0.001-0.003) is a sharp tick or rasp; "
                       "longer (0.005-0.02) is a fuller thump. Too long and the firings blur into a drone."},
    {"burst", "attack", "How long each firing takes to rise, in seconds. 0 is an instant edge, the brightest and sharpest; a "
                        "few milliseconds softens it and takes the click off: darker, rounder."},
    {"burst", "noise", "What each firing is made of: 0 a clean click, 1 a burst of noise. A little noise sounds like real "
                       "combustion; all noise is a hiss on every firing."},
    {"burst", "seed", "Which random sequence the noise uses (0: one from the block's id)."},
    {"pulses", "freq", "Firings a second: rpm / 60 x cylinders / 2."},
    {"pulses", "gain", "Each pulse's level."},
    {"pulses", "decay", "How long each pulse lasts, in seconds: short is sharp, long is full (as burst's decay)."},
    {"pulses", "attack", "How long each pulse rises, in seconds: 0 is an instant edge (as burst's attack)."},
    {"pulses", "jitter", "Timing wobble, a fraction of the gap between pulses (as firings' jitter)."},
    {"pulses", "ampJitter", "Level wobble from pulse to pulse (as firings' ampJitter)."},
    {"pulses", "noise", "0 a click .. 1 a burst of noise, for each pulse."},
    {"pulses", "skip", "The chance a pulse is dropped: the burble off the pedal (as misfire)."},
    {"pulses", "boost", "The chance a pulse bangs: overrun pops (as pops)."},
    {"pulses", "boostGain", "How much louder a bang is."},
    {"pulses", "boostDecay", "How long a bang lasts, in seconds (0: as long as the others). Shorter is a sharper crack."},
    {"pulses", "pattern", "The pulses' levels in turn, repeating (as firings' pattern)."},
    {"pulses", "seed", "Which random sequence it uses (0: one from the block's id)."},

    // ---- sample / loops ------------------------------------------------------------------------
    {"sample", "file", "The WAV to play (16-bit), found next to the patch or in the project's sounds folder."},
    {"sample", "loop", "On: it plays over and over. Off: it plays once each time one of its events fires."},
    {"sample", "on", "The events that start it from the beginning (and it waits silent for the first). None: it plays from the start."},
    {"sample", "rate", "Playback speed: 1 as recorded, 2 twice as fast and an octave up, 0.5 half and an octave down. Tie it "
                       "to the revs and a recording follows the engine (like tape: its whole character moves with it)."},
    {"sample", "gain", "Its level."},
    {"loops", "loops", "The recordings, each made at a steady rpm. The engine's revs crossfade between the nearest two, so "
                       "more recordings across the range sound smoother."},
    {"loops", "mode", "How a recording is moved to the revs: grains (small pieces in step with the firings: its resonances "
                      "stay put, most natural), orders (rebuilt from its harmonics: very clean), tape (sped up and slowed down: "
                      "everything moves, the simplest)."},
    {"loops", "rpm", "The revs it plays at (default: the engine's). Override it to make the recordings follow something else."},
    {"loops", "pitch", "Multiplies the revs it plays at: 2 sounds like twice the revs."},
    {"loops", "gain", "Its level."},
    {"loops", "formant", "How much the recording's body (its resonances) stays where it was recorded as the pitch moves: 1 "
                         "stays, natural; 0 moves with the pitch, like tape (chipmunk-like when sped up)."},
    {"loops", "scatter", "grains: how far, in firings, each grain is taken from where it should be, at random. More is "
                         "smoother and less repetitive; too much smears it."},
    {"loops", "life", "A slow, small wander of pitch and level, so a held rev doesn't sound frozen. 0 off, 1 as designed."},
    {"compressor", "threshold", "The level (dBFS) above which it starts holding the sound down. Lower: it works on more of the sound."},
    {"compressor", "ratio", "How hard it holds down what's over the threshold: 4 means 4 dB louder in comes out 1 dB louder. 1 does nothing; 20 is a limiter."},
    {"compressor", "attack", "How fast it clamps down, in milliseconds. Under 1 ms catches each firing's peak (punchy, dense); 10+ lets the peaks through."},
    {"compressor", "release", "How fast it lets go, in milliseconds. About 10 recovers between firings (a racing game's engine); 100+ evens out whole phrases."},
    {"compressor", "makeup", "dB added after, to win back the level it took."},
    {"compressor", "gain", "Its level, as a multiplier."},
    {"sweep", "file", "The recording of the revs climbing (or falling) steadily: a racing game's rev sweep, or your own. "
                      "A 16-bit PCM WAV, its path relative to the patch."},
    {"sweep", "cycles", "A text file listing where each engine cycle (two turns) starts in the sweep, as sample numbers, "
                        "one a line. Each cycle's revs come from its length, and the one recorded nearest the revs wanted is played."},
    {"sweep", "rpm", "The revs to play it at. Normally the engine's own; set it to play something else."},
    {"sweep", "gain", "Its level, as a multiplier."},
    {"sweep", "xfade", "How much each cycle overlaps the next as they're joined, as a fraction of a cycle. 0.05 joins "
                       "them almost edge to edge (crisp); more blurs the joins (smoother, softer)."},
    {"sweep", "walk", "How many cycles either side of the right one it may pick from, at random. 0 always repeats the "
                      "same cycle, which buzzes like a loop; 2 to 4 sounds like a real engine's cycle-to-cycle variation."},
    {"sweep", "seed", "Where its randomness starts (0: from its id). Two sweeps with the same seed walk alike."},
    {"loops", "sync", "tape only. Tick it when each recording is a whole number of engine cycles and already loops without "
                      "a join, with its exact rpm written on it, as in a game's loop set. All the recordings are then played off "
                      "one count of the engine's cycles, so two crossfading stay in step cycle for cycle (and with a sweep block "
                      "on the same revs), and no join is made at the loop point."},
    {"loops", "exact", "Tick it when the rpm written on each recording is exact, as in a game's loop set. The revs of "
                       "each recording are then looked for within 1.5 % of its label instead of 10 %: an engine with many "
                       "cylinders repeats at several nearby lengths, and the wrong one can win, which plays that recording "
                       "at the wrong pitch (it beats against its neighbours)."},
    {"loops", "blend", "How much of the gap between two neighbouring recordings they're crossfaded over, around its middle. "
                       "1: the whole gap (smooth, but two takes heard together partly cancel each other's harmonics, which "
                       "sounds hollow and phasey). 0.3: each recording plays alone most of the time and they swap quickly "
                       "near the middle (fuller, but a difference between takes is heard as a change)."},
    {"loops", "steady", "orders: 0 plays every engine cycle as recorded (lively); 1 plays one average cycle over and over (an "
                        "organ-like, perfectly steady tone)."},
    {"loops", "half", "orders: the level of the half-orders, the uneven, lumpy part of an engine's sound. 0 smooth, 1 as recorded."},
    {"loops", "follow", "How far the pitch follows the revs away from each recording's own: 1 fully, 0.5 half as far (in octaves)."},
    {"loops", "clean", "0..1: turns down everything but steady tones (hiss, crackle). For tonal recordings like an EV whine; "
                       "not for combustion engines."},
    {"loops", "cylinders", "Firings per two turns, used to cut grains in step with the firings. 2 (once a turn) is safe for any engine."},
    {"loops", "grain", "grains: each grain's length, in firings. Longer keeps more of the recording's movement; shorter is smoother."},
    {"loops", "orders", "orders: the most harmonics rebuilt per recording. More is more faithful and costs more."},
    {"loops", "seed", "Which random sequence the grains use (0: one from the block's id)."},

    // ---- filter / resonator / shaper / delay ---------------------------------------------------
    {"filter", "mode", "What it does: lowpass (keeps the lows: darker, muffled), highpass (keeps the highs: thinner, "
                       "smaller), bandpass (keeps one band: telephone, whistle, wind), peak (a bump or dip at freq), lowshelf / "
                       "highshelf (tilt the bass or the treble up or down)."},
    {"filter", "stages", "How many copies in a row (1-4): each makes the slope steeper. 1 is gentle (12 dB an octave), 4 a "
                         "hard wall. With a high q, more stages ring more."},
    {"filter", "freq", "Where it acts, in Hz: a lowpass's cutoff (above it is turned down), a peak's centre. Tie it to load "
                       "and the sound opens up as you push: the most useful move in car sound."},
    {"filter", "q", "How sharp it is. Around 0.7 is smooth and neutral; 2-5 adds a ringing peak at freq (nasal, vocal); "
                    "higher whistles. For peak, higher q is a narrower bump."},
    {"filter", "gain", "Only for peak and shelves: how much it boosts (+) or cuts (-) there, in dB. +6 is clearly louder "
                       "there; -12 nearly removes it."},
    {"resonator", "ratios", "The modes it rings at, as multiples of freq: whole numbers sound tonal (a pipe), uneven ones "
                            "metallic (a body, a bell)."},
    {"resonator", "levels", "How loud each mode rings, in the same order as ratios."},
    {"resonator", "freq", "Its lowest mode, in Hz. Fixed, it's a body with a fixed size (an exhaust's resonance); tied to the "
                          "revs, it sweeps (and with a long decay, whines)."},
    {"resonator", "decay", "How long it rings after each strike, in seconds. 0.005-0.03 colours the sound like a pipe; "
                           "0.1 and up rings out like a bell or a whine."},
    {"resonator", "gain", "Its level."},
    {"shaper", "mode", "How it distorts: tanh (rounds the peaks: warm, like a pushed amp), hard (clips them flat: harsher), "
                       "fold (folds them back: metallic), asym (bends one side more: even harmonics, an exhaust's growl), "
                       "soft (a game engine's distortion: here drive is its level, 0.1 gentle to 0.9 hard)."},
    {"shaper", "dcblock", "Removes any offset from the input first, so the distortion stays even. Leave it on."},
    {"shaper", "drive", "How hard it's pushed: 1 is barely touched, 2-4 adds colour and grit, 10 and up is heavy distortion. "
                        "Tie it to load for grit that comes with effort."},
    {"shaper", "bias", "asym only: how lopsided. 0 is even, 0.2-0.5 a throaty growl, more is fuzzy and buzzy."},
    {"shaper", "mix", "How much of the distorted sound you hear against the clean: 1 all distorted, 0.3 a touch of grit."},
    {"shaper", "gain", "Its output level. Distortion makes things louder: turn this down to compare fairly."},
    {"delay", "max", "The longest the delay can be, in ms (memory set aside for it). Set it just above the longest time you'll use."},
    {"delay", "time", "How long until the repeat, in ms. 1-10 ms blurs into a tone (a comb: a tube, a pipe; its pitch is "
                      "1000 / time Hz); 20-50 a doubling; longer, separate echoes."},
    {"delay", "feedback", "How much of each repeat is fed back for another, -0.99..0.99. 0 is one repeat; 0.5 several, "
                          "fading; near 1 rings for a long time. Negative gives a hollower, odd-harmonic tone."},
    {"delay", "mix", "How much of the delayed sound you hear against the original: 0 none, 0.5 equal, 1 only the delay."},
    {"delay", "damp", "A lowpass in the feedback, in Hz: each repeat gets darker. Lower sounds softer and more natural; 20000 is off."},
    {"delay", "gain", "Its output level."},

    // ---- amp / stack / follow / space / output -------------------------------------------------
    {"amp", "gain", "Its level: multiplies what comes in. Put an envelope or automation here to shape a sound's volume."},
    {"amp", "bias", "With something wired into mod: 1 is amplitude modulation (the level pulses with mod: tremolo, a "
                    "throb), 0 is ring modulation (only the sum and difference of the two: metallic, clangorous). In between, a mix."},
    {"stack", "shape", "The waveform of every partial: sine (smooth, organ-like) to saw (rich, brassy)."},
    {"stack", "ratios", "The partials, as multiples of freq: 1, 2, 3 is a full tone; 1, 1.5, 2 a fifth and an octave (a power "
                        "chord); 1, 1.25, 1.5 a major chord (sweet, can sound musical rather than mechanical)."},
    {"stack", "levels", "Each partial's level, in the same order: higher partials quieter sounds natural."},
    {"stack", "voices", "How many slightly detuned copies of each partial, 1-4. More is wider and lusher (and smoother); 1 is "
                        "pure and focused."},
    {"stack", "freq", "The pitch of the first partial, in Hz. Tie it to motorHz or rpmHz to follow the car."},
    {"stack", "spread", "How far apart the voices are tuned, in cents. 5-15 is a gentle shimmer; 30 and up is a wide, "
                        "slightly out-of-tune chorus."},
    {"stack", "gain", "Its level."},
    {"follow", "attack", "How fast it follows when its input gets louder, in seconds. Short (0.001-0.01) catches each "
                         "firing; longer follows only the overall level."},
    {"follow", "release", "How fast it falls when its input gets quieter, in seconds. Short follows every beat; long smooths "
                          "it into a slow level."},
    {"follow", "gain", "Scales the result. Negative (-1) turns it upside down: wired to an amp with bias 1, one sound ducks "
                       "another (gets quieter when it's loud)."},
    {"space", "maxSize", "The biggest size it can grow to (memory set aside). Set just above the largest size you'll use."},
    {"space", "size", "How big the space is: 0.1 a car's cabin, 0.5 a small room, 1 a room, 2 a hall. Bigger sounds further away."},
    {"space", "decay", "How long it rings, in seconds to fade 60 dB. A cabin 0.2-0.5; a room 0.5-1.5; a hall 2+."},
    {"space", "damp", "Each reflection gets darker above this, in Hz: low is soft furnishings, high is hard, bright walls."},
    {"space", "mix", "How much of the space you hear against the dry sound. Inside a car, keep it low (0.1-0.25)."},
    {"space", "gain", "Its output level."},
    {"output", "gain", "This output's level in the mix: the final fader for everything wired into it."},
    {"output", "pan", "Left (-1) to right (1); 0 centred. A slow small wander here (a few %) makes a sound feel less fixed."},

    // ---- controls ------------------------------------------------------------------------------
    {"value", "value", "A named expression: say it once (\"push\": load, smoothed) and use the name anywhere. Change it "
                       "here and every block using it follows."},
    {"lfo", "rate", "How many cycles a second. Under 1 is slow breathing; 2-6 a wobble or tremolo; faster a flutter."},
    {"lfo", "shape", "The wave it moves in: sine (smooth), triangle (even back and forth), square (jumps between two), saw (ramps up and drops)."},
    {"lfo", "phase", "Where in its cycle it starts, 0..1. Two LFOs at the same rate with different phases move out of step."},
    {"wander", "rate", "How many times a second it glides to a new random place. 0.2-1 is a slow, organic drift; faster is restless."},
    {"wander", "seed", "Which random path it takes (0: one from its id). Two wanders with different seeds move independently."},
    {"env", "on", "The events that open it: each starts the attack and keeps it open for hold seconds. Tick any number."},
    {"env", "gate", "Holds it open while this is above 0.5 (pedal, load, speed...), like holding a key down; it releases "
                    "when it drops. Scale the source up (pedal x 10) to open it on a light touch."},
    {"env", "attack", "How long it takes to rise to full, in seconds. Short (under 0.01) is a hit; long (0.1+) a swell."},
    {"env", "hold", "How long an event keeps it open, in seconds, after it reaches full (a gate holds it as long as it's open)."},
    {"env", "decay", "With a sustain: how long it falls from full to the sustain level. Without: how long it falls to silence. Seconds, to within 1 %."},
    {"env", "sustain", "The level it settles at while open, 0..1. 1 (or none) stays at full; 0.3-0.6 is a burst then a held "
                       "level, like most real sounds."},
    {"env", "release", "How long it fades to silence once it closes, in seconds (none: as its decay). Short is abrupt; long trails away."},
    {"random", "on", "The events that pick a new random value. Each shift, pop or lift-off a little different."},
    {"random", "rate", "Also picks a new value this many times a second (0: only on events)."},
    {"random", "seed", "Which random sequence (0: one from its id)."},
};

}  // namespace

const char* fieldHelp(const std::string& type, const std::string& field) {
    for (auto& h : HELP) if (type == h.type && field == h.field) return h.text;
    return nullptr;
}

using sc::json::Value;

const char* fieldUnused(const Value& obj, const std::string& field) {
    const Value* ty = obj.get("type");
    if (!ty || !ty->isStr()) return nullptr;
    auto choice = [&](const char* k, const char* def) { const Value* m = obj.get(k); return m && m->isStr() ? m->str : std::string(def); };
    if (ty->str == "osc" && field == "pw" && choice("shape", "sine") != "pulse")
        return "only a pulse has a width (square is a pulse fixed at 0.5); set shape to pulse";
    if (ty->str == "filter" && field == "gain") {
        const std::string m = choice("mode", "lowpass");
        if (m != "peak" && m != "lowshelf" && m != "highshelf") return "only peak and shelf modes boost or cut; this mode only filters";
    }
    if (ty->str == "shaper" && field == "bias" && choice("mode", "tanh") != "asym") return "only asym is lopsided; set mode to asym";
    return nullptr;
}


std::vector<std::string> lintPatch(const Value& root) {
    std::vector<std::string> out;
    auto str = [](const Value* v) { return v && v->isStr() ? v->str : std::string(); };
    std::set<std::string> fed;   // nodes something takes in (directly)
    const Value* nodes = root.get("nodes");
    auto wiredIds = [&](const Value& v, auto&& self) -> void {
        if (v.isStr()) fed.insert(v.str);
        else if (v.isArr()) for (auto& x : v.arr) self(x, self);
        else if (v.isObj()) { if (const Value* f = v.get("from"); f && f->isStr()) fed.insert(f->str); }
    };
    for (const char* list : {"nodes", "controls"}) {
        const Value* l = root.get(list);
        if (!l || !l->isArr()) continue;
        const bool isNode = std::strcmp(list, "nodes") == 0;
        for (auto& n : l->arr) {
            const std::string id = str(n.get("id")), type = str(n.get("type"));
            const sc::PatchType* t = nullptr;
            for (auto& x : isNode ? sc::patchNodeTypes() : sc::patchControlTypes()) if (type == x.type) t = &x;
            if (!t) continue;
            for (auto& kv : n.obj) {
                const std::string& k = kv.first;
                if (k == "id" || k == "type" || k == "ui" || k == "comment") continue;
                bool known = false, input = false;
                for (auto& f : t->fields) known |= k == f.name;
                for (auto* i : t->inputs) if (k == i) { input = true; wiredIds(kv.second, wiredIds); }
                if (!known && !input) out.push_back(id + "." + k + ": a " + type + " has no setting '" + k + "' (it's ignored)");
                else if (const char* why = fieldUnused(n, k)) out.push_back(id + "." + k + " does nothing: " + why);
            }
        }
    }
    // nodes no output hears (through any chain)
    if (nodes && nodes->isArr()) {
        std::set<std::string> heard;
        std::vector<std::string> todo;
        for (auto& n : nodes->arr) if (str(n.get("type")) == "output") todo.push_back(str(n.get("id")));
        while (!todo.empty()) {
            std::string id = todo.back();
            todo.pop_back();
            if (!heard.insert(id).second) continue;
            for (auto& n : nodes->arr) {
                if (str(n.get("id")) != id) continue;
                fed.clear();
                for (auto& kv : n.obj) {
                    const sc::PatchType* t = nullptr;
                    for (auto& x : sc::patchNodeTypes()) if (str(n.get("type")) == x.type) t = &x;
                    if (t) for (auto* i : t->inputs) if (kv.first == i) wiredIds(kv.second, wiredIds);
                }
                for (auto& f : fed) todo.push_back(f);
            }
        }
        for (auto& n : nodes->arr)
            if (!heard.count(str(n.get("id")))) out.push_back(str(n.get("id")) + " isn't heard: nothing that reaches an output takes it in");
    }
    return out;
}
