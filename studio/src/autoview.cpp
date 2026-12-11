// A field's automations, as FMOD Studio shows a property's: a row a parameter it follows, each a
// curve you draw over that parameter (rpm across, the field's value up), and modulators (an
// envelope fired by events, an LFO, random, wander) with their own shape. Rows multiply (or add).
// The patch's expression underneath is the same: "formula" shows it as one.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

#include "automation.h"
#include "curvedata.h"
#include "exprdata.h"
#include "studio.h"

using namespace autom;

namespace {

std::set<std::string> formulaView;   // fields shown as a formula instead
std::set<std::string> openFormula;   // a row's formula, opened

float traced(Studio& s, const std::string& path) {
    sc::PatchVoice* p = s.audio.engine.patch();
    return p ? p->trace(path) : NAN;
}

// the parameters to automate over, as menu items; true (and *out) when one is picked
bool parameterItems(Studio& s, std::string* out) {
    bool picked = false;
    ImGui::SeparatorText("the car");
    for (auto& src : sc::patchSources()) {
        if (ImGui::MenuItem(src.name)) { *out = src.name; picked = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", src.help);
    }
    if (Value* knobs = jget(s.doc.root, "knobs"); knobs && knobs->isObj() && !knobs->obj.empty()) {
        ImGui::SeparatorText("knobs");
        for (auto& kv : knobs->obj) if (kv.first[0] != '_' && ImGui::MenuItem(kv.first.c_str())) { *out = kv.first; picked = true; }
    }
    if (!s.doc.controls().arr.empty()) {
        ImGui::SeparatorText("controls and modulators");
        for (auto& c : s.doc.controls().arr) {
            const std::string id = idOf(c);
            if (id.empty()) continue;
            if (ImGui::MenuItem(id.c_str(), typeOf(c).c_str())) { *out = id; picked = true; }
        }
    }
    return picked;
}

struct ModType { const char* type; const char* name; const char* help; };
const ModType MODS[] = {
    {"env", "envelope", "rises and falls when events fire (a shift, lifting off...): attack, hold, decay"},
    {"lfo", "LFO", "a steady wobble: sine, triangle, square or saw, rate times a second"},
    {"random", "random", "a new random value on each event (or rate times a second)"},
    {"wander", "wander", "glides to a new random place rate times a second: slow, organic drift"},
};

}  // namespace

// the "+ automation" and "+ modulator" buttons (a field with no automation yet, or under the rows)
bool automateButtons(Studio& s, Value& obj, const char* field, const std::string& key, float def) {
    bool changed = false;
    std::string src;
    if (ImGui::SmallButton("+ automation")) ImGui::OpenPopup("##automate");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("make it follow one of the car's values, a knob or a control: a curve you draw over it");
    if (ImGui::BeginPopup("##automate")) {
        if (parameterItems(s, &src)) {
            s.doc.checkpoint();
            if (!obj.get(field)) jset(obj, field, jnum(def));
            addAutomation(obj, field, src, s.doc.root);
            changed = true;
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+ modulator")) ImGui::OpenPopup("##modulate");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("move it with an envelope, an LFO or randomness: a new control, drawn here");
    if (ImGui::BeginPopup("##modulate")) {
        for (auto& m : MODS) {
            if (ImGui::MenuItem(m.name)) {
                s.doc.checkpoint();
                if (!obj.get(field)) jset(obj, field, jnum(def));
                std::string base = key.substr(key.find(':') + 1);
                std::replace(base.begin(), base.end(), '.', '_');
                const std::string id = newModulator(s.doc.root, m.type, base);
                addModulation(obj, field, id, s.doc.root);
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", m.help);
        }
        ImGui::EndPopup();
    }
    if (changed) { s.edited(); s.exprOpen.insert(key); }
    return changed;
}

void drawAutomation(Studio& s, Value& obj, const sc::PatchField& fd, const std::string& key) {
    Value* f = jget(obj, fd.name);
    if (!f) return;
    // curves, or the formula
    const bool asFormula = formulaView.count(key) > 0;
    {
        const float now = traced(s, key);
        if (!std::isnan(now)) { ImGui::TextDisabled("now %.4g", now); ImGui::SameLine(); }
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - ImGui::GetFontSize() * 9.5f));
        if (ImGui::RadioButton("curves", !asFormula)) formulaView.erase(key);
        ImGui::SameLine();
        if (ImGui::RadioButton("formula", asFormula)) formulaView.insert(key);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("the same thing as one expression: terms, combinations and steps");
    }
    if (asFormula) {
        if (ImGui::SmallButton("plot every part")) s.addPlots(exprPaths(*f, key));
        drawExprEditor(s, *f, key);
        return;
    }

    View v = read(*f);
    const bool many = v.rows.size() > 1;
    if (many) {
        ImGui::TextDisabled("rows");
        ImGui::SameLine();
        int added = v.op == "add";
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        if (ImGui::Combo("##op", &added, "multiplied\0added\0")) {
            s.doc.checkpoint();
            Value terms = *f->get(v.op);
            jerase(*f, v.op);
            Value nf = jobj();
            jset(nf, added ? "add" : "mul", terms);
            for (auto& kv : f->obj) jset(nf, kv.first, kv.second);
            *f = nf;
            s.edited();
            return;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("multiplied: each row scales the others (1: no change)\nadded: each row adds to the others (0: no change)");
    }

    int remove = -1;
    for (int i = 0; i < (int)v.rows.size(); ++i) {
        const Row& r = v.rows[i];
        Value* t = term(*f, v, i);
        if (!t) break;
        const std::string tkey = key + termPath(v, i);
        ImGui::PushID(i);
        ImGui::Separator();
        // the row's head: how it combines, what it follows, now
        if (many) {
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 1, 1), "%s", i == 0 ? " " : v.op == "add" ? "+" : "x");
            ImGui::SameLine();
        }
        if (r.kind == NUMBER) {
            float x = (float)t->num;
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(many ? "a number" : "the value");
            ImGui::SameLine(ImGui::GetFontSize() * 6);
            ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() * 1.4f);
            if (ImGui::DragFloat("##n", &x, std::max(0.0005f, std::fabs(x) * 0.005f), 0, 0, "%.4g")) {
                *t = jnum(x);
                if (many) { s.doc.dirty = true; } else s.liveConstant(key, x);
            }
            if (ImGui::IsItemActivated()) s.doc.checkpoint();
            if (ImGui::IsItemDeactivatedAfterEdit() && many) s.edited();
        } else if (r.kind == SOURCE) {
            // the parameter: pick another and the curve moves across to its span
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
            std::string type;
            const bool mod = isModulator(s.doc.root, r.src, &type);
            if (ImGui::BeginCombo("##src", r.src.c_str(), ImGuiComboFlags_HeightLarge)) {
                std::string ns;
                if (parameterItems(s, &ns) && ns != r.src) {
                    s.doc.checkpoint();
                    float lo, hi, nlo, nhi;
                    span(s.doc.root, r.src, lo, hi);
                    span(s.doc.root, ns, nlo, nhi);
                    if (t->isStr()) *t = jstr(ns);
                    else {
                        jset(*t, "src", jstr(ns));
                        std::vector<curves::Pt> pts;
                        if (r.curve && curves::readPoints(*t, pts) && hi > lo) {
                            for (auto& p : pts) p.x = curves::tidy(nlo + (p.x - lo) / (hi - lo) * (nhi - nlo), nhi - nlo);
                            curves::writePoints(*t, pts);
                        }
                    }
                    s.edited();
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("what this row follows%s", mod ? (": a " + type + " modulator").c_str() : "");
            const float in = s.audio.engine.patch() ? s.audio.engine.patch()->probe(r.src) : NAN, out = traced(s, tkey);
            if (!std::isnan(in)) { ImGui::SameLine(); ImGui::TextDisabled("%.3g -> %.4g", in, std::isnan(out) ? in : out); }
        } else {
            const bool open = openFormula.count(tkey) > 0;
            ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
            if (ImGui::Button(((open ? "v  " : ">  ") + exprs::describe(*t) + "###f").c_str(), ImVec2(-ImGui::GetFrameHeight() * 1.4f, 0))) {
                if (open) openFormula.erase(tkey); else openFormula.insert(tkey);
            }
            ImGui::PopStyleVar();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("a formula of several values: click to edit it");
        }
        // remove the row
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight()));
        if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) remove = i;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(v.rows.size() > 1 ? "remove this row" : "stop following it: back to a number (where it is now)");

