// The studio's state, shared by its windows: the document, the sound, what's selected, and the
// actions every window can take.
#pragma once

#include <complex>
#include <map>
#include <mutex>
#include <thread>
#include <set>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "audio.h"
#include "character.h"
#include "document.h"
#include "wires.h"
#include "imgui.h"
#include "patch.h"

struct Selection {
    enum Kind { NONE, NODE, CONTROL, PATCH } kind = NONE;
    std::string id;
};

// the Character window's state: what moves what (measured in the background), the comparison
struct CharacterState {
    std::thread worker;
    std::atomic<bool> running{false}, cancel{false};
    std::atomic<int> done{0};
    int total = 0;
    std::mutex m;                               // guards what the worker writes
    character::DriveMeasure base{};
    std::vector<character::Effect> effects;
    std::string err, measuredText, pendingText;  // the patch (with its knobs as turned) measured, and being measured
    double finishedAt = 0, editedAt = 0;
    int patchSide = 0, refSide = 1;             // patch: now / cruising / pulling / off; reference: none / whole / playing part
    character::Measure now, ref;
    double nowAt = -1;
    const void* refFor = nullptr;               // the reference ref was measured from
    int refSideFor = -1;
    ~CharacterState() { cancel = true; if (worker.joinable()) worker.join(); }
};

struct Studio {
    AudioHost audio;
    Document doc;
    Selection sel;
    std::map<std::string, float> knobValues;   // knobs as turned here (kept across recompiles)
    bool needCompile = false;
    std::string compileError;                  // empty: the patch playing is the one shown
    std::string status;
    double statusUntil = 0;

    // the graph view: a stable number per node id; nodes still to be placed
    std::unordered_map<std::string, int> uids;
    int nextUid = 1;
    std::unordered_set<int> placed;
    std::map<int, ImVec2> placeAt;             // new nodes: where they were made (screen space)
    int uid(const std::string& id);

    // actions
    void open(const std::string& path);
    void newPatch(const std::string& templatePath = "");   // a template: a copy of it, unsaved
    void newPatchText(const std::string& text);            // a patch from text, unsaved (a lesson's)
    void save();
    void saveAs(const std::string& path);
    void undo();
    void redo();
    void compile();                            // now (needCompile asks for it at the end of the frame)
    void edited(bool recompile = true);        // after a change to the document
    std::string renderDrive(std::string* err); // the standard drive to a WAV; its path
    void say(const std::string& s, double secs = 4);
    // a plain-number field turned live: no recompile if the playing patch can take it as it is
    void liveConstant(const std::string& key, float v);

    // monitoring: a node heard alone, nodes silenced, a node on the scope -- by id, kept across
    // recompiles (dropped when the node goes, or stops reaching an output)
    std::string solo, tap;
    std::set<std::string> muted, bypassed;
    void setSolo(const std::string& id);       // "" for none; the same id again: none
    void toggleMute(const std::string& id);
    void toggleBypass(const std::string& id);  // passes its input straight through (not for sources and outputs)
    void setTap(const std::string& id);        // "" for none; the same id again: none
    void applyMonitors();                      // to the playing patch (holding audio.mu)

    // A/B against a recording
    std::string refInput;                      // as typed / picked
    std::vector<float> refSpec;                // its average spectrum, dB per bin (the scope's FFT)
    bool loadReference(const std::string& path);
    void flipAB();

    std::set<std::string> exprOpen;            // expression fields ("node:<id>.<field>") with their editor open

    // plots: values over time, by PatchVoice::trace path ("node:fire.attack", ".../1", "...#curve",
    // or a source's / control's name), in the Plot window
    CharacterState chr;

    // the Learn window: the lesson open (-1: the list), its step; a lesson waiting to replace unsaved work
    int learnLesson = -1, learnStep = 0, learnPending = -1;
    bool resetView = false;                    // the graph's view back to the top left (a new patch)
    std::set<int> learnDone;

    std::vector<std::string> plots;
    bool plotted(const std::string& path) const;
    void togglePlot(const std::string& path);
    void addPlots(const std::vector<std::string>& paths);

    ImVec2 graphCenter{400, 300};              // the graph view's middle on screen (where a clicked block goes)

    bool askSaveAs = false, askOpen = false, askDropComments = false, confirmDropComments = false;
    bool showDemo = false;
};

// the windows
void drawGraph(Studio& s);
void drawInspector(Studio& s);
void drawPatchPanel(Studio& s);
void drawControls(Studio& s);
void drawKnobs(Studio& s);
void drawCar(Studio& s);
void drawMeters(Studio& s);
void drawScope(Studio& s);
void drawPlots(Studio& s);
void drawCharacter(Studio& s);
void drawAssistant(Studio& s);    // the Assistant window (assistantpanel.cpp)
void assistantPump(Studio& s);    // every frame: runs the assistant's document tools
void drawLearn(Studio& s);
void learnOpen(Studio& s, int lesson, int step);
// a small button that plots path (lit while it's plotted)
bool plotButton(Studio& s, const std::string& path, const char* tip = nullptr);
std::string plotLabel(Studio& s, const std::string& path);              // "fire.attack > term 1 (load -> 0.002..0.05)"
std::vector<std::string> exprPaths(const Value& e, const std::string& key);   // a field's value, every term's and step's
void drawReference(Studio& s);
void drawMonitorButtons(Studio& s, const std::string& id, bool small);   // S / M / B / scope, for a node

// the curve editor (curve.cpp): an expression's "curve" / "range" as a graph to shape by hand
void drawCurveEditor(Studio& s, Value& expr, const std::string& key);
// the visual expression editor (expr.cpp): its base, its steps, its curve
void drawExprEditor(Studio& s, Value& expr, const std::string& key);
// a field as FMOD shows a property: its automations (curves over parameters) and modulators
void drawAutomation(Studio& s, Value& obj, const sc::PatchField& f, const std::string& key);
bool automateButtons(Studio& s, Value& obj, const char* field, const std::string& key, float def = 1);
// a block's own picture at the top of the Inspector: a filter's response, an envelope's shape...
void drawBlockView(Studio& s, Value& obj, const std::string& type, const std::string& prefix);
void drawFieldsOf(Studio& s, Value& obj, const std::vector<sc::PatchField>& fields, const std::string& prefix);
std::string describeExpr(const Value& expr);              // one line, e.g. "load -> 10..2"

// the blocks (blocks.cpp): what each type is for, the Blocks window, adding one
struct BlockInfo { const char* type; const char* group; const char* what; const char* more; };
const BlockInfo* blockInfo(const std::string& type);   // nullptr for an unknown type
std::string addNode(Studio& s, const std::string& type, ImVec2 screenPos);   // its new id (selected)
std::string addControl(Studio& s, const std::string& type);
void drawBlocks(Studio& s);

// shared bits
const sc::PatchType* nodeType(const std::string& type);
const sc::PatchType* controlType(const std::string& type);
std::string idOf(const Value& v);
std::string typeOf(const Value& v);
ImU32 categoryColor(const std::string& type);
// a node's input: what it does with what's wired to it (short, for the card; long, for tooltips),
// and whether it's the sound itself or something that acts on it (mod, fm)
struct PortRole { const char* shortText; const char* longText; bool isSound; };
PortRole portRole(const std::string& type, const std::string& port);

// a "..." button listing the WAVs under the patch's folder and the project's sounds/; paths relative to the patch
bool wavPicker(Document& doc, float btn, std::string* picked);
constexpr int SCOPE_FFT = 4096;                // the scope's FFT size (shared with the reference's spectrum)
void scopeFft(std::vector<std::complex<float>>& a);   // in place, forward, radix 2
