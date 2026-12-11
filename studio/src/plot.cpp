// The Plot window: values over the last ~11 s, recorded every block (5.3 ms) as the engine runs --
// a field, any term inside its expression, its value after any step, a source, a control. Picked
// with the small plot buttons in the Inspector, the expression editor and the Meters.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>

#include "exprdata.h"
#include "studio.h"

bool Studio::plotted(const std::string& path) const { return std::find(plots.begin(), plots.end(), path) != plots.end(); }

void Studio::togglePlot(const std::string& path) {
    auto it = std::find(plots.begin(), plots.end(), path);
    if (it != plots.end()) plots.erase(it);
    else { plots.push_back(path); ImGui::SetWindowFocus("Plot"); }
    audio.setPlots(plots);
}

void Studio::addPlots(const std::vector<std::string>& paths) {
    for (auto& p : paths) if (!plotted(p)) plots.push_back(p);
    audio.setPlots(plots);
    ImGui::SetWindowFocus("Plot");
}

namespace {

constexpr const char* STEP_NAMES[][2] = {{"pow", "power"}, {"curve", "curve"}, {"scale", "times"}, {"offset", "plus"},
                                         {"clamp", "limits"}, {"smooth", "smoothing"}, {"base", ""}};

// the sub-expression at "/1/src" inside e (nullptr: not there)
const Value* walk(const Value* e, const std::string& rest) {
    size_t i = 0;
    while (e && i < rest.size() && rest[i] == '/') {
        size_t j = rest.find_first_of("/#", i + 1);
        std::string part = rest.substr(i + 1, (j == std::string::npos ? rest.size() : j) - i - 1);
        if (part == "src") e = e->isObj() ? e->get("src") : nullptr;
        else if (const char* k = exprs::opKey(*e)) {
            const Value* terms = e->get(k);
            size_t n = (size_t)std::atoi(part.c_str());
            e = terms && terms->isArr() && n < terms->arr.size() ? &terms->arr[n] : nullptr;
        } else e = nullptr;
        i = j == std::string::npos ? rest.size() : j;
    }
    return e;
}

}  // namespace

std::string plotLabel(Studio& s, const std::string& path) {
    const bool isNode = path.rfind("node:", 0) == 0, isCtl = path.rfind("control:", 0) == 0;
    if (!isNode && !isCtl) return path;                        // a source, a knob, a control
    std::string rest = path.substr(isNode ? 5 : 8);
    size_t dot = rest.find('.');
    if (dot == std::string::npos) return rest;
    const std::string id = rest.substr(0, dot);
    size_t end = rest.find_first_of("/#", dot);
    const std::string field = rest.substr(dot + 1, (end == std::string::npos ? rest.size() : end) - dot - 1);
    std::string tail = end == std::string::npos ? "" : rest.substr(end);
    std::string label = id + "." + field;
    // the terms, in words
    std::string step;
    if (size_t h = tail.find('#'); h != std::string::npos) { step = tail.substr(h + 1); tail = tail.substr(0, h); }
    for (size_t i = 0; i < tail.size();) {
        size_t j = tail.find('/', i + 1);
        std::string part = tail.substr(i + 1, (j == std::string::npos ? tail.size() : j) - i - 1);
        label += part == "src" ? " > inner" : " > term " + std::to_string(std::atoi(part.c_str()) + 1);
        i = j == std::string::npos ? tail.size() : j;
    }
    if (step == "base") label += " > before its steps";
    else if (!step.empty()) for (auto& n : STEP_NAMES) if (step == n[0]) label += std::string(" > after ") + n[1];
    // and what that term is
    Value* obj = isNode ? s.doc.node(id) : s.doc.control(id);
    const Value* e = obj ? walk(obj->get(field), tail) : nullptr;
    if (e && !tail.empty()) {
        std::string d = exprs::describe(step == "base" ? exprs::baseOf(*e) : *e);
        if (d.size() > 48) d = d.substr(0, 45) + "...";
        label += "  (" + d + ")";
    }
    return label;
}

std::vector<std::string> exprPaths(const Value& e, const std::string& key) {
    std::vector<std::string> out{key};
    std::function<void(const Value&, const std::string&)> go = [&](const Value& x, const std::string& k) {
        if (exprs::hasSteps(x)) {
            out.push_back(k + "#base");
            for (auto& st : exprs::steps()) if (exprs::hasStep(x, st.key)) out.push_back(k + "#" + st.key);
        }
        if (const char* op = exprs::opKey(x)) {
            const Value* terms = x.get(op);
            for (size_t i = 0; terms && i < terms->arr.size(); ++i) {
                const std::string t = k + "/" + std::to_string(i);
                out.push_back(t);
                go(terms->arr[i], t);
            }
        } else if (const Value* src = x.isObj() ? x.get("src") : nullptr; src && src->isObj()) {
            out.push_back(k + "/src");
            go(*src, k + "/src");
        }
    };
    go(e, key);
    // a term that's only a number or a source, with no steps, is #base of its parent too: once is enough
    std::vector<std::string> uniq;
    for (auto& p : out) if (std::find(uniq.begin(), uniq.end(), p) == uniq.end()) uniq.push_back(p);
    return uniq;
}

