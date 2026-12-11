// The blocks: what each node and control type is for, in plain words, and the Blocks window --
// every block, grouped, to read about and drag into the graph (or click to add).
#include <cmath>
#include <cstdio>
#include <cstring>

#include "studio.h"

namespace {

const std::vector<BlockInfo>& blocks() {
    static const std::vector<BlockInfo> b = {
        // sources: where sound starts
        {"osc", "sources", "A steady tone",
         "A pitch you set, as a sine, saw, square, pulse or triangle. Tie its freq to rpm or motorRpm and it rises "
         "with them: an EV's motor whine, a turbo's whistle, the hum under an engine. Its fm input lets another "
         "block bend its pitch, for metallic or gritty tones."},
        {"stack", "sources", "A chord of tones",
         "Several tones at once, each freq times a ratio (1, 1.5, 2 is a root, a fifth and an octave), each as loud "
         "as its level, each a few voices wide and spread apart in cents for a wide, moving sound. Tie freq to "
         "motorRpm or kmh: the layered tone of an electric car's drive sound, a sci-fi hum, a pad under a whine."},
        {"noise", "sources", "Hiss",
         "White (bright), pink (even) or brown (deep rumble). Filtered, it's wind, intake rush or a little roughness. "
         "Keep it quiet: a little goes a long way before it reads as broadband noise."},
        {"sample", "sources", "A sound file",
         "A WAV, looped or played on an event: a shift's clunk, a pop on lifting off, the limiter, a backfire."},
        {"loops", "sources", "Recordings of a real engine",
         "The same engine recorded at several revs, blended as the revs change -- as grains, rebuilt as a bank of "
         "oscillators (orders), or like tape. As real as its recordings are clean."},
        // shaping: what's done to it
        {"filter", "shaping", "Cut or boost part of the sound",
         "lowpass: darker, muffled; highpass: thinner; bandpass: only one band; peak: a bump or a dip at freq; "
         "shelves: tilt the bass or the treble. Make freq follow load or the revs and the sound opens up as you push."},
        {"resonator", "shaping", "Rings like a pipe, a box or a bell",
         "Gives what goes in a body: it rings at freq (and freq x each ratio) every time it's struck. Fed pulses it "
         "sounds like a tube or a cavity. If freq follows the revs, the ring sweeps with them -- with a long decay "
         "or a high gain that's heard as a whine."},
        {"shaper", "shaping", "Distortion",
         "Adds harmonics: tanh rounds it off, fold folds it back, asym is lopsided like a real exhaust, hard clips "
         "it. Rasp, growl and grit. drive is how hard it's pushed, mix how much of it you hear."},
        {"delay", "shaping", "Hears it again a moment later",
         "Very short with feedback, it's a comb filter: the tone of a tube or an exhaust pipe. Longer, echoes. "
         "damp darkens each repeat."},
        {"amp", "shaping", "Louder, quieter, or one signal times another",
         "A gain. With something on its mod input, the input is multiplied by it: tremolo, a choppy fuel cut, "
         "ring-modulated metal."},
        {"follow", "shaping", "How loud something is, as a signal",
         "Follows its input's level (rising over attack, falling over release) and passes that on, not the sound. "
         "Into an amp's mod it makes one layer move with another; with gain -1 and the amp's bias 1, a layer ducks "
         "under a louder one -- a whine that steps back when the bangs come."},
        {"space", "shaping", "A room around it",
         "Reflections that build into a tail: size 0.1 is a car's cabin, 1 a room, 2 a hall; decay is how long it "
         "rings. A touch puts a sound inside the car or gives a synthetic tone air. Too much and it hangs on "
         "after the sound stops."},
        // combustion: the engine's firings, a step at a time -- when they happen, which happen, what each sounds like
        {"firings", "combustion", "When the engine fires",
         "The heart of a combustion engine: freq firings a second (the revs x cylinders / 120 -- fireHz), each its own "
         "level in turn (the pattern: firing order, one bank stronger than the other), wobbling a little in time "
         "(jitter) and level (ampJitter). Silent on its own: it's a firing stream, to go through misfire and pops "
         "and be made a sound by burst."},
        {"misfire", "combustion", "Some firings don't happen",
         "Drops firings by chance: the burble of an engine off the pedal, or a rough idle. A firing stream in, a "
         "firing stream out (to burst, or to pops)."},
        {"pops", "combustion", "Some firings bang",
         "Fuel lighting in the exhaust: by chance a firing bangs, louder by gain. Only the bangs come out, so they "
         "can be made a sound of their own (a burst with a short decay is a sharp crack) and sent through the "
         "same pipes. Usually its chance follows overrun (off the pedal) and an envelope fired on liftoff."},
        {"burst", "combustion", "What each firing sounds like",
         "Turns each firing in into a sound: rising over attack, falling over decay, a click or (noise) a burst "
         "of noise, as loud as the firing. Short and sharp is bright and rasping; longer is fuller and softer."},
        {"pulses", "combustion", "Firings, misfire, pops and burst in one",
         "The older all-in-one block (some patches have it): firings freq times a second, skip (misfire), boost "
         "(pops) and the burst's decay and attack, all in one. The separate blocks do the same, one step each."},
        // out
        {"output", "out", "To the speakers",
         "Sends a chain to the mix, at a level and a place between left and right. A patch can have several -- "
         "exhaust, intake, whine -- to balance one against another (and solo each)."},
        // controls: numbers that change, for fields to follow
        {"value", "controls", "A named expression",
         "Work something out once -- how open the throttle is, a level that rises with the revs -- and use it by "
         "name in any field."},
        {"lfo", "controls", "A slow wobble",
         "-1..1 at a rate: vibrato on a whine, a pulsing level."},
        {"wander", "controls", "A slow random drift",
         "-1..1, gliding to somewhere new rate times a second: keeps a steady sound from being static."},
        {"env", "controls", "An envelope (ADSR)",
         "A shape from 0 to 1 and back: attack (rise), decay (fall to the sustain level), sustain (held while open), "
         "release (fade once closed). Opened by events (for hold seconds) or held open by a gate (the pedal, load...). It "
         "makes a number, not a sound: put it on a block's gain to shape that sound's level, or on any other setting."},
        {"random", "controls", "A new random number",
         "0..1, new on each event and/or rate times a second: each pop or shift a little different."},
    };
    return b;
}

}  // namespace

