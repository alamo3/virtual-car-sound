// The sound design studio.
//
//   sound_studio [patch.json] [--no-audio] [--mode drive|standard|test|rev|hold]
//                [--screenshot out.png [--frames N]] [--size WxH]
//                [--solo node] [--mute node] [--bypass node] [--plot path|node.field*] [--tap node] [--reference rec.wav [--listen-ref]] [--show window] [--curve node.field]
//
// Opens a patch (soundcore/patches/inline5.json if none is given) and plays it through the car's
// own engine as you edit it.
#define GL_SILENCE_DEPRECATION
#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "imgui_internal.h"
#include "imgui_stdlib.h"
#include "imnodes.h"
#include "studio.h"

bool writePng(const std::string& path, const uint8_t* rgba, int w, int h);

namespace fs = std::filesystem;

namespace {

const char* NEW_PATCH = R"({
  "name": "New patch",
  "idle": 900, "redline": 7000,
  "nodes": [
    {"id": "tone", "type": "osc", "shape": "saw", "freq": {"src": "rpmHz", "scale": 2}, "gain": 0.3, "ui": {"x": 40, "y": 60}},
    {"id": "lp", "type": "filter", "in": "tone", "freq": {"src": "load", "range": [500, 4000], "smooth": 0.05}, "ui": {"x": 300, "y": 60}},
    {"id": "out", "type": "output", "in": "lp", "gain": {"src": "load", "range": [0.4, 1]}, "ui": {"x": 560, "y": 60}}
  ]
}
)";

void writeWav(const std::string& path, const std::vector<float>& x, int sr) {
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto u16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    f.write("RIFF", 4); u32(36 + (uint32_t)x.size() * 2); f.write("WAVEfmt ", 8);
    u32(16); u16(1); u16(2); u32(sr); u32(sr * 4); u16(4); u16(16);
    f.write("data", 4); u32((uint32_t)x.size() * 2);
    for (float s : x) { int16_t v = (int16_t)std::lround(std::fmax(-1.f, std::fmin(1.f, s)) * 32767); f.write((const char*)&v, 2); }
}

std::string configDir() {
    const char* home = std::getenv("HOME");
    fs::path d = fs::path(home ? home : ".") / ".config" / "vcs-sound-studio";
    std::error_code ec;
    fs::create_directories(d, ec);
    return d.string();
}

double now() { return ImGui::GetTime(); }

}  // namespace

// --- the studio's actions --------------------------------------------------------------------

int Studio::uid(const std::string& id) {
    auto it = uids.find(id);
    if (it != uids.end()) return it->second;
    return uids[id] = nextUid++;
}

void Studio::say(const std::string& m, double secs) { status = m; statusUntil = now() + secs; }

void Studio::edited(bool recompile) {
    doc.dirty = true;
    if (recompile) needCompile = true;
}

void Studio::liveConstant(const std::string& key, float v) {
    doc.dirty = true;
    sc::PatchVoice* p = audio.engine.patch();
    if (!compileError.empty() || !p || !p->setConstant(key, v)) needCompile = true;
}

void Studio::compile() {
    needCompile = false;
    std::string err;
    auto v = sc::compilePatch(doc.text(), AudioHost::SR, doc.dir(), &err);
    if (!v) { compileError = err; return; }
    compileError.clear();
    for (auto& kv : knobValues) v->setKnob(kv.first, kv.second);
    std::lock_guard<std::mutex> g(audio.mu);
    audio.engine.setPatch(std::move(v));
    applyMonitors();   // solo / mute / scope carry over to the new version
    int listen = audio.car.listen.load();
    if (listen != (int)sc::Sound::PATCH) audio.engine.setSound((sc::Sound)listen);
    audio.engine.setActive(true);
}

static void freshView(Studio& s) {
    s.placed.clear();
    if (s.sel.kind == Selection::NODE && !s.doc.node(s.sel.id)) s.sel = {};
    if (s.sel.kind == Selection::CONTROL && !s.doc.control(s.sel.id)) s.sel = {};
}

void Studio::open(const std::string& path) {
    Document d;
    std::string err;
    std::error_code ec;
    fs::path full = fs::weakly_canonical(path, ec);
    if (!d.load(ec ? path : full.string(), &err)) { say(err, 8); return; }
    doc = std::move(d);
    sel = {};
    uids.clear();
    placed.clear();
    knobValues.clear();
    compile();
    say(compileError.empty() ? "opened " + path : "opened, but it doesn't compile yet");
}

