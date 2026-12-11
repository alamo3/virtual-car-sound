// The Learn window: a guided course for beginners (lessons.h has the content). The list of lessons;
// then a lesson a step at a time: why, what to do, what to listen for, a tick when it's done (the
// patch is read, so doing it any way counts), "show me" to have it done. Each lesson loads its own
// small patch, asking first if yours has unsaved changes.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "lessons.h"
#include "studio.h"

using namespace learn;

namespace {

const ImVec4 ACCENT(0.55f, 0.85f, 1, 1), DONE(0.45f, 0.85f, 0.5f, 1), TASK(1, 0.82f, 0.45f, 1);

void wrapped(const std::string& text, ImVec4 col = ImVec4(0, 0, 0, 0)) {
    ImGui::PushTextWrapPos(0);
    size_t a = 0;
    while (a <= text.size()) {
        size_t b = text.find("\n\n", a);
        std::string para = text.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (col.w > 0) ImGui::TextColored(col, "%s", para.c_str()); else ImGui::TextUnformatted(para.c_str());
        if (b == std::string::npos) break;
        ImGui::Spacing();
        a = b + 2;
    }
    ImGui::PopTextWrapPos();
}

void openStep(Studio& s) {
    const Lesson& l = lessons()[s.learnLesson];
    if (s.learnStep < 0 || s.learnStep >= (int)l.steps.size()) return;
    const Step& st = l.steps[s.learnStep];
    if (!st.select.empty()) {
        if (s.doc.node(st.select)) s.sel = {Selection::NODE, st.select};
        else if (s.doc.control(st.select)) s.sel = {Selection::CONTROL, st.select};
        ImGui::SetWindowFocus("Graph");
        ImGui::SetWindowFocus("Learn");
    }
}

void start(Studio& s, int i) {
    s.newPatchText(lessons()[i].patch);
    s.learnLesson = i;
    s.learnStep = 0;
    s.say("lesson " + std::to_string(i + 1) + ": its own patch, unsaved (yours is untouched on disk)");
    openStep(s);
}

// the five waves: each drawn, its harmonics beside it; click one to hear it on the lesson's tone
void waveExplorer(Studio& s) {
    struct W { const char* shape; const char* name; const char* words; };
    static const W WAVES[] = {
        {"sine", "sine", "pure, round, a hum"},
        {"triangle", "triangle", "soft, mellow"},
        {"square", "square", "hollow, woody"},
        {"saw", "saw", "bright, full, brassy"},
        {"pulse", "pulse", "thin, nasal"},
    };
    Value* tone = s.doc.node("tone");
    const std::string cur = tone ? str(s.doc, "tone", "shape") : "";
    const float pw = tone ? num(s.doc, "tone", "pw", 0.5f) : 0.5f;
    const float fs = ImGui::GetFontSize(), W0 = ImGui::GetContentRegionAvail().x, rowH = fs * 3.2f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (auto& w : WAVES) {
        ImGui::PushID(w.shape);
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const bool on = cur == w.shape || (cur.empty() && std::string(w.shape) == "sine");
        if (ImGui::InvisibleButton("##w", ImVec2(W0, rowH)) && tone) {
            s.doc.checkpoint();
            jset(*tone, "shape", jstr(w.shape));
            s.edited();
        }
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(o, ImVec2(o.x + W0, o.y + rowH), on ? IM_COL32(40, 70, 105, 255) : hov ? IM_COL32(38, 42, 50, 255) : IM_COL32(26, 28, 33, 255), 4.f);
        dl->AddText(ImVec2(o.x + fs * 0.4f, o.y + fs * 0.3f), IM_COL32(235, 235, 240, 255), w.name);
        dl->AddText(ImVec2(o.x + fs * 0.4f, o.y + fs * 1.6f), IM_COL32(150, 155, 165, 255), w.words);
        // two cycles of it
        const float gx = o.x + fs * 9, gw = (W0 - fs * 9.5f) * 0.45f, gy = o.y + rowH * 0.5f, ga = rowH * 0.36f;
        std::vector<ImVec2> pts;
        const std::string sh = w.shape;
        const float width = sh == "pulse" ? (cur == "pulse" ? pw : 0.2f) : 0.5f;
        for (int i = 0; i <= 120; ++i) {
            const float ph = std::fmod(2.f * i / 120, 1.f);
            float y = sh == "sine" ? std::sin(2 * 3.14159265f * ph) : sh == "triangle" ? 1 - 4 * std::fabs(ph - 0.5f)
                    : sh == "saw" ? 1 - 2 * ph : (ph < width ? 1.f : -1.f);
            pts.push_back(ImVec2(gx + gw * i / 120, gy - y * ga));
        }
        dl->AddPolyline(pts.data(), (int)pts.size(), IM_COL32(110, 190, 255, 255), 0, 1.6f);
        // its first 12 harmonics, as bars (level: 1/n saw; odd 1/n square; odd 1/n^2 triangle; sinc for a pulse)
        const float hx = gx + gw + fs * 0.8f, hw = W0 - (hx - o.x) - fs * 0.4f, bw = hw / 12;
        for (int n = 1; n <= 12; ++n) {
            float a = 0;
            if (sh == "sine") a = n == 1;
            else if (sh == "saw") a = 1.f / n;
            else if (sh == "square") a = n % 2 ? 1.f / n : 0;
            else if (sh == "triangle") a = n % 2 ? 1.f / (n * n) : 0;
            else a = std::fabs(std::sin(3.14159265f * n * width)) / (n * std::max(0.05f, std::sin(3.14159265f * width)));
            const float h = std::min(1.f, a) * (rowH - fs * 0.6f);
            dl->AddRectFilled(ImVec2(hx + (n - 1) * bw + 1, o.y + rowH - fs * 0.3f - h), ImVec2(hx + n * bw - 1, o.y + rowH - fs * 0.3f), IM_COL32(120, 230, 140, 200));
        }
        if (hov) ImGui::SetTooltip("%s\nleft: two cycles of the wave; right: its harmonics (1 = the pitch, 2 = twice it...)\nclick to hear it", w.name);
        ImGui::PopID();
    }
    if (!tone) ImGui::TextDisabled("(this patch has no block called tone to play them on)");
}

// would starting a lesson lose work? (a lesson's own patch is scratch: never asks)
bool unsaved(Studio& s) { return s.doc.dirty && !(s.doc.path.empty() && s.doc.name().rfind("Lesson ", 0) == 0); }

void lessonList(Studio& s) {
    ImGui::TextColored(ACCENT, "Learn sound design");
    wrapped("A guided course, from what a waveform is to building an engine and working from references. Each lesson starts "
            "from its own small patch, so your work isn't changed (you're asked to save first if it has unsaved changes). Each "
            "step says what to do and why; it ticks itself off when the patch shows you've done it, and \"show me\" does it for "
            "you. Have the Car window handy: most steps want you to drive and listen.");
    ImGui::Spacing();
    const auto& L = lessons();
    for (int i = 0; i < (int)L.size(); ++i) {
        ImGui::PushID(i);
        ImGui::Separator();
        if (ImGui::Button(s.learnDone.count(i) ? "again" : "start", ImVec2(ImGui::GetFontSize() * 4, 0))) {
            if (unsaved(s)) s.learnPending = i; else start(s, i);
        }
        ImGui::SameLine();
        if (s.learnDone.count(i)) ImGui::TextColored(DONE, "%s", L[i].title.c_str()); else ImGui::TextUnformatted(L[i].title.c_str());
        ImGui::Indent(ImGui::GetFontSize() * 4.6f);
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", L[i].goal.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Unindent(ImGui::GetFontSize() * 4.6f);
        ImGui::PopID();
    }
}

}  // namespace

