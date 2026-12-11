// The assistant: a language model (any OpenRouter model with tool calling) that changes the patch
// from a request in words. It can't hear, so it works from measurements: it reads the patch, looks
// up blocks, measures the sound at set revs and load (level, spectrum, the strongest tones, how the
// level throbs, the Character qualities), changes the patch (each change one undo step), and
// measures again. Requests go out through the system's curl (no library needed); the key stays in a
// private file. No UI here (assistantpanel.cpp): the loop runs on its own thread, and the tools that
// touch the open document run on the UI thread through pump().
#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "json.h"

namespace assistant {

using Value = sc::json::Value;

struct Settings {
    std::string key;            // OpenRouter API key (or OPENROUTER_API_KEY)
    std::string model;          // e.g. "anthropic/claude-..." -- any with tool calling
    std::string rules;          // the user's standing rules, added to the instructions
    int maxSteps = 40;          // model calls per request, at most
    bool vision = false;        // the model can see pictures (the look tool)
    bool audio = false;         // the model can hear (the listen tool)
    std::string thinking = "low";   // reasoning effort asked of the model: "low", "medium", "high", or "" (the model's own)
};
std::string settingsPath();                       // ~/.config/sound-studio/assistant.json
bool loadSettings(Settings* s);                   // false: none saved (defaults kept)
bool saveSettings(const Settings& s, std::string* err);   // the file private to the user (0600)
const char* defaultRules();

// an HTTPS request through the system's curl: POST when body isn't empty. The key goes in a
// private temporary config file, never on the command line. cancel: stop it early.
// onData: each piece of the answer as it arrives (a streamed answer).
using OnData = std::function<void(const std::string&)>;
bool http(const std::string& url, const std::string& key, const std::string& body, std::string* response,
          std::string* err, std::atomic<bool>* cancel = nullptr, const OnData& onData = {});

// the models OpenRouter offers that can call tools: {id, name}, cheapest first within a provider
struct ModelInfo { std::string id, name; double promptPerM = 0, completionPerM = 0; bool images = false, audio = false; };
bool listModels(std::vector<ModelInfo>* out, std::string* err);

// ---- the tools (no network, no UI; tested) -----------------------------------------------------
std::string describeBlocks(const Value& args);                       // {"types": [...]}
// {"states": [{"rpm", "load", "kmh"}...], "solo": id, "mute": [ids]}: the sound held in each state
std::string measure(const std::string& patchText, const std::string& baseDir, const Value& args);
std::string measureDrive(const std::string& patchText, const std::string& baseDir);
// edit_patch's small changes, applied to a copy of the patch: {"ops": [{"op": "set", "target":
// "node:<id>" | "control:<id>" | "patch", "field", "value"}, {"op": "unset", ...}, {"op": "add_node",
// "node": {...}}, {"op": "add_control", "control": {...}}, {"op": "remove", "id"}]}. False: why not.
bool applyEdits(Value& root, const Value& args, std::string* err);
Value toolDefinitions(bool vision, bool audio);                      // OpenAI-style "tools"

// saved conversations: ~/.config/sound-studio/sessions/<id>.json
struct SessionInfo { std::string id, title, model, patch; double updated = 0; double cost = 0; };
std::string sessionsDir();
std::vector<SessionInfo> listSessions();          // newest first
bool deleteSession(const std::string& id);
std::string systemPrompt(const Settings& s);

// ---- the conversation --------------------------------------------------------------------------
struct Entry {
    enum Kind { USER, TEXT, TOOL, ERROR, INFO } kind;
    std::string text;          // what's shown
    std::string detail;        // a tool's arguments and result, shown on demand
};

class Agent {
public:
    // how requests go out (tests replace it): the request body -> the response body
    // (a streamed answer, "data: {...}" lines, may come through onData as it arrives; the whole
    // response, streamed or a plain JSON answer, comes back in response)
    using Transport = std::function<bool(const std::string& body, std::string* response, std::string* err,
                                         std::atomic<bool>* cancel, const OnData& onData)>;
    // the tools that need the open document, run on the UI thread in pump(): "get_patch" (returns
    // the patch's text) and "set_patch" (args: {"patch": text}; returns "" or why it was refused;
    // edit_patch arrives as a set_patch of the edited whole; "get_reference" (args {"from", "to"}):
    // "WAV|<what it is>|<wav bytes>", or why not)
    using UiTool = std::function<std::string(const std::string& name, const Value& args, std::string* baseDir)>;

    Settings settings;
    Transport transport;       // default: OpenRouter through http()
    UiTool uiTool;

    Agent();
    ~Agent();
    void send(const std::string& request);   // starts (or continues) the conversation on its thread
    void stop();                              // ends the request in progress (the conversation stays)
    void clear();                             // a new conversation
    bool load(const std::string& id, std::string* err);   // a saved one, to read or carry on
    std::string sessionId();                  // "" until the first request
    std::string patchPath;                    // the patch it's about (set before send(); saved with it)
    std::string sessionPatch();               // the patch a loaded session was about
    bool busy() const { return busy_; }
    std::vector<Entry> entries();             // a copy, for drawing
    int changes() const { return changes_; }  // patch changes made this conversation
    std::string status();                     // what it's doing now ("thinking, 12 s"); "" when idle
    double cost() const { return cost_; }     // US$ this conversation, as OpenRouter reports it
    // input tokens sent this conversation, and how many of them came from the provider's cache
    double promptTokens() const { return promptTokens_; }
    double cachedTokens() const { return cachedTokens_; }
    void pump();                              // on the UI thread, every frame: runs pending UI tools

private:
    void run(std::string request);
    std::string callTool(const std::string& name, const Value& args);
    std::string ui(const std::string& name, const Value& args, std::string* baseDir);
    void add(Entry::Kind k, const std::string& text, const std::string& detail = "");
    void setStatus(const std::string& s, bool restartClock = true);
    void save();                               // the conversation to its file (worker or idle)
    void pruneImages();                        // only the last two pictures are kept in what's sent
    void onStream(const std::string& piece);   // a streamed answer's pieces: progress as it comes

    std::thread worker_;
    std::atomic<bool> busy_{false}, cancel_{false};
    std::atomic<int> changes_{0};
    std::atomic<double> cost_{0}, promptTokens_{0}, cachedTokens_{0};
    std::string status_, sse_;
    double statusSince_ = 0;
    size_t thinkChars_ = 0, textChars_ = 0, callChars_ = 0;
    std::string callName_;
    std::string sessionId_, title_, sessionPatch_;
    std::vector<Value> pendingImages_;         // pictures from this step's tools, sent after their results
    std::mutex mu_;
    std::vector<Entry> entries_;
    Value messages_;           // the conversation as sent (after the system prompt)
    // a UI tool waiting for pump()
    std::mutex uiMu_;
    std::condition_variable uiCv_;
    bool uiPending_ = false, uiDone_ = false;
    std::string uiName_, uiResult_, uiDir_;
    Value uiArgs_;
};

}  // namespace assistant
