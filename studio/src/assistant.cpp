#include "assistant.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <chrono>

#include "character.h"
#include "listen.h"
#include "wires.h"
#include "engine.h"
#include "fieldhelp.h"
#include "patch.h"

namespace fs = std::filesystem;

namespace assistant {

namespace json = sc::json;

namespace {

Value str(const std::string& s) { Value v; v.type = Value::String; v.str = s; return v; }
Value num(double x) { Value v; v.type = Value::Number; v.num = x; return v; }
Value boolean(bool b) { Value v; v.type = Value::Bool; v.b = b; return v; }
Value arr() { Value v; v.type = Value::Array; return v; }
Value obj() { Value v; v.type = Value::Object; return v; }
void set(Value& o, const std::string& k, Value v) {
    for (auto& kv : o.obj) if (kv.first == k) { kv.second = std::move(v); return; }
    o.obj.emplace_back(k, std::move(v));
}
std::string text(const Value* v) { return v && v->isStr() ? v->str : ""; }
double number(const Value* v, double def) { return v && v->isNum() ? v->num : def; }

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

std::string readFile(const std::string& p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

}  // namespace

// ---- settings ------------------------------------------------------------------------------------

std::string settingsPath() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    std::string base = xdg && *xdg ? xdg : std::string(home ? home : ".") + "/.config";
    return base + "/sound-studio/assistant.json";
}

const char* defaultRules() {
    return "- Voices are sound design, not songs: no melodies, chords that read as music, or jingles.\n"
           "- Nothing cartoonish or high-pitched.\n"
           "- Avoid white/broadband noise as a main layer (filtered noise underneath is fine).\n"
           "- The speaker this is heard through has almost no bass below ~120 Hz (its peak is at 200 Hz): "
           "a sound whose character lives below 120 Hz won't be heard; put the weight from 120 Hz up.\n"
           "- Explain each change simply: I'm learning sound design.";
}

bool loadSettings(Settings* s) {
    if (const char* k = std::getenv("OPENROUTER_API_KEY"); k && *k) s->key = k;
    if (s->rules.empty()) s->rules = defaultRules();
    std::string t = readFile(settingsPath());
    if (t.empty()) return false;
    Value v;
    if (!json::parse(t, v) || !v.isObj()) return false;
    if (s->key.empty()) s->key = text(v.get("key"));
    s->model = text(v.get("model"));
    if (v.get("rules")) s->rules = text(v.get("rules"));
    s->maxSteps = (int)number(v.get("maxSteps"), s->maxSteps);
    if (const Value* t = v.get("thinking"); t && t->isStr()) s->thinking = t->str;
    if (const Value* t = v.get("vision"); t && t->type == Value::Bool) s->vision = t->b;
    if (const Value* t = v.get("audio"); t && t->type == Value::Bool) s->audio = t->b;
    return true;
}

bool saveSettings(const Settings& s, std::string* err) {
    const std::string p = settingsPath();
    std::error_code ec;
    fs::create_directories(fs::path(p).parent_path(), ec);
    Value v = obj();
    set(v, "key", str(s.key));
    set(v, "model", str(s.model));
    set(v, "rules", str(s.rules));
    set(v, "maxSteps", num(s.maxSteps));
    set(v, "thinking", str(s.thinking));
    set(v, "vision", boolean(s.vision));
    set(v, "audio", boolean(s.audio));
    const std::string t = json::write(v);
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { if (err) *err = "can't write " + p; return false; }
    ::fchmod(fd, 0600);
    bool ok = ::write(fd, t.data(), t.size()) == (ssize_t)t.size();
    ::close(fd);
    if (!ok && err) *err = "can't write " + p;
    return ok;
}

// ---- https through curl --------------------------------------------------------------------------

bool http(const std::string& url, const std::string& key, const std::string& body, std::string* response,
          std::string* err, std::atomic<bool>* cancel, const OnData& onData) {
    char tmpl[] = "/tmp/sound-studio-XXXXXX";
    if (!::mkdtemp(tmpl)) { if (err) *err = "can't make a temporary folder"; return false; }
    const std::string dir = tmpl;   // 0700: only this user can read the key in it
    auto writePrivate = [](const std::string& p, const std::string& t) {
        int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) return false;
        bool ok = ::write(fd, t.data(), t.size()) == (ssize_t)t.size();
        ::close(fd);
        return ok;
    };
    auto quote = [](const std::string& s) {
        std::string q = "\"";
        for (char c : s) { if (c == '"' || c == '\\') q += '\\'; if (c != '\n' && c != '\r') q += c; }
        return q + "\"";
    };
    std::string cfg = "silent\nshow-error\nno-buffer\nmax-time = 900\nurl = " + quote(url) + "\n";
    if (!key.empty()) cfg += "header = " + quote("Authorization: Bearer " + key) + "\n";
    cfg += "header = \"X-Title: Sound Studio\"\n";
    if (!body.empty()) {
        if (!writePrivate(dir + "/body.json", body)) { if (err) *err = "can't write the request"; fs::remove_all(dir); return false; }
        cfg += "header = \"Content-Type: application/json\"\ndata-binary = " + quote("@" + dir + "/body.json") + "\n";
    }
    if (!writePrivate(dir + "/curl.cfg", cfg)) { if (err) *err = "can't write the request"; fs::remove_all(dir); return false; }

    int out[2];
    if (::pipe(out) != 0) { fs::remove_all(dir); if (err) *err = "pipe failed"; return false; }
    const std::string cfgPath = dir + "/curl.cfg", errPath = dir + "/err.txt";
    pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(out[1], 1);
        int e = ::open(errPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (e >= 0) ::dup2(e, 2);
        ::close(out[0]);
        ::execlp("curl", "curl", "-K", cfgPath.c_str(), (char*)nullptr);
        ::_exit(127);
    }
    ::close(out[1]);
    if (pid < 0) { ::close(out[0]); fs::remove_all(dir); if (err) *err = "can't run curl"; return false; }
    std::string got;
    bool cancelled = false;
    for (;;) {
        pollfd p{out[0], POLLIN, 0};
        int r = ::poll(&p, 1, 100);
        if (cancel && *cancel) { ::kill(pid, SIGTERM); cancelled = true; break; }
        if (r <= 0) continue;
        char b[16384];
        ssize_t n = ::read(out[0], b, sizeof b);
        if (n <= 0) break;
        got.append(b, (size_t)n);
        if (onData) onData(std::string(b, (size_t)n));
    }
    ::close(out[0]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    std::string curlErr = readFile(errPath);
    fs::remove_all(dir);
    if (cancelled) { if (err) *err = "stopped"; return false; }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (err) *err = WIFEXITED(status) && WEXITSTATUS(status) == 127 ? "curl isn't installed" : "curl: " + curlErr;
        return false;
    }
    *response = std::move(got);
    return true;
}

bool listModels(std::vector<ModelInfo>* out, std::string* err) {
    std::string resp;
    if (!http("https://openrouter.ai/api/v1/models", "", "", &resp, err)) return false;
    Value v;
    if (!json::parse(resp, v) || !v.get("data") || !v.get("data")->isArr()) { if (err) *err = "unexpected answer from OpenRouter"; return false; }
    out->clear();
    for (auto& m : v.get("data")->arr) {
        bool tools = false;
        if (const Value* sp = m.get("supported_parameters"); sp && sp->isArr())
            for (auto& p : sp->arr) tools |= p.isStr() && p.str == "tools";
        if (!tools) continue;
        ModelInfo mi;
        mi.id = text(m.get("id"));
        mi.name = text(m.get("name"));
        if (const Value* pr = m.get("pricing")) {
            mi.promptPerM = std::atof(text(pr->get("prompt")).c_str()) * 1e6;
            mi.completionPerM = std::atof(text(pr->get("completion")).c_str()) * 1e6;
        }
        if (const Value* a = m.get("architecture"))
            if (const Value* im = a->get("input_modalities"); im && im->isArr())
                for (auto& x : im->arr) {
                    mi.images |= x.isStr() && x.str == "image";
                    mi.audio |= x.isStr() && x.str == "audio";
                }
        out->push_back(mi);
    }
    std::sort(out->begin(), out->end(), [](const ModelInfo& a, const ModelInfo& b) { return a.id < b.id; });
    return true;
}

