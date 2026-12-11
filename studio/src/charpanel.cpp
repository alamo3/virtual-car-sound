// The Character window: the sound in qualities you'd say out loud, against a reference if there's
// one, and what to turn to move each -- measured, not guessed: the patch is rendered through the
// standard drive with every knob and field nudged in turn, in the background, after each edit.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "studio.h"

using namespace character;

namespace {

// the patch as it plays: its knobs where they're turned
Value withKnobs(Studio& s) {
    Value r = s.doc.root;
    Value* knobs = jget(r, "knobs");
    for (auto& kv : s.knobValues) {
        Value* k = knobs ? jget(*knobs, kv.first) : nullptr;
        if (!k) continue;
        if (k->isNum()) *k = jnum(kv.second); else jset(*k, "value", jnum(kv.second));
    }
    return r;
}

void startAnalysis(Studio& s, const std::string& text) {
    CharacterState& c = s.chr;
    if (c.worker.joinable()) c.worker.join();
    Value root = withKnobs(s);
    c.cancel = false;
    c.done = 0;
    c.total = (int)candidates(root).size();
    c.pendingText = text;
    c.running = true;
    const std::string dir = s.doc.dir();
    c.worker = std::thread([&c, root, dir, text] {
        DriveMeasure b{};
        std::vector<Effect> fx;
        std::string err;
        const bool ok = measureEffects(root, dir, &b, &fx, &err, &c.cancel, &c.done);
        std::lock_guard<std::mutex> g(c.m);
        if (ok) { c.base = b; c.effects = std::move(fx); c.measuredText = text; c.err.clear(); }
        else if (!c.cancel) { c.err = err; c.measuredText = text; }
        c.running = false;
    });
}

std::string fmtQ(int q, float v) {
    if (q == ROUGH) return roughPercent(v);
    char b[32];
    std::snprintf(b, sizeof b, "%.1f dB", v);
    return b;
}

// one suggestion: a control, which way, and what a step of it does
struct Move { const Effect* e; int dir; float gain; int sideQ; float side; };

std::vector<Move> movesFor(const std::vector<Effect>& fx, int q, int more, int window) {
    std::vector<Move> out;
    for (auto& e : fx) {
        auto d = [&](int qq) {
            if (window >= 0) return e.delta[window][qq];
            float m = 0;
            for (int w = 0; w < NWIN; ++w) m += e.delta[w][qq];
            return m / NWIN;
        };
        const float x = d(q);
        if (std::fabs(x) < 0.15f) continue;
        Move mv{&e, (x > 0) == (more > 0) ? 1 : -1, std::fabs(x), -1, 0};
        // what else it does most, if it's worth saying
        for (int k = 0; k < NQ; ++k) {
            if (k == q) continue;
            const float y = d(k) * mv.dir;
            if (std::fabs(y) >= quality(k).notable * 0.5f && std::fabs(y) > std::fabs(mv.side)) { mv.sideQ = k; mv.side = y; }
        }
        out.push_back(mv);
    }
    std::sort(out.begin(), out.end(), [](const Move& a, const Move& b) { return a.gain > b.gain; });
    if (out.size() > 4) out.resize(4);
    return out;
}

void apply(Studio& s, const Move& m) {
    s.doc.checkpoint();
    const Candidate& c = m.e->c;
    if (!c.knob.empty()) {
        // a knob turned live: that's where it starts from
        if (s.knobValues.count(c.knob)) {
            Value* k = jget(*jget(s.doc.root, "knobs"), c.knob);
            if (k->isNum()) *k = jnum(s.knobValues[c.knob]); else jset(*k, "value", jnum(s.knobValues[c.knob]));
        }
        nudge(s.doc.root, c, m.dir);
        Value* k = jget(*jget(s.doc.root, "knobs"), c.knob);
        const Value* v = k->isNum() ? k : k->get("value");
        if (v && v->isNum()) s.knobValues[c.knob] = (float)v->num;
    } else nudge(s.doc.root, c, m.dir);
    s.edited();
    s.say(c.label + (m.dir > 0 ? " up a step" : " down a step") + " (Ctrl+Z undoes it)");
}

void drawMoves(Studio& s, const std::vector<Effect>& fx, int q, int more, int window, bool stale) {
    const Quality& Q = quality(q);
    auto moves = movesFor(fx, q, more, window);
    ImGui::TextDisabled("to make it %s:", more > 0 ? Q.more : Q.less);
    if (moves.empty()) { ImGui::SameLine(); ImGui::TextDisabled("nothing in this patch moves it much"); return; }
    for (auto& mv : moves) {
        ImGui::PushID(mv.e->c.label.c_str());
        ImGui::PushID(more);
        // can it go that way? (a knob at its end can't)
        Value probe = s.doc.root;
        const bool can = nudge(probe, mv.e->c, mv.dir);
        ImGui::BeginDisabled(!can || stale);
        if (ImGui::SmallButton(mv.dir > 0 ? "up" : "down")) apply(s, mv);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", !can ? "it's at the end of its range" : stale ? "wait: the patch changed, measuring again"
                                    : mv.e->c.knob.empty() ? "a step: x1.25 (down: / 1.25)" : "a step: 15 % of the knob's range");
        ImGui::SameLine();
        ImGui::TextUnformatted(mv.e->c.label.c_str());
        ImGui::SameLine(ImGui::GetFontSize() * 11.5f);
        ImGui::Text("%s%.1f dB", more > 0 ? "+" : "-", mv.gain);
        if (mv.sideQ >= 0) {
            ImGui::SameLine();
            ImGui::TextDisabled(" also %s %+.1f", mv.side > 0 ? quality(mv.sideQ).more : quality(mv.sideQ).less, mv.side);
        }
        ImGui::PopID();
        ImGui::PopID();
    }
}

}  // namespace

