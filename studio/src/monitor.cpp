// Listening closely: a node heard alone (solo), nodes silenced (mute), a node on the scope (tap);
// and A/B against a recording -- flip between the patch and it at matched loudness, with its
// average spectrum laid over the patch's on the scope.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>

#include "effects.h"
#include "studio.h"
#include "imgui_stdlib.h"

namespace fs = std::filesystem;

// --- solo / mute / tap -------------------------------------------------------------------------

void Studio::applyMonitors() {
    sc::PatchVoice* v = audio.engine.patch();
    audio.scopeTap = false;
    if (!v) return;
    if (!solo.empty() && !v->setSolo(solo)) { say("solo off: '" + solo + "' isn't heard any more"); solo.clear(); }
    for (auto it = muted.begin(); it != muted.end();) {
        if (v->setMute(*it, true)) ++it;
        else it = muted.erase(it);
    }
    for (auto it = bypassed.begin(); it != bypassed.end();) {
        if (v->setBypass(*it, true)) ++it;
        else it = bypassed.erase(it);
    }
    if (!tap.empty() && !v->setTap(tap)) { say("scope back to the output: '" + tap + "' isn't heard any more"); tap.clear(); }
    audio.scopeTap = !tap.empty();
}

void Studio::setSolo(const std::string& id) {
    std::string want = id == solo ? "" : id;
    std::lock_guard<std::mutex> g(audio.mu);
    sc::PatchVoice* v = audio.engine.patch();
    if (!v) return;
    if (!v->setSolo(want)) { say("'" + want + "' doesn't reach an output, so it isn't heard (wire it to one)"); return; }
    solo = want;
}

void Studio::toggleMute(const std::string& id) {
    bool m = !muted.count(id);
    std::lock_guard<std::mutex> g(audio.mu);
    sc::PatchVoice* v = audio.engine.patch();
    if (!v || !v->setMute(id, m)) return;
    if (m) muted.insert(id); else muted.erase(id);
}

void Studio::toggleBypass(const std::string& id) {
    bool on = !bypassed.count(id);
    std::lock_guard<std::mutex> g(audio.mu);
    sc::PatchVoice* v = audio.engine.patch();
    if (!v) return;
    if (!v->setBypass(id, on)) { say("'" + id + "' has no input to pass through: mute it instead"); return; }
    if (on) bypassed.insert(id); else bypassed.erase(id);
}

void Studio::setTap(const std::string& id) {
    std::string want = id == tap ? "" : id;
    std::lock_guard<std::mutex> g(audio.mu);
    sc::PatchVoice* v = audio.engine.patch();
    if (!v) return;
    if (!v->setTap(want)) { say("'" + want + "' doesn't reach an output, so it isn't run (wire it to one)"); return; }
    tap = want;
    audio.scopeTap = !tap.empty();
}