// ---- describe_blocks -------------------------------------------------------------------------------

namespace {

const char* kindName(sc::PatchField::Kind k) {
    switch (k) {
        case sc::PatchField::EXPR: return "expression";
        case sc::PatchField::NUMBER: return "number";
        case sc::PatchField::CHOICE: return "choice";
        case sc::PatchField::FLAG: return "true/false";
        case sc::PatchField::NUMBERS: return "list of numbers";
        case sc::PatchField::EVENTS: return "list of events";
        case sc::PatchField::TEXT: return "text";
        case sc::PatchField::LOOPS: return "list of recordings";
    }
    return "";
}

std::string typeLine(const sc::PatchType& t, bool control) {
    return std::string("- ") + t.type + (control ? " (control)" : "") + ": " + (t.help ? t.help : "");
}

}  // namespace

std::string describeBlocks(const Value& args) {
    std::vector<std::string> want;
    if (const Value* t = args.get("types"); t && t->isArr())
        for (auto& x : t->arr) if (x.isStr()) want.push_back(x.str);
    std::string out;
    if (want.empty()) {
        out += "Node types (make sound or process it):\n";
        for (auto& t : sc::patchNodeTypes()) out += typeLine(t, false) + "\n";
        out += "\nControl types (values over time that fields can follow):\n";
        for (auto& t : sc::patchControlTypes()) out += typeLine(t, true) + "\n";
        out += "\nAsk with types [...] for a type's fields, or [\"sources\"] / [\"events\"].\n";
        return out;
    }
    for (auto& w : want) {
        if (w == "sources") {
            out += "Sources (names any expression can use; knobs and controls are sources too):\n";
            for (auto& s : sc::patchSources()) out += std::string("- ") + s.name + ": " + (s.help ? s.help : "") + "\n";
            continue;
        }
        if (w == "events") {
            out += "Events (what env / random / sample 'on' can list):";
            for (auto* e : sc::patchEvents()) out += std::string(" ") + e;
            out += "\n";
            continue;
        }
        const sc::PatchType* t = nullptr;
        bool control = false;
        for (auto& x : sc::patchNodeTypes()) if (w == x.type) t = &x;
        for (auto& x : sc::patchControlTypes()) if (w == x.type) { t = &x; control = true; }
        if (!t) { out += "No block type '" + w + "'.\n"; continue; }
        out += std::string("## ") + t->type + (control ? " (a control)" : "") + "\n" + (t->help ? t->help : "") + "\n";
        if (!t->inputs.empty()) {
            out += "Audio inputs:";
            for (auto* i : t->inputs) out += std::string(" ") + i;
            out += " (each: a node id, a list of them, or [{\"from\": id, \"gain\": g}])\n";
        }
        for (auto& f : t->fields) {
            out += std::string("- ") + f.name + " (" + kindName(f.kind);
            if (f.kind == sc::PatchField::CHOICE && f.choices) out += std::string(": ") + f.choices;
            else if (f.kind == sc::PatchField::EXPR || f.kind == sc::PatchField::NUMBER || f.kind == sc::PatchField::FLAG)
                out += fmt(", default %s", f.choices && f.kind == sc::PatchField::EXPR ? f.choices : fmt("%g", f.def).c_str());
            else if (f.choices) out += std::string(", default ") + f.choices;
            out += ")";
            if (f.help && *f.help) out += std::string(" [") + f.help + "]";
            if (const char* h = fieldHelp(t->type, f.name)) out += std::string(": ") + h;
            out += "\n";
        }
        out += "\n";
    }
    return out;
}

// ---- measure -------------------------------------------------------------------------------------

namespace {

constexpr int SR = 48000;

void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -2.f * (float)M_PI / (float)len;
        const std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1);
            for (size_t k = 0; k < len / 2; ++k) {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

float db(double p) { return 10.f * (float)std::log10(p + 1e-20); }

// what's measured of a stretch of sound, as text
std::string analyse(const std::vector<float>& x) {
    std::string out;
    const size_t n = x.size();
    double ms = 0, peak = 0;
    int clipped = 0;
    for (float s : x) { ms += (double)s * s; peak = std::max(peak, (double)std::fabs(s)); clipped += std::fabs(s) > 0.999f; }
    ms /= std::max<size_t>(n, 1);
    out += fmt("level %.1f dBFS (peak %.1f dBFS%s)\n", db(ms), 20 * std::log10(peak + 1e-9), clipped ? fmt(", %d samples clipped", clipped).c_str() : "");
    if (ms < 1e-12) { out += "silent\n"; return out; }

    // the average spectrum
    const int N = 16384;
    std::vector<double> pw(N / 2, 0.0);
    int frames = 0;
    std::vector<std::complex<float>> a(N);
    for (size_t at = 0; at + N <= n; at += N / 2, ++frames) {
        for (int i = 0; i < N; ++i) a[i] = x[at + i] * (0.5f - 0.5f * std::cos(2.f * (float)M_PI * i / (N - 1)));
        fft(a);
        for (int i = 0; i < N / 2; ++i) pw[i] += std::norm(a[i]);
    }
    if (frames == 0) return out;
    double total = 0;
    for (double p : pw) total += p;
    const double hzPerBin = (double)SR / N;
    out += "spectrum by octave (share of the energy, dB):";
    for (double c : {31.5, 63.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0}) {
        double lo = c / std::sqrt(2.0), hi = c * std::sqrt(2.0), e = 0;
        for (int i = std::max(1, (int)(lo / hzPerBin)); i < std::min(N / 2, (int)(hi / hzPerBin)); ++i) e += pw[i];
        out += fmt(" %s %.0f", c < 1000 ? fmt("%g", c).c_str() : fmt("%gk", c / 1000).c_str(), db(e / total));
    }
    out += "\n";
    // the strongest tones: local maxima standing above their surroundings
    std::vector<std::pair<float, float>> peaks;   // (dB, Hz)
    for (int i = 4; i < N / 2 - 4; ++i) {
        if (i * hzPerBin < 20 || i * hzPerBin > 12000) continue;
        if (!(pw[i] > pw[i - 1] && pw[i] >= pw[i + 1])) continue;
        double around = 0;
        int cnt = 0;
        for (int k = -40; k <= 40; ++k) if (std::abs(k) > 3 && i + k > 0 && i + k < N / 2) { around += pw[i + k]; cnt++; }
        if (cnt == 0 || pw[i] < 4 * around / cnt) continue;   // 6 dB over its neighbourhood
        double l = db(pw[i - 1]), m = db(pw[i]), r = db(pw[i + 1]);
        double d = 0.5 * (l - r) / (l - 2 * m + r);
        peaks.push_back({(float)m, (float)((i + d) * hzPerBin)});
    }
    std::sort(peaks.begin(), peaks.end(), [](auto& a, auto& b) { return a.first > b.first; });
    if (!peaks.empty()) {
        out += "strongest tones (Hz, dB below the strongest):";
        const float top = peaks[0].first;
        for (size_t i = 0; i < peaks.size() && i < 10; ++i) out += fmt(" %.1f (%.0f)", peaks[i].second, peaks[i].first - top);
        out += "\n";
    } else {
        out += "no distinct tones (noise-like)\n";
    }
    // how the level moves: the strongest throb between 0.5 and 40 Hz, and how deep (50 ms windows)
    const int B = SR / 200;
    std::vector<float> blk, env;
    for (size_t at = 0; at + B <= n; at += B) {
        double e = 0;
        for (int i = 0; i < B; ++i) e += (double)x[at + i] * x[at + i];
        blk.push_back((float)(e / B));
    }
    for (size_t i = 10; i <= blk.size(); ++i) {
        double e = 0;
        for (size_t k = i - 10; k < i; ++k) e += blk[k];
        env.push_back((float)std::sqrt(e / 10));
    }
    if (env.size() > 100) {
        double mean = 0;
        for (float v : env) mean += v;
        mean /= env.size();
        std::vector<float> sorted = env;
        std::sort(sorted.begin(), sorted.end());
        float lo = sorted[sorted.size() / 20], hi = sorted[sorted.size() * 19 / 20];
        double best = 0, bestHz = 0;
        for (double hz = 0.5; hz <= 40; hz += 0.25) {
            std::complex<double> c = 0;
            for (size_t i = 0; i < env.size(); ++i) c += (env[i] - mean) * std::polar(1.0, -2 * M_PI * hz * i / 200.0);
            if (std::abs(c) > best) { best = std::abs(c); bestHz = hz; }
        }
        out += fmt("level movement: swings %.1f dB (5th to 95th percentile of 50 ms windows), strongest throb at %.2f Hz\n",
                   20 * std::log10((hi + 1e-9) / (lo + 1e-9)), bestHz);
    }
    character::Measure q = character::measure(x.data(), n, SR);
    if (q.valid) {
        out += "qualities:";
        for (int k = 0; k < character::NQ; ++k) {
            if (k == character::ROUGH) out += std::string(" roughness ") + character::roughPercent(q.v[k]);
            else out += fmt(" %s %.1f dB", character::quality(k).name, q.v[k]);
            out += k + 1 < character::NQ ? "," : "\n";
        }
    }
    return out;
}

}  // namespace