// for screenshots: lesson n (1-based), step k
void learnOpen(Studio& s, int lesson, int step) {
    if (lesson < 1 || lesson > (int)lessons().size()) return;
    start(s, lesson - 1);
    s.learnStep = std::max(0, step - 1);
    openStep(s);
}

void drawLearn(Studio& s) {
    const auto& L = lessons();
    // replacing unsaved work: ask
    if (s.learnPending >= 0) ImGui::OpenPopup("Leave unsaved changes?");
    if (ImGui::BeginPopupModal("Leave unsaved changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("The patch open now has unsaved changes. The lesson opens its own patch in its place.");
        if (ImGui::Button("Save it first")) { s.save(); if (!s.doc.dirty) { start(s, s.learnPending); s.learnPending = -1; ImGui::CloseCurrentPopup(); } }
        ImGui::SameLine();
        if (ImGui::Button("Discard and start")) { start(s, s.learnPending); s.learnPending = -1; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { s.learnPending = -1; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (s.learnLesson < 0 || s.learnLesson >= (int)L.size()) { lessonList(s); return; }

    const Lesson& l = L[s.learnLesson];
    const int n = (int)l.steps.size();
    s.learnStep = std::clamp(s.learnStep, 0, n - 1);
    const Step& st = l.steps[s.learnStep];

    if (ImGui::SmallButton("< all lessons")) { s.learnLesson = -1; return; }
    ImGui::SameLine();
    if (ImGui::SmallButton("restart this lesson")) { start(s, s.learnLesson); }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("its starting patch again (your changes to it go)");
    ImGui::TextColored(ACCENT, "%s", l.title.c_str());
    char prog[32];
    std::snprintf(prog, sizeof prog, "step %d of %d", s.learnStep + 1, n);
    ImGui::ProgressBar((float)(s.learnStep + 1) / n, ImVec2(-1, ImGui::GetFontSize() * 0.9f), prog);
    ImGui::Spacing();

    ImGui::SeparatorText(st.title.c_str());
    wrapped(st.text);
    if (st.widget == "waves") { ImGui::Spacing(); waveExplorer(s); }

    const bool checked = st.done != nullptr;
    const bool done = checked && st.done(s.doc);
    if (!st.task.empty()) {
        ImGui::Spacing();
        ImGui::Separator();
        if (checked) ImGui::TextColored(done ? DONE : TASK, done ? "[done]" : "[to do]");
        else ImGui::TextColored(TASK, "[try it]");
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(done ? DONE : TASK, "%s", st.task.c_str());
        ImGui::PopTextWrapPos();
    }
    if (!st.listen.empty()) {
        ImGui::TextDisabled("listen for:");
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(st.listen.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::BeginDisabled(s.learnStep == 0);
    if (ImGui::Button("< back")) { --s.learnStep; openStep(s); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!st.show || done);
    if (ImGui::Button("show me")) {
        s.doc.checkpoint();
        st.show(s.doc);
        s.edited();
        s.say("done for you: look at what changed, and listen (Ctrl+Z undoes it)");
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", !st.show ? "nothing to do here but listen" : done ? "already done" : "do this step for me (then look at what changed)");
    ImGui::SameLine();
    const bool last = s.learnStep == n - 1;
    if (done) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(50, 120, 70, 255));
    if (ImGui::Button(last ? "finish" : "next >")) {
        if (last) { s.learnDone.insert(s.learnLesson); s.learnLesson = s.learnLesson + 1 < (int)L.size() ? s.learnLesson + 1 : -1; s.learnStep = 0;
                    if (s.learnLesson >= 0) start(s, s.learnLesson); }
        else { ++s.learnStep; openStep(s); }
    }
    if (done) ImGui::PopStyleColor();
    if (checked && !done && ImGui::IsItemHovered()) ImGui::SetTooltip("you can go on without doing it, too");
}
