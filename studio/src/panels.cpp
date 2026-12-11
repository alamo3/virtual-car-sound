// The car (how it's driven), the patch's knobs (turned live), and the meters.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <tuple>

#include "studio.h"

void drawKnobs(Studio& s) {
    sc::PatchVoice* p = s.audio.engine.patch();
    if (!p || p->knobs().empty()) {
        ImGui::TextDisabled("This patch has no knobs. Add some under Patch: they become sources its expressions can use.");
        return;
    }
    for (auto& k : p->knobs()) {
        float v = s.knobValues.count(k.name) ? s.knobValues[k.name] : k.def;
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 7);
        if (ImGui::SliderFloat(k.name.c_str(), &v, k.min, k.max, "%.3f")) { s.knobValues[k.name] = v; p->setKnob(k.name, v); }
        ImGui::SameLine();
        ImGui::PushID(k.name.c_str());
        if (ImGui::SmallButton("keep")) {
            // the knob's setting becomes its default in the patch
            Value* knobs = jget(s.doc.root, "knobs");
            if (Value* kv = knobs ? jget(*knobs, k.name) : nullptr) {
                s.doc.checkpoint();
                if (kv->isNum()) *kv = jnum(v); else jset(*kv, "value", jnum(v));
                s.say(k.name + ": saved as its default");
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("make this its default in the patch");
        ImGui::SameLine();
        if (ImGui::SmallButton("reset")) { s.knobValues.erase(k.name); p->setKnob(k.name, k.def); }
        ImGui::PopID();
    }
}

// the app's test drive, run once over whichever drive is on: its stages lit up as it goes
static void drawTestDrive(Studio& s, const CarSnapshot& snap) {
    CarControls& c = s.audio.car;
    const bool on = snap.testDriving;
    const ImVec2 big(ImGui::GetFontSize() * 8, ImGui::GetFrameHeight() * 1.4f);
    ImGui::PushStyleColor(ImGuiCol_Button, on ? IM_COL32(170, 70, 60, 255) : IM_COL32(50, 120, 190, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? IM_COL32(195, 85, 70, 255) : IM_COL32(65, 140, 215, 255));
    if (ImGui::Button(on ? "stop  (T)" : "test drive  (T)", big)) { if (on) c.testStop = true; else c.testStart = true; }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("the app's test drive: idle, pull away (a left bend), hard to 100 km/h, off the pedal\n"
                          "(a right bend, tires squealing), brake to a stop, idle -- once, then back to the drive above");
    bool rep = c.testRepeat;
    ImGui::SameLine();
    if (ImGui::Checkbox("again", &rep)) c.testRepeat = rep;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("run it over and over");
    if (on) { ImGui::SameLine(); ImGui::TextDisabled("%.1f s", snap.ro.testDriveT); }
    // its stages, the one it's in lit (wrapping when the window is narrow)
    const int at = snap.ro.testDriveStage;
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    for (int i = 0; i < sc::TestDrive::STAGES; ++i) {
        char t[48];
        std::snprintf(t, sizeof t, "%s%s", i ? "> " : "", sc::TestDrive::stageName(i));
        if (i) {
            ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
            if (ImGui::GetCursorScreenPos().x + ImGui::CalcTextSize(t).x > right) ImGui::NewLine();
        }
        bool now = on && i == at, done = on && i < at;
        ImVec4 col = now ? ImVec4(0.55f, 0.85f, 1, 1) : done ? ImVec4(0.45f, 0.55f, 0.65f, 1) : ImVec4(0.4f, 0.4f, 0.42f, 1);
        ImGui::TextColored(col, "%s", t);
    }
    ImGui::Separator();
}

void drawCar(Studio& s) {
    CarControls& c = s.audio.car;
    ImGuiIO& io = ImGui::GetIO();
    int mode = c.mode.load();
    ImGui::TextUnformatted("drive");
    ImGui::SameLine(); ImGui::RadioButton("yourself", &mode, (int)CarMode::DRIVE);
    ImGui::SameLine(); ImGui::RadioButton("standard drive", &mode, (int)CarMode::STANDARD);
    ImGui::SameLine(); ImGui::RadioButton("rev in place", &mode, (int)CarMode::REV);
    ImGui::SameLine(); ImGui::RadioButton("hold steady", &mode, (int)CarMode::HOLD);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("set a speed, revs and load and keep them there: to listen to one state at length");
    c.mode = mode;

    CarSnapshot snap = s.audio.snapshot();
    drawTestDrive(s, snap);
    if (mode == (int)CarMode::DRIVE) {
        static float pedal = 0, keyPedal = 1, brake = 0, yaw = 0;
        bool typing = io.WantTextInput;
        bool gas = !typing && (ImGui::IsKeyDown(ImGuiKey_UpArrow) || ImGui::IsKeyDown(ImGuiKey_W));
        bool stop = !typing && (ImGui::IsKeyDown(ImGuiKey_DownArrow) || ImGui::IsKeyDown(ImGuiKey_S));
        bool floor = !typing && ImGui::IsKeyDown(ImGuiKey_Space);
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 7);
        ImGui::SliderFloat("pedal", &pedal, 0, 1, "%.2f");
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 7);
        ImGui::SliderFloat("brake", &brake, 0, 1, "%.2f");
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 7);
        ImGui::SliderFloat("W / Up key", &keyPedal, 0.05f, 1, "%.2f pedal");
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 7);
        ImGui::SliderFloat("cornering", &yaw, -0.6f, 0.6f, "%.2f rad/s");
        if (ImGui::IsItemDeactivated()) yaw = 0;
        ImGui::TextDisabled("hold W / Up to drive, Space to floor it, S / Down to brake");
        bool rev = c.reverse;
        if (ImGui::Checkbox("reverse (R)", &rev) || (!typing && ImGui::IsKeyPressed(ImGuiKey_R, false))) c.reverse = !c.reverse.load();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("in reverse: the reverse source is 1 and the reverse event fires");
        c.pedal = floor ? 1.f : gas ? keyPedal : pedal;
        c.brake = stop ? 1.f : brake;
        c.yaw = yaw;
    } else if (mode == (int)CarMode::STANDARD) {
        char b[96];
        std::snprintf(b, sizeof b, "%.1f / 52 s  %s", snap.driveT, snap.stage);
        ImGui::ProgressBar(snap.driveT / 52.f, ImVec2(-ImGui::GetFontSize() * 7, 0), b);
        ImGui::SameLine();
        if (ImGui::Button("restart")) c.restart = true;
        ImGui::TextDisabled("the drive the tests and sc_render use: idle, pull, cruise, kickdown, lift, brake, launch");
    } else if (mode == (int)CarMode::HOLD) {
        const sc::SoundInfo& si = s.audio.engine.soundInfo();
        const float w = -ImGui::GetFontSize() * 7;
        float kmh = c.holdKmh, load = c.holdLoad, rpm = c.holdRpm;
        bool autoRpm = c.holdAutoRpm;
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("speed", &kmh, 0, 250, "%.0f km/h");
        ImGui::BeginDisabled(autoRpm);
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("revs", &rpm, si.idle, si.redline, autoRpm ? "from the gearbox" : "%.0f rpm");
        ImGui::EndDisabled();
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("load", &load, 0, 1, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("how hard the engine works (the pedal): 0 off the pedal (overrun), 1 flat out");
        ImGui::Checkbox("revs from the gearbox", &autoRpm);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("on: the gearbox picks the gear and revs for the speed and load, as on the road\n"
                              "(it may shift as you change them); off: the revs are exactly as set");
        ImGui::SameLine();
        for (auto [name, k, r, l] : {std::tuple{"idle", 0.f, si.idle, 0.f}, {"cruise", 80.f, 2200.f, 0.2f},
                                     {"pull", 70.f, 4500.f, 1.f}, {"lift", 90.f, 4000.f, 0.f}, {"redline", 120.f, si.redline, 1.f}}) {
            ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
            if (ImGui::SmallButton(name)) { kmh = k; rpm = std::clamp(r, si.idle, si.redline); load = l; }
        }
        ImGui::TextDisabled("arrow keys: Up/Down revs, Left/Right load (no cruise settle while held)");
        if (!io.WantTextInput) {
            float step = (si.redline - si.idle) * 0.4f * io.DeltaTime;
            if (ImGui::IsKeyDown(ImGuiKey_UpArrow)) rpm += step;
            if (ImGui::IsKeyDown(ImGuiKey_DownArrow)) rpm -= step;
            if (ImGui::IsKeyDown(ImGuiKey_RightArrow)) load += 0.6f * io.DeltaTime;
            if (ImGui::IsKeyDown(ImGuiKey_LeftArrow)) load -= 0.6f * io.DeltaTime;
        }
        c.holdKmh = kmh; c.holdLoad = std::clamp(load, 0.f, 1.f); c.holdRpm = std::clamp(rpm, si.idle, si.redline);
        c.holdAutoRpm = autoRpm;
    } else {
        float rev = c.rev.load();
        bool floor = !io.WantTextInput && ImGui::IsKeyDown(ImGuiKey_Space);
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 7);
        ImGui::SliderFloat("throttle", &rev, 0, 1, "%.2f");
        c.rev = floor ? 1.f : rev;
        ImGui::TextDisabled("Space: floor it (from 95 %% it sits on the limiter)");
    }

    // events on demand: hear what a patch does on a shift, at a stop, on starting up, without driving to it
    {
        ImGui::TextUnformatted("fire");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("fire an event in the patch now, as if the car had made it:\nto hear a chime, a startup, a shift's bark on demand");
        const float right = ImGui::GetWindowContentRegionMax().x + ImGui::GetWindowPos().x;
        for (const char* e : sc::patchEvents()) {
            ImGui::SameLine(0, ImGui::GetFontSize() * 0.3f);
            if (ImGui::GetCursorScreenPos().x + ImGui::CalcTextSize(e).x + ImGui::GetStyle().FramePadding.x * 2 > right) ImGui::NewLine();
            ImGui::BeginDisabled(!s.audio.engine.patch());
            if (ImGui::SmallButton(e)) s.audio.engine.patch()->fire(e);
            ImGui::EndDisabled();
        }
    }

    ImGui::Separator();
    int listen = c.listen.load();
    ImGui::TextUnformatted("listen to");
    ImGui::SameLine(); ImGui::RadioButton("the patch", &listen, (int)sc::Sound::PATCH);
    const char* builtins[] = {"V8", "Hypercar", "Turbofan", "Warp"};
    for (int i = 0; i < 4; ++i) { ImGui::SameLine(); ImGui::RadioButton(builtins[i], &listen, i); }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("the built-in sounds, to compare with");
    c.listen = listen;

    bool gs = c.gearshifts, st = c.settle, pause = c.paused;
    float vol = c.volume;
    if (ImGui::Checkbox("gearshifts", &gs)) c.gearshifts = gs;
    ImGui::SameLine();
    if (ImGui::Checkbox("cruise settle", &st)) c.settle = st;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("as in the car: eases down at a steady cruise and at idle");
    ImGui::SameLine();
    if (ImGui::Checkbox("pause", &pause)) c.paused = pause;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    if (ImGui::SliderFloat("volume", &vol, 0, 1, "%.2f")) c.volume = vol;
}