std::string measure(const std::string& patchText, const std::string& baseDir, const Value& args) {
    struct State { float rpm, load, kmh; };
    std::vector<State> states;
    if (const Value* s = args.get("states"); s && s->isArr())
        for (auto& v : s->arr)
            states.push_back({(float)number(v.get("rpm"), 3000), (float)number(v.get("load"), 0.3), (float)number(v.get("kmh"), 60)});
    std::string err;
    auto probe = sc::compilePatch(patchText, SR, baseDir, &err);
    if (!probe) return "The patch doesn't compile: " + err;
    const sc::PatchInfo info = probe->info();
    if (states.empty())
        states = {{info.idle, 0.f, 0.f}, {std::max(info.idle, 2200.f), 0.2f, 70.f}, {0.6f * info.redline, 1.f, 90.f},
                  {0.92f * info.redline, 1.f, 120.f}, {0.6f * info.redline, 0.f, 100.f}};
    if (states.size() > 8) states.resize(8);
    const std::string solo = text(args.get("solo"));
    std::vector<std::string> mute;
    if (const Value* m = args.get("mute"); m && m->isArr()) for (auto& v : m->arr) if (v.isStr()) mute.push_back(v.str);

    std::string out;
    if (!solo.empty()) out += "Soloing '" + solo + "'.\n";
    if (!mute.empty()) { out += "Muted:"; for (auto& m : mute) out += " " + m; out += ".\n"; }
    for (auto& st : states) {
        auto v = sc::compilePatch(patchText, SR, baseDir, &err);
        if (!v) return "The patch doesn't compile: " + err;
        if (!solo.empty() && !v->setSolo(solo)) return "Can't solo '" + solo + "': no such node, or it doesn't reach an output.";
        for (auto& m : mute) if (!v->setMute(m, true)) return "Can't mute '" + m + "': no such node.";
        sc::Engine e(SR);
        e.skipChime();
        e.setCruiseSettle(false);
        e.setPatch(std::move(v));
        sc::Inputs in;
        in.holdRpm = std::clamp(st.rpm, info.idle, info.redline);
        in.pedal = std::clamp(st.load, 0.f, 1.f);
        in.speedMs = std::max(0.f, st.kmh) / 3.6f;
        in.motorRpm = (int)(st.kmh * 77.5f);
        const int B = 256;
        float l[B], r[B];
        for (int i = 0; i < SR * 2 / B; ++i) e.render(in, l, r, B);   // settle
        std::vector<float> x;
        x.reserve(SR * 4);
        for (int i = 0; i < SR * 4 / B; ++i) {
            e.render(in, l, r, B);
            for (int k = 0; k < B; ++k) x.push_back(0.5f * (l[k] + r[k]));
        }
        out += fmt("\n### held at %.0f rpm, load %.2f, %.0f km/h (rpmHz %.1f)\n", in.holdRpm, in.pedal, st.kmh, in.holdRpm / 60.f);
        out += analyse(x);
    }
    return out;
}

std::string measureDrive(const std::string& patchText, const std::string& baseDir) {
    character::DriveMeasure dm;
    std::string err;
    if (!character::measureDrive(patchText, baseDir, &dm, &err)) return "Couldn't measure: " + err;
    std::string out = "The patch through the standard drive (52 s: idle, pull away, cruise, kickdown, lift, brake):\n";
    for (int w = 0; w < character::NWIN; ++w) {
        out += std::string("- ") + character::windowName(w) + ":";
        for (int k = 0; k < character::NQ; ++k) {
            if (k == character::ROUGH) out += std::string(" roughness ") + character::roughPercent(dm[w].v[k]);
            else out += fmt(" %s %.1f dB", character::quality(k).name, dm[w].v[k]);
            out += k + 1 < character::NQ ? "," : "\n";
        }
    }
    return out;
}

// ---- edit_patch ----------------------------------------------------------------------------------

bool applyEdits(Value& root, const Value& args, std::string* err) {
    const Value* ops = args.get("ops");
    if (!ops || !ops->isArr() || ops->arr.empty()) { *err = "no ops given"; return false; }
    auto find = [&](const std::string& list, const std::string& id) -> Value* {
        Value* l = jget(root, list);
        if (!l || !l->isArr()) return nullptr;
        for (auto& n : l->arr) if (const Value* i = n.get("id"); i && i->isStr() && i->str == id) return &n;
        return nullptr;
    };
    int k = 0;
    for (auto& op : ops->arr) {
        ++k;
        const std::string what = text(op.get("op"));
        auto fail = [&](const std::string& why) { *err = fmt("op %d (%s): ", k, what.c_str()) + why; return false; };
        if (what == "set" || what == "unset") {
            const std::string target = text(op.get("target")), field = text(op.get("field"));
            if (field.empty()) return fail("no field");
            Value* o = nullptr;
            if (target == "patch") o = &root;
            else if (target.rfind("node:", 0) == 0) o = find("nodes", target.substr(5));
            else if (target.rfind("control:", 0) == 0) o = find("controls", target.substr(8));
            if (!o) return fail("no such target '" + target + "' (\"node:<id>\", \"control:<id>\" or \"patch\")");
            if (what == "unset") { jerase(*o, field); continue; }
            const Value* v = op.get("value");
            if (!v) return fail("no value");
            if (field == "id") return fail("ids can't be changed here (add a new block and remove the old)");
            jset(*o, field, *v);
        } else if (what == "add_node" || what == "add_control") {
            const bool node = what == "add_node";
            const Value* b = op.get(node ? "node" : "control");
            if (!b || !b->isObj()) return fail(std::string("no ") + (node ? "node" : "control") + " object");
            const Value* id = b->get("id");
            if (!id || !id->isStr() || id->str.empty()) return fail("it needs an id");
            if (find("nodes", id->str) || find("controls", id->str)) return fail("the id '" + id->str + "' is taken");
            if (!b->get("type")) return fail("it needs a type");
            Value* l = jget(root, node ? "nodes" : "controls");
            if (!l) { jset(root, node ? "nodes" : "controls", jarr()); l = jget(root, node ? "nodes" : "controls"); }
            l->arr.push_back(*b);
        } else if (what == "remove") {
            const std::string id = text(op.get("id"));
            if (find("nodes", id)) deleteNode(root, id);
            else if (Value* l = jget(root, "controls"); l && find("controls", id)) {
                for (size_t i = 0; i < l->arr.size(); ++i)
                    if (const Value* x = l->arr[i].get("id"); x && x->isStr() && x->str == id) { l->arr.erase(l->arr.begin() + i); break; }
            } else return fail("no block '" + id + "'");
        } else {
            return fail("unknown op (set, unset, add_node, add_control, remove)");
        }
    }
    return true;
}

