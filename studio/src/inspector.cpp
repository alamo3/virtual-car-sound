// The inspector (the selected node or control, field by field, from the runtime's own catalogue),
// the patch's settings and knobs, and the list of controls.
#include <algorithm>
#include <map>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>

#include "studio.h"
#include "automation.h"
#include "fieldhelp.h"
#include "imgui_stdlib.h"
#include "loopset.h"
#include "curvedata.h"
#include "exprdata.h"

const sc::PatchType* nodeType(const std::string& type) {
    for (auto& t : sc::patchNodeTypes()) if (type == t.type) return &t;
    return nullptr;
}
const sc::PatchType* controlType(const std::string& type) {
    for (auto& t : sc::patchControlTypes()) if (type == t.type) return &t;
    return nullptr;
}
std::string idOf(const Value& v) {
    for (auto& kv : v.obj) if (kv.first == "id" && kv.second.isStr()) return kv.second.str;
    return "";
}
std::string typeOf(const Value& v) {
    for (auto& kv : v.obj) if (kv.first == "type" && kv.second.isStr()) return kv.second.str;
    return "";
}
ImU32 categoryColor(const std::string& t) {
    if (t == "firings" || t == "misfire" || t == "pops" || t == "burst" || t == "pulses") return IM_COL32(150, 85, 120, 220);
    if (t == "osc" || t == "stack" || t == "noise" || t == "sample" || t == "loops") return IM_COL32(40, 110, 130, 220);
    if (t == "follow") return IM_COL32(90, 100, 140, 220);
    if (t == "output") return IM_COL32(60, 120, 60, 220);
    if (t == "shaper") return IM_COL32(140, 70, 50, 220);
    return IM_COL32(110, 90, 50, 220);
}

// a "..." button listing the WAVs near the patch: under its folder, and the project's sounds/ folder
// (sounds/extracted, sounds/kit), as paths relative to the patch
bool wavPicker(Document& doc, float btn, std::string* picked) {
    namespace fs = std::filesystem;
    bool chose = false;
    if (ImGui::Button("...", ImVec2(btn, 0))) ImGui::OpenPopup("wavs");
    if (ImGui::BeginPopup("wavs")) {
        std::error_code ec;
        fs::path base = doc.dir();
        std::vector<fs::path> roots{base};
        for (fs::path p = fs::absolute(base, ec); !p.empty() && p != p.parent_path(); p = p.parent_path())
            if (fs::is_directory(p / "sounds", ec)) { roots.push_back(p / "sounds"); break; }
        int shown = 0;
        for (auto& root : roots) {
            if (roots.size() > 1) ImGui::SeparatorText(fs::relative(root, base, ec).string().c_str());
            for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
                 it != fs::recursive_directory_iterator() && shown < 600; it.increment(ec)) {
                if (it->path().extension() != ".wav") continue;
                std::string rel = fs::relative(it->path(), base, ec).string();
                if (ImGui::Selectable(rel.c_str())) { *picked = rel; chose = true; }
                shown++;
            }
        }
        if (!shown) ImGui::TextDisabled("no WAVs under %s", base.string().c_str());
        ImGui::EndPopup();
    }
    return chose;
}