bool plotButton(Studio& s, const std::string& path, const char* tip) {
    ImGui::PushID(path.c_str());
    const float h = ImGui::GetFrameHeight() * 0.8f;
    const bool on = s.plotted(path);
    ImGui::PushStyleColor(ImGuiCol_Button, on ? IM_COL32(60, 150, 90, 255) : ImGui::GetColorU32(ImGuiCol_Button));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float dy = (ImGui::GetFrameHeight() - h) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + dy));
    bool clicked = ImGui::Button("##plot", ImVec2(h * 1.2f, h));
    ImGui::PopStyleColor();
    // a little line chart drawn on it
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const float w = b.x - a.x, ht = b.y - a.y;
    ImVec2 pts[5] = {{a.x + w * 0.15f, a.y + ht * 0.75f}, {a.x + w * 0.38f, a.y + ht * 0.4f}, {a.x + w * 0.55f, a.y + ht * 0.6f},
                     {a.x + w * 0.7f, a.y + ht * 0.25f}, {a.x + w * 0.88f, a.y + ht * 0.35f}};
    ImGui::GetWindowDrawList()->AddPolyline(pts, 5, IM_COL32(235, 235, 235, 255), 0, 1.5f);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s%s", on ? "plotted: click to take it off the Plot window" : (tip ? tip : "plot this over time (the Plot window)"),
                          on ? "" : "");
    if (clicked) s.togglePlot(path);
    ImGui::PopID();
    return clicked;
}