// ---- the tools and instructions ----------------------------------------------------------------

namespace {

Value tool(const char* name, const char* desc, Value params) {
    Value f = obj();
    set(f, "name", str(name));
    set(f, "description", str(desc));
    set(f, "parameters", std::move(params));
    Value t = obj();
    set(t, "type", str("function"));
    set(t, "function", std::move(f));
    return t;
}

Value schema(std::vector<std::pair<std::string, Value>> props, std::vector<std::string> required = {}) {
    Value s = obj();
    set(s, "type", str("object"));
    Value p = obj();
    for (auto& kv : props) set(p, kv.first, kv.second);
    set(s, "properties", p);
    Value r = arr();
    for (auto& x : required) r.arr.push_back(str(x));
    set(s, "required", r);
    return s;
}

Value prop(const char* type, const char* desc) {
    Value v = obj();
    set(v, "type", str(type));
    set(v, "description", str(desc));
    return v;
}

}  // namespace

namespace {
const Value& baseTools();
}

Value toolDefinitions(bool vision, bool audio) {
    Value t = baseTools();
    if (vision) {
        Value course = prop("object", "As for timeline.");
        t.arr.push_back(tool("look",
                             "See a picture: a spectrogram of the standard drive (or a rev sweep) with the revs and the level drawn on it. "
                             "Good for seeing at a glance how the sound changes as the car drives: where tones sit and move, gaps, "
                             "harshness, what comes and goes with load.",
                             schema({{"course", course}, {"solo", prop("string", "A node id to see alone.")}})));
    }
    if (audio) {
        t.arr.push_back(tool("listen",
                             "Hear a short clip (mono, 16 kHz, up to 15 s, its peak raised to -1 dBFS): the patch held steady, through a rev "
                             "sweep, or a stretch of the standard drive; one block soloed; or the reference recording the user loaded. Your "
                             "hearing is approximate: use it for character (harsh, thin, whiny, aggressive, real or synthetic), and check "
                             "pitches and levels with the measuring tools.",
                             schema({{"what", prop("string", "\"held\", \"sweep\", \"drive\" or \"reference\".")},
                                     {"rpm", prop("number", "held: revs")}, {"load", prop("number", "held, sweep: 0..1")},
                                     {"kmh", prop("number", "held: road speed")}, {"seconds", prop("number", "held, sweep: how long")},
                                     {"from_rpm", prop("number", "sweep")}, {"to_rpm", prop("number", "sweep")},
                                     {"from", prop("number", "drive, reference: seconds in to start (the drive: 0 idle, ~4 pull away, "
                                                             "~17 kickdown, ~25 lift off, ~30 brake, ~34 launch)")},
                                     {"to", prop("number", "drive, reference: seconds in to end")},
                                     {"solo", prop("string", "A node id to hear alone (not for the reference).")}},
                                    {"what"})));
    }
    return t;
}

namespace {
const Value& baseTools() {
    static const Value tools = [] {
        Value t = arr();
        t.arr.push_back(tool("get_patch", "The patch open in the studio, as JSON (it may have changed since you last read it: the user edits it too).", schema({})));
        Value types = prop("array", "Block type names (e.g. [\"filter\", \"env\"]), or [\"sources\"] / [\"events\"]. Empty: every type in one line each.");
        Value item = obj();
        set(item, "type", str("string"));
        set(types, "items", item);
        t.arr.push_back(tool("describe_blocks", "What block types exist, and for named types every field: its kind, default, unit and what it does to the sound.",
                             schema({{"types", types}})));
        {
            Value ops = prop("array", "The changes, applied in order.");
            Value op = obj();
            set(op, "type", str("object"));
            set(op, "description", str(
                "One of: {\"op\": \"set\", \"target\": \"node:<id>\" | \"control:<id>\" | \"patch\", \"field\": name, \"value\": any JSON (a number, "
                "an expression object, a wire list...)}; {\"op\": \"unset\", \"target\", \"field\"} (back to its default); "
                "{\"op\": \"add_node\", \"node\": {id, type, fields...}}; {\"op\": \"add_control\", \"control\": {id, type, fields...}}; "
                "{\"op\": \"remove\", \"id\"} (a node's wires go with it). To wire, set the input field (\"in\", \"mod\", \"fm\"...) of the "
                "receiving node."));
            set(ops, "items", op);
            t.arr.push_back(tool("edit_patch",
                                 "Change the open patch with small edits (the usual way to change it: quicker than set_patch). All the ops "
                                 "apply together as one undo step, or none do: the result must compile, or the error comes back.",
                                 schema({{"ops", ops}}, {"ops"})));
        }
        t.arr.push_back(tool("set_patch",
                             "Replace the open patch with this JSON (the whole patch: only for a rebuild; for changes use edit_patch). It must compile; if it doesn't, nothing changes and the "
                             "error comes back. Applied as one undo step the user can take back. Keep node ids and 'ui' positions of nodes you keep.",
                             schema({{"patch", prop("string", "The complete patch, as JSON text.")}}, {"patch"})));
        Value states = prop("array", "Conditions to hold the car in, each {rpm, load (0 off the pedal .. 1 flat out), kmh}. Default: idle, a cruise, a pull, near the redline, and a lift-off.");
        Value st = schema({{"rpm", prop("number", "revs")}, {"load", prop("number", "0..1")}, {"kmh", prop("number", "road speed")}});
        set(states, "items", st);
        Value mute = prop("array", "Node ids to silence (and what they alone feed).");
        set(mute, "items", item);
        t.arr.push_back(tool("measure",
                             "Render the open patch held steady in each condition (2 s to settle, then 4 s measured) and report: level and peak, "
                             "the spectrum by octave, the strongest tones (Hz), how the level moves (swing and the strongest throb rate: beating "
                             "between tones shows here), and the Character qualities (loudness, depth below 200 Hz, brightness above 3 kHz, "
                             "roughness, whine, crackle). Solo or mute nodes to find out where something comes from.",
                             schema({{"states", states}, {"solo", prop("string", "A node id to hear alone.")}, {"mute", mute}})));
        t.arr.push_back(tool("measure_drive", "The Character qualities of the open patch over the standard drive: cruising, pulling hard, off the pedal.", schema({})));
        {
            Value course = prop("object", "Omit for the standard drive (52 s). Or a sweep: {\"from_rpm\", \"to_rpm\", \"load\" (0..1), \"seconds\"}.");
            Value tr = prop("array", "Up to 6 values to follow over time: a source (\"load\"), a control's id, or a field (\"node:<id>.<field>\", "
                                     "\"control:<id>.<field>\").");
            Value item = obj();
            set(item, "type", str("string"));
            set(tr, "items", item);
            Value mute = prop("array", "Node ids to silence.");
            set(mute, "items", item);
            t.arr.push_back(tool("timeline",
                                 "How the sound changes over time, as a table: the standard drive (or a rev sweep), a row every few seconds "
                                 "with the revs, load, speed, gear, level, the spectrum by octave and the strongest tone, plus any field "
                                 "you name. A spectrogram you can read.",
                                 schema({{"course", course}, {"every", prop("number", "Seconds per row (default 2).")}, {"trace", tr},
                                         {"solo", prop("string", "A node id to hear alone.")}, {"mute", mute}})));
            t.arr.push_back(tool("waveform",
                                 "The shape of the sound over one engine cycle (two turns: every cylinder fires once) held at set revs "
                                 "and load: peaks, asymmetry, crest factor, zero crossings, and the shape itself as 128 numbers. From what's "
                                 "heard, or from one block's own signal (to see what a block does to its input).",
                                 schema({{"rpm", prop("number", "revs")}, {"load", prop("number", "0..1")}, {"kmh", prop("number", "road speed")},
                                         {"node", prop("string", "A block's id: its own signal instead of what's heard.")},
                                         {"cycles", prop("number", "1..4 engine cycles")}})));
        }
        return t;
    }();
    return tools;
}
}  // namespace