namespace {

std::vector<std::string> split(const char* s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (const char* p = s; p && *p; ++p) {
        if (*p == sep) { out.push_back(cur); cur.clear(); } else cur += *p;
    }
    out.push_back(cur);
    for (auto& x : out) { size_t a = x.find_first_not_of(' '), b = x.find_last_not_of(' '); x = a == std::string::npos ? "" : x.substr(a, b - a + 1); }
    return out;
}

bool identifier(const std::string& s) {
    if (s.empty() || !(std::isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (char c : s) if (!(std::isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

std::string fmt(float x) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", x);
    return b;
}

// a text box holding its own text while it's being typed in
bool textBox(const std::string& key, std::string& text, bool* committed, float width = -1) {
    static std::string activeKey, buf;
    bool mine = activeKey == key;
    std::string& t = mine ? buf : text;
    ImGui::SetNextItemWidth(width);
    std::string local = t;
    bool changed = ImGui::InputText(("##" + key).c_str(), mine ? &buf : &local);
    if (ImGui::IsItemActivated()) { activeKey = key; buf = text; }
    *committed = false;
    if (ImGui::IsItemDeactivated() && mine) {
        *committed = ImGui::IsItemDeactivatedAfterEdit();
        text = buf;
        activeKey.clear();
    }
    return changed;
}

// every string in an expression that names `from` now names `to`
void renameInExpr(Value& v, const std::string& from, const std::string& to) {
    if (v.isStr() && v.str == from) v.str = to;
    else if (v.isArr()) for (auto& a : v.arr) renameInExpr(a, from, to);
    else if (v.isObj()) for (auto& kv : v.obj) if (kv.first != "comment") renameInExpr(kv.second, from, to);
}

void renameSource(Studio& s, const std::string& from, const std::string& to) {
    auto fix = [&](Value& list, const sc::PatchType* (*typeFn)(const std::string&)) {
        for (auto& x : list.arr) {
            const sc::PatchType* t = typeFn(typeOf(x));
            if (!t) continue;
            for (auto& f : t->fields) if (f.kind == sc::PatchField::EXPR) if (Value* v = jget(x, f.name)) renameInExpr(*v, from, to);
        }
    };
    fix(s.doc.nodes(), nodeType);
    fix(s.doc.controls(), controlType);
}

// one field of a node, control or the patch, as its kind says

// a loop set: one row per recording (its file, the revs it was made at, its gain), and what the
// analysis made of it (the revs it's really at; for resynthesis, the cycles and orders it found)
void drawLoops(Studio& s, Value& obj, const char* name) {
    Document& doc = s.doc;
    Value* v = jget(obj, name);
    const float btn = ImGui::GetFrameHeight() * 1.2f;
    std::string mode = "grains";
    if (Value* m = jget(obj, "mode"); m && m->isStr()) mode = m->str;
    int cyl = 2, orders = 512;
    if (Value* c = jget(obj, "cylinders"); c && c->isNum()) cyl = (int)c->num;
    if (Value* o = jget(obj, "orders"); o && o->isNum()) orders = (int)o->num;
    if (v && v->isArr()) {
        int remove = -1;
        for (size_t i = 0; i < v->arr.size(); ++i) {
            Value& e = v->arr[i];
            if (!e.isObj()) continue;
            ImGui::PushID((int)i);
            Value* fv = jget(e, "file");
            std::string file = fv && fv->isStr() ? fv->str : "";
            // its name (the folders are mostly the same for every row); the path on hover
            std::string shown = file.empty() ? "(pick a WAV)" : std::filesystem::path(file).filename().string();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(shown.c_str());
            if (ImGui::IsItemHovered() && !file.empty()) ImGui::SetTooltip("%s", file.c_str());
            ImGui::SameLine();
            float room = ImGui::GetContentRegionAvail().x - btn * 2 - ImGui::GetStyle().ItemSpacing.x;
            if (room > 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room);
            std::string picked;
            if (wavPicker(doc, btn, &picked)) { doc.checkpoint(); jset(e, "file", jstr(picked)); s.edited(); }
            ImGui::SameLine();
            if (ImGui::Button("x", ImVec2(btn, 0))) remove = (int)i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("take this recording out");
            Value* rv = jget(e, "rpm");
            float rpm = rv && rv->isNum() ? (float)rv->num : 3000.f;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
            bool ch = ImGui::DragFloat("rpm", &rpm, 10, 300, 20000, "%.0f");
            if (ImGui::IsItemActivated()) doc.checkpoint();
            if (ch) { jset(e, "rpm", jnum(std::round(rpm))); doc.dirty = true; }
            if (ImGui::IsItemDeactivatedAfterEdit()) s.edited();
            if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) ImGui::SetTooltip("the revs it was recorded at, roughly: the analysis finds the true revs near it");
            ImGui::SameLine();
            Value* gv = jget(e, "gain");
            float g = gv && gv->isNum() ? (float)gv->num : 1.f;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.5f);
            ch = ImGui::DragFloat("gain", &g, 0.01f, 0, 8, "%.2f");
            if (ImGui::IsItemActivated()) doc.checkpoint();
            if (ch) { jset(e, "gain", jnum(g)); doc.dirty = true; }
            if (ImGui::IsItemDeactivatedAfterEdit()) s.edited();
            if (!file.empty()) {   // what it is (measured once, remembered: the compile shares it)
                std::string path = file[0] == '/' ? file : (std::filesystem::path(doc.dir()) / file).string();
                std::string err;
                sc::LoopOptions opt;   // as the compiler asks, so it's the same (remembered) measurement
                opt.cylinders = std::max(1, std::min(16, cyl));
                opt.maxOrders = mode == "orders" ? std::max(8, std::min(2048, orders)) : 0;
                opt.findRevs = mode != "tape";
                if (Value* c = jget(obj, "clean"); c && c->isNum()) opt.clean = std::fmax(0.f, std::fmin(1.f, (float)c->num));
                auto a = sc::analyseLoop(path, rpm, opt, &err);
                if (!a) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", err.c_str());
                else if (mode == "orders")
                    ImGui::TextDisabled("is %.0f rpm, %.1f s: %d cycles x %d orders", a->rpm, (double)a->data.size() / a->rate, a->nCycles, a->K);
                else if (mode == "tape") ImGui::TextDisabled("%.1f s, played like tape", (double)a->data.size() / a->rate);
                else ImGui::TextDisabled("is %.0f rpm, %.1f s: grains of %.1f ms", a->rpm, (double)a->data.size() / a->rate, 1000.0 * a->firing / a->rate);
                if (a && ImGui::IsItemHovered())
                    ImGui::SetTooltip("the revs it's really at, from its own rhythm (labels are round numbers)%s",
                                      mode == "orders" ? ";\nresynthesised cycle by cycle, each cycle as this many oscillators" : ";\na grain is a firing long (cylinders), two of them overlapping");
            }
            ImGui::Separator();
            ImGui::PopID();
        }
        if (remove >= 0) { doc.checkpoint(); v->arr.erase(v->arr.begin() + remove); s.edited(); }
    }
    if (ImGui::Button("+ recording")) {
        doc.checkpoint();
        if (!v || !v->isArr()) { jset(obj, name, jarr()); v = jget(obj, name); }
        Value e = jobj();
        float last = 3000;
        if (!v->arr.empty()) if (Value* r = jget(v->arr.back(), "rpm"); r && r->isNum()) last = (float)r->num + 1500;
        jset(e, "file", jstr(""));
        jset(e, "rpm", jnum(last));
        v->arr.push_back(e);
        s.edited();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("another recording: they're crossfaded by the revs, each played nearest the revs it was made at");
}

// the field table (ended and begun again around an expression's editor, which takes the full width)
bool beginFields() {
    if (!ImGui::BeginTable("fields", 2, ImGuiTableFlags_SizingStretchProp)) return false;
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 6);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
    return true;
}

// a resonator's modes or a stack's tones, one row each: its ratio, the pitch that makes now (freq x
// ratio), its level. ratios and levels are two lists in the file, one entry per partial.
void drawPartials(Studio& s, Value& obj, const sc::PatchType& t, const std::string& prefix) {
    Document& doc = s.doc;
    auto list = [&](const char* name) {
        std::vector<float> out;
        if (Value* v = jget(obj, name); v && v->isArr()) for (auto& a : v->arr) out.push_back(a.isNum() ? (float)a.num : 0.f);
        else for (auto& f : t.fields) if (f.name == std::string(name) && f.choices)
            for (auto& p : split(f.choices, ',')) out.push_back((float)std::atof(p.c_str()));
        return out;
    };
    std::vector<float> ratios = list("ratios"), levels = list("levels");
    levels.resize(ratios.size(), 1.f);
    const float f0 = s.audio.engine.patch() ? s.audio.engine.patch()->trace(prefix + ".freq") : NAN;
    const bool ring = t.type == std::string("resonator");
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled(ring ? "modes: each rings at freq x its ratio, as loud as its level, when the input strikes it"
                             : "tones: each sounds at freq x its ratio, as loud as its level");
    ImGui::PopTextWrapPos();
    if (std::isfinite(f0)) ImGui::TextDisabled("freq now %.1f Hz", f0);
    else ImGui::TextDisabled("freq now: not playing (the pitches show while it's heard)");
    bool changed = false, done = false;
    int remove = -1;
    if (ImGui::BeginTable("partials", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        const float fs = ImGui::GetFontSize();
        ImGui::TableSetupColumn("#", 0, fs * 1.5f);
        ImGui::TableSetupColumn("ratio", 0, fs * 5);
        ImGui::TableSetupColumn("pitch now", 0, fs * 6);
        ImGui::TableSetupColumn("level", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("", 0, fs * 1.5f);
        ImGui::TableHeadersRow();
        float peak = 0;
        for (float l : levels) peak = std::max(peak, std::fabs(l));
        for (size_t i = 0; i < ratios.size(); ++i) {
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%zu", i + 1);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::DragFloat("##r", &ratios[i], 0.005f, 0.01f, 64.f, "x %.3g")) changed = true;
            if (ImGui::IsItemActivated()) doc.checkpoint();
            done |= ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) ImGui::SetTooltip("this partial's pitch, as a multiple of freq: 2 an octave up, 1.5 a fifth, 2.76 a bell's");
            ImGui::TableNextColumn();
            if (std::isfinite(f0)) ImGui::Text("%.1f Hz", f0 * ratios[i]); else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            // its level: a bar to see the balance at a glance, and the number
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetFrameHeight();
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x, a.y + h * 0.2f), ImVec2(a.x + w * std::min(1.f, std::fabs(levels[i]) / std::max(1e-6f, peak)), a.y + h * 0.8f),
                                                      IM_COL32(70, 120, 180, 110), 2.f);
            ImGui::SetNextItemWidth(-1);
            char fmt[48];
            if (levels[i] > 0.f) std::snprintf(fmt, sizeof fmt, "%%.3g  (%+.1f dB)", 20.f * std::log10(levels[i] / std::max(1e-6f, peak)));
            else std::snprintf(fmt, sizeof fmt, "%%.3g  (off)");
            if (ImGui::DragFloat("##l", &levels[i], 0.005f, 0.f, 4.f, fmt)) changed = true;
            if (ImGui::IsItemActivated()) doc.checkpoint();
            done |= ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) ImGui::SetTooltip("how loud this partial is (dB: against the loudest)");
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(ratios.size() <= 1);
            if (ImGui::SmallButton("x")) remove = (int)i;
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    const bool add = ImGui::SmallButton("+ partial");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("another partial, the next whole multiple up, at half the last one's level");
    if (add) { doc.checkpoint(); float r = std::floor(ratios.back()) + 1.f; ratios.push_back(r); levels.push_back(levels.back() * 0.5f); changed = done = true; }
    if (remove >= 0) { doc.checkpoint(); ratios.erase(ratios.begin() + remove); levels.erase(levels.begin() + remove); changed = done = true; }
    if (changed) {
        Value r = jarr(), l = jarr();
        for (size_t i = 0; i < ratios.size(); ++i) { r.arr.push_back(jnum(std::round(ratios[i] * 1000.f) / 1000.f)); l.arr.push_back(jnum(std::round(levels[i] * 1000.f) / 1000.f)); }
        jset(obj, "ratios", r);
        jset(obj, "levels", l);
        doc.dirty = true;
    }
    if (done) s.edited();   // heard when let go (a list isn't turned live: it rebuilds, crossfaded)
}

// why a field does nothing in the block's current mode (nullptr: it's used)
bool explainAll = false;   // "explain every setting": each setting's explanation written under it

void drawField(Studio& s, Value& obj, const sc::PatchField& f, const std::string& prefix) {
    using K = sc::PatchField;
    Document& doc = s.doc;
    const std::string key = prefix + "." + f.name;
    // ratios and levels go together: one table, one row a partial, in place of the two lists
    const sc::PatchType* partialsOf = nullptr;
    if (f.kind == K::NUMBERS && (f.name == std::string("ratios") || f.name == std::string("levels")) && prefix.rfind("node:", 0) == 0) {
        const sc::PatchType* t = nodeType(typeOf(obj));
        bool both = false;
        if (t) for (auto& g : t->fields) both |= g.name == std::string(f.name == std::string("ratios") ? "levels" : "ratios");
        if (both) {
            if (f.name == std::string("levels")) return;
            partialsOf = t;
        }
    }
    if (partialsOf) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("partials");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("ratios and levels: each partial's pitch (a multiple of freq) and how loud it is");
        ImGui::EndTable();
        ImGui::PushID(key.c_str());
        ImGui::Indent(ImGui::GetFontSize() * 0.8f);
        drawPartials(s, obj, *partialsOf, prefix);
        ImGui::Unindent(ImGui::GetFontSize() * 0.8f);
        ImGui::PopID();
        ImGui::Separator();
        beginFields();
        return;
    }
    Value* v = jget(obj, f.name);
    static std::unordered_set<std::string> asText;   // number fields switched to expressions
    std::set<std::string>& exprOpen = s.exprOpen;

    // a field the block ignores in its current mode: greyed, and says why
    const char* unused = fieldUnused(obj, f.name);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    if (v && !unused) ImGui::TextUnformatted(f.name); else ImGui::TextDisabled("%s", f.name);
    // what it does, in words (and its unit); hovering the name, or written under it
    const char* explained = fieldHelp(prefix == "patch" ? "patch" : typeOf(obj), f.name);
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
        if (explained) ImGui::TextUnformatted(explained);
        if (f.help && *f.help) { if (explained) ImGui::Spacing(); ImGui::TextDisabled("%s", f.help); }
        if (unused) { ImGui::Spacing(); ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "not used now: %s", unused); }
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if (unused) ImGui::BeginDisabled();
    struct EndUnused { bool on; ~EndUnused() { if (on) ImGui::EndDisabled(); } } endUnused{unused != nullptr};
    if (f.kind == K::EXPR && prefix != "patch") {   // its value over time, at the column's right edge
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight()));
        plotButton(s, key, "plot this field's value over time (the Plot window)");
    }
    ImGui::TableNextColumn();
    ImGui::PushID(key.c_str());
    const float btn = ImGui::GetFrameHeight() * 1.2f;

    auto resetButton = [&]() {
        if (!v) return;
        ImGui::SameLine();
        if (ImGui::Button("x", ImVec2(btn, 0))) {
            doc.checkpoint();
            jerase(obj, f.name);
            if (f.kind == K::EXPR) s.liveConstant(key, f.def); else s.edited();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("back to the default");
    };

    switch (f.kind) {
        case K::EXPR: {
            // a plain number: a slider. Anything else: a line saying what it does, which opens the
            // visual editor below (or, with {}, the JSON itself)
            bool number = (v ? v->isNum() : !f.choices) && !asText.count(key);
            bool open = exprOpen.count(key) > 0;
            if (number) {
                float x = v ? (float)v->num : f.def;
                ImGui::SetNextItemWidth(-btn * 2.6f);
                bool changed = ImGui::DragFloat("##v", &x, std::fmax(0.0005f, std::fabs(x) * 0.005f), 0, 0, "%.4g");
                if (ImGui::IsItemActivated()) doc.checkpoint();
                if (changed) { jset(obj, f.name, jnum(x)); s.liveConstant(key, x); }
                if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) ImGui::SetTooltip("drag, or Ctrl+click to type; f: make it follow the car");
                ImGui::SameLine();
                if (ImGui::Button("+", ImVec2(btn, 0))) ImGui::OpenPopup("##automate-field");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("automate it: a curve over the revs, load, a knob... or a modulator (envelope, LFO, random)");
                if (ImGui::BeginPopup("##automate-field")) {
                    if (automateButtons(s, obj, f.name, key, f.def)) ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                }
            } else if (asText.count(key) || (v && v->isObj() && exprs::describe(*v).find('?') != std::string::npos)) {
                // the JSON, typed
                std::string text = v ? sc::json::write(*v) : f.choices ? std::string(f.choices) : fmt(f.def);
                bool done;
                textBox(key, text, &done, -btn * (v ? 3.9f : 2.6f));
                if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
                    ImGui::SetTooltip("e.g.  load    {\"src\": \"rpmN\", \"range\": [400, 3000]}    {\"mul\": [\"load\", \"rpmN\"], \"smooth\": 0.05}");
                if (done) {
                    Value nv;
                    std::string err;
                    std::string t = text;
                    if (identifier(t)) nv = jstr(t);
                    else if (!sc::json::parse(t, nv, &err)) { s.say("not an expression: " + err); nv = Value(); }
                    if (nv.type != Value::Null) {
                        doc.checkpoint();
                        jset(obj, f.name, nv);
                        if (nv.isNum()) { asText.erase(key); s.liveConstant(key, (float)nv.num); }
                        else s.edited();
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("{}", ImVec2(btn, 0))) asText.erase(key);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("back to the visual editor");
            } else {
                // what it does, in a line: click to edit it
                std::string line = v ? exprs::describe(*v) : std::string(f.choices) + "  (the default)";
                ImGui::PushStyleColor(ImGuiCol_Button, open ? IM_COL32(45, 75, 110, 255) : IM_COL32(40, 44, 52, 255));
                ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
                if (ImGui::Button((std::string(open ? "v  " : ">  ") + line + "###sum").c_str(), ImVec2(-btn * (v ? 3.9f : 2.6f), 0))) {
                    if (open) exprOpen.erase(key);
                    else {
                        if (!v) {   // a default that's a name ("rpm"): make it the field's, to edit
                            doc.checkpoint();
                            Value nv;
                            if (identifier(f.choices)) nv = jstr(f.choices); else sc::json::parse(f.choices, nv, nullptr);
                            jset(obj, f.name, nv);
                        }
                        exprOpen.insert(key);
                    }
                }
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n\nclick to %s", line.c_str(), open ? "close its editor" : "edit it");
                ImGui::SameLine();
                if (ImGui::Button("{}", ImVec2(btn, 0))) asText.insert(key);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("type it as JSON instead");
            }
            if (!number) {
                ImGui::SameLine();
                if (ImGui::Button("#", ImVec2(btn, 0))) {
                    asText.erase(key);
                    exprOpen.erase(key);
                    if (v && !v->isNum()) { doc.checkpoint(); jerase(obj, f.name); s.edited(); }
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("back to a plain number (its default)");
            }
            resetButton();
            // the editor, the inspector's whole width, under the field
            Value* now = jget(obj, f.name);
            if (open && now && !now->isNum() && !asText.count(key)) {
                ImGui::PopID();          // the table's own ID is under the field's
                ImGui::EndTable();
                ImGui::Indent(ImGui::GetFontSize() * 0.8f);
                ImGui::Spacing();
                ImGui::PushID(key.c_str());   // each open field's editor its own IDs (two open: no clash)
                drawAutomation(s, obj, f, key);
                ImGui::PopID();
                ImGui::Spacing();
                ImGui::Unindent(ImGui::GetFontSize() * 0.8f);
                ImGui::Separator();
                beginFields();
                ImGui::PushID(key.c_str());   // popped as the field ends
            } else if (open && (!now || now->isNum())) exprOpen.erase(key);
            break;
        }
        case K::NUMBER: {
            float x = v && v->isNum() ? (float)v->num : f.def;
            ImGui::SetNextItemWidth(-btn * 1.3f);
            bool changed = ImGui::DragFloat("##v", &x, std::fmax(0.01f, std::fabs(x) * 0.005f), 0, 0, "%.4g");
            if (ImGui::IsItemActivated()) doc.checkpoint();
            if (changed) { jset(obj, f.name, jnum(x)); doc.dirty = true; }
            if (ImGui::IsItemDeactivatedAfterEdit()) s.edited();
            resetButton();
            break;
        }
        case K::CHOICE: {
            auto opts = split(f.choices, '|');
            std::string cur = v && v->isStr() ? v->str : opts[0];
            ImGui::SetNextItemWidth(-btn * 1.3f);
            if (ImGui::BeginCombo("##v", cur.c_str())) {
                for (auto& o : opts) if (ImGui::Selectable(o.c_str(), o == cur) && o != cur) {
                    doc.checkpoint();
                    if (o == opts[0]) jerase(obj, f.name); else jset(obj, f.name, jstr(o));
                    s.edited();
                }
                ImGui::EndCombo();
            }
            resetButton();
            break;
        }
        case K::FLAG: {
            bool b = v && v->type == Value::Bool ? v->b : f.def != 0;
            if (ImGui::Checkbox("##v", &b)) { doc.checkpoint(); jset(obj, f.name, jbool(b)); s.edited(); }
            resetButton();
            break;
        }
        case K::NUMBERS: {
            std::string text;
            if (v && v->isArr()) for (auto& a : v->arr) text += (text.empty() ? "" : ", ") + sc::json::write(a);
            else text = f.choices ? f.choices : "";
            bool done;
            textBox(key, text, &done, -btn * 1.3f);
            if (done) {
                Value a = jarr();
                bool ok = true;
                for (auto& p : split(text.c_str(), ',')) {
                    char* end;
                    double d = std::strtod(p.c_str(), &end);
                    if (p.empty() || *end) ok = false; else a.arr.push_back(jnum(d));
                }
                if (!ok || a.arr.empty()) s.say(std::string(f.name) + ": numbers, separated by commas");
                else { doc.checkpoint(); jset(obj, f.name, a); s.edited(); }
            }
            resetButton();
            break;
        }
        case K::EVENTS: {
            std::vector<std::string> on;
            if (v && v->isStr()) on.push_back(v->str);
            if (v && v->isArr()) for (auto& a : v->arr) if (a.isStr()) on.push_back(a.str);
            bool changed = false;
            // every event, in a grid that wraps (one line cut most of them off), each saying when it happens
            static const std::map<std::string, const char*> WHEN = {
                {"shift", "an upshift (any gear change up)"},
                {"downshift", "a downshift"},
                {"liftoff", "the pedal lifted after pushing"},
                {"limiter", "the revs hitting the limiter"},
                {"cut", "the fuel cut starting (overrun: off the pedal, coasting in gear)"},
                {"gear", "any gear change, up or down"},
                {"start", "the patch starting (the car switched on)"},
                {"stop", "the car coming to a stop"},
                {"pullaway", "the car starting to move from a stop"},
                {"reverse", "reverse selected (R in the Car window)"},
            };
            const int per = std::max(1, (int)(ImGui::GetContentRegionAvail().x / (ImGui::GetFontSize() * 7.5f)));
            if (ImGui::BeginTable("##events", per)) {
                for (const char* e : sc::patchEvents()) {
                    ImGui::TableNextColumn();
                    bool has = std::find(on.begin(), on.end(), e) != on.end();
                    if (ImGui::Checkbox(e, &has)) {
                        changed = true;
                        if (has) on.push_back(e); else on.erase(std::remove(on.begin(), on.end(), std::string(e)), on.end());
                    }
                    if (ImGui::IsItemHovered()) { auto w = WHEN.find(e); ImGui::SetTooltip("fires on %s\n(the Car window's fire row fires it by hand)", w != WHEN.end() ? w->second : e); }
                }
                ImGui::EndTable();
            }
            if (changed) {
                doc.checkpoint();
                if (on.empty()) jerase(obj, f.name);
                else if (on.size() == 1) jset(obj, f.name, jstr(on[0]));
                else { Value a = jarr(); for (auto& e : on) a.arr.push_back(jstr(e)); jset(obj, f.name, a); }
                s.edited();
            }
            break;
        }
        case K::LOOPS:
            drawLoops(s, obj, f.name);
            break;
        case K::TEXT: {
            std::string text = v && v->isStr() ? v->str : "";
            bool done;
            textBox(key, text, &done, -btn * 2.6f);
            if (done) { doc.checkpoint(); if (text.empty()) jerase(obj, f.name); else jset(obj, f.name, jstr(text)); s.edited(); }
            if (std::strcmp(f.name, "file") == 0) {
                ImGui::SameLine();
                std::string picked;
                if (wavPicker(doc, btn, &picked)) { doc.checkpoint(); jset(obj, f.name, jstr(picked)); s.edited(); }
            }
            break;
        }
    }
    ImGui::PopID();
    if (explainAll && explained) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", explained);
        ImGui::PopTextWrapPos();
    }
}