void Studio::newPatch(const std::string& templatePath) {
    Document d;
    std::string text = NEW_PATCH;
    if (!templatePath.empty()) {
        std::ifstream f(templatePath);
        std::stringstream ss;
        ss << f.rdbuf();
        std::string err;
        if (!f || !d.loadText(ss.str(), &err)) { say("can't read the template " + templatePath + (err.empty() ? "" : ": " + err)); return; }
        text.clear();
    }
    if (!text.empty()) d.loadText(text, nullptr);
    doc = std::move(d);
    sel = {};
    uids.clear();
    placed.clear();
    knobValues.clear();
    compile();
    if (!templatePath.empty()) say("a new patch from the " + fs::path(templatePath).stem().string() + " template: Save as to keep it");
}

void Studio::newPatchText(const std::string& text) {
    Document d;
    std::string err;
    if (!d.loadText(text, &err)) { say("can't read it: " + err); return; }
    doc = std::move(d);
    sel = {};
    uids.clear();
    placed.clear();
    knobValues.clear();
    exprOpen.clear();
    resetView = true;
    compile();
}

void Studio::save() {
    if (doc.path.empty()) { askSaveAs = true; return; }
    if (doc.inlineComments > 0 && !confirmDropComments) { askDropComments = true; return; }
    std::string err;
    if (doc.save(&err)) say("saved " + doc.path); else say(err, 8);
}

void Studio::saveAs(const std::string& p) {
    fs::path path = p;
    if (path.extension() != ".json") path += ".json";
    if (path.is_relative()) path = fs::path(STUDIO_PATCH_DIR) / path;
    doc.path = path.string();
    save();
}

void Studio::undo() { if (doc.undo()) { freshView(*this); needCompile = true; } }
void Studio::redo() { if (doc.redo()) { freshView(*this); needCompile = true; } }

std::string Studio::renderDrive(std::string* err) {
    auto v = sc::compilePatch(doc.text(), AudioHost::SR, doc.dir(), err);
    if (!v) return "";
    for (auto& kv : knobValues) v->setKnob(kv.first, kv.second);
    sc::Engine e(AudioHost::SR, STUDIO_EFFECTS_DIR);
    e.setPatch(std::move(v));
    e.skipChime();
    sc::DriveSim sim;
    const int frames = 256;
    const float dt = (float)frames / AudioHost::SR;
    std::vector<float> l(frames), r(frames), out;
    out.reserve((size_t)AudioHost::SR * 53 * 2);
    for (float t = 0; t < 52; t += dt) {
        e.render(sim.step(t, dt), l.data(), r.data(), frames);
        for (int i = 0; i < frames; ++i) { out.push_back(l[i]); out.push_back(r[i]); }
    }
    std::error_code ec;
    fs::create_directories(STUDIO_RENDER_DIR, ec);
    std::string stem = doc.path.empty() ? "untitled" : fs::path(doc.path).stem().string();
    std::string path = (fs::path(STUDIO_RENDER_DIR) / (stem + ".wav")).string();
    writeWav(path, out, AudioHost::SR);
    return path;
}

// --- the window ------------------------------------------------------------------------------

static void layout(ImGuiID dock, ImVec2 size) {
    ImGui::DockBuilderRemoveNode(dock);
    ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dock, size);
    ImGuiID center = dock, left, right, bottom, bl, bm, br;
    bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.36f, nullptr, &center);
    left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.22f, nullptr, &center);
    right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.30f, nullptr, &center);
    bl = ImGui::DockBuilderSplitNode(bottom, ImGuiDir_Left, 0.34f, nullptr, &br);
    bm = ImGui::DockBuilderSplitNode(br, ImGuiDir_Left, 0.40f, nullptr, &br);
    ImGui::DockBuilderDockWindow("Graph", center);
    ImGui::DockBuilderDockWindow("Inspector", right);
    ImGui::DockBuilderDockWindow("Character", right);
    ImGui::DockBuilderDockWindow("Learn", right);
    ImGui::DockBuilderDockWindow("Assistant", right);
    ImGui::DockBuilderDockWindow("Patch", left);
    ImGui::DockBuilderDockWindow("Controls", left);
    ImGui::DockBuilderDockWindow("Knobs", left);
    ImGui::DockBuilderDockWindow("Blocks", left);
    ImGui::DockBuilderDockWindow("Car", bl);
    ImGui::DockBuilderDockWindow("Reference", bl);
    ImGui::DockBuilderDockWindow("Meters", bm);
    ImGui::DockBuilderDockWindow("Plot", bm);
    ImGui::DockBuilderDockWindow("Scope", br);
    ImGui::DockBuilderFinish(dock);
}