std::string systemPrompt(const Settings& s) {
    std::string p =
        "You are a sound designer working inside Sound Studio, a tool for designing the sounds a car plays as it's driven "
        "(engine, electric drive, warnings, events). A sound is a patch: JSON describing blocks (nodes that make or process "
        "audio, controls that make values over time) wired together, whose fields are expressions of the car's state "
        "(rpm, load, speed...). The user asks for changes in words; you make them.\n\n"
        "You can't hear. Work from measurements:\n"
        "1. Read the patch (get_patch) and look up any block you're unsure of (describe_blocks).\n"
        "2. Measure before changing anything, in the conditions the request is about (measure, measure_drive). Solo and mute "
        "nodes to find out where a problem comes from.\n"
        "3. Make the change (set_patch). Prefer small, targeted changes; don't remove or restyle what the user didn't ask about.\n"
        "4. Measure again and compare. If the numbers don't show the change worked, say so and try something else or stop.\n"
        "Work in small steps and keep your thinking brief: decide the next one or two things to find out or change, do them, "
        "and let the measurements guide the next step rather than planning everything up front. For a broad request (\"make it "
        "sound more professional\"), pick the two or three changes that matter most, make them one at a time, and say what "
        "else you'd try next.\n"
        "5. Finish with a short summary: what you changed, why, what the measurements showed, and anything you couldn't verify "
        "(timbre is only partly visible in numbers: tell the user what to listen for).\n\n"
        "Ways to listen: measure (held states, numbers), timeline (how it changes over the drive or a rev sweep, a "
        "readable spectrogram, and any field's value over time), waveform (the shape of an engine cycle, from the output or "
        "one block), measure_drive (qualities by stretch of the drive)" + std::string(s.vision ? ", look (a spectrogram picture)" : "") +
        std::string(s.audio ? ", listen (hear a clip of the patch or the reference: approximate, so check what you hear against "
                              "the numbers; good for character)" : "") + ". Choose the one that answers the question at hand.\n\n"
        "How engines that sound real are built (in games and in cars):\n"
        "- A tonal core from the firings: firings or pulses (an uneven pattern for character) exciting the exhaust's body (a "
        "resonator, or a short delay used as a comb tuned to the pipe), so the harmonics come from the firing rate.\n"
        "- Layers with jobs, each in its own range: body (120-400 Hz, the weight), growl (400 Hz-1.5 kHz, load-driven "
        "distortion: an asym shaper), rasp or intake (1.5-5 kHz, noise pulsed by the firings), mechanical detail (a quiet "
        "whine or tick). Three to six layers, each mixed with a wire gain.\n"
        "- Load changes the character, not just the level: on load brighter and gritty (drive up, a lowpass opening), off "
        "load darker and hollow with burble and pops (misfire / pops, or pulses' skip / boost, on overrun). Games crossfade "
        "on-load and off-load layers: use amps whose gain follows load and overrun.\n"
        "- Noise is never static: pulse it with the firings (follow on the firings into an amp's mod) and gate it with an "
        "amp's gain by load or speed. A filter's gain does nothing outside peak and shelf modes. Noise stays under the tones.\n"
        "- Tones following the revs at fixed ratios of one source, never along separate curves that cross.\n"
        "Read the edit results: a WARNING lists settings that do nothing.\n\n"
        "Useful facts: two tones a few Hz apart beat at the difference (the level throbs); tones that follow the revs along "
        "different curves can cross and beat; keep tones that play together at fixed ratios of the same source. rpmHz = rpm/60; "
        "a four-stroke engine fires rpmHz x cylinders / 2 times a second.\n\n"
        "The user's standing rules:\n" + s.rules + "\n\n";
    std::string readme = readFile(std::string(STUDIO_PATCH_DIR) + "/README.md");
    if (!readme.empty()) p += "The patch format (soundcore/patches/README.md):\n\n" + readme + "\n\n";
    p += describeBlocks(obj());
    return p;
}

// ---- the agent -----------------------------------------------------------------------------------

Agent::Agent() {
    messages_ = arr();
    transport = [this](const std::string& body, std::string* resp, std::string* err, std::atomic<bool>* cancel, const OnData& onData) {
        return http("https://openrouter.ai/api/v1/chat/completions", settings.key, body, resp, err, cancel, onData);
    };
}