void fieldTable(Studio& s, Value& obj, const std::vector<sc::PatchField>& fields, const std::string& prefix) {
    if (!beginFields()) return;
    for (auto& f : fields) drawField(s, obj, f, prefix);
    ImGui::EndTable();
}

void liveBar(Studio& s, const std::string& name) {
    float v = s.audio.engine.patch() ? s.audio.engine.patch()->probe(name) : NAN;
    if (std::isnan(v)) { ImGui::TextDisabled("(not playing)"); return; }
    char b[32];
    std::snprintf(b, sizeof b, "%.4g", v);
    ImGui::ProgressBar(std::fmin(1.f, std::fabs(v)), ImVec2(-1, 0), b);
}

}  // namespace

void drawInspector(Studio& s) {
    Document& doc = s.doc;
    if (s.sel.kind == Selection::PATCH) { drawPatchPanel(s); return; }
    bool isNode = s.sel.kind == Selection::NODE;
    Value* obj = isNode ? doc.node(s.sel.id) : s.sel.kind == Selection::CONTROL ? doc.control(s.sel.id) : nullptr;
    if (!obj) {
        ImGui::TextDisabled("Select a node in the graph, or a control.");
        ImGui::Spacing();
        ImGui::TextWrapped("Every field is an expression of the car: a number, a source's name, or a mapping such as "
                           "{\"src\": \"load\", \"range\": [400, 3000], \"smooth\": 0.05}. See soundcore/patches/README.md.");
        return;
    }
    std::string type = typeOf(*obj);
    const sc::PatchType* t = isNode ? nodeType(type) : controlType(type);
    ImGui::TextColored(ImVec4(0.6f, 0.8f, 1, 1), "%s", type.c_str());
    if (const BlockInfo* b = t ? blockInfo(t->type) : nullptr) {
        ImGui::SameLine();
        ImGui::TextUnformatted(b->what);
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", b->more);
        ImGui::PopTextWrapPos();
    } else if (t) { ImGui::SameLine(); ImGui::TextDisabled("%s", t->help); }

    // the id; renaming it rewires / re-points everything that uses it
    std::string id = s.sel.id;
    bool done;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("id");
    ImGui::SameLine();
    textBox("inspector.id." + id, id, &done, -ImGui::GetFrameHeight() * 4);
    if (done && id != s.sel.id) {
        if (!identifier(id)) s.say("an id is letters, digits and _");
        else if (doc.idTaken(id)) s.say("'" + id + "' is taken");
        else {
            doc.checkpoint();
            const std::string old = s.sel.id;
            jset(*obj, "id", jstr(id));
            if (isNode) {
                for (auto& n : doc.nodes().arr) {
                    const sc::PatchType* nt = nodeType(typeOf(n));
                    if (nt) for (const char* p : nt->inputs) if (Value* w = jget(n, p)) renameInExpr(*w, old, id);
                }
                s.uids[id] = s.uid(old);
                s.uids.erase(old);
            } else {
                renameSource(s, old, id);
            }
            s.sel.id = id;
            if (s.solo == old) s.solo = id;   // listening to it under its new name
            if (s.tap == old) s.tap = id;
            if (s.muted.erase(old)) s.muted.insert(id);
            if (s.bypassed.erase(old)) s.bypassed.insert(id);
            s.edited();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete")) {
        doc.checkpoint();
        if (isNode) deleteNode(doc.root, s.sel.id);   // and the wires from it
        else {
            Value& list = doc.controls();
            for (size_t i = 0; i < list.arr.size(); ++i) if (idOf(list.arr[i]) == s.sel.id) { list.arr.erase(list.arr.begin() + (long)i); break; }
        }
        s.sel = {};
        s.edited();
        return;
    }
    ImGui::Checkbox("explain every setting", &explainAll);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("write what each setting does under it (or hover a setting's name)");
    if (!isNode) { ImGui::TextUnformatted("now"); ImGui::SameLine(); liveBar(s, s.sel.id); }
    else { ImGui::TextUnformatted("listen"); ImGui::SameLine(); drawMonitorButtons(s, s.sel.id, false); }
    // its inputs: what each does, and what's wired in (several into one are mixed)
    if (isNode && t && !t->inputs.empty()) {
        ImGui::SeparatorText("inputs");
        for (const char* port : t->inputs) {
            const PortRole role = portRole(type, port);
            const auto srcs = wiredTo(*obj, port);
            if (role.isSound) ImGui::TextUnformatted(port); else ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.35f, 1), "%s", port);
            ImGui::SameLine(ImGui::GetFontSize() * 3.5f);
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s", role.longText);
            ImGui::PopTextWrapPos();
            if (srcs.empty()) { ImGui::TextDisabled("nothing wired in"); continue; }
            if (srcs.size() > 1) ImGui::TextColored(ImVec4(0.55f, 0.85f, 1, 1), "added together (mixed), each at its level here:");
            // each wire's level into the input, in dB, live as it's dragged
            for (auto& src : srcs) {
                ImGui::PushID(port);
                ImGui::PushID(src.c_str());
                float g = wireGain(*obj, port, src);
                float db = g > 0.f ? std::max(-60.f, 20.f * std::log10(g)) : -60.f;
                ImGui::Bullet();
                ImGui::TextUnformatted(src.c_str());
                ImGui::SameLine(ImGui::GetFontSize() * 7.5f);
                ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 2.5f);
                bool ch = ImGui::SliderFloat("##lvl", &db, -60.f, 12.f, db <= -60.f ? "off" : "%+.1f dB");
                if (ImGui::IsItemActivated()) s.doc.checkpoint();
                if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
                    ImGui::SetTooltip("%s's level into %s (0 dB: as it comes). Ctrl+click to type a value.", src.c_str(), port);
                if (ch) {
                    const float ng = db <= -60.f ? 0.f : std::pow(10.f, db / 20.f);
                    setWireGain(*obj, port, src, ng);
                    s.liveConstant("wire:" + s.sel.id + "." + port + "." + src, ng);
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) s.edited(false);
                ImGui::SameLine();
                ImGui::BeginDisabled(std::fabs(g - 1.f) < 1e-4f);
                if (ImGui::SmallButton("0")) {
                    s.doc.checkpoint();
                    setWireGain(*obj, port, src, 1.f);
                    s.liveConstant("wire:" + s.sel.id + "." + port + "." + src, 1.f);
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("back to 0 dB");
                ImGui::PopID();
                ImGui::PopID();
            }
        }
    }
    ImGui::Separator();
    if (!t) { ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "unknown type '%s'", type.c_str()); return; }
    drawBlockView(s, *obj, type, (isNode ? "node:" : "control:") + s.sel.id);
    // a volume envelope, as a synth's notes have: an ADSR on its gain, one click
    if (isNode) {
        bool hasGain = false;
        for (auto& f : t->fields) hasGain |= f.kind == sc::PatchField::EXPR && f.name == std::string("gain");
        if (hasGain && type != "output" && type != "filter") {   // (a filter's gain is a boost in dB, not a level)
            const std::string env = autom::volumeEnvelope(doc.root, *obj);
            if (env.empty()) {
                if (ImGui::SmallButton("+ volume envelope (ADSR)")) {
                    doc.checkpoint();
                    doc.controls();                     // (made first: making it may move the nodes)
                    const std::string id = s.sel.id;
                    autom::addVolumeEnvelope(doc.root, *doc.node(id));
                    s.exprOpen.insert("node:" + id + ".gain");
                    s.edited();
                    return;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("shape this block's volume with attack, decay, sustain and release, like a synth's notes:\n"
                                      "silent until it opens, then up to its gain. It opens while the pedal's pressed, to start;\n"
                                      "change what opens it (events, or another gate) under gain.");
            } else {
                ImGui::TextDisabled("volume envelope: %s (under gain)", env.c_str());
            }
        }
    }
    fieldTable(s, *obj, t->fields, (isNode ? "node:" : "control:") + s.sel.id);
    if (Value* c = jget(*obj, "comment"); c && c->isStr()) { ImGui::Spacing(); ImGui::TextWrapped("%s", c->str.c_str()); }
}