int main(int argc, char** argv) {
    std::string patch, shot, modeArg, select, soloArg, tapArg, refArg;
    std::vector<std::string> muteArgs, bypassArgs, plotArgs;
    bool listenRef = false;
    std::string learnArg, showArg;
    std::vector<std::string> curveArgs;
    int frameNo = 0;
    bool device = true;
    int shotFrames = 90, winW = 1680, winH = 1020;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--no-audio") device = false;
        else if (a == "--screenshot" && i + 1 < argc) shot = argv[++i];
        else if (a == "--frames" && i + 1 < argc) shotFrames = std::atoi(argv[++i]);
        else if (a == "--mode" && i + 1 < argc) modeArg = argv[++i];
        else if (a == "--select" && i + 1 < argc) select = argv[++i];   // a node, for screenshots
        else if (a == "--solo" && i + 1 < argc) soloArg = argv[++i];
        else if (a == "--mute" && i + 1 < argc) muteArgs.push_back(argv[++i]);
        else if (a == "--bypass" && i + 1 < argc) bypassArgs.push_back(argv[++i]);
        else if (a == "--plot" && i + 1 < argc) plotArgs.push_back(argv[++i]);   // a trace path, or "node.field*": every part
        else if (a == "--tap" && i + 1 < argc) tapArg = argv[++i];
        else if (a == "--reference" && i + 1 < argc) refArg = argv[++i];
        else if (a == "--listen-ref") listenRef = true;
        else if (a == "--show" && i + 1 < argc) showArg = argv[++i];
        else if (a == "--learn" && i + 1 < argc) learnArg = argv[++i];   // lesson[.step], for screenshots
        else if (a == "--curve" && i + 1 < argc) curveArgs.push_back(argv[++i]);   // node.field: its expression editor open   // a window's tab to the front (screenshots)
        else if (a == "--size" && i + 1 < argc) std::sscanf(argv[++i], "%dx%d", &winW, &winH);
        else if (a[0] != '-') patch = a;
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
    }

    if (!glfwInit()) { std::fprintf(stderr, "can't start GLFW (no display?)\n"); return 1; }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* win = glfwCreateWindow(winW, winH, "Sound Studio", nullptr, nullptr);
    if (!win) { std::fprintf(stderr, "can't open a window\n"); return 1; }
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImNodes::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    static std::string ini = configDir() + "/imgui.ini";
    bool firstRun = !shot.empty() || !fs::exists(ini);
    if (!firstRun) {   // a layout saved before the Reference window existed: lay it out afresh, once
        std::ifstream f(ini);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.find("[Window][Reference]") == std::string::npos || text.find("[Window][Blocks]") == std::string::npos) firstRun = true;
    }
    io.IniFilename = shot.empty() ? ini.c_str() : nullptr;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 4;
    style.FrameRounding = 3;
    style.TabRounding = 3;
    float xs = 1, ys = 1;
    glfwGetWindowContentScale(win, &xs, &ys);
    if (xs > 1.01f) style.ScaleAllSizes(xs);
    style.FontScaleDpi = xs;
    io.ConfigDpiScaleFonts = true;
    for (const char* f : {"/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"})
        if (fs::exists(f)) { io.Fonts->AddFontFromFileTTF(f, 16.f); break; }
    ImNodes::StyleColorsDark();
    ImNodes::GetIO().LinkDetachWithModifierClick.Modifier = &ImGui::GetIO().KeyCtrl;
    ImNodes::GetStyle().Flags |= ImNodesStyleFlags_GridSnapping;
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init("#version 330");

    Studio s;
    std::string err;
    if (!s.audio.start(device, &err)) {
        std::fprintf(stderr, "%s: carrying on without sound\n", err.c_str());
        s.audio.start(false, nullptr);
    }
    if (modeArg == "standard") s.audio.car.mode = (int)CarMode::STANDARD;
    else if (modeArg == "test") { s.audio.car.testRepeat = true; s.audio.car.testStart = true; }
    else if (modeArg == "rev") s.audio.car.mode = (int)CarMode::REV;
    else if (modeArg == "hold") s.audio.car.mode = (int)CarMode::HOLD;
    if (patch.empty()) patch = std::string(STUDIO_PATCH_DIR) + "/inline5.json";
    if (fs::exists(patch)) s.open(patch); else s.newPatch();
    if (!select.empty()) s.sel = {s.doc.node(select) ? Selection::NODE : Selection::CONTROL, select};
    if (!soloArg.empty()) s.setSolo(soloArg);
    for (auto& c : curveArgs) s.exprOpen.insert("node:" + c);
    for (auto& m : muteArgs) s.toggleMute(m);
    for (auto& b : bypassArgs) s.toggleBypass(b);
    for (auto& p : plotArgs) {
        // "fire.attack*": the field and every part of it
        if (p.size() > 1 && p.back() == '*') {
            std::string f = p.substr(0, p.size() - 1);
            size_t dot = f.find('.');
            Value* n = dot == std::string::npos ? nullptr : s.doc.node(f.substr(0, dot));
            Value* v = n ? jget(*n, f.substr(dot + 1)) : nullptr;
            if (v) s.addPlots(exprPaths(*v, "node:" + f));
        } else s.togglePlot(p);
    }
    if (!tapArg.empty()) s.setTap(tapArg);
    if (!refArg.empty() && s.loadReference(refArg) && listenRef) s.audio.refListen = true;

    double lastWatch = 0;
    bool warnedDisk = false, wantClose = false;
    int frame = 0;
    std::string saveAsName, openPath;
    while (true) {
        glfwPollEvents();
        if (glfwWindowShouldClose(win)) {
            if (!s.doc.dirty || !shot.empty()) break;
            glfwSetWindowShouldClose(win, GLFW_FALSE);
            wantClose = true;
        }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        ImGuiViewport* vp = ImGui::GetMainViewport();
        // the status line
        if (ImGui::BeginViewportSideBar("##status", vp, ImGuiDir_Down, ImGui::GetFrameHeight(), ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar)) {
            if (ImGui::BeginMenuBar()) {
                if (!s.compileError.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "doesn't compile (still playing the last good one): %s", s.compileError.c_str());
                else ImGui::TextColored(ImVec4(0.5f, 0.85f, 0.5f, 1), "playing");
                if (s.audio.refListen && s.audio.reference()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1, 0.7f, 0.35f, 1), "  |  B: the reference"); }
                if (s.audio.snapshot().testDriving) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.5f, 0.8f, 1, 1), "  |  test drive: %s", s.audio.snapshot().stage); }
                if (!s.solo.empty()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.95f, 0.8f, 0.3f, 1), "  |  solo %s", s.solo.c_str()); }
                if (!s.muted.empty()) {
                    std::string m;
                    for (auto& id : s.muted) m += (m.empty() ? "" : ", ") + id;
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.9f, 0.45f, 0.45f, 1), "  |  muted %s", m.c_str());
                }
                if (!s.bypassed.empty()) {
                    std::string m;
                    for (auto& id : s.bypassed) m += (m.empty() ? "" : ", ") + id;
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(1, 0.7f, 0.35f, 1), "  |  bypassed %s", m.c_str());
                }
                if (!s.tap.empty()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.45f, 0.75f, 1, 1), "  |  scope: %s", s.tap.c_str()); }
                if (now() < s.statusUntil) { ImGui::SameLine(); ImGui::TextDisabled("  |  %s", s.status.c_str()); }
                ImGui::EndMenuBar();
            }
        }
        ImGui::End();

        // menus and shortcuts
        bool doOpen = false, doSaveAs = false, doRender = false;
        if (ImGui::BeginMainMenuBar()) {
            if (ImGui::BeginMenu("File")) {
                if (ImGui::MenuItem("New", "Ctrl+N")) s.newPatch();
                if (ImGui::BeginMenu("New from template")) {
                    // soundcore/patches/templates: a starting point for each kind of car sound
                    std::error_code ec;
                    std::vector<std::pair<std::string, std::string>> ts;   // name, path
                    for (auto& f : fs::directory_iterator(fs::path(STUDIO_PATCH_DIR) / "templates", ec)) {
                        if (f.path().extension() != ".json") continue;
                        std::ifstream in(f.path());
                        std::string line, name = f.path().stem().string();
                        while (std::getline(in, line))
                            if (auto k = line.find("\"name\": \""); k != std::string::npos) { name = line.substr(k + 9, line.find('"', k + 9) - k - 9); break; }
                        ts.emplace_back(name, f.path().string());
                    }
                    std::sort(ts.begin(), ts.end());
                    for (auto& t : ts) if (ImGui::MenuItem(t.first.c_str())) s.newPatch(t.second);
                    if (ts.empty()) ImGui::TextDisabled("no templates in %s/templates", STUDIO_PATCH_DIR);
                    ImGui::EndMenu();
                }
                if (ImGui::MenuItem("Open...", "Ctrl+O")) doOpen = true;
                if (ImGui::BeginMenu("Open patch")) {
                    // every patch in the folder by its name, with a box to search them (name or file, any words, any case)
                    struct Item { std::string name, file, path, hay; };
                    static std::vector<Item> items;
                    static std::string find;
                    if (ImGui::IsWindowAppearing()) {
                        items.clear(); find.clear();
                        std::error_code ec;
                        for (auto& f : fs::directory_iterator(STUDIO_PATCH_DIR, ec)) {
                            if (f.path().extension() != ".json") continue;
                            Item it; it.file = f.path().filename().string(); it.path = f.path().string(); it.name = f.path().stem().string();
                            std::ifstream in(f.path());
                            std::string line;
                            for (int n = 0; n < 40 && std::getline(in, line); ++n)
                                if (auto k = line.find("\"name\": \""); k != std::string::npos) { it.name = line.substr(k + 9, line.find('"', k + 9) - k - 9); break; }
                            it.hay = it.name + " " + it.file;
                            for (auto& c : it.hay) c = (char)std::tolower((unsigned char)c);
                            items.push_back(std::move(it));
                        }
                        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
                            return std::lexicographical_compare(a.hay.begin(), a.hay.end(), b.hay.begin(), b.hay.end()); });
                        ImGui::SetKeyboardFocusHere();
                    }
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
                    const bool enter = ImGui::InputTextWithHint("##findpatch", "search", &find, ImGuiInputTextFlags_EnterReturnsTrue);
                    std::vector<std::string> words;
                    { std::istringstream ws(find); std::string w; while (ws >> w) { for (auto& c : w) c = (char)std::tolower((unsigned char)c); words.push_back(w); } }
                    int shown = 0;
                    ImGui::BeginChild("##patches", ImVec2(ImGui::GetFontSize() * 30, ImGui::GetFontSize() * 24));
                    for (auto& it : items) {
                        bool hit = true;
                        for (auto& w : words) if (it.hay.find(w) == std::string::npos) { hit = false; break; }
                        if (!hit) continue;
                        // Enter opens the first one found
                        if (ImGui::MenuItem(it.name.c_str(), it.file.c_str()) || (enter && shown == 0)) { s.open(it.path); ImGui::CloseCurrentPopup(); }
                        ++shown;
                    }
                    if (!shown) ImGui::TextDisabled(items.empty() ? "no patches in the folder" : "nothing found");
                    ImGui::EndChild();
                    ImGui::EndMenu();
                }
                if (ImGui::MenuItem("Save", "Ctrl+S")) s.save();
                if (ImGui::MenuItem("Save as...")) doSaveAs = true;
                if (ImGui::MenuItem("Reload from disk", nullptr, false, !s.doc.path.empty())) s.open(s.doc.path);
                ImGui::Separator();
                if (ImGui::MenuItem("Render the standard drive to WAV", "Ctrl+R")) doRender = true;
                ImGui::Separator();
                if (ImGui::MenuItem("Quit", "Ctrl+Q")) glfwSetWindowShouldClose(win, GLFW_TRUE);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Edit")) {
                if (ImGui::MenuItem("Undo", "Ctrl+Z")) s.undo();
                if (ImGui::MenuItem("Redo", "Ctrl+Shift+Z")) s.redo();
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("View")) {
                if (ImGui::MenuItem("Reset layout")) firstRun = true;
                ImGui::MenuItem("ImGui demo", nullptr, &s.showDemo);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Help")) {
                if (ImGui::MenuItem("Learn sound design (a guided course)")) { s.learnLesson = -1; ImGui::SetWindowFocus("Learn"); }
                ImGui::EndMenu();
            }
            ImGui::TextDisabled("   %s%s", s.doc.name().c_str(), s.doc.dirty ? "  (unsaved)" : "");
            ImGui::EndMainMenuBar();
        }
        const bool typing = io.WantTextInput;
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) s.save();
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_O)) doOpen = true;
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_N)) s.newPatch();
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_R)) doRender = true;
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Q)) glfwSetWindowShouldClose(win, GLFW_TRUE);
        if (!typing && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) s.undo();
        if (!typing && ImGui::IsKeyPressed(ImGuiKey_B, false) && !io.KeyCtrl && !io.KeyAlt) s.flipAB();
        if (!typing && ImGui::IsKeyPressed(ImGuiKey_T, false) && !io.KeyCtrl && !io.KeyAlt) {
            if (s.audio.snapshot().testDriving) s.audio.car.testStop = true; else s.audio.car.testStart = true;
        }
        if (!typing && (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z) || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y))) s.redo();
        if (s.askSaveAs) { doSaveAs = true; s.askSaveAs = false; }

        ImGuiID dock = ImGui::DockSpaceOverViewport(0, vp);
        if (firstRun) { layout(dock, vp->WorkSize); firstRun = false; }
        if (!learnArg.empty() && frameNo == 1) { int l = 0, st = 1; std::sscanf(learnArg.c_str(), "%d.%d", &l, &st); learnOpen(s, l, st); }
        if (!showArg.empty() && ++frameNo == 3) ImGui::SetWindowFocus(showArg.c_str());

        if (ImGui::Begin("Graph")) drawGraph(s);
        ImGui::End();
        if (ImGui::Begin("Inspector")) drawInspector(s);
        ImGui::End();
        if (ImGui::Begin("Patch")) drawPatchPanel(s);
        ImGui::End();
        if (ImGui::Begin("Controls")) drawControls(s);
        ImGui::End();
        if (ImGui::Begin("Knobs")) drawKnobs(s);
        ImGui::End();
        if (ImGui::Begin("Blocks")) drawBlocks(s);
        ImGui::End();
        if (ImGui::Begin("Car")) drawCar(s);
        ImGui::End();
        if (ImGui::Begin("Meters")) drawMeters(s);
        ImGuiID metersDock = ImGui::GetWindowDockID();
        ImGui::End();
        // (a layout saved before there was a Plot window: it joins the Meters' tabs)
        if (metersDock && !ImGui::FindWindowByName("Plot")) ImGui::SetNextWindowDockID(metersDock, ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Plot")) drawPlots(s);
        ImGui::End();
        // (a saved layout without it: a tab beside the Inspector)
        if (!ImGui::FindWindowByName("Character"))
            if (ImGuiWindow* insp = ImGui::FindWindowByName("Inspector"); insp && insp->DockId) ImGui::SetNextWindowDockID(insp->DockId, ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Character")) drawCharacter(s);
        ImGui::End();
        if (!ImGui::FindWindowByName("Learn"))
            if (ImGuiWindow* insp = ImGui::FindWindowByName("Inspector"); insp && insp->DockId) ImGui::SetNextWindowDockID(insp->DockId, ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Learn")) drawLearn(s);
        ImGui::End();
        if (!ImGui::FindWindowByName("Assistant"))
            if (ImGuiWindow* insp = ImGui::FindWindowByName("Inspector"); insp && insp->DockId) ImGui::SetNextWindowDockID(insp->DockId, ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Assistant")) drawAssistant(s);
        ImGui::End();
        assistantPump(s);
        if (ImGui::Begin("Reference")) drawReference(s);
        ImGui::End();
        if (ImGui::Begin("Scope")) drawScope(s);
        ImGui::End();
        if (s.showDemo) ImGui::ShowDemoWindow(&s.showDemo);

        // popups
        if (doOpen) { openPath = s.doc.path.empty() ? std::string(STUDIO_PATCH_DIR) + "/" : s.doc.path; ImGui::OpenPopup("open"); }
        if (ImGui::BeginPopupModal("open", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Patch file:");
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 36);
            bool go = ImGui::InputText("##path", &openPath, ImGuiInputTextFlags_EnterReturnsTrue);
            if (ImGui::Button("Open") || go) { s.open(openPath); ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (doSaveAs) { saveAsName = s.doc.path.empty() ? "my_patch" : fs::path(s.doc.path).stem().string(); ImGui::OpenPopup("save as"); }
        if (ImGui::BeginPopupModal("save as", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Name (in %s), or a full path:", STUDIO_PATCH_DIR);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 30);
            bool go = ImGui::InputText("##name", &saveAsName, ImGuiInputTextFlags_EnterReturnsTrue);
            if (ImGui::Button("Save") || go) { ImGui::CloseCurrentPopup(); s.saveAs(saveAsName); }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (s.askDropComments) { ImGui::OpenPopup("drop comments?"); s.askDropComments = false; }
        if (ImGui::BeginPopupModal("drop comments?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("This file has %d // comments inside it. Saving keeps the comment block at the top,\n"
                        "but drops those. (Notes on a node can go in its \"comment\" field instead.)", s.doc.inlineComments);
            if (ImGui::Button("Save anyway")) { s.confirmDropComments = true; ImGui::CloseCurrentPopup(); s.save(); s.confirmDropComments = false; }
            ImGui::SameLine();
            if (ImGui::Button("Save as a new file")) { ImGui::CloseCurrentPopup(); s.askSaveAs = true; s.doc.inlineComments = 0; }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (wantClose) { ImGui::OpenPopup("unsaved"); wantClose = false; }
        if (ImGui::BeginPopupModal("unsaved", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("The patch has unsaved changes.");
            if (ImGui::Button("Save and quit")) { s.save(); if (!s.doc.dirty) glfwSetWindowShouldClose(win, GLFW_TRUE); ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (ImGui::Button("Quit without saving")) { s.doc.dirty = false; glfwSetWindowShouldClose(win, GLFW_TRUE); ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (doRender) {
            std::string e;
            std::string path = s.renderDrive(&e);
            s.say(path.empty() ? "can't render: " + e : "rendered the standard drive to " + path, 10);
        }

        // the edit, heard
        if (s.needCompile) s.compile();
        // the file changed on disk (an editor, git): take it in if nothing here is unsaved
        if (now() - lastWatch > 0.5) {
            lastWatch = now();
            if (s.doc.changedOnDisk()) {
                if (!s.doc.dirty) {
                    Selection keep = s.sel;
                    auto knobs = s.knobValues;
                    s.open(s.doc.path);
                    s.sel = keep;
                    s.knobValues = knobs;
                    freshView(s);
                    s.compile();
                    s.say("reloaded: the file changed on disk");
                } else if (!warnedDisk) {
                    s.say("the file changed on disk, and there are unsaved edits here (File > Reload to take the disk's)", 10);
                    warnedDisk = true;
                }
            } else {
                warnedDisk = false;
            }
        }
        std::string title = "Sound Studio - " + s.doc.name() + (s.doc.dirty ? " *" : "");
        static std::string lastTitle;
        if (title != lastTitle) { glfwSetWindowTitle(win, title.c_str()); lastTitle = title; }

        ImGui::Render();
        int fw, fh;
        glfwGetFramebufferSize(win, &fw, &fh);
        glViewport(0, 0, fw, fh);
        glClearColor(0.08f, 0.08f, 0.1f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        if (!shot.empty() && ++frame >= shotFrames) {
            std::vector<uint8_t> px((size_t)fw * fh * 4), flipped(px.size());
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            for (int y = 0; y < fh; ++y) std::memcpy(&flipped[(size_t)y * fw * 4], &px[(size_t)(fh - 1 - y) * fw * 4], (size_t)fw * 4);
            bool ok = writePng(shot, flipped.data(), fw, fh);
            std::fprintf(stderr, ok ? "screenshot: %s\n" : "can't write %s\n", shot.c_str());
            break;
        }
        glfwSwapBuffers(win);
    }

    s.audio.stop();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImNodes::DestroyContext();
    ImGui::DestroyContext();
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