        // the row's body: the curve, the modulator
        if (r.kind == SOURCE) {
            if (r.curve) drawCurveEditor(s, *t, tkey);
            else {
                ImGui::TextDisabled("%s as it is", r.src.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("draw a curve")) {
                    s.doc.checkpoint();
                    giveCurve(*f, v, i, s.doc.root);
                    s.edited();
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("shape how this row follows %s (a straight line to start: the same as now)", r.src.c_str());
            }
            std::string type;
            if (isModulator(s.doc.root, r.src, &type)) {
                if (Value* c = s.doc.control(r.src)) {
                    char lbl[96];
                    std::snprintf(lbl, sizeof lbl, "the %s '%s'###mod", type.c_str(), r.src.c_str());
                    if (ImGui::TreeNodeEx(lbl, ImGuiTreeNodeFlags_DefaultOpen)) {
                        drawBlockView(s, *c, type, "control:" + r.src);
                        if (const sc::PatchType* ct = controlType(type)) drawFieldsOf(s, *c, ct->fields, "control:" + r.src);
                        ImGui::TreePop();
                    }
                }
            }
        } else if (r.kind == FORMULA && openFormula.count(tkey)) {
            ImGui::Indent(ImGui::GetFontSize() * 0.8f);
            drawExprEditor(s, *t, tkey);
            ImGui::Unindent(ImGui::GetFontSize() * 0.8f);
        }
        ImGui::PopID();
        // (the field may have changed under us: stop drawing this frame)
        if (jget(obj, fd.name) != f || read(*f).rows.size() != v.rows.size()) return;
    }
    if (remove >= 0) {
        s.doc.checkpoint();
        float now = traced(s, key);
        if (std::isnan(now)) now = fd.def;
        removeRow(obj, fd.name, remove, std::round(now * 10000) / 10000);
        s.edited();
        return;
    }
    if (!v.steps.empty()) {
        ImGui::Separator();
        std::string st;
        for (auto& k : v.steps) st += (st.empty() ? "" : ", ") + k;
        ImGui::TextDisabled("then: %s", st.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("edit")) formulaView.insert(key);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("steps applied to the rows together: edit them in the formula view");
    }
    ImGui::Separator();
    automateButtons(s, obj, fd.name, key, fd.def);
    ImGui::SameLine();
    if (ImGui::SmallButton("plot every part")) s.addPlots(exprPaths(*f, key));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("plot this field and each of its rows over time (the Plot window)");
}