Agent::~Agent() {
    cancel_ = true;
    { std::lock_guard<std::mutex> g(uiMu_); uiDone_ = true; uiResult_ = "stopped"; }
    uiCv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void Agent::add(Entry::Kind k, const std::string& t, const std::string& detail) {
    std::lock_guard<std::mutex> g(mu_);
    entries_.push_back({k, t, detail});
}

std::vector<Entry> Agent::entries() {
    std::lock_guard<std::mutex> g(mu_);
    return entries_;
}

void Agent::send(const std::string& request) {
    if (busy_) return;
    if (worker_.joinable()) worker_.join();
    busy_ = true;
    cancel_ = false;
    add(Entry::USER, request);
    {
        std::lock_guard<std::mutex> g(mu_);
        if (sessionId_.empty()) {
            std::time_t now = std::time(nullptr);
            char b[32];
            std::strftime(b, sizeof b, "%Y%m%d-%H%M%S", std::localtime(&now));
            static std::atomic<unsigned> n{0};
            sessionId_ = std::string(b) + fmt("-%04x", (unsigned)((std::chrono::steady_clock::now().time_since_epoch().count() / 1000 + n++ * 7919) & 0xffff));
            title_ = request.substr(0, 80);
            sessionPatch_ = patchPath;
        }
    }
    worker_ = std::thread([this, request] { run(request); save(); busy_ = false; });
}

std::string Agent::sessionId() { std::lock_guard<std::mutex> g(mu_); return sessionId_; }
std::string Agent::sessionPatch() { std::lock_guard<std::mutex> g(mu_); return sessionPatch_; }

std::string sessionsDir() { return fs::path(settingsPath()).parent_path().string() + "/sessions"; }

void Agent::save() {
    Value v = obj();
    {
        std::lock_guard<std::mutex> g(mu_);
        if (sessionId_.empty()) return;
        set(v, "id", str(sessionId_));
        set(v, "title", str(title_));
        set(v, "patch", str(sessionPatch_));
        Value es = arr();
        for (auto& e : entries_) {
            Value x = obj();
            set(x, "kind", num((int)e.kind));
            set(x, "text", str(e.text));
            if (!e.detail.empty()) set(x, "detail", str(e.detail));
            es.arr.push_back(x);
        }
        set(v, "entries", es);
    }
    set(v, "model", str(settings.model));
    set(v, "updated", num((double)std::time(nullptr)));
    set(v, "cost", num(cost_));
    set(v, "promptTokens", num(promptTokens_));
    set(v, "cachedTokens", num(cachedTokens_));
    set(v, "changes", num(changes_));
    set(v, "messages", messages_);
    std::error_code ec;
    fs::create_directories(sessionsDir(), ec);
    const std::string p = sessionsDir() + "/" + text(v.get("id")) + ".json", t = json::write(v);
    int fd = ::open((p + ".tmp").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    bool ok = ::write(fd, t.data(), t.size()) == (ssize_t)t.size();
    ::close(fd);
    if (ok) fs::rename(p + ".tmp", p, ec);
}

bool Agent::load(const std::string& id, std::string* err) {
    if (busy_) { *err = "it's still working"; return false; }
    if (worker_.joinable()) worker_.join();
    Value v;
    std::string t = readFile(sessionsDir() + "/" + id + ".json");
    if (t.empty() || !json::parse(t, v, err) || !v.isObj()) { if (err->empty()) *err = "can't read that session"; return false; }
    std::lock_guard<std::mutex> g(mu_);
    sessionId_ = text(v.get("id"));
    title_ = text(v.get("title"));
    sessionPatch_ = text(v.get("patch"));
    entries_.clear();
    if (const Value* es = v.get("entries"); es && es->isArr())
        for (auto& e : es->arr) entries_.push_back({(Entry::Kind)(int)number(e.get("kind"), 4), text(e.get("text")), text(e.get("detail"))});
    messages_ = v.get("messages") && v.get("messages")->isArr() ? *v.get("messages") : arr();
    cost_ = number(v.get("cost"), 0);
    promptTokens_ = number(v.get("promptTokens"), 0);
    cachedTokens_ = number(v.get("cachedTokens"), 0);
    changes_ = (int)number(v.get("changes"), 0);
    return true;
}

std::vector<SessionInfo> listSessions() {
    std::vector<SessionInfo> out;
    std::error_code ec;
    for (auto& f : fs::directory_iterator(sessionsDir(), ec)) {
        if (f.path().extension() != ".json") continue;
        Value v;
        if (!json::parse(readFile(f.path().string()), v) || !v.isObj()) continue;
        out.push_back({text(v.get("id")), text(v.get("title")), text(v.get("model")), text(v.get("patch")), number(v.get("updated"), 0),
                       number(v.get("cost"), 0)});
    }
    std::sort(out.begin(), out.end(), [](const SessionInfo& a, const SessionInfo& b) { return a.updated > b.updated; });
    return out;
}

bool deleteSession(const std::string& id) {
    std::error_code ec;
    return fs::remove(sessionsDir() + "/" + id + ".json", ec);
}

void Agent::pruneImages() {
    int seen = 0;
    for (size_t i = messages_.arr.size(); i-- > 0;) {
        Value& m = messages_.arr[i];
        Value* c = jget(m, "content");
        if (!c || !c->isArr()) continue;
        bool hasImage = false;
        for (auto& p : c->arr) hasImage |= text(p.get("type")) == "image_url" || text(p.get("type")) == "input_audio";
        if (!hasImage) continue;
        if (++seen <= 2) continue;
        Value keep = arr();
        for (auto& p : c->arr) if (text(p.get("type")) != "image_url" && text(p.get("type")) != "input_audio") keep.arr.push_back(p);
        Value note = obj();
        set(note, "type", str("text"));
        set(note, "text", str("(the picture or clip itself was removed to save cost)"));
        keep.arr.push_back(note);
        *c = keep;
    }
}

void Agent::stop() {
    cancel_ = true;
    std::lock_guard<std::mutex> g(uiMu_);
    if (uiPending_) { uiPending_ = false; uiDone_ = true; uiResult_ = "stopped"; uiCv_.notify_all(); }
}

void Agent::clear() {
    stop();
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> g(mu_);
    entries_.clear();
    messages_ = arr();
    changes_ = 0;
    cost_ = 0;
    promptTokens_ = cachedTokens_ = 0;
    sessionId_.clear();
    title_.clear();
    sessionPatch_.clear();
}

void Agent::pump() {
    std::unique_lock<std::mutex> g(uiMu_);
    if (!uiPending_) return;
    std::string name = uiName_, dir;
    Value args = uiArgs_;
    g.unlock();
    std::string r = uiTool ? uiTool(name, args, &dir) : "the studio isn't connected";
    g.lock();
    uiResult_ = r;
    uiDir_ = dir;
    uiPending_ = false;
    uiDone_ = true;
    uiCv_.notify_all();
}

std::string Agent::ui(const std::string& name, const Value& args, std::string* baseDir) {
    std::unique_lock<std::mutex> g(uiMu_);
    uiName_ = name;
    uiArgs_ = args;
    uiPending_ = true;
    uiDone_ = false;
    uiCv_.wait(g, [this] { return uiDone_ || cancel_; });
    uiPending_ = false;
    if (baseDir) *baseDir = uiDir_;
    return uiDone_ ? uiResult_ : "stopped";
}

namespace {
// what's set but does nothing in the patch, as a note after its text or an edit's result
std::string lintNotes(const std::string& patchText) {
    Value root;
    if (!json::parse(patchText, root)) return "";
    auto warn = lintPatch(root);
    if (warn.empty()) return "";
    std::string o = "\n\nWARNING, these do nothing as set:\n";
    for (auto& w : warn) o += "- " + w + "\n";
    o += "(A filter's gain only works in peak and shelf modes, in dB: to fade a layer in and out, put an amp after it and "
         "automate the amp's gain.)";
    return o;
}
}  // namespace

std::string Agent::callTool(const std::string& name, const Value& args) {
    if (name == "get_patch") { std::string p = ui("get_patch", args, nullptr); return p + lintNotes(p); }
    if (name == "set_patch") {
        std::string r = ui("set_patch", args, nullptr);
        if (r.empty()) { changes_++; return "Applied (one undo step)." + lintNotes(text(args.get("patch"))); }
        return "Not applied: " + r;
    }
    if (name == "edit_patch") {
        Value root;
        std::string err;
        if (!json::parse(ui("get_patch", obj(), nullptr), root, &err)) return "Couldn't read the patch: " + err;
        if (!applyEdits(root, args, &err)) return "Not applied: " + err;
        Value a = obj();
        set(a, "patch", str(json::write(root)));
        std::string r = ui("set_patch", a, nullptr);
        if (r.empty()) { changes_++; return "Applied (one undo step)." + lintNotes(json::write(root)); }
        return "Not applied: " + r;
    }
    if (name == "describe_blocks") return describeBlocks(args);
    if (name == "listen") {
        std::string wav, caption, err;
        if (text(args.get("what")) == "reference") {
            std::string r = ui("get_reference", args, nullptr);
            if (r.rfind("WAV|", 0) != 0) return r;
            size_t bar = r.find('|', 4);
            caption = r.substr(4, bar - 4);
            wav = r.substr(bar + 1);
        } else {
            std::string dir;
            std::string patch = ui("get_patch", obj(), &dir);
            if (!listen::clip(patch, dir, args, &wav, &caption, &err)) return err;
        }
        Value au = obj();
        set(au, "type", str("input_audio"));
        Value ia = obj();
        set(ia, "data", str(listen::base64(wav)));
        set(ia, "format", str("wav"));
        set(au, "input_audio", ia);
        Value cap = obj();
        set(cap, "type", str("text"));
        set(cap, "text", str("The clip from listen: " + caption));
        Value parts = arr();
        parts.arr.push_back(cap);
        parts.arr.push_back(au);
        Value m = obj();
        set(m, "role", str("user"));
        set(m, "content", parts);
        pendingImages_.push_back(m);
        return "The clip follows: " + caption;
    }
    if (name == "timeline" || name == "waveform" || name == "look") {
        std::string dir;
        std::string patch = ui("get_patch", obj(), &dir);
        if (name == "timeline") return listen::timeline(patch, dir, args);
        if (name == "waveform") return listen::waveform(patch, dir, args);
        std::string png, caption, err;
        if (!listen::look(patch, dir, args, &png, &caption, &err)) return err;
        // the picture follows the tool results, as the user's (tool results carry text only)
        Value img = obj();
        set(img, "type", str("image_url"));
        Value url = obj();
        set(url, "url", str("data:image/png;base64," + listen::base64(png)));
        set(img, "image_url", url);
        Value cap = obj();
        set(cap, "type", str("text"));
        set(cap, "text", str("The picture from look: " + caption));
        Value parts = arr();
        parts.arr.push_back(cap);
        parts.arr.push_back(img);
        Value m = obj();
        set(m, "role", str("user"));
        set(m, "content", parts);
        pendingImages_.push_back(m);
        return "The picture follows (" + caption + ")";
    }
    if (name == "measure" || name == "measure_drive") {
        std::string dir;
        std::string patch = ui("get_patch", obj(), &dir);
        return name == "measure" ? measure(patch, dir, args) : measureDrive(patch, dir);
    }
    return "No tool called '" + name + "'.";
}

namespace {

// one line for the transcript: what a tool call did
std::string toolLine(const std::string& name, const Value& args) {
    if (name == "get_patch") return "read the patch";
    if (name == "set_patch") return "rewrote the patch";
    if (name == "edit_patch") {
        std::string t;
        if (const Value* ops = args.get("ops"); ops && ops->isArr())
            for (auto& o : ops->arr) {
                std::string w = text(o.get("op")), d;
                if (w == "set" || w == "unset") d = text(o.get("target")) + "." + text(o.get("field"));
                else if (w == "add_node") d = "added " + text(o.get("node") ? o.get("node")->get("id") : nullptr);
                else if (w == "add_control") d = "added " + text(o.get("control") ? o.get("control")->get("id") : nullptr);
                else if (w == "remove") d = "removed " + text(o.get("id"));
                if (w == "unset") d += " (default)";
                t += (t.empty() ? "" : ", ") + d;
            }
        return "changed " + t;
    }
    if (name == "measure_drive") return "measured it over the standard drive";
    if (name == "timeline" || name == "look") {
        std::string t = name == "look" ? "looked at a spectrogram of " : "followed ";
        const Value* c = args.get("course");
        t += c && c->isObj() ? fmt("a sweep %.0f to %.0f rpm at load %.2g", number(c->get("from_rpm"), 0), number(c->get("to_rpm"), 0),
                                   number(c->get("load"), 1))
                             : std::string("the standard drive");
        if (const Value* s = args.get("solo"); s && s->isStr() && !s->str.empty()) t += ", " + s->str + " alone";
        if (const Value* tr = args.get("trace"); tr && tr->isArr() && !tr->arr.empty()) {
            t += ", tracing";
            for (auto& x : tr->arr) if (x.isStr()) t += " " + x.str;
        }
        return t;
    }
    if (name == "listen") {
        const std::string w = text(args.get("what"));
        std::string t = "listened to ";
        if (w == "reference") t += "the reference";
        else if (w == "sweep") t += fmt("a sweep %.0f to %.0f rpm", number(args.get("from_rpm"), 0), number(args.get("to_rpm"), 0));
        else if (w == "drive") t += fmt("the drive from %.0f to %.0f s", number(args.get("from"), 17), number(args.get("to"), 25));
        else t += fmt("it held at %.0f rpm / load %.2g", number(args.get("rpm"), 3000), number(args.get("load"), 0.3));
        if (const Value* s = args.get("solo"); s && s->isStr() && !s->str.empty()) t += ", " + s->str + " alone";
        return t;
    }
    if (name == "waveform") {
        std::string n = text(args.get("node"));
        return fmt("looked at the waveform%s at %.0f rpm / load %.2g", n.empty() ? "" : (" of " + n).c_str(), number(args.get("rpm"), 3000),
                   number(args.get("load"), 0.3));
    }
    if (name == "describe_blocks") {
        std::string t;
        if (const Value* ty = args.get("types"); ty && ty->isArr())
            for (auto& x : ty->arr) if (x.isStr()) t += (t.empty() ? "" : ", ") + x.str;
        return t.empty() ? "looked up the block types" : "looked up " + t;
    }
    if (name == "measure") {
        std::string t = "measured";
        if (const Value* s = args.get("solo"); s && s->isStr()) t += " " + s->str + " alone,";
        if (const Value* m = args.get("mute"); m && m->isArr() && !m->arr.empty()) {
            t += " muting";
            for (auto& x : m->arr) if (x.isStr()) t += " " + x.str;
            t += ",";
        }
        if (const Value* s = args.get("states"); s && s->isArr() && !s->arr.empty()) {
            t += " at";
            for (size_t i = 0; i < s->arr.size(); ++i)
                t += fmt("%s %.0f rpm / load %.2g", i ? "," : "", number(s->arr[i].get("rpm"), 3000), number(s->arr[i].get("load"), 0.3));
        } else {
            t += " at idle, a cruise, a pull, near the redline and lifting off";
        }
        return t;
    }
    return name;
}

}  // namespace

namespace {

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string kilo(size_t n) { return n < 1000 ? fmt("%zu chars", n) : fmt("%.1fk chars", n / 1000.0); }

// a streamed answer ("data: {...}" lines) put back together as one message; false: not a stream
bool assemble(const std::string& sse, Value* message, Value* error, Value* usage, std::string* finish) {
    size_t i = sse.find_first_not_of(" \r\n\t");
    if (i == std::string::npos || (sse.compare(i, 5, "data:") != 0 && sse[i] != ':')) return false;
    std::string content;
    struct Call { std::string id, name, args; };
    std::vector<Call> calls;
    std::istringstream in(sse);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("data:", 0) != 0) continue;
        std::string payload = line.substr(5);
        while (!payload.empty() && (payload[0] == ' ')) payload.erase(0, 1);
        while (!payload.empty() && (payload.back() == '\r')) payload.pop_back();
        if (payload.empty() || payload == "[DONE]") continue;
        Value v;
        if (!json::parse(payload, v)) continue;
        if (const Value* e = v.get("error")) { *error = *e; continue; }
        if (const Value* u = v.get("usage"); u && u->isObj()) *usage = *u;
        const Value* ch = v.get("choices");
        if (!ch || !ch->isArr() || ch->arr.empty()) continue;
        if (const Value* f = ch->arr[0].get("finish_reason"); f && f->isStr()) *finish = f->str;
        const Value* d = ch->arr[0].get("delta");
        if (!d) continue;
        content += text(d->get("content"));
        if (const Value* tc = d->get("tool_calls"); tc && tc->isArr())
            for (auto& c : tc->arr) {
                size_t idx = (size_t)number(c.get("index"), (double)calls.size());
                if (idx > 64) continue;
                if (calls.size() <= idx) calls.resize(idx + 1);
                if (const Value* id = c.get("id"); id && id->isStr() && !id->str.empty()) calls[idx].id = id->str;
                if (const Value* f = c.get("function")) {
                    calls[idx].name += text(f->get("name"));
                    calls[idx].args += text(f->get("arguments"));
                }
            }
    }
    *message = obj();
    set(*message, "role", str("assistant"));
    set(*message, "content", str(content));
    if (!calls.empty()) {
        Value tcs = arr();
        for (size_t k = 0; k < calls.size(); ++k) {
            if (calls[k].name.empty()) continue;
            Value f = obj();
            set(f, "name", str(calls[k].name));
            set(f, "arguments", str(calls[k].args.empty() ? "{}" : calls[k].args));
            Value c = obj();
            set(c, "id", str(calls[k].id.empty() ? fmt("call_%zu", k) : calls[k].id));
            set(c, "type", str("function"));
            set(c, "function", f);
            tcs.arr.push_back(c);
        }
        set(*message, "tool_calls", tcs);
    }
    return true;
}

}  // namespace

