// The course. Each lesson starts from its own small patch, so nothing you've made is changed; each
// step's check reads the patch, so it ticks itself off as you do it however you do it.
#include "lessons.h"

#include <algorithm>
#include <cmath>

#include "wires.h"

namespace learn {

std::string str(Document& d, const std::string& id, const char* field) {
    Value* n = d.node(id);
    if (!n) n = d.control(id);
    const Value* v = n ? n->get(field) : nullptr;
    return v && v->isStr() ? v->str : "";
}

float num(Document& d, const std::string& id, const char* field, float def) {
    Value* n = d.node(id);
    if (!n) n = d.control(id);
    const Value* v = n ? n->get(field) : nullptr;
    return v && v->isNum() ? (float)v->num : def;
}

bool follows(Document& d, const std::string& id, const char* field, const std::string& src) {
    Value* n = d.node(id);
    if (!n) n = d.control(id);
    const Value* v = n ? n->get(field) : nullptr;
    if (!v) return false;
    const std::string j = sc::json::write(*v);
    if (j.find("\"" + src + "\"") != std::string::npos) return true;
    // through a named value: "motor" -> its value mentions src
    for (auto& c : d.controls().arr)
        if (const Value* i = c.get("id"); i && i->isStr() && j.find("\"" + i->str + "\"") != std::string::npos && i->str != id)
            if (follows(d, i->str, "value", src)) return true;
    return false;
}

bool modulatedBy(Document& d, const std::string& id, const char* field, const std::string& type) {
    for (auto& c : d.controls().arr) {
        const Value* i = c.get("id");
        const Value* t = c.get("type");
        if (i && i->isStr() && t && t->isStr() && t->str == type && follows(d, id, field, i->str)) return true;
    }
    return false;
}

bool wired(Document& d, const std::string& id, const char* port, const std::string& from) {
    Value* n = d.node(id);
    if (!n) return false;
    auto w = wiredTo(*n, port);
    return std::find(w.begin(), w.end(), from) != w.end();
}

namespace {

Value parse(const char* json) { Value v; sc::json::parse(json, v); return v; }
void set(Document& d, const std::string& id, const char* field, const char* json) {
    Value* n = d.node(id);
    if (!n) n = d.control(id);
    if (n) jset(*n, field, parse(json));
}
void addNode(Document& d, const char* json) {
    Value v = parse(json);
    const Value* i = v.get("id");
    if (i && !d.node(i->str)) d.nodes().arr.push_back(v);
}
void addControl(Document& d, const char* json) {
    Value v = parse(json);
    const Value* i = v.get("id");
    if (i && !d.control(i->str)) d.controls().arr.push_back(v);
}
void wire(Document& d, const std::string& id, const char* port, const std::string& from) {
    Value* n = d.node(id);
    if (!n) return;
    auto w = wiredTo(*n, port);
    if (std::find(w.begin(), w.end(), from) == w.end()) { w.push_back(from); setWired(*n, port, w); }
}
void unwire(Document& d, const std::string& id, const char* port, const std::string& from) {
    Value* n = d.node(id);
    if (!n) return;
    auto w = wiredTo(*n, port);
    w.erase(std::remove(w.begin(), w.end(), from), w.end());
    setWired(*n, port, w);
}
bool near(float a, float b, float tol) { return !std::isnan(a) && std::fabs(a - b) <= tol; }

// a car the lessons share: an engine's revs, gears, a pedal; quiet and safe levels
const char* CAR = R"("idle": 900, "redline": 6500, "trim": 1, "clip": 1.3, "highpass": 25,)";
std::string patch(const char* name, const char* body) { return std::string("{\n  \"name\": \"") + name + "\",\n  " + CAR + "\n" + body + "\n}\n"; }

std::vector<Lesson> build() {
    std::vector<Lesson> L;

    // ------------------------------------------------------------------------------------------
    L.push_back({"1. Start here: how the studio works",
        "Find your way round: what you hear, how to drive the car, how to change a block.",
        patch("Lesson 1", R"(  "nodes": [
    {"id": "tone", "type": "osc", "shape": "saw", "freq": {"src": "rpmHz", "scale": 1}, "gain": 0.25, "ui": {"x": 40, "y": 80}},
    {"id": "soft", "type": "filter", "mode": "lowpass", "in": "tone", "freq": 900, "ui": {"x": 320, "y": 80}},
    {"id": "out", "type": "output", "in": "soft", "ui": {"x": 600, "y": 80}}
  ])"),
        {
        {"What you're hearing",
         "A patch is a set of blocks wired together, shown in the Graph. Sound flows left to right along the wires: here a tone "
         "(an oscillator) goes through a filter (soft) into an output (out).\n\n"
         "Only what reaches an output block is heard. A block that isn't wired to an output, through any chain, is silent, however "
         "it's set. When something sounds wrong, follow the wires back from the output.",
         "", "A low buzz: the tone, softened by the filter.", "", "", nullptr, nullptr},
        {"Drive the car",
         "The sound follows the car. In the Car window, choose \"drive yourself\", then hold W (or Up) to press the pedal, Space to "
         "floor it, S (or Down) to brake. The revs, speed and gear are in Meters.\n\n"
         "This tone's pitch is the engine's revs per second (rpmHz): the faster the engine turns, the higher it goes. That's the most "
         "basic idea in car sound: tie the sound to what the car is doing.",
         "Drive: pull away, go up through the gears, lift off.", "The pitch rising with the revs, dropping at each gear change.", "", "", nullptr, nullptr},
        {"Change a block",
         "Click a block in the Graph and the Inspector (on the right) shows everything about it: what it does, what's wired in, and "
         "its settings. Drag a number to change it; you hear it as you drag. Ctrl+click a number to type it.",
         "Select tone and set its gain to 0.1.", "Quieter, same tone.", "tone", "",
         [](Document& d) { return near(num(d, "tone", "gain"), 0.1f, 0.03f); },
         [](Document& d) { set(d, "tone", "gain", "0.1"); }},
        {"Listen to one part",
         "Each block has S M B buttons. S (solo) plays only that block; M (mute) silences it; B (bypass) lets the sound through it "
         "unchanged. Solo and bypass are how you learn what each part of a sound is doing: switch it off and on, and listen to what "
         "goes away.\n\n"
         "Ctrl+Z undoes anything; Ctrl+Shift+Z redoes it. Nothing you do here can break the car.",
         "Bypass soft (B on its card), listen, then bypass it again to turn it back on.", "Without the filter: brighter, buzzier. That's what the filter takes away.", "soft", "", nullptr, nullptr},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"2. Waveforms: the raw colours",
        "Hear the five waves, know what each is made of, and choose one for a sound you imagine.",
        patch("Lesson 2", R"(  "nodes": [
    {"id": "tone", "type": "osc", "shape": "sine", "freq": 220, "gain": 0.3, "ui": {"x": 40, "y": 80}},
    {"id": "out", "type": "output", "in": "tone", "ui": {"x": 360, "y": 80}}
  ])"),
        {
        {"Pitch and colour",
         "Every steady sound has a pitch (how high: here 220 times a second, 220 Hz, the A below middle C) and a colour, or timbre (what it sounds "
         "like). Colour comes from harmonics: quieter tones at 2, 3, 4... times the pitch, sounding with it. Which harmonics are "
         "there, and how loud, is the whole difference between a flute and a trumpet on the same note.\n\n"
         "An oscillator's shape picks its harmonics. The explorer below draws each wave and its harmonics; the pitch is held still "
         "here, so all you hear change is the colour.",
         "", "", "tone", "waves", nullptr, nullptr},
        {"Sine: one pitch, nothing else",
         "A sine has no harmonics at all: the purest sound there is. Smooth, round, a hum. On its own it can sound plain or "
         "electronic; underneath other sounds it's the best way to add weight (a sub layer), because it adds depth without "
         "changing their colour.\n\n"
         "Small speakers barely play low sines (under about 120 Hz): a sub layer is felt in a car, but can vanish on a laptop.",
         "Listen to the sine (it's playing now).", "A soft, pure hum.", "tone", "waves",
         [](Document& d) { return str(d, "tone", "shape") == "sine" || str(d, "tone", "shape").empty(); },
         [](Document& d) { set(d, "tone", "shape", "\"sine\""); }},
        {"Triangle: soft and mellow",
         "A triangle has only the odd harmonics (3, 5, 7...) and they fade fast. A little colour over a sine: mellow, flute-like, "
         "gentle. Good for soft tones that should still be heard on small speakers.",
         "Set tone's shape to triangle.", "Slightly brighter than the sine, still soft.", "tone", "waves",
         [](Document& d) { return str(d, "tone", "shape") == "triangle"; },
         [](Document& d) { set(d, "tone", "shape", "\"triangle\""); }},
        {"Square: hollow",
         "A square also has only odd harmonics, but strong ones. The missing even harmonics give it a hollow, woody sound: a "
         "clarinet, an old game console. It sounds synthetic, which can be what you want for a futuristic tone.",
         "Set tone's shape to square.", "Hollow and buzzy, a bit retro.", "tone", "waves",
         [](Document& d) { return str(d, "tone", "shape") == "square"; },
         [](Document& d) { set(d, "tone", "shape", "\"square\""); }},
        {"Saw: everything",
         "A saw has every harmonic, each quieter the higher it is. It's the richest, brightest wave: brassy, aggressive, full. "
         "Engines are rich in harmonics too, which is why a filtered saw already sounds a little like one.\n\n"
         "Because it has everything, a saw is the best starting point for shaping with a filter: you can take away any part. "
         "Most sound designers start here.",
         "Set tone's shape to saw.", "Bright and buzzy, the fullest of the five.", "tone", "waves",
         [](Document& d) { return str(d, "tone", "shape") == "saw"; },
         [](Document& d) { set(d, "tone", "shape", "\"saw\""); }},
        {"Pulse: thin and nasal",
         "A pulse is a square whose high part is narrower or wider than half (its width, pw). At 0.5 it's a square. Narrower, "
         "some harmonics vanish and others get strong: thinner, nasal, reedy. Very narrow, it becomes a train of clicks.\n\n"
         "Pulse width only does something on the pulse shape.",
         "Set tone's shape to pulse and its pw to 0.15.", "Thin and nasal. Drag pw slowly and hear the colour move.", "tone", "waves",
         [](Document& d) { return str(d, "tone", "shape") == "pulse" && near(num(d, "tone", "pw"), 0.15f, 0.08f); },
         [](Document& d) { set(d, "tone", "shape", "\"pulse\""); set(d, "tone", "pw", "0.15"); }},
        {"Choosing a wave for a sound in your head",
         "Describe the sound you imagine in words, then match the words:\n\n"
         "pure, smooth, round, a hum, weight underneath: sine\n"
         "soft, mellow, gentle, flute-like: triangle\n"
         "hollow, woody, retro, synthetic: square\n"
         "bright, full, brassy, aggressive, engine-like: saw\n"
         "thin, nasal, reedy, buzzy: pulse (narrow)\n"
         "air, breath, hiss, wind, roar, no pitch: noise (lesson 7)\n\n"
         "When unsure, start with a saw and filter it (next lessons): it's easier to take brightness away than to add it.",
         "Imagine a warm, smooth hum under a luxury car's cabin. Pick the wave for it.", "", "tone", "waves",
         [](Document& d) { return str(d, "tone", "shape") == "sine" || str(d, "tone", "shape") == "triangle"; },
         [](Document& d) { set(d, "tone", "shape", "\"sine\""); }},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"3. Pitch: following the car",
        "Make a tone rise and fall with the engine, and thicken it with octaves and detuning.",
        patch("Lesson 3", R"(  "nodes": [
    {"id": "tone", "type": "osc", "shape": "saw", "freq": 80, "gain": 0.2, "ui": {"x": 40, "y": 80}},
    {"id": "soft", "type": "filter", "mode": "lowpass", "in": "tone", "freq": 1200, "ui": {"x": 340, "y": 80}},
    {"id": "out", "type": "output", "in": "soft", "ui": {"x": 640, "y": 80}}
  ])"),
        {
        {"A fixed pitch sounds dead",
         "This tone stays at 80 Hz whatever the car does. Drive and listen: it sounds pasted on, not part of the car. A car's "
         "sound comes from parts turning, so its pitch moves with them.",
         "Drive the car (W, Space) and listen.", "The tone doesn't respond at all.", "tone", "", nullptr, nullptr},
        {"Automate the pitch over the revs",
         "Open tone's freq: click the + beside it, then + automation, then rpm. A curve appears: the revs across, the pitch up. "
         "It starts flat at 80; drag its right point up to about 260 so it climbs with the revs. Drag the left point to set "
         "the pitch at idle.\n\n"
         "This is automation: a curve that turns something the car does into a setting. Every setting in the studio can be "
         "automated this way.",
         "Make tone's freq follow rpm (+ then + automation then rpm), rising from left to right.", "The tone climbing with the revs and falling at each shift.", "tone", "",
         [](Document& d) { return follows(d, "tone", "freq", "rpm") || follows(d, "tone", "freq", "rpmHz"); },
         [](Document& d) { set(d, "tone", "freq", R"({"src": "rpm", "curve": [[900, 60], [6500, 260]]})"); }},
        {"Orders: how car sounds are tuned",
         "Sound people talk about orders: a sound that happens N times per turn of the engine is its Nth order. rpmHz (revs per "
         "second) is order 1; a four-cylinder fires twice a turn (order 2); a V8 four times (order 4). Tying pitch to rpmHz times "
         "a number keeps it locked to the engine exactly, as real engine sounds are.\n\n"
         "The ratio setting multiplies the pitch: 2 is an octave up (the same note, higher), 0.5 an octave down, 1.5 a fifth.",
         "Set tone's ratio to 0.5: an octave down.", "The same movement, deeper.", "tone", "",
         [](Document& d) { return near(num(d, "tone", "ratio"), 0.5f, 0.01f); },
         [](Document& d) { set(d, "tone", "ratio", "0.5"); }},
        {"Thicken with a second, detuned tone",
         "One oscillator is thin. Two at almost the same pitch drift in and out of step with each other, a slow beating that "
         "makes the sound wider and more alive. The detune setting shifts the pitch in cents (100 cents is a semitone); 5 to 15 "
         "is a gentle thickening, more sounds out of tune.\n\n"
         "Add an osc from Blocks (or right-click the graph), name it tone2, give it the same freq and ratio as tone and a detune "
         "of 10, and wire its out into soft's in. Several wires into one input are mixed together.",
         "Add a second oscillator tone2, detuned by about 10 cents, wired into soft.", "A wider, slowly moving tone.", "", "",
         [](Document& d) { return d.node("tone2") && wired(d, "soft", "in", "tone2") && std::fabs(num(d, "tone2", "detune", 0)) >= 3; },
         [](Document& d) {
             addNode(d, R"({"id": "tone2", "type": "osc", "shape": "saw", "freq": {"src": "rpm", "curve": [[900, 60], [6500, 260]]}, "ratio": 0.5, "detune": 10, "gain": 0.2, "ui": {"x": 40, "y": 300}})");
             wire(d, "soft", "in", "tone2");
         }},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"4. Filters: carving the sound",
        "Use a filter to take away brightness or bass, add a resonant peak, and open it up as you push.",
        patch("Lesson 4", R"(  "nodes": [
    {"id": "tone", "type": "osc", "shape": "saw", "freq": {"src": "rpmHz", "scale": 1}, "gain": 0.2, "ui": {"x": 40, "y": 80}},
    {"id": "lp", "type": "filter", "mode": "lowpass", "in": "tone", "freq": 2000, "q": 0.7, "ui": {"x": 340, "y": 80}},
    {"id": "out", "type": "output", "in": "lp", "ui": {"x": 640, "y": 80}}
  ])"),
        {
        {"What a filter does",
         "A filter turns some frequencies down. A lowpass lets the lows through and turns down everything above its frequency "
         "(the cutoff): the higher harmonics go, the sound gets darker and softer, as if heard through a wall or from inside a car.\n\n"
         "Select lp: the Inspector draws its response, how much it lets through at each frequency. Drag the dot left and right.",
         "Select lp and drag the dot in its graph to around 300 Hz.", "Dark and muffled: the saw's brightness gone.", "lp", "",
         [](Document& d) { float f = num(d, "lp", "freq"); return !std::isnan(f) && f <= 450; },
         [](Document& d) { set(d, "lp", "freq", "300"); }},
        {"Resonance (Q)",
         "Q is how sharp the filter's corner is. Raise it and a peak grows at the cutoff: that frequency rings out, nasal or "
         "vocal. A little (1 to 3) gives a filter character; a lot whistles, which usually sounds cheap, so use it with care.\n\n"
         "Scroll the mouse wheel over the filter's graph, or drag q.",
         "Set lp's q to about 5, then sweep its frequency and listen.", "A ringing, vowel-like peak moving with the cutoff.", "lp", "",
         [](Document& d) { return num(d, "lp", "q", 0.7f) >= 3; },
         [](Document& d) { set(d, "lp", "q", "5"); }},
        {"Highpass and bandpass",
         "A highpass is the opposite: it takes away the lows, leaving the sound thin, small, distant (a phone, a tiny speaker). "
         "Used gently (under 100 Hz) it cleans up rumble you can't hear but that eats loudness. A bandpass keeps only a band "
         "around its frequency: a telephone, a narrow whistle, wind through a gap.",
         "Set lp's mode to highpass, then try bandpass. Then set it back to lowpass with q 0.7.", "Thin; then a narrow band; then back to warm.", "lp", "",
         [](Document& d) { return str(d, "lp", "mode") == "lowpass" && num(d, "lp", "q", 0.7f) < 2; },
         [](Document& d) { set(d, "lp", "mode", "\"lowpass\""); set(d, "lp", "q", "0.7"); }},
        {"The most important move in car sound",
         "Real engines get brighter when they work harder: more pedal, more load, more harmonics. Make the filter follow load "
         "and the sound opens up as you push and relaxes when you cruise. It's the single change that makes a sound feel like "
         "it's responding to your foot.\n\n"
         "Click the + beside lp's freq, + automation, load. Drag the left point (no load) down to about 400 Hz and the right "
         "(full load) up to about 3000.",
         "Make lp's freq follow load: dark when cruising, open when you push.", "Floor it: the sound opens and roars. Lift: it closes.", "lp", "",
         [](Document& d) { return follows(d, "lp", "freq", "load") || follows(d, "lp", "freq", "pedal"); },
         [](Document& d) { set(d, "lp", "freq", R"({"src": "load", "curve": [[0, 400], [1, 3000]]})"); }},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"5. Envelopes (ADSR): how sounds start and end",
        "Shape a sound in time: a sharp hit, a slow swell, a long tail, fired by what the car does.",
        patch("Lesson 5", R"(  "controls": [
    {"id": "hit", "type": "env", "on": "shift", "attack": 0.005, "hold": 0, "decay": 0.25}
  ],
  "nodes": [
    {"id": "air", "type": "noise", "color": "pink", "gain": 0.5, "ui": {"x": 40, "y": 80}},
    {"id": "band", "type": "filter", "mode": "bandpass", "in": "air", "freq": 700, "q": 1.5, "ui": {"x": 300, "y": 80}},
    {"id": "level", "type": "amp", "in": "band", "gain": "hit", "ui": {"x": 560, "y": 80}},
    {"id": "out", "type": "output", "in": "level", "ui": {"x": 820, "y": 80}}
  ])"),
        {
        {"Attack, decay, sustain, release",
         "An envelope is a shape in time, from 0 to 1 and back. On a synth it's the ADSR on each note: pressing a key starts "
         "the Attack (the rise to full) and the Decay (the fall to the Sustain level, held for as long as the key is down); "
         "letting go starts the Release (the fade to silence).\n\n"
         "Here there's no keyboard. The \"key\" is something the car does, and the envelope isn't built into a sound: you put "
         "it on whatever you want it to shape. Here one called hit sets the level of a band of noise (the amp's gain), so you "
         "only hear the noise while the envelope is up. Without a sustain level it's the simplest shape: rise, hold, fall.\n\n"
         "It's fired by events: this one by each gear shift. In the Car window's fire row, click shift to fire it now. Its "
         "shape is drawn in the Inspector (Controls, hit).\n\n"
         "There are two ways to trigger an envelope. Events fire it once: shift, downshift, gear (any change), liftoff (pedal "
         "released), limiter, cut (fuel cut when coasting), start, stop, pullaway, reverse; tick any number of them. A gate "
         "holds it open for as long as anything you like is above 0.5: the pedal, load, speed, another control. Between them, "
         "anything the car does can trigger a sound.\n\n"
         "An envelope is a control: it makes a number from 0 to 1, not a sound. Use it to move any setting of any block: a "
         "level (as here), a filter's frequency, a pitch. To give any sound a synth-style ADSR on its volume in one click, "
         "select it and press + volume envelope (ADSR) in the Inspector.",
         "Fire shift a few times (the fire row in the Car window), or drive through the gears.", "A short whoosh each time.", "", "", nullptr, nullptr},
        {"Attack: sharp or soft",
         "A short attack (a few milliseconds) is a hit: clicks, knocks, bangs, the start of a firing. A long one (a tenth of a "
         "second or more) is a swell: wind rising, a whoosh approaching. Our ears judge a sound largely by its first moments, "
         "so the attack changes its character more than you'd expect.",
         "Set hit's attack to 0.15, and fire shift.", "A soft swell instead of a hit.", "", "",
         [](Document& d) { return num(d, "hit", "attack", 0) >= 0.08f; },
         [](Document& d) { set(d, "hit", "attack", "0.15"); }},
        {"Decay: short or ringing",
         "The decay is the tail. Short is dry and tight; long is a ring, a whoosh trailing away. Drag the corners of the "
         "envelope's graph in the Inspector to set attack, hold and decay by eye.",
         "Set hit's decay to 1 and fire shift.", "A long tail after each swell.", "", "",
         [](Document& d) { return num(d, "hit", "decay", 0) >= 0.7f; },
         [](Document& d) { set(d, "hit", "decay", "1"); }},
        {"Held open by the car",
         "An envelope can also be held open by a gate: while the gate is above 0.5 it stays up, and it decays when the gate "
         "drops. Gate it with pedal and the noise swells when you press and fades when you lift: the start of an intake or a "
         "turbo layer.",
         "Set hit's gate to follow pedal (its + then + automation then pedal), then drive.", "The whoosh swelling as you press, fading as you lift.", "", "",
         [](Document& d) { return follows(d, "hit", "gate", "pedal") || follows(d, "hit", "gate", "load"); },
         [](Document& d) { set(d, "hit", "gate", "\"pedal\""); }},
        {"Sustain and release: a full ADSR",
         "Give it a sustain level and it rises to full, falls (over its decay) to that level, and stays there while the "
         "pedal is down; let go and it fades over its release. A swell then a steadier level is how most real sounds behave: "
         "a burst of effort, then a held tone.\n\n"
         "In the envelope's graph, drag the top line down to give it a sustain level; then drag the corners: the decay's end "
         "(across: how long it falls, up and down: the level it holds) and the release's end.",
         "Give hit a sustain of about 0.4 and a release of about 0.5 s, then press and hold the pedal.", "A swell, settling to a steady rush while you hold, fading when you lift.", "hit", "",
         [](Document& d) { float su = num(d, "hit", "sustain"), re = num(d, "hit", "release"); return su >= 0.15f && su <= 0.8f && re >= 0.3f; },
         [](Document& d) { set(d, "hit", "decay", "0.3"); set(d, "hit", "sustain", "0.4"); set(d, "hit", "release", "0.5"); }},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"6. Modulation: making it alive",
        "Use LFOs and random movement so a sound breathes instead of sitting still.",
        patch("Lesson 6", R"(  "nodes": [
    {"id": "tone", "type": "osc", "shape": "pulse", "pw": 0.4, "freq": {"src": "rpmHz", "scale": 1}, "gain": 0.2, "ui": {"x": 40, "y": 80}},
    {"id": "lp", "type": "filter", "mode": "lowpass", "in": "tone", "freq": 1200, "q": 2, "ui": {"x": 340, "y": 80}},
    {"id": "out", "type": "output", "in": "lp", "ui": {"x": 640, "y": 80}}
  ])"),
        {
        {"Why things need to move",
         "Real sounds are never perfectly still: an engine's firings vary, air swirls, parts vibrate. A sound with nothing moving "
         "in it sounds synthetic and tiring after a few seconds. Modulation is any setting moving on its own, and a little of it "
         "goes a long way.",
         "Listen to the tone at idle for a few seconds.", "Static: nothing changes unless the revs do.", "", "", nullptr, nullptr},
        {"An LFO: a steady wobble",
         "An LFO (low-frequency oscillator) is a wave too slow to hear as a pitch, used to move a setting. On a filter it's a "
         "wah; on level, a tremolo; on pitch, a vibrato.\n\n"
         "On lp's freq: + then + modulator then LFO. The LFO's shape and rate show under the field. Its row's curve sets how far "
         "it swings the setting.",
         "Add an LFO modulator to lp's freq.", "The tone opening and closing, steadily.", "lp", "",
         [](Document& d) { return modulatedBy(d, "lp", "freq", "lfo"); },
         [](Document& d) {
             addControl(d, R"({"id": "lp_freq_lfo", "type": "lfo", "rate": 2})");
             set(d, "lp", "freq", R"({"mul": [1200, {"src": "lp_freq_lfo", "curve": [[-1, 0.7], [1, 1.3]]}]})");
         }},
        {"Rate and depth",
         "Slow (under 1 a second) feels like breathing; fast (5 or more) like a flutter or a motor's whirr. The depth (how far "
         "the curve swings) matters more: a little sounds alive, a lot sounds like an effect. Set the rate slow and the swing "
         "small.",
         "Set the LFO's rate to 0.5 or less.", "A slow, gentle movement you feel more than notice.", "lp", "",
         [](Document& d) { for (auto& c : d.controls().arr) if (const Value* t = c.get("type"); t && t->isStr() && t->str == "lfo") { const Value* r = c.get("rate"); if (r && r->isNum() && r->num <= 0.6) return true; } return false; },
         [](Document& d) { for (auto& c : d.controls().arr) if (const Value* t = c.get("type"); t && t->isStr() && t->str == "lfo") jset(c, "rate", jnum(0.4)); }},
        {"Wander: organic drift",
         "An LFO repeats, and the ear notices patterns. Wander glides to a new random place a few times a second: no pattern, "
         "more natural. Use it for the tiny irregularities of real machines: a few cents of pitch drift, a little level change.\n\n"
         "Add a wander modulator to tone's detune and keep its curve small: a few cents either way.",
         "Add a wander modulator to tone's detune.", "A slight, irregular life in the pitch.", "tone", "",
         [](Document& d) { return modulatedBy(d, "tone", "detune", "wander"); },
         [](Document& d) {
             addControl(d, R"({"id": "tone_detune_wander", "type": "wander", "rate": 1})");
             set(d, "tone", "detune", R"({"src": "tone_detune_wander", "curve": [[-1, -6], [1, 6]]})");
         }},
        {"Pulse width movement",
         "A classic: modulate a pulse's width slowly. The colour shifts back and forth, like two tones beating: a rich, "
         "chorus-like sound from one oscillator.",
         "Add an LFO to tone's pw.", "The colour slowly shifting.", "tone", "",
         [](Document& d) { return modulatedBy(d, "tone", "pw", "lfo"); },
         [](Document& d) {
             addControl(d, R"({"id": "tone_pw_lfo", "type": "lfo", "rate": 0.3})");
             set(d, "tone", "pw", R"({"src": "tone_pw_lfo", "curve": [[-1, 0.2], [1, 0.5]]})");
         }},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"7. Noise: air, wind and roar",
        "Use noise for what has no pitch: air, hiss, wind and road roar.",
        patch("Lesson 7", R"(  "nodes": [
    {"id": "air", "type": "noise", "color": "white", "gain": 0.15, "ui": {"x": 40, "y": 80}},
    {"id": "band", "type": "filter", "mode": "bandpass", "in": "air", "freq": 1500, "q": 0.8, "ui": {"x": 300, "y": 80}},
    {"id": "out", "type": "output", "in": "band", "ui": {"x": 580, "y": 80}}
  ])"),
        {
        {"Noise colours",
         "Noise is every frequency at once, at random: no pitch. White noise is equal at all frequencies and sounds bright and "
         "hissy. Pink turns the highs down (each octave equal energy): like rain or a waterfall, the most natural. Brown turns "
         "them down further: a deep rumble, distant thunder, the low roar inside a car.",
         "Try air's color as white, pink, then brown. Leave it on pink.", "Hiss, then rain, then rumble.", "air", "",
         [](Document& d) { return str(d, "air", "color") == "pink"; },
         [](Document& d) { set(d, "air", "color", "\"pink\""); }},
        {"Shape noise with a filter",
         "Noise on its own is harsh, and too much of it sounds like a broken speaker. Filtered, it becomes a sound: a bandpass "
         "sweeping slowly is wind, a low bandpass is the roar of tyres, a high one is air rushing. The filter's frequency is "
         "where the noise sits; its Q, how narrow (higher Q: more like a whistle).",
         "Move band's freq down to about 400 Hz.", "A lower, rounder rush, like tyres on a road.", "band", "",
         [](Document& d) { float f = num(d, "band", "freq"); return !std::isnan(f) && f <= 600; },
         [](Document& d) { set(d, "band", "freq", "400"); }},
        {"Make it follow speed",
         "Wind and road noise grow with speed, not revs. Automate air's gain over kmh: silent when stopped, rising to full at "
         "motorway speed. Noise that follows speed is a strong cue that the car is moving, even in an electric car with no engine.",
         "Make air's gain follow kmh (0 when stopped).", "Drive: the rush builds as you go faster and dies away as you stop.", "air", "",
         [](Document& d) { return follows(d, "air", "gain", "kmh") || follows(d, "air", "gain", "speedN"); },
         [](Document& d) { set(d, "air", "gain", R"({"src": "kmh", "curve": [[0, 0], [130, 0.25]]})"); }},
        {"Keep noise underneath",
         "A rule of thumb: noise is seasoning. Under a tonal sound, a little noise adds air and realism; as the main layer it "
         "tires the ear fast. When a sound feels harsh, check the noise first.",
         "", "", "", "", nullptr, nullptr},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"8. Distortion: grit and growl",
        "Add harmonics with a shaper for grit, growl and aggression, and place it in the chain.",
        patch("Lesson 8", R"(  "nodes": [
    {"id": "tone", "type": "osc", "shape": "sine", "freq": {"src": "rpmHz", "scale": 4}, "gain": 0.5, "ui": {"x": 40, "y": 80}},
    {"id": "grit", "type": "shaper", "mode": "tanh", "in": "tone", "drive": 1, "gain": 0.5, "ui": {"x": 320, "y": 80}},
    {"id": "out", "type": "output", "in": "grit", "ui": {"x": 600, "y": 80}}
  ])"),
        {
        {"What distortion does",
         "A shaper bends the wave: pushed hard, its peaks are squashed. Squashing a wave adds harmonics, so a pure sine grows "
         "colour, then grit, then a buzz. Its graph in the Inspector shows what comes out for what goes in; the straighter it "
         "is, the cleaner.",
         "Select grit and raise drive to about 6.", "The pure tone getting richer, then gritty.", "grit", "",
         [](Document& d) { return num(d, "grit", "drive", 1) >= 4; },
         [](Document& d) { set(d, "grit", "drive", "6"); }},
        {"Modes",
         "tanh rounds the peaks off gently: warm, like a pushed amplifier. hard clips them flat: harsher, buzzier. fold folds them "
         "back over: metallic, complex. asym bends one side more than the other: that adds even harmonics, the lopsided growl "
         "of a real exhaust.",
         "Try each mode and leave grit on asym.", "Warm, harsh, metallic, then a throaty growl.", "grit", "",
         [](Document& d) { return str(d, "grit", "mode") == "asym"; },
         [](Document& d) { set(d, "grit", "mode", "\"asym\""); }},
        {"Grit that comes with effort",
         "Like brightness, grit should come when the car works. Automate drive over load: clean when cruising, gritty when "
         "pushed. Distortion that's always on fights everything else for space.",
         "Make grit's drive follow load.", "Clean at a cruise, a growl when you floor it.", "grit", "",
         [](Document& d) { return follows(d, "grit", "drive", "load") || follows(d, "grit", "drive", "pedal"); },
         [](Document& d) { set(d, "grit", "drive", R"({"src": "load", "curve": [[0, 1], [1, 6]]})"); }},
        {"Before or after the filter",
         "The order of blocks matters. Distortion after a filter re-adds brightness the filter took away (harsher). Before a "
         "filter, the filter smooths the grit (warmer, more like a real exhaust, whose pipes filter the engine's raw sound). "
         "Add a lowpass at about 1500 Hz after grit, wired into out instead of grit.",
         "Add a lowpass filter after grit, between it and out.", "The growl kept, its fizz smoothed off.", "", "",
         [](Document& d) {
             for (auto& n : d.nodes().arr) {
                 const Value* t = n.get("type");
                 const Value* i = n.get("id");
                 if (t && t->isStr() && t->str == "filter" && i && wired(d, i->str, "in", "grit") && wired(d, "out", "in", i->str)) return true;
             }
             return false;
         },
         [](Document& d) {
             addNode(d, R"({"id": "smooth", "type": "filter", "mode": "lowpass", "in": "grit", "freq": 1500, "ui": {"x": 600, "y": 260}})");
             unwire(d, "out", "in", "grit");
             wire(d, "out", "in", "smooth");
         }},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"9. Layering and mixing",
        "Build a sound from layers, each with a job, and balance them.",
        patch("Lesson 9", R"(  "nodes": [
    {"id": "sub", "type": "osc", "shape": "sine", "freq": {"src": "rpmHz", "scale": 4}, "gain": 0.3, "ui": {"x": 40, "y": 40}},
    {"id": "body", "type": "osc", "shape": "saw", "freq": {"src": "rpmHz", "scale": 4}, "gain": 0.15, "ui": {"x": 40, "y": 240}},
    {"id": "bodyLp", "type": "filter", "mode": "lowpass", "in": "body", "freq": {"src": "load", "curve": [[0, 500], [1, 2500]]}, "ui": {"x": 320, "y": 240}},
    {"id": "air", "type": "noise", "color": "pink", "gain": 0.2, "ui": {"x": 40, "y": 440}},
    {"id": "airBand", "type": "filter", "mode": "bandpass", "in": "air", "freq": 2500, "q": 0.7, "ui": {"x": 320, "y": 440}},
    {"id": "out", "type": "output", "in": ["sub", "bodyLp", "airBand"], "ui": {"x": 640, "y": 240}}
  ])"),
        {
        {"Low, middle and top",
         "Most designed sounds are layers, each with one job. Here: sub (a sine for weight), body (a filtered saw: the "
         "character, where most of the sound is), and air (filtered noise: presence and realism). Three is plenty to start; "
         "each extra layer should earn its place.\n\n"
         "Solo each one (S on its card) and listen to what it brings, then unsolo.",
         "Solo sub, body and air in turn.", "Weight; character; air.", "", "", nullptr, nullptr},
        {"Balance with the wire levels",
         "The three wires into out are mixed. Select out: each wire has its own level in dB. Mixing is mostly turning things "
         "down: the air layer should be felt, not noticed. Turn it down until you'd only miss it if it were gone (try muting it).",
         "Turn the air layer (airBand) down to -10 dB or lower at out's input.", "Air underneath, the body in front.", "out", "",
         [](Document& d) { Value* n = d.node("out"); return n && wireGain(*n, "in", "airBand") <= 0.35f; },
         [](Document& d) { if (Value* n = d.node("out")) setWireGain(*n, "in", "airBand", 0.3f); }},
        {"Give each layer its own frequencies",
         "Layers that occupy the same frequencies blur into mud. Keep them apart: the sub low, the body in the middle, the air on "
         "top. A highpass on the body around 120 Hz leaves the lows to the sub (and your small speaker won't play much below "
         "that anyway).",
         "", "", "", "", nullptr, nullptr},
        {"Judge on more than one speaker",
         "A mix that's right on headphones can be thin on a small speaker or boomy in a car. Check on what it'll be played "
         "through. Listen at a low volume too: balance problems show more when it's quiet.",
         "", "", "", "", nullptr, nullptr},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"10. Engine basics: firings and pipes",
        "Build an engine the way the Inline-5 is built: firing pulses ringing an exhaust.",
        patch("Lesson 10", R"(  "nodes": [
    {"id": "firings", "type": "firings", "freq": {"src": "rpmHz", "scale": 2.5}, "ui": {"x": 40, "y": 80}},
    {"id": "fire", "type": "burst", "in": "firings", "decay": 0.002, "gain": 0.5, "ui": {"x": 300, "y": 80}},
    {"id": "out", "type": "output", "in": "fire", "ui": {"x": 820, "y": 80}}
  ])"),
        {
        {"An engine is a train of firings",
         "An engine's sound starts as a series of explosions, one per cylinder firing: a five-cylinder fires 2.5 times per turn "
         "(rpmHz x 2.5). At idle they're slow enough to hear one by one; at high revs they blur into a tone. That's why engines "
         "sound like a pitch that's also a rhythm.\n\n"
         "firings makes the timing; fire (a burst) turns each into a click.",
         "Drive: listen from idle to the redline.", "Ticking at idle, blurring into a buzz as the revs climb.", "fire", "", nullptr, nullptr},
        {"Each firing's shape",
         "The burst's decay is how long each firing lasts. Very short is a sharp tick; longer is a fuller thump. Its graph in "
         "the Inspector shows one firing; drag its fall.",
         "Set fire's decay to about 0.006.", "Fuller, heavier pulses.", "fire", "",
         [](Document& d) { return num(d, "fire", "decay", 0) >= 0.0045f; },
         [](Document& d) { set(d, "fire", "decay", "0.006"); }},
        {"Pipes: what gives an engine its voice",
         "Clicks alone sound like a machine gun. In a car they ring the exhaust: pipes and silencers that resonate at a few "
         "frequencies of their own. A resonator does that: each pulse strikes it and it rings.\n\n"
         "Add a resonator called pipes, freq 90, ratios 1, 2.1, 3.3, levels 1, 0.5, 0.3, decay 0.03; wire fire into it and "
         "pipes into out (instead of fire).",
         "Add a resonator between fire and out.", "The clicks become a throaty engine note.", "", "",
         [](Document& d) {
             for (auto& n : d.nodes().arr) {
                 const Value* t = n.get("type");
                 const Value* i = n.get("id");
                 if (t && t->isStr() && t->str == "resonator" && i && wired(d, i->str, "in", "fire") && wired(d, "out", "in", i->str)) return true;
             }
             return false;
         },
         [](Document& d) {
             addNode(d, R"({"id": "pipes", "type": "resonator", "in": "fire", "freq": 90, "ratios": [1, 2.1, 3.3], "levels": [1, 0.5, 0.3], "decay": 0.03, "gain": 0.6, "ui": {"x": 560, "y": 80}})");
             unwire(d, "out", "in", "fire");
             wire(d, "out", "in", "pipes");
         }},
        {"Uneven is real",
         "Perfectly even firings sound like a machine. Real ones vary a little in timing and strength, and that's much of what "
         "makes an engine sound alive. firings' jitter wobbles the timing; ampJitter, the level.",
         "Set firings' ampJitter to about 0.2.", "A rougher, more organic engine.", "firings", "",
         [](Document& d) { return num(d, "firings", "ampJitter", 0) >= 0.1f; },
         [](Document& d) { set(d, "firings", "ampJitter", "0.2"); }},
        {"Where to go from here",
         "Open the Inline-5 (soundcore/patches/inline5.json) and you'll recognise every part: firings, bursts, pipes, a body "
         "filter that opens with the revs, a shaper for rasp, an intake that roars with load, crackle on the overrun. It's "
         "these same ideas, layered and tuned.",
         "", "", "", "", nullptr, nullptr},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"11. An electric car's sound",
        "Design a motor sound: tones that follow the motor, push and regen, without being shrill.",
        std::string(R"({
  "name": "Lesson 11",
  "idle": 900, "redline": 7000, "engine": false, "gears": false, "launch": "ev", "trim": 1, "clip": 1.3, "highpass": 30,
  "nodes": [
    {"id": "hum", "type": "stack", "shape": "sine", "ratios": [1, 2, 3], "levels": [1, 0.4, 0.2], "freq": {"src": "motorHz", "scale": 1, "offset": 110}, "gain": 0.25, "ui": {"x": 40, "y": 80}},
    {"id": "out", "type": "output", "in": "hum", "ui": {"x": 400, "y": 80}}
  ]
}
)"),
        {
        {"No firings: a motor",
         "An electric motor turns smoothly, so there's no rhythm, only tones that follow its speed (motorHz). Real motors whine "
         "at many times their speed, high and thin; designed EV sounds usually keep their pitch lower and warmer so they're "
         "pleasant to live with. Drive and listen: a hum of three partials rises with speed.",
         "Drive: pull away and accelerate.", "A smooth rising hum, no steps.", "hum", "", nullptr, nullptr},
        {"Keep it low and warm",
         "Shrill sounds tire the ear and read as cheap. Keep the main tone low (here it starts at 110 Hz plus the motor) and add "
         "brightness only with effort. A stack's partials are its colour: more upper partials, brighter.",
         "Set hum's gain to follow power or load, so it's present when you push.", "Quiet when coasting, fuller as you accelerate.", "hum", "",
         [](Document& d) { return follows(d, "hum", "gain", "power") || follows(d, "hum", "gain", "load") || follows(d, "hum", "gain", "pedal"); },
         [](Document& d) { set(d, "hum", "gain", R"({"src": "power", "curve": [[-1, 0.12], [0, 0.15], [1, 0.3]]})"); }},
        {"Regen: the car braking itself",
         "Lifting off an EV slows it by turning the motor into a generator (regen). Giving regen its own colour (a darker or "
         "lower layer) tells the driver it's happening. regen goes 0 to 1 as the car regenerates.\n\n"
         "Add a lowpass after hum, wired to out, whose freq drops with regen.",
         "Add a filter after hum whose freq follows regen.", "Lift off at speed: the hum darkens as the car slows itself.", "", "",
         [](Document& d) {
             for (auto& n : d.nodes().arr) {
                 const Value* t = n.get("type");
                 const Value* i = n.get("id");
                 if (t && t->isStr() && t->str == "filter" && i && wired(d, "out", "in", i->str) && follows(d, i->str, "freq", "regen")) return true;
             }
             return false;
         },
         [](Document& d) {
             addNode(d, R"({"id": "dark", "type": "filter", "mode": "lowpass", "in": "hum", "freq": {"src": "regen", "curve": [[0, 3000], [1, 500]]}, "ui": {"x": 300, "y": 260}})");
             unwire(d, "out", "in", "hum");
             wire(d, "out", "in", "dark");
         }},
        {"Templates",
         "File, New from template has complete starting points built on these ideas: electric (a layered motor sound), "
         "synth_drive (a designed, futuristic drive sound), avas (the pedestrian warning sound, only at low speed) and events "
         "(one-off sounds for doors, starting, gear changes).",
         "", "", "", "", nullptr, nullptr},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"12. Space: rooms, tubes and echoes",
        "Place a sound somewhere: in a cabin, down a pipe, in a room.",
        patch("Lesson 12", R"(  "nodes": [
    {"id": "tone", "type": "osc", "shape": "saw", "freq": {"src": "rpmHz", "scale": 1}, "gain": 0.2, "ui": {"x": 40, "y": 80}},
    {"id": "lp", "type": "filter", "mode": "lowpass", "in": "tone", "freq": 1500, "ui": {"x": 320, "y": 80}},
    {"id": "out", "type": "output", "in": "lp", "ui": {"x": 880, "y": 80}}
  ])"),
        {
        {"Short delays are tone, long ones are space",
         "A delay plays the sound again a moment later. Very short (1 to 10 ms) with feedback, the repeats blur into a tone: a "
         "comb, the sound of a tube or a pipe. Longer (50 ms and up), you hear separate echoes.\n\n"
         "Add a delay called tube between lp and out: time 3, feedback 0.5, mix 0.4.",
         "Add a delay between lp and out.", "A hollow, piped colour.", "", "",
         [](Document& d) {
             for (auto& n : d.nodes().arr) {
                 const Value* t = n.get("type");
                 const Value* i = n.get("id");
                 if (t && t->isStr() && t->str == "delay" && i && wired(d, i->str, "in", "lp") && (wired(d, "out", "in", i->str) || [&] {
                     for (auto& m : d.nodes().arr) if (const Value* j = m.get("id"); j && wired(d, "out", "in", j->str) && wired(d, j->str, "in", i->str)) return true;
                     return false; }())) return true;
             }
             return false;
         },
         [](Document& d) {
             addNode(d, R"({"id": "tube", "type": "delay", "in": "lp", "time": 3, "feedback": 0.5, "mix": 0.4, "max": 20, "ui": {"x": 600, "y": 80}})");
             unwire(d, "out", "in", "lp");
             wire(d, "out", "in", "tube");
         }},
        {"A room around it",
         "The space block is a small room: size 0.1 is a car's cabin, 1 a room, 2 a hall; decay is how long it rings. Sounds "
         "heard inside a car are short and close; keep the room small and the mix low, or the sound seems far away.\n\n"
         "Add a space after the delay, size 0.2, mix 0.2, wired to out.",
         "Add a space block before out.", "The sound sitting in a small, real place.", "", "",
         [](Document& d) {
             for (auto& n : d.nodes().arr) {
                 const Value* t = n.get("type");
                 const Value* i = n.get("id");
                 if (t && t->isStr() && t->str == "space" && i && wired(d, "out", "in", i->str)) return true;
             }
             return false;
         },
         [](Document& d) {
             std::string from = d.node("tube") ? "tube" : "lp";
             addNode(d, R"({"id": "cabin", "type": "space", "size": 0.2, "decay": 0.4, "mix": 0.2, "ui": {"x": 600, "y": 280}})");
             wire(d, "cabin", "in", from);
             unwire(d, "out", "in", from);
             wire(d, "out", "in", "cabin");
         }},
        {"Less is more",
         "Space is easy to overdo: it makes everything sound bigger at first, then washed out. Turn the mix up until you hear "
         "it, then back off by half.",
         "", "", "", "", nullptr, nullptr},
        }});

