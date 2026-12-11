// The visual expression editor: how a field follows the car, built from menus, sliders and a
// curve instead of typed JSON (exprdata.h has the model). A field follows a base -- a number, one
// of the car's values, a knob, a control, or several of them combined -- then any steps
// (power, a drawn curve, times, plus, keep within, smooth), in that order.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "exprdata.h"
#include "studio.h"

namespace {

// a slider's edit: an undo step when it starts, the sound following while it moves, a last compile at the end
void dragged(Studio& s, bool changed) {
    static double last = 0;
    if (ImGui::IsItemActivated()) s.doc.checkpoint();
    if (changed) {
        s.doc.dirty = true;
        if (ImGui::GetTime() - last > 0.15) { s.edited(); last = ImGui::GetTime(); }
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) s.edited();
}

float speedFor(float x) { return std::max(0.001f, std::fabs(x) * 0.01f); }

std::string baseLabel(const Value& b) {
    if (b.isNum()) return "a number";
    if (b.isStr()) return b.str;
    if (const char* k = exprs::opKey(b))
        for (auto& o : exprs::ops()) if (std::string(o.key) == k) return o.name;
    return "an expression";
}

// the base menu: a number, the car's values, the knobs, the controls, the combinations.
// Returns true (and sets *out) when one is picked.
bool baseMenu(Studio& s, const Value& cur, Value* out) {
    bool picked = false;
    const std::string now = baseLabel(cur);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11);
    if (!ImGui::BeginCombo("##base", now.c_str(), ImGuiComboFlags_HeightLarge)) return false;
    if (ImGui::Selectable("a number", cur.isNum())) { *out = jnum(cur.isNum() ? cur.num : 1); picked = true; }
    ImGui::SeparatorText("the car");
    for (auto& src : sc::patchSources()) {
        if (ImGui::Selectable(src.name, cur.isStr() && cur.str == src.name)) { *out = jstr(src.name); picked = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", src.help);
    }
    if (Value* knobs = jget(s.doc.root, "knobs"); knobs && knobs->isObj() && !knobs->obj.empty()) {
        ImGui::SeparatorText("knobs");
        for (auto& kv : knobs->obj)
            if (ImGui::Selectable(kv.first.c_str(), cur.isStr() && cur.str == kv.first)) { *out = jstr(kv.first); picked = true; }
    }
    if (!s.doc.controls().arr.empty()) {
        ImGui::SeparatorText("controls");
        for (auto& c : s.doc.controls().arr) {
            std::string id = idOf(c);
            if (id.empty()) continue;
            if (ImGui::Selectable(id.c_str(), cur.isStr() && cur.str == id)) { *out = jstr(id); picked = true; }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("the control '%s' (a %s)", id.c_str(), typeOf(c).c_str());
        }
    }
    ImGui::SeparatorText("combine several");
    for (auto& o : exprs::ops()) {
        const char* k = exprs::opKey(cur);
        if (ImGui::Selectable(o.name, k && std::string(k) == o.key)) {
            Value terms = jarr();
            if (k) terms = *cur.get(k);                // another combination: the same terms
            else terms.arr = {cur, jnum(1)};           // what it was, and a second term to set
            Value c = jobj();
            jset(c, o.key, terms);
            *out = c;
            picked = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", o.help);
    }
    ImGui::EndCombo();
    return picked;
}

void editor(Studio& s, Value& e, const std::string& key, int depth);

// the base: its menu, then what it needs (a number's value, a source's live value, a combination's terms)
// False if it replaced e (the caller stops drawing it this frame).
bool drawBase(Studio& s, Value& e, const std::string& key, int depth) {
    Value base = exprs::baseOf(e);
    Value picked;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled(depth ? "term" : "follows");
    ImGui::SameLine(ImGui::GetFontSize() * 8.5f);
    if (baseMenu(s, base, &picked)) {
        s.doc.checkpoint();
        exprs::setBase(e, picked);
        s.edited();
        return false;
    }
    // a number: its value
    Value* num = e.isNum() ? &e : (e.isObj() && jget(e, "src") && jget(e, "src")->isNum()) ? jget(e, "src") : nullptr;
    // what this line is worth, plotted: the base before any steps (or, with none, the whole of it)
    const std::string basePath = key + (exprs::hasSteps(e) ? "#base" : "");
    if (num) {
        ImGui::SameLine();
        float x = (float)num->num;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
        bool ch = ImGui::DragFloat("##n", &x, speedFor(x), 0, 0, "%.4g");
        if (ch) num->num = x;
        dragged(s, ch);
        return true;
    }
    // a source: where it is now
    if (base.isStr()) {
        ImGui::SameLine();
        float v = s.audio.engine.patch() ? s.audio.engine.patch()->probe(base.str) : NAN;
        if (!std::isnan(v)) ImGui::TextDisabled("now %.4g", v);
        for (auto& src : sc::patchSources())
            if (base.str == src.name && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", src.help);
        ImGui::SameLine();
        plotButton(s, basePath, depth ? "plot this term (before its steps) over time" : "plot this (before the steps) over time");
        return true;
    }
    if (exprs::opKey(e)) {
        ImGui::SameLine();
        float v = s.audio.engine.patch() ? s.audio.engine.patch()->trace(basePath) : NAN;
        if (!std::isnan(v)) { ImGui::TextDisabled("now %.4g", v); ImGui::SameLine(); }
        plotButton(s, basePath, "plot the terms combined (before the steps) over time");
    }
    // a combination: its terms, each an expression of its own
    if (const char* k = exprs::opKey(e)) {
        Value& terms = *jget(e, k);
        int remove = -1;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (size_t i = 0; i < terms.arr.size(); ++i) {
            ImGui::PushID((int)i);
            ImGui::Indent(ImGui::GetFontSize());
            const float top = ImGui::GetCursorScreenPos().y;
            ImGui::BeginGroup();
            editor(s, terms.arr[i], key + "/" + std::to_string(i), depth + 1);
            ImGui::EndGroup();
            const float x = ImGui::GetItemRectMin().x - ImGui::GetFontSize() * 0.5f;
            dl->AddLine(ImVec2(x, top), ImVec2(x, ImGui::GetItemRectMax().y), IM_COL32(110, 160, 220, 120), 2.f);
            ImGui::SameLine();
            ImGui::BeginDisabled(terms.arr.size() <= 1);
            if (ImGui::SmallButton("x")) remove = (int)i;
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("remove this term");
            ImGui::Unindent(ImGui::GetFontSize());
            ImGui::PopID();
            if (remove >= 0) break;
        }
        if (remove >= 0) {
            s.doc.checkpoint();
            terms.arr.erase(terms.arr.begin() + remove);
            s.edited();
            return false;
        }
        ImGui::Indent(ImGui::GetFontSize());
        if (ImGui::SmallButton("+ term")) { s.doc.checkpoint(); terms.arr.push_back(jnum(1)); s.edited(); ImGui::Unindent(ImGui::GetFontSize()); return false; }
        ImGui::Unindent(ImGui::GetFontSize());
        return true;
    }
    // another expression as the base ({"src": {...}}): edit it in place
    if (Value* src = jget(e, "src"); src && src->isObj()) {
        ImGui::Indent(ImGui::GetFontSize());
        editor(s, *src, key + "/src", depth + 1);
        ImGui::Unindent(ImGui::GetFontSize());
    }
    return true;
}

// the steps it has, in the order they're applied; then "+ step"
void drawSteps(Studio& s, Value& e, const std::string& key) {
    const float labelAt = ImGui::GetFontSize() * 8.5f;
    const char* remove = nullptr;
    for (auto& st : exprs::steps()) {
        if (!exprs::hasStep(e, st.key)) continue;
        ImGui::PushID(st.key);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("then");
        ImGui::SameLine();
        ImGui::TextUnformatted(st.name);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", st.help);
        ImGui::SameLine(labelAt);
        const std::string k = st.key;
        const float w = ImGui::GetFontSize() * 7;
        if (k == "pow" || k == "scale" || k == "offset") {
            Value& v = *jget(e, st.key);
            float x = (float)v.num;
            ImGui::SetNextItemWidth(w);
            bool ch = ImGui::DragFloat("##v", &x, speedFor(x), 0, 0, "%.4g");
            if (ch) v = jnum(x);
            dragged(s, ch);
        } else if (k == "clamp") {
            Value& v = *jget(e, "clamp");
            float ab[2] = {v.isArr() && v.arr.size() == 2 ? (float)v.arr[0].num : 0.f, v.isArr() && v.arr.size() == 2 ? (float)v.arr[1].num : 1.f};
            ImGui::SetNextItemWidth(w * 1.6f);
            bool ch = ImGui::DragFloat2("##v", ab, speedFor(std::max(std::fabs(ab[0]), std::fabs(ab[1]))), 0, 0, "%.4g");
            if (ch) { Value a = jarr(); a.arr = {jnum(ab[0]), jnum(std::max(ab[0], ab[1]))}; v = a; }
            dragged(s, ch);
        } else if (k == "smooth") {
            Value& v = *jget(e, "smooth");
            bool two = v.isArr();
            if (!two) {
                float x = (float)v.num;
                ImGui::SetNextItemWidth(w);
                bool ch = ImGui::DragFloat("##v", &x, 0.002f, 0, 10, "%.3g s");
                if (ch) v = jnum(std::max(0.f, x));
                dragged(s, ch);
            } else {
                float ab[2] = {(float)v.arr[0].num, (float)v.arr[1].num};
                ImGui::SetNextItemWidth(w * 1.6f);
                bool ch = ImGui::DragFloat2("##v", ab, 0.002f, 0, 10, "%.3g s");
                if (ch) { Value a = jarr(); a.arr = {jnum(std::max(0.f, ab[0])), jnum(std::max(0.f, ab[1]))}; v = a; }
                dragged(s, ch);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("rising, falling");
            }
            ImGui::SameLine();
            if (ImGui::Checkbox("up / down", &two)) {
                s.doc.checkpoint();
                if (two) { Value a = jarr(); a.arr = {v, v}; v = a; } else v = v.arr[0];
                s.edited();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("a different time rising and falling");
        }
        {
            ImGui::SameLine();
            float v = s.audio.engine.patch() ? s.audio.engine.patch()->trace(key + "#" + st.key) : NAN;
            if (!std::isnan(v)) { ImGui::TextDisabled("= %.4g", v); ImGui::SameLine(); }
            plotButton(s, key + "#" + st.key, "plot the value after this step over time");
        }
        if (k != "curve") {
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = st.key;
        } else {
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = st.key;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("no curve");
            drawCurveEditor(s, e, key);
        }
        ImGui::PopID();
    }
    if (remove) { s.doc.checkpoint(); exprs::removeStep(e, remove); s.edited(); return; }
    // what can still be added
    bool any = false;
    for (auto& st : exprs::steps()) any |= !exprs::hasStep(e, st.key);
    if (!any) return;
    if (ImGui::SmallButton("+ step")) ImGui::OpenPopup("steps");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("shape it further: a curve, a power, times, plus, limits, smoothing");
    if (ImGui::BeginPopup("steps")) {
        for (auto& st : exprs::steps()) {
            if (exprs::hasStep(e, st.key)) continue;
            if (ImGui::Selectable(st.name)) { s.doc.checkpoint(); exprs::addStep(e, st.key, s.doc.root); s.edited(); }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", st.help);
        }
        ImGui::EndPopup();
    }
}

void editor(Studio& s, Value& e, const std::string& key, int depth) {
    ImGui::PushID(key.c_str());
    if (depth > 6) { ImGui::TextDisabled("%s", exprs::describe(e).c_str()); ImGui::PopID(); return; }
    if (drawBase(s, e, key, depth)) drawSteps(s, e, key);
    ImGui::PopID();
}

}  // namespace

void drawExprEditor(Studio& s, Value& e, const std::string& key) { editor(s, e, key, 0); }
std::string describeExpr(const Value& e) { return exprs::describe(e); }