void drawFieldsOf(Studio& s, Value& obj, const std::vector<sc::PatchField>& fields, const std::string& prefix) {
    ImGui::PushID(prefix.c_str());
    fieldTable(s, obj, fields, prefix);
    ImGui::PopID();
}

void drawPatchPanel(Studio& s) {
    using F = sc::PatchField;
    static const std::vector<F> fields = {
        {F::TEXT, "name", 0, nullptr, "shown in the app"},
        {F::NUMBER, "idle", 900, nullptr, "rpm: the bottom of the rev range (rpm, rpmN)"},
        {F::NUMBER, "redline", 7000, nullptr, "rpm: the top"},
        {F::FLAG, "engine", 0, nullptr, "a combustion engine: makes its own fuel cuts on the limiter (no stutter from the output stage)"},
        {F::FLAG, "gears", 1, nullptr, "on: a gearbox shifts through 7 gears; off: one fixed gear, the revs following speed (an electric car)"},
        {F::CHOICE, "launch", 0, "none|ev|boom", "the launch effect it gets"},
        {F::NUMBER, "trim", 1, nullptr, "output gain"},
        {F::NUMBER, "clip", 1.3f, nullptr, "the safety soft-clipper's drive (0: off)"},
        {F::NUMBER, "highpass", 25, nullptr, "Hz, on the mix (0: off)"}};
    Document& doc = s.doc;
    ImGui::Checkbox("explain every setting", &explainAll);
    fieldTable(s, doc.root, fields, "patch");

    ImGui::SeparatorText("knobs");
    ImGui::TextDisabled("macro controls of the patch's own: sources for its expressions, turned live in Knobs");
    Value* knobs = jget(doc.root, "knobs");
    if (knobs && knobs->isObj() && ImGui::BeginTable("knobs", 5, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("name");
        ImGui::TableSetupColumn("default");
        ImGui::TableSetupColumn("min");
        ImGui::TableSetupColumn("max");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < knobs->obj.size(); ++i) {
            std::string name = knobs->obj[i].first;
            if (name == "comment" || name[0] == '_') continue;
            Value& k = knobs->obj[i].second;
            if (k.isNum()) { Value o = jobj(); jset(o, "value", k); k = o; }
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            std::string nn = name;
            bool done;
            textBox("knob.name." + name, nn, &done);
            if (done && nn != name) {
                if (!identifier(nn) || doc.idTaken(nn)) s.say("'" + nn + "': taken, or not letters, digits and _");
                else { doc.checkpoint(); knobs->obj[i].first = nn; renameSource(s, name, nn); s.edited(); }
            }
            const char* keys[] = {"value", "min", "max"};
            const float defs[] = {0, 0, 1};
            for (int c = 0; c < 3; ++c) {
                ImGui::TableNextColumn();
                Value* x = jget(k, keys[c]);
                float f = x && x->isNum() ? (float)x->num : defs[c];
                ImGui::SetNextItemWidth(-1);
                bool ch = ImGui::DragFloat((std::string("##") + keys[c]).c_str(), &f, 0.01f, 0, 0, "%.3g");
                if (ImGui::IsItemActivated()) doc.checkpoint();
                if (ch) { jset(k, keys[c], jnum(f)); doc.dirty = true; }
                if (ImGui::IsItemDeactivatedAfterEdit()) s.edited();
            }
            ImGui::TableNextColumn();
            if (ImGui::Button("x")) { doc.checkpoint(); knobs->obj.erase(knobs->obj.begin() + (long)i); s.edited(); ImGui::PopID(); break; }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("+ knob")) {
        doc.checkpoint();
        if (!knobs || !knobs->isObj()) {
            size_t at = 0;
            for (size_t i = 0; i < doc.root.obj.size(); ++i) if (doc.root.obj[i].first == "controls" || doc.root.obj[i].first == "nodes") { at = i; break; }
            doc.root.obj.insert(doc.root.obj.begin() + (long)at, {"knobs", jobj()});
            knobs = jget(doc.root, "knobs");
        }
        Value k = jobj();
        jset(k, "value", jnum(0.5));
        jset(k, "min", jnum(0));
        jset(k, "max", jnum(1));
        jset(*knobs, doc.freshId("knob"), k);
        s.edited();
    }
}

void drawControls(Studio& s) {
    Document& doc = s.doc;
    Value& list = doc.controls();
    ImGui::TextDisabled("block-rate values: named expressions, LFOs, wanders, event envelopes, randoms");
    if (ImGui::Button("+ add")) ImGui::OpenPopup("add control");
    if (ImGui::BeginPopup("add control")) {
        for (auto& t : sc::patchControlTypes()) {
            const BlockInfo* b = blockInfo(t.type);
            if (ImGui::MenuItem(t.type, b ? b->what : nullptr)) addControl(s, t.type);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", b ? b->more : t.help);
        }
        ImGui::EndPopup();
    }
    int sel = -1;
    for (size_t i = 0; i < list.arr.size(); ++i) if (s.sel.kind == Selection::CONTROL && idOf(list.arr[i]) == s.sel.id) sel = (int)i;
    ImGui::SameLine();
    ImGui::BeginDisabled(sel <= 0);
    if (ImGui::ArrowButton("up", ImGuiDir_Up)) { doc.checkpoint(); std::swap(list.arr[sel], list.arr[sel - 1]); s.edited(); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(sel < 0 || sel + 1 >= (int)list.arr.size());
    if (ImGui::ArrowButton("down", ImGuiDir_Down)) { doc.checkpoint(); std::swap(list.arr[sel], list.arr[sel + 1]); s.edited(); }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("controls run in order: each can use the ones above it");

    if (ImGui::BeginTable("controls", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("id", ImGuiTableColumnFlags_WidthStretch, 2);
        ImGui::TableSetupColumn("type", ImGuiTableColumnFlags_WidthStretch, 1);
        ImGui::TableSetupColumn("now", ImGuiTableColumnFlags_WidthStretch, 2);
        for (size_t i = 0; i < list.arr.size(); ++i) {
            std::string id = idOf(list.arr[i]);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Selectable(id.c_str(), (int)i == sel, ImGuiSelectableFlags_SpanAllColumns)) s.sel = {Selection::CONTROL, id};
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", typeOf(list.arr[i]).c_str());
            ImGui::TableNextColumn();
            ImGui::PushID((int)i);
            liveBar(s, id);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}