void drawCharacter(Studio& s) {
    CharacterState& c = s.chr;
    const double t = ImGui::GetTime();

    // what moves what: measured again (in the background) a moment after each edit
    const std::string text = sc::json::write(withKnobs(s));
    static std::string lastSeen;
    if (text != lastSeen) { lastSeen = text; c.editedAt = t; }
    bool stale;
    {
        std::lock_guard<std::mutex> g(c.m);
        stale = c.measuredText != text;
    }
    if (stale && !c.running && t - c.editedAt > 1.2 && s.compileError.empty()) startAnalysis(s, text);

    // what to compare
    static const char* PATCH[] = {"as you hear it now (the last 4 s)", "cruising (the standard drive)", "pulling hard (the standard drive)", "off the pedal (the standard drive)"};
    static const char* REF[] = {"nothing", "the reference (all of it)", "the reference (the 4 s playing now)"};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15);
    ImGui::Combo("the patch", &c.patchSide, PATCH, 4);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("now: drive the car to match what the reference is doing (a hard pull, a cruise) and compare");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15);
    ImGui::Combo("against", &c.refSide, REF, 3);
    auto ref = s.audio.reference();
    if (c.refSide > 0 && !ref) { ImGui::SameLine(); ImGui::TextDisabled("(load one in Reference)"); }

    // the patch's side
    Measure pm;
    if (c.patchSide == 0) {
        if (t - c.nowAt > 0.5) {
            c.nowAt = t;
            const bool patch = s.audio.car.listen.load() == (int)sc::Sound::PATCH && !s.audio.refListen;
            auto x = s.audio.recent(AudioHost::RECENT);
            c.now = patch && x.size() > (size_t)AudioHost::SR ? measure(x.data(), x.size(), AudioHost::SR) : Measure{};
        }
        pm = c.now;
    } else {
        std::lock_guard<std::mutex> g(c.m);
        pm = c.base[c.patchSide - 1];
    }
    // the reference's
    Measure rm;
    if (c.refSide > 0 && ref) {
        const int which = c.refSide == 2 ? (int)(s.audio.refPos.load() / 2) + 2 : 1;   // the playing part: re-measured every 2 s
        if (c.refFor != ref.get() || c.refSideFor != which) {
            c.refFor = ref.get();
            c.refSideFor = which;
            std::vector<float> m;
            size_t a = 0, b = ref->l.size();
            if (c.refSide == 2) {
                const size_t mid = (size_t)(s.audio.refPos.load() * 48000);
                a = mid > 2 * 48000 ? mid - 2 * 48000 : 0;
                b = std::min(ref->l.size(), a + 4 * 48000);
            }
            b = std::min(b, a + (size_t)90 * 48000);
            for (size_t i = a; i < b; ++i) m.push_back(0.5f * (ref->l[i] + ref->r[i]));
            c.ref = measure(m.data(), m.size(), 48000);
        }
        rm = c.ref;
    }
    const bool haveRef = rm.valid;

    // the qualities
    ImGui::Spacing();
    if (!pm.valid) ImGui::TextDisabled(c.patchSide == 0 ? "(play the patch to measure it)" : "(measuring the patch...)");
    std::vector<Effect> fx;
    int window = c.patchSide == 0 ? -1 : c.patchSide - 1;
    {
        std::lock_guard<std::mutex> g(c.m);
        fx = c.effects;
    }
    if (ImGui::BeginTable("qualities", haveRef ? 4 : 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("quality", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5.5f);
        ImGui::TableSetupColumn("patch", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 4.3f);
        if (haveRef) {
            ImGui::TableSetupColumn("reference", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 4.6f);
            ImGui::TableSetupColumn("the reference is", ImGuiTableColumnFlags_WidthStretch);
        }
        ImGui::TableHeadersRow();
        for (int q = 0; q < NQ; ++q) {
            const Quality& Q = quality(q);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(Q.name);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Q.what);
            ImGui::TableNextColumn();
            if (pm.valid) ImGui::TextUnformatted(fmtQ(q, pm.v[q]).c_str()); else ImGui::TextDisabled("-");
            if (!haveRef) continue;
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(fmtQ(q, rm.v[q]).c_str());
            ImGui::TableNextColumn();
            if (!pm.valid) continue;
            const float d = rm.v[q] - pm.v[q];
            if (q == LOUD) {
                ImGui::TextDisabled("%+.1f dB", d);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("a recording's level says little about the car's: A/B's match loudness levels them");
                continue;
            }
            if (std::fabs(d) < Q.notable) ImGui::TextDisabled("about the same");
            else ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "%s %+.1f", d > 0 ? Q.more : Q.less, d);
        }
        ImGui::EndTable();
    }

    // what to turn
    ImGui::Spacing();
    ImGui::SeparatorText("what to turn");
    if (c.running) {
        ImGui::ProgressBar(c.total ? (float)c.done / c.total : 0.f, ImVec2(-1, 0), "measuring what each control does...");
    } else if (!c.err.empty()) {
        ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "couldn't measure: %s", c.err.c_str());
    } else if (stale && !fx.empty()) {
        ImGui::TextDisabled("the patch changed: measuring again in a moment");
    }
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Each control nudged a step and the patch driven through the standard drive%s: what it did to each quality.",
                        window >= 0 ? (std::string(" (") + windowName(window) + ")").c_str() : " (all of it)");
    ImGui::PopTextWrapPos();
    if (fx.empty()) return;
    for (int q = 0; q < NQ; ++q) {
        const Quality& Q = quality(q);
        // against a reference, the way to go is the way it differs
        int want = 0;
        if (haveRef && pm.valid && q != LOUD) {
            const float d = rm.v[q] - pm.v[q];
            if (std::fabs(d) >= Q.notable) want = d > 0 ? 1 : -1;
        }
        char label[96];
        if (want) std::snprintf(label, sizeof label, "%s: make it %s, like the reference###%s", Q.name, want > 0 ? Q.more : Q.less, Q.name);
        else std::snprintf(label, sizeof label, "%s: %s or %s###%s", Q.name, Q.more, Q.less, Q.name);
        if (want) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.8f, 0.4f, 1));
        const bool open = ImGui::TreeNodeEx(label, want ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        if (want) ImGui::PopStyleColor();
        if (!open) continue;
        if (want) drawMoves(s, fx, q, want, window, stale);
        else { drawMoves(s, fx, q, 1, window, stale); drawMoves(s, fx, q, -1, window, stale); }
        ImGui::TreePop();
    }
}