void drawPlots(Studio& s) {
    AudioHost::Plots pl = s.audio.plots();
    if (pl.paths.empty()) {
        ImGui::TextDisabled("Nothing plotted yet.");
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("Click a plot button: on a field in the Inspector (its whole value), on a term or a step in the "
                            "expression editor (that part alone, or its value after that step), or on a value in the Meters' "
                            "every value. \"plot every part\" at the top of an expression editor plots all of it at once.");
        ImGui::PopTextWrapPos();
        return;
    }
    if (ImGui::SmallButton("clear")) { s.plots.clear(); s.audio.setPlots(s.plots); return; }
    ImGui::SameLine();
    static bool fitAll = false;
    fitAll = ImGui::SmallButton("fit all");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("fit every scale to what's on screen now");
    ImGui::SameLine();
    static bool together = false;
    ImGui::Checkbox("one chart", &together);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("all of them in one chart, each scaled to its own range (to see what moves with what)");
    ImGui::SameLine();
    ImGui::TextDisabled("the last %.0f s, every block (5.3 ms)", AudioHost::PLOT * 256.0 / AudioHost::SR);

    static const ImU32 COLS[] = {IM_COL32(90, 170, 255, 255), IM_COL32(255, 170, 60, 255), IM_COL32(110, 210, 120, 255),
                                 IM_COL32(235, 100, 120, 255), IM_COL32(190, 140, 255, 255), IM_COL32(240, 220, 90, 255),
                                 IM_COL32(90, 220, 220, 255), IM_COL32(230, 140, 200, 255)};
    const int N = AudioHost::PLOT;
    std::string remove, refit;
    // each chart's scale: it only grows (to take in anything new), so the shape holds still as the
    // values come and go; "fit" fits it to what's on screen again
    static std::map<std::string, std::pair<float, float>> held;
    if (fitAll) held.clear();
    for (auto it = held.begin(); it != held.end();) it = std::find(pl.paths.begin(), pl.paths.end(), it->first) == pl.paths.end() ? held.erase(it) : std::next(it);
    auto dataRange = [&](const std::vector<float>& v, float& lo, float& hi) {
        lo = INFINITY; hi = -INFINITY;
        for (float x : v) if (std::isfinite(x)) { lo = std::min(lo, x); hi = std::max(hi, x); }
    };
    std::vector<std::pair<float, float>> ranges(pl.paths.size());
    for (size_t k = 0; k < pl.paths.size(); ++k) {
        float lo, hi;
        dataRange(pl.v[k], lo, hi);
        auto it = held.find(pl.paths[k]);
        if (it != held.end() && std::isfinite(lo)) { lo = std::min(lo, it->second.first); hi = std::max(hi, it->second.second); }
        else if (it != held.end()) { lo = it->second.first; hi = it->second.second; }
        if (!std::isfinite(lo)) { lo = 0; hi = 1; }
        if (hi - lo < 1e-6f * std::max(1.f, std::fabs(hi))) {   // flat: a little room round it
            float m = std::max(1e-3f, std::fabs(hi) * 0.1f);
            lo -= m; hi += m;
        }
        bool seen = false;
        for (float x : pl.v[k]) if (std::isfinite(x)) { seen = true; break; }
        if (seen || it != held.end()) held[pl.paths[k]] = {lo, hi};   // nothing seen yet: no scale to keep
        ranges[k] = {lo, hi};
    }
    auto range = [&](size_t k, float& lo, float& hi) { lo = ranges[k].first; hi = ranges[k].second; };
    auto chart = [&](const std::vector<size_t>& which, float height) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const ImVec2 b(a.x + w, a.y + height);
        dl->AddRectFilled(a, b, IM_COL32(22, 24, 28, 255), 3.f);
        for (int g = 1; g < 11; ++g) {   // a line a second
            float x = b.x - (float)g * (float)AudioHost::SR / 256.f / N * w;
            if (x > a.x) dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), IM_COL32(50, 54, 60, 255));
        }
        std::vector<ImVec2> pts;
        for (size_t k : which) {
            float lo, hi;
            range(k, lo, hi);
            pts.clear();
            for (int i = 0; i < N; ++i) {
                float y = pl.v[k][(pl.at + i) % N];
                if (!std::isfinite(y)) { if (pts.size() > 1) dl->AddPolyline(pts.data(), (int)pts.size(), COLS[k % 8], 0, 1.5f); pts.clear(); continue; }
                pts.push_back(ImVec2(a.x + w * i / (N - 1), b.y - 3 - (height - 6) * (y - lo) / (hi - lo)));
            }
            if (pts.size() > 1) dl->AddPolyline(pts.data(), (int)pts.size(), COLS[k % 8], 0, 1.5f);
        }
        // the scale, one chart one trace: its top and bottom
        if (which.size() == 1) {
            char t[32];
            std::snprintf(t, sizeof t, "%.4g", ranges[which[0]].second);
            dl->AddText(ImVec2(a.x + 4, a.y + 1), IM_COL32(150, 150, 155, 255), t);
            std::snprintf(t, sizeof t, "%.4g", ranges[which[0]].first);
            dl->AddText(ImVec2(a.x + 4, b.y - ImGui::GetFontSize() - 1), IM_COL32(150, 150, 155, 255), t);
        }
        ImGui::Dummy(ImVec2(w, height));
        // where the mouse is: that moment's values
        if (ImGui::IsItemHovered()) {
            int i = std::clamp((int)((ImGui::GetMousePos().x - a.x) / w * (N - 1)), 0, N - 1);
            dl->AddLine(ImVec2(a.x + w * i / (N - 1), a.y), ImVec2(a.x + w * i / (N - 1), b.y), IM_COL32(200, 200, 200, 120));
            ImGui::BeginTooltip();
            ImGui::Text("%.2f s ago", (N - 1 - i) * 256.0 / AudioHost::SR);
            for (size_t k : which) ImGui::TextColored(ImColor(COLS[k % 8]).Value, "%.5g  %s", pl.v[k][(pl.at + i) % N], plotLabel(s, pl.paths[k]).c_str());
            ImGui::EndTooltip();
        }
    };
    auto header = [&](size_t k) {
        float lo, hi;
        dataRange(pl.v[k], lo, hi);
        const float now = pl.v[k][(pl.at + N - 1) % N];
        ImGui::PushID((int)k);
        if (ImGui::SmallButton("x")) remove = pl.paths[k];
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("stop plotting it");
        ImGui::SameLine();
        if (ImGui::SmallButton("fit")) refit = pl.paths[k];
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("fit the scale to what's on screen now (it otherwise only grows, so the shape holds still)");
        ImGui::SameLine();
        ImGui::TextColored(ImColor(COLS[k % 8]).Value, "%s", plotLabel(s, pl.paths[k]).c_str());
        ImGui::SameLine();
        if (std::isfinite(lo)) ImGui::TextDisabled("  now %.5g   seen %.5g .. %.5g", now, lo, hi);
        else ImGui::TextDisabled("  (not heard: no value)");
        ImGui::PopID();
    };
    if (together) {
        for (size_t k = 0; k < pl.paths.size(); ++k) header(k);
        std::vector<size_t> all(pl.paths.size());
        for (size_t k = 0; k < all.size(); ++k) all[k] = k;
        chart(all, std::max(ImGui::GetFontSize() * 8, ImGui::GetContentRegionAvail().y - 4));
    } else {
        for (size_t k = 0; k < pl.paths.size(); ++k) {
            header(k);
            chart({k}, ImGui::GetFontSize() * 3.6f);
            ImGui::Spacing();
        }
    }
    if (!refit.empty()) held.erase(refit);
    if (!remove.empty()) s.togglePlot(remove);
}
