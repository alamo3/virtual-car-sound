// A block's own picture at the top of the Inspector, as an effect's panel in FMOD Studio: a filter's
// response (drag its handle: frequency across, gain or level up; the wheel for its Q), an envelope's
// shape (drag its corners), an LFO's cycle, a shaper's curve, a resonator's or stack's partials, and a
// modulator's last few seconds. Live: it draws what the block is doing now. Where a field is
// automated, dragging scales its curve (a frequency) or moves it (a gain, in dB).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#include "automation.h"
#include "curvedata.h"
#include "dsp.h"
#include "studio.h"

using namespace autom;

namespace {

const ImU32 GRID = IM_COL32(255, 255, 255, 18), AXIS = IM_COL32(150, 155, 165, 220), LINE = IM_COL32(110, 190, 255, 255),
            LIVE = IM_COL32(120, 230, 140, 255), HOT = IM_COL32(255, 220, 120, 255), FILL = IM_COL32(110, 190, 255, 40);

float fieldNow(Studio& s, const Value& obj, const std::string& prefix, const char* field, float def) {
    if (sc::PatchVoice* p = s.audio.engine.patch()) {
        float v = p->trace(prefix + "." + field);
        if (!std::isnan(v)) return v;
    }
    const Value* v = obj.get(field);
    return v && v->isNum() ? (float)v->num : def;
}

// the row a drag moves: a number, or the first row that's a number or a drawn curve (the rows
// multiplied: scaling one scales it all). -1: none (a dB gain moves only a lone row)
int adjustRow(const Value* f, bool additive) {
    if (!f || f->isNum()) return 0;
    View v = read(*f);
    if (additive && v.rows.size() != 1) return -1;
    if (!v.op.empty() && v.op != "mul") return -1;
    for (int i = 0; i < (int)v.rows.size(); ++i)
        if (v.rows[i].kind == NUMBER || (v.rows[i].kind == SOURCE && v.rows[i].curve)) return i;
    return -1;
}
bool adjustable(const Value* f, bool additive) { return adjustRow(f, additive) >= 0; }

// a drag on a field: from where it was when the drag began, to target (scaling, or adding for dB)
struct Adjust {
    std::string key;     // prefix.field being dragged
    Value snap;          // the field then (null: absent)
    float v0 = 0;        // its value then
    double last = 0;
};
Adjust adj;

void beginAdjust(Studio& s, Value& obj, const std::string& prefix, const char* field, float def) {
    s.doc.checkpoint();
    adj.key = prefix + "." + field;
    const Value* f = obj.get(field);
    adj.snap = f ? *f : Value();
    adj.v0 = fieldNow(s, obj, prefix, field, def);
}

void adjustTo(Studio& s, Value& obj, const char* field, float target, bool additive) {
    float tidy = curves::tidy(target, std::max(1e-3f, std::fabs(target)));
    if (adj.snap.type == Value::Null || adj.snap.isNum()) {
        jset(obj, field, jnum(tidy));
        s.liveConstant(adj.key, tidy);
        return;
    }
    Value f = adj.snap;
    View v = read(f);
    const int row = adjustRow(&f, additive);
    if (row < 0) return;
    Value* t = term(f, v, row);
    const float ratio = adj.v0 != 0 ? target / adj.v0 : 1.f, delta = target - adj.v0;
    if (v.rows[row].kind == NUMBER) t->num = additive ? t->num + delta : t->num * ratio;
    else {
        std::vector<curves::Pt> pts;
        curves::readPoints(*t, pts);
        float span = 0;
        for (auto& p : pts) span = std::max(span, std::fabs(p.y));
        for (auto& p : pts) p.y = curves::tidy(additive ? p.y + delta : p.y * ratio, std::max(1e-3f, span));
        curves::writePoints(*t, pts);
    }
    jset(obj, field, f);
    s.doc.dirty = true;
    if (ImGui::GetTime() - adj.last > 0.15) { s.edited(); adj.last = ImGui::GetTime(); }
}

// the graph's area: an invisible button, and the mapping into it
struct Area {
    ImVec2 o, o1;
    float W, H;
    bool hovered, active;
    ImDrawList* dl;
};
Area area(float heightEm) {
    Area a;
    const float fs = ImGui::GetFontSize();
    a.o = ImGui::GetCursorScreenPos();
    a.W = ImGui::GetContentRegionAvail().x;
    a.H = fs * heightEm;
    ImGui::InvisibleButton("##view", ImVec2(a.W, a.H));
    a.hovered = ImGui::IsItemHovered();
    a.active = ImGui::IsItemActive();
    a.o1 = ImVec2(a.o.x + a.W, a.o.y + a.H);
    a.dl = ImGui::GetWindowDrawList();
    a.dl->AddRectFilled(a.o, a.o1, IM_COL32(22, 24, 28, 255), 3.f);
    return a;
}

// --- a filter: its response, 20 Hz - 20 kHz, -30..+18 dB ---------------------------------------
void filterView(Studio& s, Value& obj, const std::string& prefix) {
    static const char* MODES[] = {"lowpass", "highpass", "bandpass", "peak", "lowshelf", "highshelf"};
    int mode = 0;
    if (const Value* m = obj.get("mode"); m && m->isStr()) for (int i = 0; i < 6; ++i) if (m->str == MODES[i]) mode = i;
    int stages = 1;
    if (const Value* st = obj.get("stages"); st && st->isNum()) stages = std::clamp((int)st->num, 1, 4);
    const float f = fieldNow(s, obj, prefix, "freq", 1000), q = std::max(0.05f, fieldNow(s, obj, prefix, "q", 0.707f)),
                db = fieldNow(s, obj, prefix, "gain", 0);
    const bool gainMode = mode >= 3;
    const int SR = 48000;
    sc::Biq b;
    switch (mode) {
        case 1: b.highPass(f, q, SR); break;
        case 2: b.bandPass(f, q, SR); break;
        case 3: b.peak(f, q, db, SR); break;
        case 4: b.lowShelf(f, q, db, SR); break;
        case 5: b.highShelf(f, q, db, SR); break;
        default: b.lowPass(f, q, SR);
    }
    auto resp = [&](float hz) { return 20.f * std::log10(std::max(1e-6f, std::pow(b.magnitude(hz, SR), (float)stages))); };

    Area a = area(8.5f);
    const float lf0 = std::log10(20.f), lf1 = std::log10(20000.f), d0 = -30, d1 = 18;
    auto X = [&](float hz) { return a.o.x + (std::log10(hz) - lf0) / (lf1 - lf0) * a.W; };
    auto Y = [&](float d) { return a.o.y + (1 - (std::clamp(d, d0, d1) - d0) / (d1 - d0)) * a.H; };
    auto HZ = [&](float x) { return std::pow(10.f, lf0 + (x - a.o.x) / a.W * (lf1 - lf0)); };
    auto DB = [&](float y) { return d0 + (1 - (y - a.o.y) / a.H) * (d1 - d0); };
    ImDrawList* dl = a.dl;
    dl->PushClipRect(a.o, a.o1, true);
    for (float g : {50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f}) dl->AddLine(ImVec2(X(g), a.o.y), ImVec2(X(g), a.o1.y), GRID);
    for (float d = -24; d <= 12; d += 12) dl->AddLine(ImVec2(a.o.x, Y(d)), ImVec2(a.o1.x, Y(d)), d == 0 ? IM_COL32(255, 255, 255, 45) : GRID);
    std::vector<ImVec2> line;
    for (int i = 0; i <= 160; ++i) { float hz = std::pow(10.f, lf0 + (lf1 - lf0) * i / 160.f); line.push_back(ImVec2(X(hz), Y(resp(hz)))); }
    const ImDrawListFlags fl = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;   // no seams between the slices
    for (size_t i = 1; i < line.size(); ++i)
        dl->AddQuadFilled(ImVec2(line[i - 1].x, Y(0)), line[i - 1], line[i], ImVec2(line[i].x, Y(0)), FILL);
    dl->Flags = fl;
    dl->AddPolyline(line.data(), (int)line.size(), LINE, 0, 2.f);
    // the handle: at the frequency; up and down its gain (peak, shelves) or nothing
    const ImVec2 h(X(std::clamp(f, 20.f, 20000.f)), gainMode ? Y(db) : Y(resp(f)));
    const ImGuiIO& io = ImGui::GetIO();
    const bool near = a.hovered && std::hypot(io.MousePos.x - h.x, io.MousePos.y - h.y) < ImGui::GetFontSize() * 1.2f;
    const bool fAdj = adjustable(obj.get("freq"), false), gAdj = gainMode && adjustable(obj.get("gain"), true), qAdj = adjustable(obj.get("q"), false);
    static int dragging = 0;   // 1: the handle
    static float g0 = 0;
    if (a.active && ImGui::IsItemActivated() && near && (fAdj || gAdj)) { dragging = 1; beginAdjust(s, obj, prefix, "freq", 1000); g0 = db; }
    if (dragging == 1 && a.active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
        if (fAdj) { adj.key = prefix + ".freq"; adjustTo(s, obj, "freq", std::clamp(HZ(io.MousePos.x), 20.f, 20000.f), false); }
        if (gAdj) {
            // the gain: its own drag state, swapped in
            static Adjust gadj;
            if (ImGui::IsItemActivated() || gadj.key != prefix + ".gain") {
                gadj = Adjust{prefix + ".gain", obj.get("gain") ? *obj.get("gain") : Value(), g0, 0};
            }
            std::swap(adj, gadj);
            adjustTo(s, obj, "gain", std::clamp(DB(io.MousePos.y), -24.f, 18.f), true);
            std::swap(adj, gadj);
        }
    }
    if (dragging && !a.active) {
        dragging = 0;
        s.edited();
    }
    // the wheel: Q
    if (a.hovered && io.MouseWheel != 0 && qAdj) {
        beginAdjust(s, obj, prefix, "q", 0.707f);
        adjustTo(s, obj, "q", std::clamp(q * std::pow(1.12f, io.MouseWheel), 0.1f, 30.f), false);
        s.edited();
    }
    const float r = ImGui::GetFontSize() * 0.35f;
    dl->AddCircleFilled(h, near || dragging ? r * 1.4f : r, (fAdj || gAdj) ? (near || dragging ? HOT : IM_COL32(230, 235, 245, 255)) : IM_COL32(120, 125, 135, 255));
    dl->PopClipRect();
    char b1[64];
    for (float g : {100.f, 1000.f, 10000.f}) { std::snprintf(b1, sizeof b1, g >= 1000 ? "%.0fk" : "%.0f", g >= 1000 ? g / 1000 : g); dl->AddText(ImVec2(X(g) + 2, a.o1.y - ImGui::GetFontSize()), AXIS, b1); }
    std::snprintf(b1, sizeof b1, "%s  %.0f Hz  Q %.2f%s", MODES[mode], f, q, stages > 1 ? (std::string("  x") + std::to_string(stages)).c_str() : "");
    dl->AddText(ImVec2(a.o.x + 4, a.o.y + 2), AXIS, b1);
    if (gainMode) { std::snprintf(b1, sizeof b1, "%+.1f dB", db); dl->AddText(ImVec2(a.o1.x - ImGui::CalcTextSize(b1).x - 4, a.o.y + 2), AXIS, b1); }
    if (a.hovered) {
        std::string tip = "its response now (it moves as the car does)\n";
        tip += fAdj ? "drag the dot: across sets the frequency" : "the frequency is a formula: shape it below";
        if (gainMode) tip += gAdj ? ", up and down the gain" : "; the gain is a formula";
        tip += qAdj ? "\nthe wheel: Q (how sharp)" : "";
        if (!dragging) ImGui::SetTooltip("%s", tip.c_str());
        else ImGui::SetTooltip("%.0f Hz%s", f, gainMode ? ("  " + std::to_string((int)std::round(db)) + " dB").c_str() : "");
    }
}

// --- a modulator's history: what it did over the last few seconds --------------------------------
std::map<std::string, std::vector<float>> hist;
void history(Studio& s, const std::string& id, float lo, float hi) {
    auto& h = hist[id];
    sc::PatchVoice* p = s.audio.engine.patch();
    const float v = p ? p->probe(id) : NAN;
    if (!std::isnan(v)) { h.push_back(v); if (h.size() > 360) h.erase(h.begin()); }
    Area a = area(3.f);
    auto Y = [&](float y) { return a.o.y + (1 - (std::clamp(y, lo, hi) - lo) / std::max(1e-6f, hi - lo)) * a.H; };
    if (lo < 0) a.dl->AddLine(ImVec2(a.o.x, Y(0)), ImVec2(a.o1.x, Y(0)), GRID);
    std::vector<ImVec2> line;
    for (size_t i = 0; i < h.size(); ++i) line.push_back(ImVec2(a.o1.x - (h.size() - 1 - i) * a.W / 359.f, Y(h[i])));
    if (line.size() > 1) a.dl->AddPolyline(line.data(), (int)line.size(), LIVE, 0, 1.5f);
    a.dl->AddText(ImVec2(a.o.x + 4, a.o.y + 2), AXIS, std::isnan(v) ? "(not playing)" : "the last few seconds");
    if (a.hovered) ImGui::SetTooltip("what it did lately: newest on the right (now %.3g)", v);
}

// --- an envelope: ADSR; drag its corners --------------------------------------------------------
// attack across; the decay's end across (decay) and up and down (the sustain level); how long it's
// held open across (hold); the release's end across. Without a sustain it's attack, hold, decay:
// dragging the top down gives it one (and its old decay becomes the release, so its tail stays).
void envView(Studio& s, Value& obj, const std::string& prefix) {
    const bool adsr = obj.get("sustain") != nullptr;
    const float at = std::max(0.f, fieldNow(s, obj, prefix, "attack", 0.005f)), ho = std::max(0.f, fieldNow(s, obj, prefix, "hold", 0)),
                de = std::max(1e-4f, fieldNow(s, obj, prefix, "decay", 0.3f)),
                su = adsr ? std::clamp(fieldNow(s, obj, prefix, "sustain", 1), 0.f, 1.f) : 1.f,
                re = std::max(1e-4f, obj.get("release") ? fieldNow(s, obj, prefix, "release", 0.3f) : de);
    const bool gated = obj.get("gate") != nullptr;
    // how long it's drawn open: its hold (a gate: as long as you hold it -- drawn as a stretch)
    const float open = adsr ? std::max(ho, de * 1.2f) : ho;
    static float span = 0;
    static int dragging = -1;
    if (dragging < 0) span = (at + open + re) * 1.12f;
    if (adsr) ImGui::TextDisabled("attack %.3g s   decay %.3g s   sustain %.2f   release %.3g s   hold %.3g s", at, de, su, re, ho);
    else ImGui::TextDisabled("attack %.3g s   hold %.3g s   decay %.3g s", at, ho, de);
    Area a = area(6.f);
    auto X = [&](float t) { return a.o.x + t / span * a.W; };
    auto Y = [&](float v) { return a.o.y + (1 - v) * (a.H - 4) + 2; };
    auto level = [&](float t) {
        if (t < at) return t / std::max(1e-6f, at);
        if (t < at + open) return adsr ? su + (1 - su) * std::exp(-(t - at) * 4.6f / de) : 1.f;
        const float from = adsr ? su + (1 - su) * std::exp(-open * 4.6f / de) : 1.f;
        return from * std::exp(-(t - at - open) * 4.6f / re);
    };
    std::vector<ImVec2> line;
    for (int i = 0; i <= 240; ++i) { const float t = span * i / 240.f; line.push_back(ImVec2(X(t), Y(level(t)))); }
    const ImDrawListFlags fl = a.dl->Flags;
    a.dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (size_t i = 1; i < line.size(); ++i)
        a.dl->AddQuadFilled(ImVec2(line[i - 1].x, a.o1.y), line[i - 1], line[i], ImVec2(line[i].x, a.o1.y), FILL);
    a.dl->Flags = fl;
    // where it's open: shaded (the key held down, in a synth)
    a.dl->AddRectFilled(ImVec2(X(at), a.o.y), ImVec2(X(at + open), a.o1.y), IM_COL32(255, 255, 255, 10));
    a.dl->AddPolyline(line.data(), (int)line.size(), LINE, 0, 2.f);
    // the handles: attack, decay / sustain, hold (end of open), release
    enum { H_ATTACK, H_DECAY, H_HOLD, H_RELEASE, NH };
    const char* NAME[NH] = {"attack", "decay", "hold", "release"};
    const ImVec2 pts[NH] = {ImVec2(X(at), Y(1)), ImVec2(X(at + std::min(de, open)), Y(adsr ? level(at + std::min(de, open)) : 1)),
                            ImVec2(X(at + open), Y(level(at + open))), ImVec2(X(at + open + re), Y(level(at + open + re)))};
    const ImGuiIO& io = ImGui::GetIO();
    int near = -1;
    float best = ImGui::GetFontSize();
    for (int i = 0; i < NH; ++i) {
        if (!adsr && i == H_DECAY) continue;   // (without a sustain the top is drawn by attack and hold)
        const float d = std::hypot(io.MousePos.x - pts[i].x, io.MousePos.y - pts[i].y);
        if (a.hovered && d < best) { best = d; near = i; }
    }
    // without a sustain: the top line between attack and hold, dragged down, makes one
    const bool onTop = !adsr && a.hovered && near < 0 && io.MousePos.x > pts[H_ATTACK].x && io.MousePos.x < pts[H_HOLD].x && std::fabs(io.MousePos.y - Y(1)) < ImGui::GetFontSize() * 0.6f;
    static float startY = 0;
    if (ImGui::IsItemActivated() && (near >= 0 || onTop)) {
        dragging = onTop ? H_DECAY : near;
        s.doc.checkpoint();
        if (onTop) {   // becomes an ADSR: the old decay (the fall to silence) is now the release
            if (!obj.get("release")) jset(obj, "release", jnum(de));
            jset(obj, "sustain", jnum(1));
            jset(obj, "decay", jnum(std::max(0.05f, de * 0.5f)));
            s.edited();
        }
        startY = io.MousePos.y;
    }
    if (dragging >= 0 && a.active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
        const float t = std::max(0.f, (io.MousePos.x - a.o.x) / a.W * span);
        auto setNum = [&](const char* f, float v) {
            if (!adjustable(obj.get(f), false)) return;
            adj = Adjust{prefix + "." + f, obj.get(f) ? *obj.get(f) : Value(), fieldNow(s, obj, prefix, f, v), 0};
            adjustTo(s, obj, f, v, false);
        };
        switch (dragging) {
            case H_ATTACK: setNum("attack", std::max(0.f, t)); break;
            case H_DECAY:
                setNum("decay", std::max(0.005f, t - at));
                if (obj.get("sustain") && adjustable(obj.get("sustain"), false)) {
                    const float sv = std::clamp(1 - (io.MousePos.y - a.o.y - 2) / (a.H - 4), 0.f, 1.f);
                    jset(obj, "sustain", jnum(std::round(sv * 100) / 100));
                    s.liveConstant(prefix + ".sustain", std::round(sv * 100) / 100);
                }
                break;
            case H_HOLD: setNum("hold", std::max(0.f, t - at)); break;
            case H_RELEASE:
                if (adsr || obj.get("release")) setNum("release", std::max(0.005f, t - at - open));
                else setNum("decay", std::max(0.005f, t - at - open));
                break;
        }
    }
    if (dragging >= 0 && !a.active) { dragging = -1; s.edited(); }
    for (int i = 0; i < NH; ++i) {
        if (!adsr && i == H_DECAY) continue;
        const bool hot = i == near || i == dragging;
        a.dl->AddCircleFilled(pts[i], ImGui::GetFontSize() * (hot ? 0.45f : 0.32f), hot ? HOT : IM_COL32(230, 235, 245, 255));
    }
    if (onTop) a.dl->AddLine(pts[H_ATTACK], pts[H_HOLD], HOT, 3.f);
    if (a.hovered && dragging < 0) {
        if (near == H_ATTACK) ImGui::SetTooltip("attack: drag across (how long it takes to rise)");
        else if (near == H_DECAY) ImGui::SetTooltip("decay and sustain: across, how long it falls; up and down, the level it holds");
        else if (near == H_HOLD) ImGui::SetTooltip("hold: drag across (how long an event keeps it open%s)", gated ? "; a gate holds it as long as it's open" : "");
        else if (near == H_RELEASE) ImGui::SetTooltip("%s: drag across (how long it fades once closed)", adsr || obj.get("release") ? "release" : "decay");
        else if (onTop) ImGui::SetTooltip("drag down: give it a sustain level (an ADSR)");
        else ImGui::SetTooltip("its shape each time it opens; the shaded part is while it's open.\ndrag a corner%s", adsr ? "" : ", or the top line down for a sustain level");
    }
    (void)NAME;
}

// --- one firing's pulse (burst, pulses): rising over attack, falling over decay; drag either -----
void pulseView(Studio& s, Value& obj, const std::string& prefix) {
    const float td = std::max(1e-4f, fieldNow(s, obj, prefix, "decay", 0.004f)), ta = std::clamp(fieldNow(s, obj, prefix, "attack", 0), 0.f, td * 0.9f);
    // as the engine shapes it: exp(-t/decay) - exp(-t/attack), its peak at 1
    float tp = 0, norm = 1;
    if (ta > 1e-6f) { tp = ta * td / (td - ta) * std::log(td / ta); norm = 1.f / (std::exp(-tp / td) - std::exp(-tp / ta)); }
    auto shape = [&](float t) { return ta > 1e-6f ? norm * (std::exp(-t / td) - std::exp(-t / ta)) : std::exp(-t / td); };
    static float span = 0;
    static int dragging = -1;
    if (dragging < 0) span = td * 5.5f;
    ImGui::TextDisabled("each firing: rises over %.3g ms, falls over %.3g ms", ta * 1000, td * 1000);
    Area a = area(5.f);
    auto X = [&](float t) { return a.o.x + t / span * a.W; };
    auto Y = [&](float v) { return a.o.y + (1 - v) * (a.H - 4) + 2; };
    std::vector<ImVec2> line;
    for (int i = 0; i <= 200; ++i) { float t = span * i / 200.f; line.push_back(ImVec2(X(t), Y(shape(t)))); }
    const ImDrawListFlags fl = a.dl->Flags;
    a.dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (size_t i = 1; i < line.size(); ++i)
        a.dl->AddQuadFilled(ImVec2(line[i - 1].x, a.o1.y), line[i - 1], line[i], ImVec2(line[i].x, a.o1.y), FILL);
    a.dl->Flags = fl;
    a.dl->AddPolyline(line.data(), (int)line.size(), LINE, 0, 2.f);
    const char* F[2] = {"attack", "decay"};
    const ImVec2 pts[2] = {ImVec2(X(tp), Y(1)), ImVec2(X(td), Y(shape(td)))};
    const ImGuiIO& io = ImGui::GetIO();
    int near = -1;
    for (int i = 0; i < 2; ++i) if (a.hovered && std::hypot(io.MousePos.x - pts[i].x, io.MousePos.y - pts[i].y) < ImGui::GetFontSize()) near = i;
    if (ImGui::IsItemActivated() && near >= 0 && adjustable(obj.get(F[near]), false)) {
        dragging = near;
        beginAdjust(s, obj, prefix, F[near], near == 0 ? 0.f : 0.004f);
    }
    if (dragging >= 0 && a.active) {
        const float t = std::max(0.f, (io.MousePos.x - a.o.x) / a.W * span);
        // the peak's handle sets attack (roughly where it peaks); decay's, decay
        adjustTo(s, obj, F[dragging], dragging == 0 ? std::min(t * 0.5f, td * 0.85f) : std::max(1e-4f, t), false);
    }
    if (dragging >= 0 && !a.active) { dragging = -1; s.edited(); }
    for (int i = 0; i < 2; ++i) a.dl->AddCircleFilled(pts[i], ImGui::GetFontSize() * (i == near || i == dragging ? 0.45f : 0.32f), i == near || i == dragging ? HOT : IM_COL32(230, 235, 245, 255));
    char b[32];
    std::snprintf(b, sizeof b, "%.3g ms", span * 1000);
    a.dl->AddText(ImVec2(a.o1.x - ImGui::CalcTextSize(b).x - 4, a.o1.y - ImGui::GetFontSize()), AXIS, b);
    if (a.hovered && dragging < 0)
        ImGui::SetTooltip(near == 0 ? "drag across: attack (a slower rise is softer, less bright)" : near == 1 ? "drag across: decay (longer is fuller, shorter sharper)"
                                    : "one firing's shape now (it changes as the car does); drag its peak or its fall");
}

// --- a delay's echoes: each a time later, quieter by feedback ----------------------------------
void delayView(Studio& s, Value& obj, const std::string& prefix) {
    const float t = std::max(0.01f, fieldNow(s, obj, prefix, "time", 10)), fb = fieldNow(s, obj, prefix, "feedback", 0),
                mix = std::clamp(fieldNow(s, obj, prefix, "mix", 1), 0.f, 1.f);
    ImGui::TextDisabled("an echo every %.3g ms (a comb at %.0f Hz and its multiples), each x%.2f", t, 1000 / t, fb);
    Area a = area(3.5f);
    // as far as the echoes are heard (to 1/1000)
    const int k = std::fabs(fb) > 1e-3f ? (int)std::ceil(std::log(1e-3f / std::max(1e-3f, mix)) / std::log(std::fabs(fb))) + 1 : 1;
    const float span = t * std::clamp(k + 1, 4, 24);
    auto X = [&](float ms) { return a.o.x + ms / span * a.W; };
    auto H = [&](float v) { return a.o1.y - std::fabs(v) * (a.H - 4); };
    a.dl->AddLine(ImVec2(X(0), a.o1.y), ImVec2(X(0), H(1 - mix)), IM_COL32(200, 200, 210, 255), 3.f);
    float lv = mix;
    for (int k = 1; k * t < span && std::fabs(lv) > 1e-3f; ++k, lv *= fb) a.dl->AddLine(ImVec2(X(k * t), a.o1.y), ImVec2(X(k * t), H(lv)), lv < 0 ? HOT : LINE, 3.f);
    if (a.hovered) ImGui::SetTooltip("the sound (grey) and its echoes (blue; orange: upside down), over %.3g ms", span);
}

// --- an LFO's cycle ---------------------------------------------------------------------------
void lfoView(Studio& s, Value& obj, const std::string& prefix) {
    int shape = 0;
    static const char* SH[] = {"sine", "triangle", "square", "saw"};
    if (const Value* m = obj.get("shape"); m && m->isStr()) for (int i = 0; i < 4; ++i) if (m->str == SH[i]) shape = i;
    const float rate = fieldNow(s, obj, prefix, "rate", 1);
    Area a = area(4.f);
    auto Y = [&](float v) { return a.o.y + (1 - (v + 1) / 2) * (a.H - 4) + 2; };
    a.dl->AddLine(ImVec2(a.o.x, Y(0)), ImVec2(a.o1.x, Y(0)), GRID);
    std::vector<ImVec2> line;
    for (int i = 0; i <= 200; ++i) {
        const double ph = std::fmod(2.0 * i / 200, 1.0);
        float v = shape == 1 ? (float)(1 - 4 * std::fabs(ph - 0.5)) : shape == 2 ? (ph < 0.5 ? 1.f : -1.f) : shape == 3 ? (float)(2 * ph - 1) : (float)std::sin(2 * M_PI * ph);
        line.push_back(ImVec2(a.o.x + a.W * i / 200.f, Y(v)));
    }
    a.dl->AddPolyline(line.data(), (int)line.size(), LINE, 0, 2.f);
    char b[64];
    std::snprintf(b, sizeof b, "%s, %.3g a second (two cycles)", SH[shape], rate);
    a.dl->AddText(ImVec2(a.o.x + 4, a.o.y + 2), AXIS, b);
    (void)s;
}

// --- a shaper's curve: what comes out for what goes in -----------------------------------------
void shaperView(Studio& s, Value& obj, const std::string& prefix) {
    static const char* MODES[] = {"tanh", "fold", "asym", "hard"};
    int mode = 0;
    if (const Value* m = obj.get("mode"); m && m->isStr()) for (int i = 0; i < 4; ++i) if (m->str == MODES[i]) mode = i;
    const float d = fieldNow(s, obj, prefix, "drive", 1), bi = fieldNow(s, obj, prefix, "bias", 0), mix = std::clamp(fieldNow(s, obj, prefix, "mix", 1), 0.f, 1.f);
    Area a = area(7.f);
    const float side = a.H;
    const ImVec2 o(a.o.x + (a.W - side) / 2, a.o.y);
    auto P = [&](float x, float y) { return ImVec2(o.x + (x + 1.5f) / 3 * side, o.y + (1 - (std::clamp(y, -1.5f, 1.5f) + 1.5f) / 3) * side); };
    a.dl->AddLine(P(-1.5f, 0), P(1.5f, 0), GRID);
    a.dl->AddLine(P(0, -1.5f), P(0, 1.5f), GRID);
    a.dl->AddLine(P(-1.5f, -1.5f), P(1.5f, 1.5f), IM_COL32(255, 255, 255, 30));
    std::vector<ImVec2> line;
    for (int i = 0; i <= 200; ++i) {
        const float x = -1.5f + 3.f * i / 200;
        float y;
        switch (mode) {
            case 1: y = std::sin(d * x * 0.25f * 2 * (float)M_PI); break;
            case 2: y = std::tanh(d * x + bi) - std::tanh(bi); break;
            case 3: y = std::clamp(d * x, -1.f, 1.f); break;
            default: y = std::tanh(d * x);
        }
        line.push_back(P(x, x + (y - x) * mix));
    }
    a.dl->AddPolyline(line.data(), (int)line.size(), LINE, 0, 2.f);
    char b[64];
    std::snprintf(b, sizeof b, "%s  drive %.2f", MODES[mode], d);
    a.dl->AddText(ImVec2(a.o.x + 4, a.o.y + 2), AXIS, b);
    // drag up and down: drive
    static bool dragging = false;
    const bool can = adjustable(obj.get("drive"), false);
    if (ImGui::IsItemActivated() && can) { dragging = true; beginAdjust(s, obj, prefix, "drive", 1); }
    if (dragging && a.active) adjustTo(s, obj, "drive", std::clamp(adj.v0 * std::pow(2.f, -ImGui::GetMouseDragDelta().y / (ImGui::GetFontSize() * 4)), 0.05f, 50.f), false);
    if (dragging && !a.active) { dragging = false; s.edited(); }
    if (a.hovered && !dragging) ImGui::SetTooltip("what comes out (up) for what goes in (across); the faint diagonal is clean\n%s",
                                                  can ? "drag up and down: drive" : "drive is a formula: shape it below");
}

// --- partials: a resonator's modes or a stack's partials at freq x each ratio ------------------
void partialsView(Studio& s, Value& obj, const std::string& prefix, float defFreq) {
    std::vector<float> ratios, levels;
    if (const Value* r = obj.get("ratios"); r && r->isArr()) for (auto& x : r->arr) if (x.isNum()) ratios.push_back((float)x.num);
    if (const Value* l = obj.get("levels"); l && l->isArr()) for (auto& x : l->arr) if (x.isNum()) levels.push_back((float)x.num);
    if (ratios.empty()) ratios = {1};
    const float f = fieldNow(s, obj, prefix, "freq", defFreq);
    Area a = area(4.5f);
    const float lf0 = std::log10(20.f), lf1 = std::log10(20000.f);
    auto X = [&](float hz) { return a.o.x + (std::log10(std::clamp(hz, 20.f, 20000.f)) - lf0) / (lf1 - lf0) * a.W; };
    for (float g : {50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f}) a.dl->AddLine(ImVec2(X(g), a.o.y), ImVec2(X(g), a.o1.y), GRID);
    float top = 1e-6f;
    for (size_t i = 0; i < ratios.size(); ++i) top = std::max(top, std::fabs(i < levels.size() ? levels[i] : 1.f));
    for (size_t i = 0; i < ratios.size(); ++i) {
        const float lv = std::fabs(i < levels.size() ? levels[i] : 1.f) / top, x = X(f * ratios[i]);
        a.dl->AddLine(ImVec2(x, a.o1.y), ImVec2(x, a.o1.y - lv * (a.H - ImGui::GetFontSize() - 4)), LINE, 3.f);
    }
    char b[64];
    for (float g : {100.f, 1000.f, 10000.f}) { std::snprintf(b, sizeof b, g >= 1000 ? "%.0fk" : "%.0f", g >= 1000 ? g / 1000 : g); a.dl->AddText(ImVec2(X(g) + 2, a.o1.y - ImGui::GetFontSize()), AXIS, b); }
    std::snprintf(b, sizeof b, "at %.0f Hz now", f);
    a.dl->AddText(ImVec2(a.o.x + 4, a.o.y + 2), AXIS, b);
    if (a.hovered) ImGui::SetTooltip("each partial at its pitch now (freq x its ratio), as tall as its level");
}

}  // namespace