    // ------------------------------------------------------------------------------------------
    L.push_back({"13. Working like a sound designer",
        "Use references, the Character window and A/B to aim at a sound instead of wandering.",
        patch("Lesson 13", R"(  "nodes": [
    {"id": "firings", "type": "firings", "freq": {"src": "rpmHz", "scale": 2.5}, "ampJitter": 0.15, "ui": {"x": 40, "y": 80}},
    {"id": "fire", "type": "burst", "in": "firings", "decay": 0.005, "gain": 0.5, "ui": {"x": 300, "y": 80}},
    {"id": "pipes", "type": "resonator", "in": "fire", "freq": 90, "ratios": [1, 2.1, 3.3], "levels": [1, 0.5, 0.3], "decay": 0.03, "gain": 0.6, "ui": {"x": 560, "y": 80}},
    {"id": "body", "type": "filter", "mode": "lowpass", "in": "pipes", "freq": {"src": "load", "curve": [[0, 1200], [1, 4000]]}, "ui": {"x": 820, "y": 80}},
    {"id": "out", "type": "output", "in": "body", "ui": {"x": 1080, "y": 80}}
  ])"),
        {
        {"Start with a target",
         "Professionals rarely start by adding things. They start with a few words (\"deep, smooth, a little menacing\") and two "
         "or three recordings that sound like that: references. Then every change is a step toward them.\n\n"
         "In the Reference window, load a recording of the kind of sound you want (an engine revving, a drive-by).",
         "Load a reference recording in the Reference window.", "", "", "", nullptr, nullptr},
        {"A/B",
         "Press B to switch between the patch and the reference, level-matched. Flip back and forth quickly: the ear notices "
         "differences in the first second after a switch. Match what the car is doing to the recording (rev in place for a "
         "revving recording).",
         "Flip A/B with B a few times.", "Which is brighter? Deeper? Rougher?", "", "", nullptr, nullptr},
        {"Put the difference in words",
         "The Character window measures both and says what's different in words (the reference is brighter, rougher...) and "
         "lists the controls in this patch that move each quality, measured, with up and down buttons. Pick the biggest "
         "difference first.",
         "Open the Character window (beside the Inspector) and read the comparison.", "", "", "", nullptr, nullptr},
        {"One change, then listen",
         "Change one thing, A/B, and say what it did. If it didn't help, undo it (Ctrl+Z). Changing several things at once, you "
         "can't tell which helped. This loop (target, compare, one change, listen) is most of what sound designers do all day.",
         "", "", "", "", nullptr, nullptr},
        {"Practise by copying",
         "The fastest way to learn is to recreate sounds you like as closely as you can, with as few blocks as you can. Where "
         "you can't get closer, that's your next thing to learn. Then make your own.\n\n"
         "Good next steps: Andy Farnell's book Designing Sound (sounds built from how they're made, engines included), and the "
         "Syntorial app for training your ear on filters, envelopes and waves.",
         "", "", "", "", nullptr, nullptr},
        }});

    return L;
}

}  // namespace

const std::vector<Lesson>& lessons() {
    static const std::vector<Lesson> L = build();
    return L;
}

}  // namespace learn
