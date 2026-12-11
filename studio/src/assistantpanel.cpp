// The Assistant window: ask for a change in words; a language model (through OpenRouter) measures
// the patch, changes it and measures again, saying what it did. Each change is one undo step.
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <cstring>
#include <mutex>
#include <thread>

#include "assistant.h"
#include "listen.h"
#include "imgui.h"
#include "patch.h"
#include "studio.h"

namespace {

assistant::Agent& agent() {
    static assistant::Agent a;
    return a;
}

bool settingsLoaded = false;
std::string saveMsg;

// the model list, fetched in the background
std::mutex modelsMu;
std::vector<assistant::ModelInfo> models;
std::string modelsErr;
bool modelsBusy = false;

void fetchModels() {
    if (modelsBusy) return;
    modelsBusy = true;
    std::thread([] {
        std::vector<assistant::ModelInfo> m;
        std::string err;
        bool ok = assistant::listModels(&m, &err);
        std::lock_guard<std::mutex> g(modelsMu);
        if (ok) { models = std::move(m); modelsErr.clear(); } else modelsErr = err;
        modelsBusy = false;
    }).detach();
}

// the tools that need the open document (on the UI thread)
std::string uiTool(Studio& s, const std::string& name, const assistant::Value& args, std::string* baseDir) {
    if (baseDir) *baseDir = s.doc.dir();
    if (name == "get_patch") return s.doc.text();
    if (name == "get_reference") {
        auto ref = s.audio.reference();
        if (!ref || ref->l.empty()) return "No reference recording is loaded (the user can load one in the Reference window).";
        const double len = ref->seconds();
        double from = std::clamp(args.get("from") && args.get("from")->isNum() ? args.get("from")->num : 0.0, 0.0, std::max(0.0, len - 0.5));
        double to = std::clamp(args.get("to") && args.get("to")->isNum() ? args.get("to")->num : from + 10, from + 0.5, std::min(len, from + 15));
        std::vector<float> x;
        for (size_t i = (size_t)(from * 48000); i < (size_t)(to * 48000) && i < ref->l.size(); ++i) x.push_back(0.5f * (ref->l[i] + ref->r[i]));
        float g = 0;
        std::string wav = listen::wav16k(x, &g);
        char cap[512];
        std::snprintf(cap, sizeof cap, "the reference recording %s from %.1f to %.1f s (of %.1f s; mono, 16 kHz; raised %.1f dB so its peak "
                      "is at -1 dBFS)", std::filesystem::path(ref->path).filename().string().c_str(), from, to, len, g);
        return std::string("WAV|") + cap + "|" + wav;
    }
    if (name == "set_patch") {
        const assistant::Value* p = args.get("patch");
        if (!p || !p->isStr()) return "no 'patch' text given";
        Document d;
        std::string err;
        if (!d.loadText(p->str, &err)) return "it isn't valid JSON: " + err;
        if (!sc::compilePatch(p->str, 48000, s.doc.dir(), &err)) return "it doesn't compile: " + err;
        // nodes it kept keep their places in the graph
        Value* oldNodes = jget(s.doc.root, "nodes");
        if (Value* nodes = jget(d.root, "nodes"); nodes && nodes->isArr() && oldNodes && oldNodes->isArr())
            for (auto& n : nodes->arr) {
                const Value* id = n.get("id");
                if (!id || !id->isStr() || n.get("ui")) continue;
                for (auto& o : oldNodes->arr)
                    if (const Value* oid = o.get("id"); oid && oid->isStr() && oid->str == id->str)
                        if (const Value* ui = o.get("ui")) jset(n, "ui", *ui);
            }
        s.doc.checkpoint();
        s.doc.root = d.root;
        s.edited();
        s.say("the assistant changed the patch (Ctrl+Z undoes it)");
        return "";
    }
    return "no such tool";
}

}  // namespace