void drawBlockView(Studio& s, Value& obj, const std::string& type, const std::string& prefix) {
    ImGui::PushID(("view" + prefix).c_str());
    const bool control = prefix.rfind("control:", 0) == 0;
    const std::string id = prefix.substr(prefix.find(':') + 1);
    if (type == "filter") filterView(s, obj, prefix);
    else if (type == "env") envView(s, obj, prefix);
    else if (type == "lfo") lfoView(s, obj, prefix);
    else if (type == "burst" || type == "pulses") pulseView(s, obj, prefix);
    else if (type == "delay") delayView(s, obj, prefix);
    else if (type == "shaper") shaperView(s, obj, prefix);
    else if (type == "resonator") partialsView(s, obj, prefix, 200);
    else if (type == "stack") partialsView(s, obj, prefix, 110);
    if (control) {
        float lo = 0, hi = 1;
        if (type == "lfo" || type == "wander") lo = -1;
        if (type == "value") {   // its own span: as seen so far
            auto& h = hist[id];
            if (!h.empty()) { lo = std::min(0.f, *std::min_element(h.begin(), h.end())); hi = std::max(lo + 1e-3f, *std::max_element(h.begin(), h.end())); }
        }
        ImGui::PushID("hist");
        history(s, id, lo, hi);
        ImGui::PopID();
    }
    ImGui::PopID();
}