void Agent::setStatus(const std::string& s, bool restartClock) {
    std::lock_guard<std::mutex> g(mu_);
    status_ = s;
    if (restartClock) statusSince_ = now();
}

std::string Agent::status() {
    std::lock_guard<std::mutex> g(mu_);
    if (!busy_ || status_.empty()) return "";
    return status_ + fmt(" -- %.0f s", now() - statusSince_);
}

void Agent::onStream(const std::string& piece) {
    sse_ += piece;
    size_t nl;
    bool changed = false;
    while ((nl = sse_.find('\n')) != std::string::npos) {
        std::string line = sse_.substr(0, nl);
        sse_.erase(0, nl + 1);
        if (line.rfind("data:", 0) != 0) continue;
        Value v;
        if (!json::parse(line.substr(5), v)) continue;
        const Value* ch = v.get("choices");
        if (!ch || !ch->isArr() || ch->arr.empty()) continue;
        const Value* d = ch->arr[0].get("delta");
        if (!d) continue;
        thinkChars_ += text(d->get("reasoning")).size();
        textChars_ += text(d->get("content")).size();
        if (const Value* tc = d->get("tool_calls"); tc && tc->isArr())
            for (auto& c : tc->arr)
                if (const Value* f = c.get("function")) {
                    if (std::string n = text(f->get("name")); !n.empty()) callName_ = n;
                    callChars_ += text(f->get("arguments")).size();
                }
        changed = true;
    }
    if (!changed) return;
    std::string s = !callName_.empty() ? "writing a call to " + callName_ + " (" + kilo(callChars_) + ")"
                  : textChars_ ? "writing (" + kilo(textChars_) + ")"
                  : thinkChars_ ? "thinking (" + kilo(thinkChars_) + ")" +
                                      (thinkChars_ > 30000 ? ": at length -- stop and ask for something smaller, or lower thinking in settings" : "")
                  : "";
    if (!s.empty()) setStatus(s, false);
}

