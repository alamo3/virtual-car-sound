// The curve editor: an expression's "curve" (or "range") drawn as a graph you shape by hand.
//
// An expression maps its source x -> pow -> curve -> scale, offset -> clamp -> smooth. The graph is
// the curve: x across (the source after pow), the curve's out up. Drag a point to move it (it stays
// between its neighbours: points go in rising x), double-click to add one on the line, right-click
// one to remove it. Where the source is a plain name (load, rpm, a knob, a control) a dot shows
// where it is now, live. The sound follows as you drag (a recompile every ~0.15 s, crossfaded).
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "curvedata.h"
#include "studio.h"

using namespace curves;

namespace {

struct Drag {
    std::string key;
    int idx = -1;
    float x0, x1, y0, y1;   // the view, frozen while dragging (else it rescales under the mouse)
    double lastCompile = 0;
};
Drag drag;

}  // namespace

void drawCurveEditor(Studio& s, Value& e, const std::string& key) {
    std::vector<Pt> pts;
    if (!readPoints(e, pts)) return;
    ImGuiIO& io = ImGui::GetIO();
    const bool dragging = drag.key == key && drag.idx >= 0;

    // the source, live (a plain name: its value; then pow)
    float live = NAN;
    std::string srcName;
    if (const Value* sv = e.get("src"); sv && sv->isStr()) {
        srcName = sv->str;
        if (sc::PatchVoice* p = s.audio.engine.patch()) live = p->probe(srcName);
        if (const Value* pw = e.get("pow"); pw && pw->isNum() && !std::isnan(live)) live = std::pow(std::max(live, 0.f), (float)pw->num);
    }

    // the view: the points, a margin round them, and where the source is now
    float x0 = pts.front().x, x1 = pts.back().x, y0 = 1e30f, y1 = -1e30f;
    for (auto& p : pts) { y0 = std::min(y0, p.y); y1 = std::max(y1, p.y); }
    if (!std::isnan(live)) { x0 = std::min(x0, live); x1 = std::max(x1, live); }
    if (x1 - x0 < 1e-6f) { x0 -= 0.5f; x1 += 0.5f; }
    if (y1 - y0 < 1e-6f) { float m = std::max(std::fabs(y0) * 0.5f, 0.5f); y0 -= m; y1 += m; }
    { float mx = (x1 - x0) * 0.06f, my = (y1 - y0) * 0.12f; x0 -= mx; x1 += mx; y0 -= my; y1 += my; }
    if (dragging) { x0 = drag.x0; x1 = drag.x1; y0 = drag.y0; y1 = drag.y1; }

    // the graph, with the out values in a gutter on its left and the source's below it
    char yt[32], yb[32];
    std::snprintf(yt, sizeof yt, "%.4g", y1);
    std::snprintf(yb, sizeof yb, "%.4g", y0);
    const float fs = ImGui::GetFontSize();
    const float gutter = std::max(ImGui::CalcTextSize(yt).x, ImGui::CalcTextSize(yb).x) + fs * 0.4f;
    const ImVec2 c0 = ImGui::GetCursorScreenPos();
    const float W = ImGui::GetContentRegionAvail().x - gutter, H = fs * 10;
    const ImVec2 o(c0.x + gutter, c0.y);
    ImGui::SetCursorScreenPos(o);
    ImGui::InvisibleButton("##curve", ImVec2(W, H), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    auto toScreen = [&](float x, float y) { return ImVec2(o.x + (x - x0) / (x1 - x0) * W, o.y + (1 - (y - y0) / (y1 - y0)) * H); };
    auto toData = [&](ImVec2 m, float& x, float& y) { x = x0 + (m.x - o.x) / W * (x1 - x0); y = y0 + (1 - (m.y - o.y) / H) * (y1 - y0); };

    // the point under the mouse
    int near = -1;
    float best = ImGui::GetFontSize() * 0.6f;
    for (int i = 0; i < (int)pts.size(); ++i) {
        ImVec2 p = toScreen(pts[i].x, pts[i].y);
        float d = std::hypot(p.x - io.MousePos.x, p.y - io.MousePos.y);
        if (d < best) { best = d; near = i; }
    }

    bool changed = false;
    if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (near >= 0) {
            s.doc.checkpoint();
            drag = {key, near, x0, x1, y0, y1, ImGui::GetTime()};
        }
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && near < 0) {
        float x, y;
        toData(io.MousePos, x, y);
        x = tidy(x, x1 - x0);
        size_t k = 0;
        while (k < pts.size() && pts[k].x < x) k++;
        s.doc.checkpoint();
        pts.insert(pts.begin() + k, {x, tidy(curveAt(pts, x), y1 - y0)});
        changed = true;
        drag = {key, (int)k, x0, x1, y0, y1, ImGui::GetTime()};
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && near >= 0 && pts.size() > 2) {
        s.doc.checkpoint();
        pts.erase(pts.begin() + near);
        changed = true;
        near = -1;
    }
    if (drag.key == key && drag.idx >= 0 && drag.idx < (int)pts.size()) {
        if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
            float x, y;
            toData(io.MousePos, x, y);
            int i = drag.idx;
            float lo = i > 0 ? pts[i - 1].x : -1e30f, hi = i + 1 < (int)pts.size() ? pts[i + 1].x : 1e30f;
            if (io.KeyShift) x = pts[i].x;                 // Shift: up and down only
            Pt np{std::clamp(tidy(x, x1 - x0), lo, hi), tidy(y, y1 - y0)};
            if (np.x != pts[i].x || np.y != pts[i].y) { pts[i] = np; changed = true; }
        }
        if (!active) {   // let go: the last compile, with it where it ended
            drag.idx = -1;
            s.edited();
        }
    }
    if (changed) {
        writePoints(e, pts);
        s.doc.dirty = true;
        if (!(drag.key == key && drag.idx >= 0) || ImGui::GetTime() - drag.lastCompile > 0.15) {
            s.edited();
            drag.lastCompile = ImGui::GetTime();
        }
    }

    // draw: the frame and grid, the curve (held flat past its ends), its points, the live dot
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o1(o.x + W, o.y + H);
    dl->AddRectFilled(o, o1, IM_COL32(22, 24, 28, 255), 3.f);
    dl->PushClipRect(o, o1, true);
    for (int g = 1; g < 4; ++g) {
        float fx = o.x + W * g / 4, fy = o.y + H * g / 4;
        dl->AddLine(ImVec2(fx, o.y), ImVec2(fx, o1.y), IM_COL32(255, 255, 255, 18));
        dl->AddLine(ImVec2(o.x, fy), ImVec2(o1.x, fy), IM_COL32(255, 255, 255, 18));
    }
    if (y0 < 0 && y1 > 0) { float zy = toScreen(0, 0).y; dl->AddLine(ImVec2(o.x, zy), ImVec2(o1.x, zy), IM_COL32(255, 255, 255, 45)); }
    std::vector<ImVec2> line;
    line.push_back(ImVec2(o.x, toScreen(0, pts.front().y).y));
    for (auto& p : pts) line.push_back(toScreen(p.x, p.y));
    line.push_back(ImVec2(o1.x, toScreen(0, pts.back().y).y));
    dl->AddPolyline(line.data(), (int)line.size(), IM_COL32(110, 190, 255, 255), 0, 2.f);
    const float r = ImGui::GetFontSize() * 0.3f;
    for (int i = 0; i < (int)pts.size(); ++i) {
        bool hot = i == near || (dragging && i == drag.idx);
        dl->AddCircleFilled(toScreen(pts[i].x, pts[i].y), hot ? r * 1.4f : r, hot ? IM_COL32(255, 220, 120, 255) : IM_COL32(230, 235, 245, 255));
    }
    float liveOut = NAN;
    if (!std::isnan(live)) {
        liveOut = curveAt(pts, live);
        ImVec2 p = toScreen(live, liveOut);
        dl->AddLine(ImVec2(p.x, o.y), ImVec2(p.x, o1.y), IM_COL32(120, 230, 140, 90));
        dl->AddCircleFilled(p, r * 0.9f, IM_COL32(120, 230, 140, 255));
    }
    dl->PopClipRect();
    // the view's edges, as numbers
    char b[32];
    const ImU32 lc = IM_COL32(150, 155, 165, 220);
    dl->AddText(ImVec2(o.x - ImGui::CalcTextSize(yt).x - fs * 0.2f, o.y), lc, yt);
    dl->AddText(ImVec2(o.x - ImGui::CalcTextSize(yb).x - fs * 0.2f, o1.y - fs), lc, yb);
    std::snprintf(b, sizeof b, "%.4g", x0); dl->AddText(ImVec2(o.x, o1.y + 1), lc, b);
    std::snprintf(b, sizeof b, "%.4g", x1); dl->AddText(ImVec2(o1.x - ImGui::CalcTextSize(b).x, o1.y + 1), lc, b);
    ImGui::SetCursorScreenPos(ImVec2(c0.x, o1.y + fs + 2));
    ImGui::Dummy(ImVec2(0, 0));

    if (hovered && !dragging) {
        if (near >= 0) ImGui::SetTooltip("%.4g -> %.4g\ndrag to move (Shift: up / down only), right-click to remove", pts[near].x, pts[near].y);
        else {
            float x, y;
            toData(io.MousePos, x, y);
            ImGui::SetTooltip("%.4g -> %.4g on the curve\ndouble-click to add a point", x, curveAt(pts, x));
        }
    } else if (dragging) {
        ImGui::SetTooltip("%.4g -> %.4g", pts[drag.idx].x, pts[drag.idx].y);
    }

    // what it means, and where it is now
    std::string after;
    for (const char* k : {"scale", "offset", "clamp", "smooth"}) if (e.get(k)) after += std::string(after.empty() ? "" : ", ") + k;
    const char* across = srcName.empty() ? "the expression" : srcName.c_str();
    if (!std::isnan(liveOut)) ImGui::TextDisabled("%s%s across, now %.4g -> %.4g%s%s", across, e.get("pow") ? " (after pow)" : "", live, liveOut,
                                                after.empty() ? "" : "; then ", after.c_str());
    else ImGui::TextDisabled("%s%s across%s%s", across, e.get("pow") ? " (after pow)" : "", after.empty() ? "" : "; then ", after.c_str());

    // the points as numbers, to type exactly
    ImGui::PushID(key.c_str());
    struct PopId { ~PopId() { ImGui::PopID(); } } popId;
    if (ImGui::TreeNode("points")) {
        int remove = -1;
        for (int i = 0; i < (int)pts.size(); ++i) {
            ImGui::PushID(i);
            float xy[2] = {pts[i].x, pts[i].y};
            ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() * 1.5f);
            if (ImGui::DragFloat2("##p", xy, std::max(1e-4f, (x1 - x0 + y1 - y0) * 0.001f), 0, 0, "%.4g")) {
                float lo = i > 0 ? pts[i - 1].x : -1e30f, hi = i + 1 < (int)pts.size() ? pts[i + 1].x : 1e30f;
                pts[i] = {std::clamp(xy[0], lo, hi), xy[1]};
                writePoints(e, pts);
                s.doc.dirty = true;
            }
            if (ImGui::IsItemActivated()) s.doc.checkpoint();
            if (ImGui::IsItemDeactivatedAfterEdit()) s.edited();
            ImGui::SameLine();
            ImGui::BeginDisabled(pts.size() <= 2);
            if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight() * 1.2f, 0))) remove = i;
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        if (remove >= 0) { s.doc.checkpoint(); pts.erase(pts.begin() + remove); writePoints(e, pts); s.edited(); }
        ImGui::TreePop();
    }
}