void assistantPump(Studio& s) {
    assistant::Agent& a = agent();
    if (!a.uiTool) a.uiTool = [&s](const std::string& n, const assistant::Value& args, std::string* dir) { return uiTool(s, n, args, dir); };
    a.pump();
}

void drawAssistant(Studio& s) {
    assistant::Agent& a = agent();
    assistant::Settings& st = a.settings;
    if (!settingsLoaded) { assistant::loadSettings(&st); settingsLoaded = true; }
    const float fs = ImGui::GetFontSize();

    // ---- settings
    ImGui::SetNextItemOpen(st.key.empty() || st.model.empty(), ImGuiCond_Appearing);
    if (ImGui::CollapsingHeader("settings")) {
        static char key[256] = "";
        static bool keyInit = false;
        if (!keyInit) { std::snprintf(key, sizeof key, "%s", st.key.c_str()); keyInit = true; }
        ImGui::SetNextItemWidth(-fs * 6);
        if (ImGui::InputText("API key", key, sizeof key, ImGuiInputTextFlags_Password)) st.key = key;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("your OpenRouter key (openrouter.ai/keys); or set OPENROUTER_API_KEY");

        static char model[160] = "";
        static bool modelInit = false;
        if (!modelInit) { std::snprintf(model, sizeof model, "%s", st.model.c_str()); modelInit = true; }
        ImGui::SetNextItemWidth(-fs * 6);
        if (ImGui::InputText("model", model, sizeof model)) st.model = model;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("an OpenRouter model id that can call tools, e.g. a Claude, GPT or Gemini model");
        {
            std::lock_guard<std::mutex> g(modelsMu);
            static bool openWhenFetched = false;
            if (ImGui::SmallButton(modelsBusy ? "fetching the list..." : "choose from the list")) {
                if (models.empty()) { fetchModels(); openWhenFetched = true; }
                else ImGui::OpenPopup("models");
            }
            if (openWhenFetched && !modelsBusy && !models.empty()) { ImGui::OpenPopup("models"); openWhenFetched = false; }
            if (!modelsErr.empty()) { openWhenFetched = false; ImGui::SameLine(); ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", modelsErr.c_str()); }
            if (ImGui::BeginPopup("models")) {
                static char filter[64] = "";
                ImGui::SetNextItemWidth(fs * 16);
                if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
                ImGui::InputTextWithHint("##filter", "filter (claude, gpt, gemini...)", filter, sizeof filter);
                ImGui::BeginChild("list", ImVec2(fs * 34, fs * 22));
                for (auto& m : models) {
                    std::string low = m.id + " " + m.name, f = filter;
                    std::transform(low.begin(), low.end(), low.begin(), ::tolower);
                    std::transform(f.begin(), f.end(), f.begin(), ::tolower);
                    if (!f.empty() && low.find(f) == std::string::npos) continue;
                    char lbl[256];
                    std::snprintf(lbl, sizeof lbl, "%s   ($%.2g / $%.2g per M tokens)%s", m.id.c_str(), m.promptPerM, m.completionPerM,
                                  m.images && m.audio ? "  sees, hears" : m.images ? "  sees pictures" : m.audio ? "  hears" : "");
                    if (ImGui::Selectable(lbl, m.id == st.model)) {
                        st.model = m.id;
                        st.vision = m.images;
                        st.audio = m.audio;
                        std::snprintf(model, sizeof model, "%s", m.id.c_str());
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::EndChild();
                ImGui::EndPopup();
            }
        }
        ImGui::Checkbox("it can see pictures", &st.vision);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("set when you choose a model from the list: it gets the look tool (a spectrogram picture).\n"
                              "Turn it off to save cost (a picture is ~1-2k tokens each time it's sent)");
        ImGui::SameLine();
        ImGui::Checkbox("it can hear audio", &st.audio);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("set when you choose a model from the list: it gets the listen tool (clips of the patch or the\n"
                              "reference, mono 16 kHz, up to 15 s; ~30 tokens a second of audio on Gemini)");
        ImGui::TextDisabled("your standing rules (added to its instructions):");
        static char rules[4096] = "";
        static bool rulesInit = false;
        if (!rulesInit) { std::snprintf(rules, sizeof rules, "%s", st.rules.c_str()); rulesInit = true; }
        if (ImGui::InputTextMultiline("##rules", rules, sizeof rules, ImVec2(-1, fs * 7))) st.rules = rules;
        {
            static const char* LV[] = {"low", "medium", "high", "the model's own"};
            int cur = st.thinking == "low" ? 0 : st.thinking == "medium" ? 1 : st.thinking == "high" ? 2 : 3;
            ImGui::SetNextItemWidth(fs * 8);
            if (ImGui::Combo("thinking", &cur, LV, 4)) st.thinking = cur == 3 ? "" : LV[cur];
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("how long a reasoning model thinks before each step (OpenRouter passes it on; some models ignore it).\n"
                                  "low: quick steps, guided by measuring (recommended); high: slow, for hard puzzles");
            ImGui::SameLine();
        }
        ImGui::SetNextItemWidth(fs * 8);
        ImGui::SliderInt("steps at most", &st.maxSteps, 5, 100);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("model calls per request: a cap on time and cost");
        if (ImGui::Button("save settings")) {
            std::string err;
            saveMsg = assistant::saveSettings(st, &err) ? "saved to " + assistant::settingsPath() + " (readable only by you)" : err;
        }
        if (!saveMsg.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", saveMsg.c_str()); }
        ImGui::Separator();
    }

    // ---- saved conversations
    {
        static std::vector<assistant::SessionInfo> sessions;
        static double listedAt = -1;
        static std::string loadErr;
        const std::string cur = a.sessionId();
        std::string label = cur.empty() ? "new conversation" : "conversation " + cur;
        for (auto& se : sessions) if (se.id == cur) label = se.title;
        ImGui::SetNextItemWidth(-fs * 5.5f);
        if (ImGui::BeginCombo("##sessions", label.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::IsWindowAppearing() || ImGui::GetTime() - listedAt > 5) { sessions = assistant::listSessions(); listedAt = ImGui::GetTime(); }
            if (ImGui::Selectable("+ new conversation", cur.empty()) && !a.busy()) a.clear();
            std::string del;
            for (auto& se : sessions) {
                char when[32];
                std::time_t t = (std::time_t)se.updated;
                std::strftime(when, sizeof when, "%b %d %H:%M", std::localtime(&t));
                const std::string patch = std::filesystem::path(se.patch).filename().string();
                char lbl[400];
                std::snprintf(lbl, sizeof lbl, "%s##%s", se.title.c_str(), se.id.c_str());
                ImGui::PushID(se.id.c_str());
                if (ImGui::Selectable(lbl, se.id == cur, ImGuiSelectableFlags_AllowOverlap, ImVec2(ImGui::GetContentRegionAvail().x - fs * 1.6f, 0)) &&
                    !a.busy()) {
                    loadErr.clear();
                    if (!a.load(se.id, &loadErr)) loadErr = "couldn't open it: " + loadErr;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s\n%s, %s%s", se.title.c_str(), when, patch.empty() ? "an unsaved patch" : patch.c_str(),
                                      se.cost > 0 ? ("\n$" + std::to_string(se.cost).substr(0, 5)).c_str() : "");
                ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - fs * 1.4f);
                if (ImGui::SmallButton("x")) del = se.id;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("delete this conversation");
                ImGui::PopID();
            }
            if (!del.empty()) { assistant::deleteSession(del); sessions = assistant::listSessions(); if (del == cur && !a.busy()) a.clear(); }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("saved conversations: pick one to read it or carry on (it's saved as it goes)");
        // a conversation about another patch: say so
        const std::string sp = a.sessionPatch();
        if (!cur.empty() && !sp.empty() && sp != s.doc.path)
            ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "this conversation was about %s; the open patch is %s",
                               std::filesystem::path(sp).filename().string().c_str(),
                               s.doc.path.empty() ? "unsaved" : std::filesystem::path(s.doc.path).filename().string().c_str());
        if (!loadErr.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", loadErr.c_str());
    }

    // ---- the conversation
    const float inputH = fs * 4.5f;
    ImGui::BeginChild("conversation", ImVec2(0, -inputH - ImGui::GetFrameHeightWithSpacing() * 1.4f), ImGuiChildFlags_Borders);
    auto entries = a.entries();
    static size_t seen = 0;
    if (entries.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("Ask for a change in words, about the patch that's open. It can't hear: it measures the sound at "
                            "set revs and load, changes the patch, and measures again, saying what it did and what to listen "
                            "for. Each change is one undo step (Ctrl+Z).");
        ImGui::Spacing();
        ImGui::TextDisabled("For example: \"the sound pulses slowly near the redline, find out why and fix it\", \"make the "
                            "cruise less whiny\", \"add an intake roar that only comes in when I push hard\".");
        ImGui::PopTextWrapPos();
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& e = entries[i];
        ImGui::PushID((int)i);
        ImGui::PushTextWrapPos(0);
        switch (e.kind) {
            case assistant::Entry::USER:
                if (i) ImGui::Separator();
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1, 1), "you:");
                ImGui::TextUnformatted(e.text.c_str());
                break;
            case assistant::Entry::TEXT:
                ImGui::TextUnformatted(e.text.c_str());
                break;
            case assistant::Entry::TOOL:
                if (ImGui::TreeNodeEx("##t", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", e.text.c_str())) {
                    ImGui::TextDisabled("%s", e.detail.c_str());
                    ImGui::TreePop();
                }
                break;
            case assistant::Entry::ERROR:
                ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", e.text.c_str());
                break;
            case assistant::Entry::INFO:
                ImGui::TextDisabled("%s", e.text.c_str());
                break;
        }
        ImGui::PopTextWrapPos();
        ImGui::PopID();
    }
    if (a.busy()) {
        std::string st = a.status();
        ImGui::TextDisabled("%s%s", st.empty() ? "working" : st.c_str(), &"..."[2 - (int)(ImGui::GetTime() * 2) % 3]);
    }
    if (entries.size() != seen) { ImGui::SetScrollHereY(1.f); seen = entries.size(); }
    ImGui::EndChild();

    // ---- the request
    static char req[4096] = "";
    ImGui::BeginDisabled(a.busy());
    ImGui::InputTextMultiline("##req", req, sizeof req, ImVec2(-1, inputH));
    bool send = ImGui::IsItemFocused() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter);
    send |= ImGui::Button("send (Ctrl+Enter)");
    ImGui::EndDisabled();
    if (send && req[0] && !a.busy()) { a.patchPath = s.doc.path; a.send(req); req[0] = 0; }
    ImGui::SameLine();
    ImGui::BeginDisabled(!a.busy());
    if (ImGui::Button("stop")) a.stop();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(a.busy() || entries.empty());
    if (ImGui::Button("new conversation")) { a.clear(); seen = 0; }
    ImGui::EndDisabled();
    if (a.changes() > 0) { ImGui::SameLine(); ImGui::TextDisabled("%d change%s: Ctrl+Z steps back", a.changes(), a.changes() == 1 ? "" : "s"); }
    if (a.cost() > 0) {
        ImGui::SameLine();
        if (a.promptTokens() > 0)
            ImGui::TextDisabled("$%.3f so far (%.0f%% of the input from the cache)", a.cost(), 100.0 * a.cachedTokens() / a.promptTokens());
        else
            ImGui::TextDisabled("$%.3f so far", a.cost());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("as OpenRouter reports it. Cached input costs a tenth (Claude) or less: the instructions and the\n"
                              "conversation so far are cached between steps (kept ~5 minutes after the last use)");
    }
}