void Agent::run(std::string request) {
    if (settings.key.empty()) { add(Entry::ERROR, "No OpenRouter key: add one above (or set OPENROUTER_API_KEY)."); return; }
    if (settings.model.empty()) { add(Entry::ERROR, "No model chosen: pick one above."); return; }
    Value u = obj();
    set(u, "role", str("user"));
    set(u, "content", str(request));
    messages_.arr.push_back(u);

    for (int step = 0; step < settings.maxSteps; ++step) {
        if (cancel_) { add(Entry::INFO, "Stopped."); return; }
        pruneImages();
        Value body = obj();
        set(body, "model", str(settings.model));
        Value msgs = arr();
        // prompt caching: the instructions are the same every step. Claude and Qwen cache only what's
        // marked (a mark on the instructions; for Claude also the automatic mark, which caches the
        // conversation so far); the others (OpenAI, DeepSeek, GLM, Kimi, Grok, Gemini) cache by themselves
        const bool claude = settings.model.rfind("anthropic/", 0) == 0, qwen = settings.model.rfind("qwen/", 0) == 0;
        Value cacheMark = obj();
        set(cacheMark, "type", str("ephemeral"));
        Value sys = obj();
        set(sys, "role", str("system"));
        if (claude || qwen) {
            Value part = obj();
            set(part, "type", str("text"));
            set(part, "text", str(systemPrompt(settings)));
            set(part, "cache_control", cacheMark);
            Value parts = arr();
            parts.arr.push_back(part);
            set(sys, "content", parts);
        } else {
            set(sys, "content", str(systemPrompt(settings)));
        }
        msgs.arr.push_back(sys);
        for (auto& m : messages_.arr) msgs.arr.push_back(m);
        set(body, "messages", msgs);
        set(body, "tools", toolDefinitions(settings.vision, settings.audio));
        set(body, "max_tokens", num(32000));
        if (claude) set(body, "cache_control", cacheMark);
        set(body, "stream", boolean(true));
        Value usage = obj();
        set(usage, "include", boolean(true));
        set(body, "usage", usage);
        if (!settings.thinking.empty()) {   // OpenRouter passes it on to models that reason
            Value rs = obj();
            set(rs, "effort", str(settings.thinking));
            set(body, "reasoning", rs);
        }

        std::string resp, err;
        sse_.clear();
        thinkChars_ = textChars_ = callChars_ = 0;
        callName_.clear();
        setStatus("waiting for " + settings.model);
        const bool ok = transport(json::write(body), &resp, &err, &cancel_, [this](const std::string& p) { onStream(p); });
        setStatus("");
        if (!ok) {
            add(cancel_ ? Entry::INFO : Entry::ERROR, cancel_ ? "Stopped." : "The request failed: " + err);
            return;
        }
        Value r, streamed, streamErr, used;
        std::string finish;
        auto account = [this](const Value& u) {
            cost_ = cost_ + number(u.get("cost"), 0);
            promptTokens_ = promptTokens_ + number(u.get("prompt_tokens"), 0);
            if (const Value* d = u.get("prompt_tokens_details")) cachedTokens_ = cachedTokens_ + number(d->get("cached_tokens"), 0);
        };
        if (assemble(resp, &streamed, &streamErr, &used, &finish)) {
            if (used.isObj()) account(used);
            r = obj();
            if (streamErr.type != Value::Null) set(r, "error", streamErr);
            Value choice = obj();
            set(choice, "message", streamed);
            Value chs = arr();
            chs.arr.push_back(choice);
            set(r, "choices", chs);
        } else if (!json::parse(resp, r) || !r.isObj()) {
            add(Entry::ERROR, "Couldn't read the answer: " + resp.substr(0, 400));
            return;
        } else if (const Value* u = r.get("usage"); u && u->isObj()) {
            account(*u);
        }
        if (const Value* e = r.get("error")) {
            std::string m = e->isObj() ? text(e->get("message")) : json::write(*e);
            const double code = e->isObj() ? number(e->get("code"), 0) : 0;
            if (code == 401) m += " (check the API key in settings)";
            else if (code == 402) m += " (the OpenRouter account is out of credit)";
            else if (code == 429) m += " (rate limited: wait a moment and send again)";
            add(Entry::ERROR, "OpenRouter: " + m);
            return;
        }
        const Value* choices = r.get("choices");
        if (!choices || !choices->isArr() || choices->arr.empty() || !choices->arr[0].get("message")) {
            add(Entry::ERROR, "Unexpected answer: " + resp.substr(0, 400));
            return;
        }
        Value msg = *choices->arr[0].get("message");
        if (finish.empty()) finish = text(choices->arr[0].get("finish_reason"));
        // what goes back into the conversation: role, content, tool calls (other fields dropped)
        Value keep = obj();
        set(keep, "role", str("assistant"));
        const std::string said = text(msg.get("content"));
        set(keep, "content", str(said));
        const Value* calls = msg.get("tool_calls");
        if (calls && calls->isArr() && !calls->arr.empty()) set(keep, "tool_calls", *calls);
        messages_.arr.push_back(keep);
        if (!said.empty()) add(Entry::TEXT, said);
        if (finish == "length") {
            add(Entry::ERROR, "The model ran out of room for its answer (it hit the output limit, often by thinking at length) "
                              "and was cut off. Send \"carry on\", or try a model that thinks less.");
            return;
        }
        if (!calls || !calls->isArr() || calls->arr.empty()) {   // done
            if (said.empty())
                add(Entry::ERROR, "The model stopped without an answer or a tool call" +
                                  (finish.empty() ? std::string(".") : " (finish reason: " + finish + ").") +
                                  " Send \"carry on\" to nudge it, or try another model.");
            return;
        }

        for (auto& c : calls->arr) {
            const Value* f = c.get("function");
            const std::string id = text(c.get("id")), name = f ? text(f->get("name")) : "";
            Value args = obj();
            std::string argText = f ? text(f->get("arguments")) : "";
            std::string result;
            if (!argText.empty() && !json::parse(argText, args)) result = "Your arguments weren't valid JSON; nothing was done.";
            else if (cancel_) result = "stopped";
            else {
                setStatus(name == "measure" || name == "measure_drive" || name == "timeline" || name == "look" || name == "waveform"
                              ? "measuring (rendering the sound)" : name == "listen" ? "rendering a clip to hear" : "running " + name);
                result = callTool(name, args);
                setStatus("");
            }
            add(Entry::TOOL, toolLine(name, args), argText.substr(0, 4000) + "\n\n" + result.substr(0, 8000));
            Value t = obj();
            set(t, "role", str("tool"));
            set(t, "tool_call_id", str(id));
            set(t, "content", str(result));
            messages_.arr.push_back(t);
        }
        for (auto& m : pendingImages_) messages_.arr.push_back(m);
        pendingImages_.clear();
        save();
    }
    add(Entry::INFO, fmt("Stopped after %d steps (the limit): ask it to carry on if it should.", settings.maxSteps));
}

}  // namespace assistant