PortRole portRole(const std::string& type, const std::string& port) {
    if (port == "mod")
        return {"scales the sound", "multiplies in, sample by sample: out = in x gain x (bias + mod). With bias 0 it's ring "
                "modulation (metallic); with bias 1 the mod swells and dips the level (tremolo, a duck with a follow at gain -1).", false};
    if (port == "fm")
        return {"bends the pitch", "bends this oscillator's pitch, sample by sample, by fmAmount cycles per unit of what comes "
                "in (phase modulation): metallic, gritty or bell-like tones.", false};
    if (type == "misfire" || type == "pops" || type == "burst")
        return {"firings", "a firing stream (from firings, misfire or pops).", true};
    if (type == "resonator")
        return {"strikes it", "each pulse that comes in strikes it, like a hammer: it rings at freq (and freq x each ratio), "
                "dying away over decay, as loud as the strike. Several wires in all strike the same resonance; a strike "
                "while it's still ringing adds to the ring.", true};
    if (type == "follow") return {"follows its level", "the sound whose loudness it follows (only its level comes out, not the sound).", true};
    if (type == "output") return {"to the speakers", "the sound sent to the speakers.", true};
    return {"the sound", "the sound this block works on.", true};
}

const BlockInfo* blockInfo(const std::string& type) {
    for (auto& b : blocks()) if (type == b.type) return &b;
    return nullptr;
}

std::string addNode(Studio& s, const std::string& type, ImVec2 screenPos) {
    Document& doc = s.doc;
    doc.checkpoint();
    Value n = jobj();
    std::string id = doc.freshId(type);
    jset(n, "id", jstr(id));
    jset(n, "type", jstr(type));
    doc.nodes().arr.push_back(n);
    s.placeAt[s.uid(id)] = screenPos;
    s.sel = {Selection::NODE, id};
    s.edited();
    return id;
}

std::string addControl(Studio& s, const std::string& type) {
    Document& doc = s.doc;
    doc.checkpoint();
    Value c = jobj();
    std::string id = doc.freshId(type);
    jset(c, "id", jstr(id));
    jset(c, "type", jstr(type));
    // the fields a type can't do without
    if (type == "value") jset(c, "value", jstr("load"));
    if (type == "env" || type == "random") jset(c, "on", jstr("shift"));
    doc.controls().arr.push_back(c);
    s.sel = {Selection::CONTROL, id};
    s.edited();
    return id;
}

void drawBlocks(Studio& s) {
    ImGui::TextDisabled("drag a block into the graph, or click add; hover for more");
    static ImGuiTextFilter filter;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##find", "find a block (e.g. whine, distortion, pipe)", filter.InputBuf, IM_ARRAYSIZE(filter.InputBuf))) filter.Build();
    std::string group;
    for (auto& b : blocks()) {
        if (!filter.PassFilter(b.type) && !filter.PassFilter(b.what) && !filter.PassFilter(b.more)) continue;
        if (std::strcmp(b.type, "pulses") == 0) continue;   // the all-in-one: still read, no longer offered
        if (b.group != group) {
            group = b.group;
            ImGui::SeparatorText(group == "controls" ? "controls (numbers that change, for fields to follow)"
                                 : group == "combustion" ? "combustion: an engine's firings, a step at a time" : group.c_str());
        }
        const bool control = group == "controls";
        ImGui::PushID(b.type);
        // its colour, its name, what it is
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetFrameHeight();
        ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + h * 0.3f, p.y + h), control ? IM_COL32(120, 110, 160, 220) : categoryColor(b.type), 2.f);
        ImGui::Dummy(ImVec2(h * 0.3f, h));
        ImGui::SameLine();
        // a click adds it; a drag (released over the graph) puts it where it's dropped
        bool clicked = ImGui::Button(b.type, ImVec2(ImGui::GetFontSize() * 6, 0));
        if (!control && ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("BLOCK", b.type, std::strlen(b.type) + 1);
            ImGui::Text("%s: %s", b.type, b.what);
            ImGui::EndDragDropSource();
        }
        if (ImGui::IsItemHovered() && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
            ImGui::TextUnformatted(b.more);
            ImGui::TextDisabled(control ? "click to add it to Controls" : "drag into the graph, or click to add it");
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(b.what);
        if (clicked) {
            if (control) addControl(s, b.type);
            else addNode(s, b.type, ImVec2(s.graphCenter.x + (float)(s.doc.nodes().arr.size() % 5) * 24.f, s.graphCenter.y));
        }
        ImGui::PopID();
    }
}