void drawMonitorButtons(Studio& s, const std::string& id, bool small) {
    auto button = [&](const char* label, bool on, ImU32 col, const char* tip) {
        if (on) {
            ImGui::PushStyleColor(ImGuiCol_Button, col);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
        }
        bool hit = small ? ImGui::SmallButton(label) : ImGui::Button(label);
        if (on) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        return hit;
    };
    ImGui::PushID(id.c_str());
    if (button(small ? "S" : "solo", s.solo == id, IM_COL32(200, 160, 30, 255), "solo: hear only this node (again: everything)")) s.setSolo(id);
    ImGui::SameLine(0, small ? 2.f : -1.f);
    if (button(small ? "M" : "mute", s.muted.count(id) > 0, IM_COL32(180, 60, 60, 255), "mute: this node gives silence (and so does what it feeds, as far as it's from it)")) s.toggleMute(id);
    ImGui::SameLine(0, small ? 2.f : -1.f);
    // bypass: only a node with an input to pass on (not a source, not an output)
    bool canBypass = false;
    if (Value* n = s.doc.node(id)) {
        const sc::PatchType* t = nodeType(typeOf(*n));
        canBypass = t && t->hasOutput && !t->inputs.empty() && std::string(t->inputs[0]) == "in";
    }
    ImGui::BeginDisabled(!canBypass);
    if (button(small ? "B" : "bypass", s.bypassed.count(id) > 0, IM_COL32(200, 120, 40, 255),
               "bypass: take this node out -- what goes in comes straight out, as if it weren't there")) s.toggleBypass(id);
    ImGui::EndDisabled();
    if (!canBypass && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("bypass: only for a block with an input to pass through (a source has none: mute it)");
    ImGui::SameLine(0, small ? 2.f : -1.f);
    if (button(small ? "~" : "scope", s.tap == id, IM_COL32(60, 140, 200, 255), "scope: show this node's signal on the scope (what you hear doesn't change)")) s.setTap(id);
    ImGui::PopID();
}

// --- the reference ----------------------------------------------------------------------------

bool Studio::loadReference(const std::string& typed) {
    std::string path = typed;
    if (!path.empty() && path[0] == '~') if (const char* home = std::getenv("HOME")) path = home + path.substr(1);
    std::error_code ec;
    if (!fs::path(path).is_absolute() && !doc.dir().empty() && fs::exists(fs::path(doc.dir()) / path, ec)) path = (fs::path(doc.dir()) / path).string();
    std::vector<float> l, r;
    int rate = 48000;
    if (!sc::readWavStereo(path, l, r, &rate) || l.size() < 1024) { say("can't read '" + path + "' (a 16-bit PCM WAV)", 8); return false; }
    auto ref = std::make_shared<Reference>();
    ref->path = path;
    // to the studio's rate (cubic)
    const double step = (double)rate / AudioHost::SR;
    size_t n = (size_t)((double)(l.size() - 3) / step);
    ref->l.resize(n);
    ref->r.resize(n);
    auto cubic = [](const std::vector<float>& d, double p) {
        size_t i = (size_t)p;
        float t = (float)(p - (double)i);
        float xm = d[i > 0 ? i - 1 : 0], x0 = d[i], x1 = d[i + 1], x2 = d[i + 2];
        float c1 = 0.5f * (x1 - xm), c2 = xm - 2.5f * x0 + 2.f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
        return ((c3 * t + c2) * t + c1) * t + x0;
    };
    double ms = 0;
    for (size_t i = 0; i < n; ++i) {
        ref->l[i] = rate == AudioHost::SR ? l[i] : cubic(l, i * step);
        ref->r[i] = rate == AudioHost::SR ? r[i] : cubic(r, i * step);
        double m = 0.5 * (ref->l[i] + ref->r[i]);
        ms += m * m;
    }
    ref->meanSq = ms / std::max<size_t>(1, n);
    // its average spectrum, in the scope's units (the scope's FFT and window, power averaged)
    const int N = SCOPE_FFT;
    std::vector<double> pw(N / 2, 0.0);
    std::vector<std::complex<float>> a(N);
    int frames = 0;
    for (size_t at = 0; at + N <= n && frames < 1500; at += N / 2, ++frames) {
        for (int i = 0; i < N; ++i) {
            float w = 0.5f - 0.5f * std::cos(2 * (float)M_PI * i / (N - 1));
            a[i] = 0.5f * (ref->l[at + i] + ref->r[at + i]) * w;
        }
        scopeFft(a);
        for (int k = 0; k < N / 2; ++k) pw[k] += std::norm(a[k]);
    }
    const float norm = 2.f / (N * 0.5f);
    refSpec.assign(N / 2, -200.f);
    for (int k = 0; k < N / 2 && frames > 0; ++k) refSpec[k] = 10.f * std::log10((float)(pw[k] / frames) * norm * norm + 1e-18f);
    audio.setReference(ref);
    refInput = typed;
    say("reference: " + fs::path(path).filename().string() + " (" + std::to_string((int)std::round(ref->seconds())) + " s)  --  B flips between it and the patch");
    return true;
}

void Studio::flipAB() {
    if (!audio.reference()) { say("load a reference first (the Reference window)"); return; }
    audio.refListen = !audio.refListen;
}

void drawReference(Studio& s) {
    AudioHost& au = s.audio;
    auto ref = au.reference();
    const float btn = ImGui::GetFrameHeight() * 1.2f;

    ImGui::TextDisabled("a recording to compare with: flip between it and the patch (B), level-matched");
    bool done = false;
    ImGui::SetNextItemWidth(-btn * 3.6f);
    if (ImGui::InputTextWithHint("##ref", "a WAV: relative to the patch, absolute, or ~/...", &s.refInput, ImGuiInputTextFlags_EnterReturnsTrue)) done = true;
    ImGui::SameLine();
    std::string picked;
    if (wavPicker(s.doc, btn, &picked)) { s.refInput = picked; done = true; }
    ImGui::SameLine();
    if (ImGui::Button("load")) done = true;
    if (done && !s.refInput.empty()) s.loadReference(s.refInput);
    if (!ref) { ImGui::TextDisabled("no reference loaded"); return; }

    ImGui::TextUnformatted(fs::path(ref->path).filename().string().c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ref->path.c_str());

    // A / B
    bool b = au.refListen;
    auto side = [&](const char* label, bool on) {
        if (on) { ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(60, 130, 70, 255)); ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(70, 150, 80, 255)); }
        bool hit = ImGui::Button(label, ImVec2(ImGui::GetFontSize() * 9, ImGui::GetFrameHeight() * 1.5f));
        if (on) ImGui::PopStyleColor(2);
        return hit;
    };
    if (side("A  the patch", !b)) au.refListen = false;
    ImGui::SameLine();
    if (side("B  the reference", b)) au.refListen = true;
    ImGui::SameLine();
    ImGui::TextDisabled("B flips");

    bool match = au.refMatch;
    if (ImGui::Checkbox("match loudness", &match)) au.refMatch = match;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("the reference levelled to the patch's loudness over the last 4 s,\nso you hear the difference in sound, not in level");
    ImGui::SameLine();
    float trim = au.refTrimDb;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    if (ImGui::DragFloat("trim", &trim, 0.1f, -24.f, 24.f, "%+.1f dB")) au.refTrimDb = trim;
    ImGui::SameLine();
    if (ImGui::SmallButton("0")) au.refTrimDb = 0.f;

    float pos = au.refPos, len = (float)ref->seconds();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##pos", &pos, 0.f, len, "%.1f s")) au.refSeek = pos;
    float fileDb = 10.f * std::log10((float)ref->meanSq + 1e-12f);
    ImGui::TextDisabled("patch %.1f dBFS (4 s)  |  reference %.1f dBFS as recorded, played %+.1f dB", au.patchDb.load(), fileDb, au.refGainDb.load());
    ImGui::TextDisabled("on the scope: the reference's average spectrum (orange) against the patch's (blue)");
}