void drawMeters(Studio& s) {
    CarSnapshot snap = s.audio.snapshot();
    const sc::Readout& ro = snap.ro;
    // an engine with gears reads in revs and gears; one fixed gear (an electric car) in speed and
    // the motor, with how hard it's regenerating
    sc::PatchVoice* pv = s.audio.engine.patch();
    const bool patchOn = s.audio.car.listen.load() == (int)sc::Sound::PATCH;
    const bool electric = !s.audio.engine.soundInfo().hasGears && s.audio.car.mode.load() != (int)CarMode::REV;
    const float motor = pv && patchOn ? pv->probe("motorRpm") : NAN, regen = pv && patchOn ? pv->probe("regen") : NAN;
    ImGui::PushFont(nullptr, ImGui::GetFontSize() * 2.f);
    if (electric) {
        ImGui::Text("%3.0f km/h", ro.kmh);
        if (std::isfinite(motor)) { ImGui::SameLine(); ImGui::Text("   motor %5.0f rpm", motor); }
    } else {
        ImGui::Text("%5.0f rpm", ro.rpm);
        ImGui::SameLine();
        if (ro.gear > 0) ImGui::Text("  gear %d", ro.gear); else ImGui::Text("  %s", ro.gear == 0 ? "N" : "-");
        ImGui::SameLine();
        ImGui::Text("  %3.0f km/h", ro.kmh);
    }
    ImGui::PopFont();
    if (ro.limiter) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1, 0.3f, 0.2f, 1), "LIMITER"); }

    const float third = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3;
    ImGui::ProgressBar(ro.load, ImVec2(electric ? third : ImGui::GetContentRegionAvail().x * 0.5f, 0), "load");
    if (electric) { ImGui::SameLine(); ImGui::ProgressBar(std::isfinite(regen) ? regen : 0.f, ImVec2(third, 0), "regen"); }
    ImGui::SameLine();
    ImGui::ProgressBar(snap.pedal, ImVec2(-1, 0), "pedal");

    // the last ~10 s: the revs (or the speed), and the load
    static float rpmHist[600] = {}, kmhHist[600] = {}, loadHist[600] = {};
    static int at = 0;
    rpmHist[at] = ro.rpm;
    kmhHist[at] = ro.kmh;
    loadHist[at] = ro.load;
    at = (at + 1) % 600;
    const float* hist = electric ? kmhHist : rpmHist;
    float top = electric ? 60.f : 1000.f;
    for (int i = 0; i < 600; ++i) top = std::max(top, hist[i]);
    ImGui::PlotLines("##rpm", hist, 600, at, electric ? "km/h" : "rpm", 0, top * 1.05f, ImVec2(-1, ImGui::GetFontSize() * 4));
    ImGui::PlotLines("##load", loadHist, 600, at, "load", 0, 1.05f, ImVec2(-1, ImGui::GetFontSize() * 2.5f));
    ImGui::TextDisabled("engine: %.1f %% of real time%s", snap.cpu * 100, ro.settled ? "   (settled)" : "");

    sc::PatchVoice* p = pv;
    if (p && ImGui::CollapsingHeader("every value")) {
        if (ImGui::BeginTable("values", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            for (auto& n : p->names()) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                plotButton(s, n);
                ImGui::SameLine();
                ImGui::TextUnformatted(n.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%.4g", p->probe(n));
            }
            ImGui::EndTable();
        }
    }
}
