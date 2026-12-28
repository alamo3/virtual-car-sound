// The patch runtime: compiles a patch's JSON into a graph once (all allocation happens here),
// then renders it block by block with no allocation. Parameters are evaluated once per block and
// glided across it sample by sample (filters re-tune every 32 samples), so sweeps don't zipper.
#include "patch.h"

#include <cerrno>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <fstream>
#include <future>
#include <functional>
#include <sstream>
#include <unordered_map>

#include "dsp.h"
#include "effects.h"
#include "json.h"
#include "loopset.h"

namespace sc {

namespace {

constexpr int MAXB = 1024;      // the most frames a graph renders at once (longer blocks are split)
constexpr int RETUNE = 32;      // filters and resonators re-tune this often (samples)

// --- sources, events -------------------------------------------------------------------------

// the car's state, in this order at the front of every patch's value table
const char* const SOURCES[] = {"rpm", "rpmN", "rpmHz", "load", "pedal", "throttle", "kmh", "speedN", "accel",
                               "overrun", "shifting", "gear", "motorRpm", "motorHz", "limiter", "cut", "engaged", "time",
                               "regen", "power", "reverse", "turn", "moving"};
enum Src { RPM, RPMN, RPMHZ, LOAD, PEDAL, THROTTLE, KMH, SPEEDN, ACCEL, OVERRUN, SHIFTING, GEAR, MOTORRPM, MOTORHZ,
           LIMITER, CUT, ENGAGED, TIME, REGEN, POWER, REVERSE, TURN, MOVING, NSOURCES };

// the gearbox's events, then the car's: the patch starting, coming to a stop, pulling away, into reverse
const char* const EVENTS[] = {"shift", "downshift", "liftoff", "limiter", "cut", "gear", "start", "stop", "pullaway", "reverse"};
constexpr int NEVENTS = 10;
using Events = unsigned;   // bit i: EVENTS[i] happened this block

struct Scope {
    std::vector<std::string> names;
    int find(const std::string& n) const {
        for (size_t i = 0; i < names.size(); ++i) if (names[i] == n) return (int)i;
        return -1;
    }
    std::string list() const {
        std::string s;
        for (auto& n : names) s += (s.empty() ? "" : ", ") + n;
        return s;
    }
};

std::string listOf(std::initializer_list<const char*> xs) {
    std::string s;
    for (const char* x : xs) s += (s.empty() ? "" : ", ") + std::string(x);
    return s;
}

std::string eventList() {
    std::string s;
    for (const char* x : EVENTS) s += (s.empty() ? "" : ", ") + std::string(x);
    return s;
}

// --- expressions (block rate) ----------------------------------------------------------------

struct EvalCtx { const float* vals; float dt; };

// every expression (and every term inside one) keeps the value it last gave, for the studio's plots
struct Expr {
    virtual ~Expr() = default;
    float eval(const EvalCtx& c) { float v = calc(c); last.store(v, std::memory_order_relaxed); return v; }
    std::atomic<float> last{NAN};
protected:
    virtual float calc(const EvalCtx& c) = 0;
};
using ExprP = std::unique_ptr<Expr>;
// where each value is: "node:fire.attack" (the field), ".../1" (its second term), "...#curve" (after
// its curve step), "...#base" (before its steps)
using Traces = std::unordered_map<std::string, const std::atomic<float>*>;

struct ConstE : Expr {
    explicit ConstE(float x) : v(x) {}
    float calc(const EvalCtx&) override { return v.load(std::memory_order_relaxed); }
    std::atomic<float> v;     // setConstant turns it while it plays
};
using Constants = std::vector<std::pair<std::string, ConstE*>>;

struct SrcE : Expr {
    explicit SrcE(int i) : idx(i) {}
    float calc(const EvalCtx& c) override { return c.vals[idx]; }
    int idx;
};

struct OpE : Expr {
    enum Op { MUL, ADD, SUB, DIV, MIN, MAX } op;
    std::vector<ExprP> args;
    float calc(const EvalCtx& c) override {
        float v = args[0]->eval(c);
        for (size_t i = 1; i < args.size(); ++i) {
            float x = args[i]->eval(c);
            switch (op) {
                case MUL: v *= x; break;
                case ADD: v += x; break;
                case SUB: v -= x; break;
                case DIV: v = std::fabs(x) < 1e-9f ? 0.f : v / x; break;
                case MIN: v = std::min(v, x); break;
                case MAX: v = std::max(v, x); break;
            }
        }
        return v;
    }
};

// x -> pow -> curve -> scale, offset -> clamp -> smooth
struct MapE : Expr {
    ExprP x;
    bool hasPow = false, hasClamp = false, smooth = false, init = false;
    float pw = 1, scale = 1, offset = 0, lo = 0, hi = 0, up = 0, down = 0, state = 0;
    std::vector<float> cx, cy;
    enum { S_POW, S_CURVE, S_SCALE, S_OFFSET, S_CLAMP, S_SMOOTH, NSTAGES };
    std::atomic<float> stage[NSTAGES];   // the value after each step (for plots)
    float calc(const EvalCtx& c) override {
        float v = x->eval(c);
        if (hasPow) v = std::pow(std::max(v, 0.f), pw);
        stage[S_POW].store(v, std::memory_order_relaxed);
        if (!cx.empty()) {
            if (v <= cx.front()) v = cy.front();
            else if (v >= cx.back()) v = cy.back();
            else {
                size_t k = 1;
                while (cx[k] < v) k++;
                float t = (v - cx[k - 1]) / std::max(1e-9f, cx[k] - cx[k - 1]);
                v = cy[k - 1] + (cy[k] - cy[k - 1]) * t;
            }
        }
        stage[S_CURVE].store(v, std::memory_order_relaxed);
        v *= scale;
        stage[S_SCALE].store(v, std::memory_order_relaxed);
        v += offset;
        stage[S_OFFSET].store(v, std::memory_order_relaxed);
        if (hasClamp) v = clampf(v, lo, hi);
        stage[S_CLAMP].store(v, std::memory_order_relaxed);
        if (smooth) {
            if (!init) { state = v; init = true; }
            float tau = v > state ? up : down;
            state += (v - state) * (tau > 0.f ? 1.f - std::exp(-c.dt / tau) : 1.f);
            v = state;
        }
        stage[S_SMOOTH].store(v, std::memory_order_relaxed);
        return v;
    }
};

bool numPair(const json::Value& v, float& a, float& b) {
    if (!v.isArr() || v.arr.size() != 2 || !v.arr[0].isNum() || !v.arr[1].isNum()) return false;
    a = (float)v.arr[0].num; b = (float)v.arr[1].num;
    return true;
}

ExprP parseExprAt(const json::Value& v, const Scope& s, std::string& err, Traces* tr, const std::string& path);

// an expression, its value (and its terms' and steps') noted in tr under path
ExprP parseExpr(const json::Value& v, const Scope& s, std::string& err, Traces* tr = nullptr, const std::string& path = "") {
    ExprP e = parseExprAt(v, s, err, tr, path);
    if (e && tr) (*tr)[path] = &e->last;
    return e;
}

ExprP parseExprAt(const json::Value& v, const Scope& s, std::string& err, Traces* tr, const std::string& path) {
    if (v.isNum()) return std::make_unique<ConstE>((float)v.num);
    if (v.isStr()) {
        int i = s.find(v.str);
        if (i < 0) { err = "unknown source '" + v.str + "' (known: " + s.list() + ")"; return nullptr; }
        return std::make_unique<SrcE>(i);
    }
    if (v.type == json::Value::Bool) return std::make_unique<ConstE>(v.b ? 1.f : 0.f);
    if (!v.isObj()) { err = "expected a number, a source's name or an expression object"; return nullptr; }

    static const struct { const char* key; OpE::Op op; } OPS[] = {
        {"mul", OpE::MUL}, {"add", OpE::ADD}, {"sub", OpE::SUB}, {"div", OpE::DIV}, {"min", OpE::MIN}, {"max", OpE::MAX}};
    ExprP base;
    for (auto& o : OPS) {
        const json::Value* a = v.get(o.key);
        if (!a) continue;
        if (base) { err = "an expression combines with one of mul / add / sub / div / min / max, not several"; return nullptr; }
        if (!a->isArr() || a->arr.empty()) { err = std::string("'") + o.key + "' takes a list of expressions"; return nullptr; }
        auto op = std::make_unique<OpE>();
        op->op = o.op;
        for (size_t k = 0; k < a->arr.size(); ++k) {
            const json::Value& x = a->arr[k];
            ExprP e = parseExpr(x, s, err, tr, path + "/" + std::to_string(k));
            if (!e) return nullptr;
            op->args.push_back(std::move(e));
        }
        base = std::move(op);
    }
    if (const json::Value* src = v.get("src")) {
        if (base) { err = "an expression has either 'src' or a combination, not both"; return nullptr; }
        base = src->isObj() ? parseExpr(*src, s, err, tr, path + "/src") : parseExpr(*src, s, err);
        if (!base) return nullptr;
    }
    if (!base) { err = "an expression object needs 'src' or one of mul / add / sub / div / min / max"; return nullptr; }

    auto m = std::make_unique<MapE>();
    bool mapped = false;
    for (auto& kv : v.obj) {
        const std::string& k = kv.first;
        const json::Value& x = kv.second;
        if (k == "src" || k == "comment" || k[0] == '_') continue;
        bool isOp = false;
        for (auto& o : OPS) isOp |= k == o.key;
        if (isOp) continue;
        mapped = true;
        if (k == "pow" && x.isNum()) { m->hasPow = true; m->pw = (float)x.num; }
        else if (k == "scale" && x.isNum()) m->scale = (float)x.num;
        else if (k == "offset" && x.isNum()) m->offset = (float)x.num;
        else if (k == "clamp" && numPair(x, m->lo, m->hi)) m->hasClamp = true;
        else if (k == "smooth" && x.isNum()) { m->smooth = true; m->up = m->down = (float)x.num; }
        else if (k == "smooth" && numPair(x, m->up, m->down)) m->smooth = true;
        else if (k == "range") {
            float a, b;
            if (!numPair(x, a, b) || !m->cx.empty()) { err = "'range' is [out at 0, out at 1] (and not with 'curve')"; return nullptr; }
            m->cx = {0.f, 1.f}; m->cy = {a, b};
        } else if (k == "curve") {
            if (!x.isArr() || x.arr.empty() || !m->cx.empty()) { err = "'curve' is a list of [x, y] points (and not with 'range')"; return nullptr; }
            for (auto& p : x.arr) {
                float a, b;
                if (!numPair(p, a, b)) { err = "'curve' is a list of [x, y] points"; return nullptr; }
                if (!m->cx.empty() && a < m->cx.back()) { err = "'curve' points go in rising x"; return nullptr; }
                m->cx.push_back(a); m->cy.push_back(b);
            }
        } else {
            err = "bad expression key '" + k + "' (an expression has src, pow, curve or range, scale, offset, clamp, smooth)";
            return nullptr;
        }
    }
    if (!mapped) return base;
    m->x = std::move(base);
    if (tr) {
        (*tr)[path + "#base"] = &m->x->last;
        static const char* const KEYS[] = {"pow", "curve", "scale", "offset", "clamp", "smooth"};
        const bool has[] = {m->hasPow, !m->cx.empty(), v.get("scale") != nullptr, v.get("offset") != nullptr, m->hasClamp, m->smooth};
        for (int k = 0; k < MapE::NSTAGES; ++k) if (has[k]) (*tr)[path + "#" + KEYS[k]] = &m->stage[k];
    }
    return m;
}

// a parameter: evaluated each block, glided across it
struct Param {
    ExprP e;
    float prev = 0, cur = 0;
    bool init = false;
    void update(const EvalCtx& c) {
        float v = e->eval(c);
        if (!std::isfinite(v)) v = 0.f;
        if (!init) { prev = cur = v; init = true; } else { prev = cur; cur = v; }
    }
    float at(int i, int n) const { return prev + (cur - prev) * (float)(i + 1) / (float)n; }
};

// reads a node's or control's fields, and complains about the ones it didn't read
class Builder {
public:
    Builder(const json::Value& v, const Scope& s, std::string what, std::string& err) : v_(v), s_(s), what_(std::move(what)), err_(err) {}
    // plain-number fields are noted as "<prefix>.<field>" for setConstant
    void constants(Constants* c, std::string prefix, Traces* t = nullptr) { consts_ = c; prefix_ = std::move(prefix); traces_ = t; }
    ExprP expr(const char* key, float def) {
        used_.push_back(key);
        const json::Value* x = v_.get(key);
        ExprP r;
        if (!x) r = std::make_unique<ConstE>(def);
        else {
            std::string e;
            r = parseExpr(*x, s_, e, traces_, prefix_ + "." + key);
            if (!r) { fail(std::string(key) + ": " + e); r = std::make_unique<ConstE>(def); }
        }
        if (traces_) (*traces_)[prefix_ + "." + key] = &r->last;
        if (auto* c = dynamic_cast<ConstE*>(r.get()); c && consts_) consts_->emplace_back(prefix_ + "." + key, c);
        return r;
    }
    void param(std::vector<Param*>& list, Param& p, const char* key, float def) { p.e = expr(key, def); list.push_back(&p); }
    // an expression that, left out, is a source ("rpm")
    void paramSrc(std::vector<Param*>& list, Param& p, const char* key, const char* src) {
        if (v_.get(key)) { param(list, p, key, 0); return; }
        used_.push_back(key);
        std::string e;
        json::Value sv;
        sv.type = json::Value::String;
        sv.str = src;
        p.e = parseExpr(sv, s_, e, traces_, prefix_ + "." + key);
        list.push_back(&p);
    }
    double number(const char* key, double def) {
        used_.push_back(key);
        const json::Value* x = v_.get(key);
        if (!x) return def;
        if (!x->isNum()) { fail(std::string(key) + ": expected a number"); return def; }
        return x->num;
    }
    bool flag(const char* key, bool def) {
        used_.push_back(key);
        const json::Value* x = v_.get(key);
        if (!x) return def;
        if (x->type != json::Value::Bool) { fail(std::string(key) + ": expected true or false"); return def; }
        return x->b;
    }
    int choice(const char* key, std::initializer_list<const char*> allowed) {   // the first is the default
        used_.push_back(key);
        const json::Value* x = v_.get(key);
        if (!x) return 0;
        int i = 0;
        if (x->isStr()) for (const char* a : allowed) { if (x->str == a) return i; i++; }
        fail(std::string(key) + ": one of " + listOf(allowed));
        return 0;
    }
    std::vector<float> numbers(const char* key, std::vector<float> def) {
        used_.push_back(key);
        const json::Value* x = v_.get(key);
        if (!x) return def;
        std::vector<float> out;
        if (x->isArr()) for (auto& a : x->arr) if (a.isNum()) out.push_back((float)a.num);
        if (!x->isArr() || out.size() != x->arr.size() || out.empty()) { fail(std::string(key) + ": expected a list of numbers"); return def; }
        return out;
    }
    Events events(const char* key) {   // "shift" or ["shift", "limiter"]
        used_.push_back(key);
        const json::Value* x = v_.get(key);
        if (!x) return 0;
        std::vector<const json::Value*> names;
        if (x->isStr()) names.push_back(x);
        else if (x->isArr()) for (auto& a : x->arr) names.push_back(&a);
        Events m = 0;
        for (auto* n : names) {
            int found = -1;
            for (int i = 0; i < NEVENTS; ++i) if (n->isStr() && n->str == EVENTS[i]) found = i;
            if (found < 0) { fail(std::string(key) + ": events are " + eventList()); return 0; }
            m |= 1u << found;
        }
        if (names.empty()) fail(std::string(key) + ": an event's name or a list of them");
        return m;
    }
    const json::Value* raw(const char* key) { used_.push_back(key); return v_.get(key); }
    std::string str(const char* key) {
        const json::Value* x = raw(key);
        if (x && !x->isStr()) fail(std::string(key) + ": expected text");
        return x && x->isStr() ? x->str : "";
    }
    void fail(const std::string& m) { if (err_.empty()) err_ = what_ + ": " + m; }
    bool finish() {
        for (auto& kv : v_.obj) {
            const std::string& k = kv.first;
            if (k == "id" || k == "type" || k == "comment" || k == "ui" || k[0] == '_') continue;
            if (std::find(used_.begin(), used_.end(), k) == used_.end()) {
                std::string known;
                for (auto& u : used_) known += (known.empty() ? "" : ", ") + u;
                fail("unknown field '" + k + "' (it has: " + known + ")");
            }
        }
        return err_.empty();
    }
    bool ok() const { return err_.empty(); }
private:
    const json::Value& v_;
    const Scope& s_;
    std::string what_;
    std::string& err_;
    std::vector<std::string> used_;
    Constants* consts_ = nullptr;
    Traces* traces_ = nullptr;
    std::string prefix_;
};

int32_t seedOf(const std::string& id) { return (int32_t)(std::hash<std::string>{}(id) & 0x7FFFFFFF) | 1; }
double rnd01(int32_t seed) { uint32_t x = (uint32_t)seed * 2654435761u; x ^= x >> 15; x *= 2246822519u; x ^= x >> 13; return (x & 0xFFFFFF) / 16777216.0; }

// --- controls (block rate) -------------------------------------------------------------------

struct Control {
    virtual ~Control() = default;
    virtual float step(const EvalCtx& c, Events ev) = 0;
    int slot = 0;
};

// a named expression: worked out once, used by name everywhere
struct ValueC : Control {
    ExprP value;
    float step(const EvalCtx& c, Events) override { return value->eval(c); }
};

struct LfoC : Control {
    ExprP rate;
    int shape = 0;   // sine, triangle, square, saw
    double ph = 0;
    float step(const EvalCtx& c, Events) override {
        ph += rate->eval(c) * c.dt;
        ph -= std::floor(ph);
        switch (shape) {
            case 1: return (float)(1 - 4 * std::fabs(ph - 0.5));
            case 2: return ph < 0.5 ? 1.f : -1.f;
            case 3: return (float)(2 * ph - 1);
            default: return sin1(ph);
        }
    }
};

struct WanderC : Control {
    explicit WanderC(int32_t seed) : n(seed) { to = n.white(); }
    ExprP rate;
    Noise n;
    float from = 0, to = 0, t = 0;
    float step(const EvalCtx& c, Events) override {
        t += std::max(0.f, rate->eval(c)) * c.dt;
        while (t >= 1.f) { t -= 1.f; from = to; to = n.white(); }
        return from + (to - from) * (0.5f - 0.5f * std::cos(kPi * t));
    }
};

// an ADSR envelope, 0..1: attack (s to full), decay (s to fall to the sustain level), sustain (the
// level it holds while open), release (s to fall to 1 % once closed). Opened by its events (for
// hold s after the peak) or by a gate (while it's over 0.5). Without a sustain it holds at full
// and decay is the fall to silence (attack, hold, decay); without a release, decay is the release.
struct EnvC : Control {
    Events on = 0;
    ExprP attack, hold, decay, sustain, release, gate;
    int stage = 0;   // idle, attack, open (decaying to the sustain level and holding there), release
    float v = 0, t = 0;
    float step(const EvalCtx& c, Events ev) override {
        bool gated = gate && gate->eval(c) > 0.5f;
        if ((ev & on) || (gated && (stage == 0 || stage == 3))) { stage = 1; t = 0; }
        if (stage == 1) {
            float a = attack->eval(c);
            v = a > 0.f ? v + c.dt / a : 1.f;
            if (v >= 1.f) { v = 1.f; stage = 2; t = 0; }
        }
        if (stage == 2) {
            t += c.dt;
            if (sustain) {
                const float s = clamp01(sustain->eval(c)), d = std::max(1e-4f, decay->eval(c));
                v = s + (v - s) * std::exp(-c.dt * 4.6f / d);
            }
            if (!gated && t >= hold->eval(c)) stage = 3;
        }
        if (stage == 3) {
            float r = std::max(1e-4f, (release ? release : decay)->eval(c));
            v *= std::exp(-c.dt * 4.6f / r);
            if (v < 1e-3f) { v = 0; stage = 0; }
        }
        return v;
    }
};

// a new random value in 0..1 on each event, or rate times a second
struct RandomC : Control {
    explicit RandomC(int32_t seed) : n(seed) { v = n.uniform(0, 1); }
    Events on = 0;
    ExprP rate;
    Noise n;
    float v, t = 0;
    float step(const EvalCtx& c, Events ev) override {
        bool fire = (ev & on) != 0;
        if (rate) {
            t += std::max(0.f, rate->eval(c)) * c.dt;
            if (t >= 1.f) { t -= std::floor(t); fire = true; }
        }
        if (fire) v = n.uniform(0, 1);
        return v;
    }
};

// --- audio nodes -----------------------------------------------------------------------------

struct Node {
    virtual ~Node() = default;
    virtual void events(Events) {}
    virtual void process(int n) = 0;
    const float* in(int p) const { return portSrc[p].empty() ? nullptr : portBuf[p].data(); }

    std::string id;
    int sr = 48000;
    std::vector<std::string> portNames;
    std::vector<std::vector<int>> portSrc;          // the nodes summed into each port
    std::vector<std::vector<std::unique_ptr<ConstE>>> portGain;   // each wire's gain (live: "wire:<node>.<port>.<from>")
    std::vector<std::vector<float>> portGainNow;    // ...where it was at the end of the last block (glided)
    std::vector<std::vector<float>> portBuf;
    std::vector<float> out = std::vector<float>(MAXB, 0.f);
    std::vector<Param*> params;
    bool live = false;                              // reaches an output
    float bypassMix = 0;                            // 0 as patched .. 1 bypassed (its input straight through), glided
    int index = 0;                                  // in the graph's nodes
};

struct OscN : Node {
    enum Shape { SINE, SAW, SQUARE, PULSE, TRI } shape = SINE;
    Param freq, ratio, detune, gain, pw, fm;
    double ph = 0;
    void process(int n) override {
        const float* fmIn = in(0);
        float d0 = std::exp2(detune.prev / 1200.f), d1 = std::exp2(detune.cur / 1200.f);
        for (int i = 0; i < n; ++i) {
            float t = (float)(i + 1) / n;
            double f = std::max(0.f, freq.at(i, n) * ratio.at(i, n) * (d0 + (d1 - d0) * t));
            double dt = std::min(0.49, f / sr);
            ph += dt;
            ph -= std::floor(ph);
            double p = ph;
            if (fmIn) { p += fm.at(i, n) * fmIn[i]; p -= std::floor(p); }
            float y;
            switch (shape) {
                case SAW: y = saw(p, dt); break;
                case SQUARE:
                case PULSE: {
                    double w = shape == SQUARE ? 0.5 : clampf(pw.at(i, n), 0.01f, 0.99f);
                    double p2 = p + w;
                    p2 -= std::floor(p2);
                    y = saw(p, dt) - saw(p2, dt);
                    break;
                }
                case TRI: y = (float)(4 * std::fabs(p - 0.5) - 1); break;
                default: y = sin1(p);
            }
            out[i] = y * gain.at(i, n);
        }
    }
};

struct NoiseN : Node {
    explicit NoiseN(int32_t seed) : white(seed), pink(seed ^ 0x5A5A5A5) {}
    int color = 0;   // white, pink, brown
    Param gain;
    Noise white;
    Pink pink;
    float brown = 0;
    void process(int n) override {
        for (int i = 0; i < n; ++i) {
            float y;
            if (color == 1) y = pink.next();
            else if (color == 2) { brown = 0.995f * brown + 0.05f * white.white(); y = brown; }
            else y = white.white() * 0.5f;
            out[i] = y * gain.at(i, n);
        }
    }
};

// firing pulses: a burst freq times a second, the pattern's levels in turn (a bank imbalance, a
// lumpy firing order), with timing / level jitter and skipped firings. Each pulse rises over
// `attack` and falls over `decay` (a difference of exponentials, scaled to a unit peak), and starts
// at its true time between samples -- an instant edge on the sample grid is heard as grit.
struct PulsesN : Node {
    explicit PulsesN(int32_t seed) : rnd(seed) {}
    Param freq, gain, decay, attack, jitter, ampJitter, noise, skip, boost, boostGain, boostDecay;
    std::vector<float> pattern{1.f};
    Noise rnd;
    double ph = 0, next = 1;
    float env = 0, envA = 0, envB = 0, envBA = 0;   // B: the bangs, with their own (sharper) fall
    size_t k = 0;
    void process(int n) override {
        float td = std::max(1e-4f, decay.cur), ta = clampf(attack.cur, 0.f, td * 0.9f);
        float dec = std::exp(-1.f / (td * sr));
        float decA = ta > 1e-6f ? std::exp(-1.f / (ta * sr)) : 0.f;
        auto peakNorm = [](float ta, float td) {
            if (ta <= 1e-6f) return 1.f;
            float tp = std::log(td / ta) * ta * td / (td - ta);
            return 1.f / (std::exp(-tp / td) - std::exp(-tp / ta));
        };
        float norm = peakNorm(ta, td);
        float tb = boostDecay.cur > 0.f ? std::max(1e-4f, boostDecay.cur) : td, tba = std::min(ta, tb * 0.9f);
        float decB = std::exp(-1.f / (tb * sr)), decBA = tba > 1e-6f ? std::exp(-1.f / (tba * sr)) : 0.f;
        float normB = peakNorm(tba, tb);
        for (int i = 0; i < n; ++i) {
            double step = std::max(0.f, freq.at(i, n)) / sr;
            ph += step;
            if (ph >= next) {
                ph -= next;
                double late = step > 0 ? ph / step : 0.0;   // samples since the firing's true time
                if (ph >= 1) { ph = 0; late = 0; }
                next = std::max(0.2, 1.0 + jitter.at(i, n) * rnd.white());
                k = (k + 1) % pattern.size();
                float a = pattern[k] * std::max(0.f, 1.f + ampJitter.at(i, n) * rnd.gauss() * 0.5f);
                bool bang = false;
                if (rnd.chance(skip.at(i, n))) a = 0;
                else if (rnd.chance(boost.at(i, n))) { a *= std::max(0.f, boostGain.at(i, n)) * (0.7f + 0.3f * rnd.uniform(0, 1)); bang = true; }
                if (bang) {
                    a *= normB;
                    envB += a * std::pow(decB, (float)late);
                    if (decBA > 0.f) envBA += a * std::pow(decBA, (float)late);
                } else {
                    a *= norm;
                    env += a * std::pow(dec, (float)late);
                    if (decA > 0.f) envA += a * std::pow(decA, (float)late);
                }
            }
            float nz = clamp01(noise.at(i, n));
            out[i] = (env - envA + envB - envBA) * ((1.f - nz) + nz * rnd.white()) * gain.at(i, n);
            env *= dec;
            envA *= decA;
            envB *= decB;
            envBA *= decBA;
        }
    }
};

// --- the engine's firings, step by step ----------------------------------------------------
// A firing stream is a signal that's 0 but for one sample at each firing, its value the firing's
// level. firings makes one; misfire and pops change which firings there are; burst turns each one
// into a sound. (pulses is all of them in one block, as older patches have it.)

// firings: freq times a second, the pattern's levels in turn, wobbling in time and level
struct FiringsN : Node {
    explicit FiringsN(int32_t seed) : rnd(seed) {}
    Param freq, gain, jitter, ampJitter;
    std::vector<float> pattern{1.f};
    Noise rnd;
    double ph = 0, next = 1;
    size_t k = 0;
    void process(int n) override {
        for (int i = 0; i < n; ++i) {
            out[i] = 0.f;
            double step = std::max(0.f, freq.at(i, n)) / sr;
            ph += step;
            if (ph < next) continue;
            ph -= next;
            if (ph >= 1) ph = 0;
            next = std::max(0.2, 1.0 + jitter.at(i, n) * rnd.white());
            k = (k + 1) % pattern.size();
            out[i] = pattern[k] * std::max(0.f, 1.f + ampJitter.at(i, n) * rnd.gauss() * 0.5f) * gain.at(i, n);
        }
    }
};

// misfire: each firing in, by chance, doesn't happen (the burble of an engine off the pedal)
struct MisfireN : Node {
    explicit MisfireN(int32_t seed) : rnd(seed) {}
    Param chance;
    Noise rnd;
    void process(int n) override {
        const float* x = in(0);
        for (int i = 0; i < n; ++i) {
            float v = x ? x[i] : 0.f;
            out[i] = v != 0.f && rnd.chance(chance.at(i, n)) ? 0.f : v;
        }
    }
};

// pops: each firing in, by chance, bangs (fuel lighting in the exhaust); only the bangs come out,
// louder by gain (x 0.7..1), to be made a sound of their own (a burst, sharper than the firings')
struct PopsN : Node {
    explicit PopsN(int32_t seed) : rnd(seed) {}
    Param chance, gain;
    Noise rnd;
    void process(int n) override {
        const float* x = in(0);
        for (int i = 0; i < n; ++i) {
            float v = x ? x[i] : 0.f;
            out[i] = v != 0.f && rnd.chance(chance.at(i, n)) ? v * std::max(0.f, gain.at(i, n)) * (0.7f + 0.3f * rnd.uniform(0, 1)) : 0.f;
        }
    }
};

// burst: each firing in becomes a sound -- rising over attack, falling over decay, a click or
// (noise) a burst of noise, its height the firing's level
struct BurstN : Node {
    explicit BurstN(int32_t seed) : rnd(seed) {}
    Param gain, decay, attack, noise;
    Noise rnd;
    float env = 0, envA = 0;
    void process(int n) override {
        const float* x = in(0);
        float td = std::max(1e-4f, decay.cur), ta = clampf(attack.cur, 0.f, td * 0.9f);
        float dec = std::exp(-1.f / (td * sr));
        float decA = ta > 1e-6f ? std::exp(-1.f / (ta * sr)) : 0.f;
        float norm = 1.f;
        if (ta > 1e-6f) {   // the rise and fall peak at 1
            float tp = std::log(td / ta) * ta * td / (td - ta);
            norm = 1.f / (std::exp(-tp / td) - std::exp(-tp / ta));
        }
        for (int i = 0; i < n; ++i) {
            if (x && x[i] != 0.f) {
                env += x[i] * norm;
                if (decA > 0.f) envA += x[i] * norm;
            }
            float nz = clamp01(noise.at(i, n));
            out[i] = (env - envA) * ((1.f - nz) + nz * rnd.white()) * gain.at(i, n);
            env *= dec;
            envA *= decA;
        }
    }
};

struct SamplerN : Node {
    std::vector<float> data;
    double pos = 0, rateScale = 1;
    bool loop = true, playing = true;
    Events on = 0;
    Param rate, gain;
    void events(Events ev) override { if (ev & on) { pos = 0; playing = true; } }
    void process(int n) override {
        const double size = (double)data.size();
        for (int i = 0; i < n; ++i) {
            if (!playing) { out[i] = 0; continue; }
            size_t a = (size_t)pos;
            float f = (float)(pos - a);
            size_t b = a + 1 < data.size() ? a + 1 : (loop ? 0 : a);
            out[i] = (data[a] + (data[b] - data[a]) * f) * gain.at(i, n);
            pos += std::max(0.f, rate.at(i, n)) * rateScale;
            if (pos >= size) { if (loop) pos = std::fmod(pos, size); else { playing = false; pos = 0; } }
        }
    }
};

// recordings of the engine at several revs (a loop set), crossfaded by the revs and played at the
// virtual engine's: as grains (pitch-synchronous: a grain of a couple of firings started at each
// firing, read at the recording's own speed, so its resonances stay put), as a bank of
// oscillators (the recording resynthesised cycle by cycle from its Fourier series: loopset.h), or
// like tape (sped up and slowed down). See patches/README.md.
// A recorded rev sweep, played cycle by cycle at the engine's revs, as racing games play theirs: each
// grain is one engine cycle of the recording (the cycles file: where each starts), taken from where
// the sweep was at the revs wanted, resampled to the cycle's length now, and joined to the next with
// a short crossfade. A small random walk around that cycle keeps it from buzzing like a loop.
struct SweepN : Node {
    explicit SweepN(int32_t seed) : rnd(seed) {}
    Param rpm, gain, xfade, walk;
    std::vector<float> data;
    std::vector<double> start, len;      // each cycle: first sample, length (source samples)
    std::vector<std::pair<float, int>> byRpm;   // (log rpm, cycle), sorted
    double rate = 48000;
    Noise rnd;
    struct Voice { double pos = 0, speed = 1; double age = 0, total = 0, fade = 1; bool on = false; };
    Voice v[3];
    double phase = 1;   // in engine cycles; a grain starts each time it passes a whole one (a synced loops node keeps the same count)

    int nearest(float lr) const {
        auto it = std::lower_bound(byRpm.begin(), byRpm.end(), std::make_pair(lr, -1));
        if (it == byRpm.end()) return byRpm.back().second;
        if (it == byRpm.begin()) return it->second;
        auto p = it - 1;
        return (lr - p->first < it->first - lr) ? p->second : it->second;
    }
    float at(double pos) const {
        long i = (long)pos;
        if (i < 1) i = 1;
        if (i > (long)data.size() - 3) i = (long)data.size() - 3;
        float t = (float)(pos - (double)i);
        float xm = data[i - 1], x0 = data[i], x1 = data[i + 1], x2 = data[i + 2];
        float c1 = 0.5f * (x1 - xm), c2 = xm - 2.5f * x0 + 2.f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
        return ((c3 * t + c2) * t + c1) * t + x0;
    }
    void process(int n) override {
        for (int i = 0; i < n; ++i) {
            const float rNow = std::max(100.f, rpm.at(i, n));
            if (phase >= 1) {
                phase -= std::floor(phase);
                const float r = rNow;
                const double cyc = sr * 120.0 / r;                       // output samples a cycle now
                const int w = (int)std::lround(std::max(0.f, walk.at(i, n)) * rnd.white());
                const int j = std::clamp(nearest(std::log(r)) + w, 0, (int)start.size() - 1);
                const double xf = clampf(xfade.at(i, n), 0.005f, 0.5f);
                int k = 0;
                for (int q = 0; q < 3; ++q) if (!v[q].on) { k = q; break; }
                Voice& g = v[k];
                g.on = true;
                g.pos = start[j];
                g.speed = len[j] / cyc;                                  // source samples an output sample
                g.age = 0;
                g.fade = std::max(1.0, xf * cyc);
                g.total = cyc + g.fade;                                  // runs on into the next cycle, fading out
            }
            float s = 0;
            for (auto& g : v) {
                if (!g.on) continue;
                double w = 1;
                if (g.age < g.fade) w = std::sin(0.5 * kPi * g.age / g.fade);
                else if (g.age > g.total - g.fade) w = std::cos(0.5 * kPi * (g.age - (g.total - g.fade)) / g.fade);
                s += at(g.pos) * (float)w;
                g.pos += g.speed;
                if (++g.age >= g.total) g.on = false;
            }
            phase += rNow / (120.0 * sr);
            out[i] = s * gain.at(i, n);
        }
    }
};

struct LoopsN : Node {
    explicit LoopsN(int32_t seed) : rnd(seed) {}
    enum Mode { GRAINS, ORDERS, TAPE, WAVETABLE } mode = GRAINS;
    Param rpm, pitch, gain, formant, scatter, life, steady, half, follow, blend;
    // the ratio of the revs wanted to a recording's, as far as it follows them (follow 1: all the way)
    static double ratio(float r, double rec, float follow) { return std::pow(std::max(1e-3, (double)r / rec), (double)follow); }
    float grainLen = 2;      // firing periods
    bool sync = false;       // tape: every recording is a whole number of engine cycles, played off one cycle count
    double phase = 0;        // that count (engine cycles since the start)
    std::vector<double> ph;  // and through this block
    Noise rnd;
    Noise wob{7919};         // life's wander: the same seed in every loops node, so layers wander together
    static constexpr int NG = 48;
    struct Grain { double pos = 0, speed = 1; float age = 0, len = 0, g = 0; bool on = false; };
    struct Loop {
        std::shared_ptr<const LoopAnalysis> a;
        float gain = 1, lrpm = 0;                // the entry's gain; log of its measured rpm
        float w0 = 0, w1 = 0;                     // crossfade weight, last block and this
        double ptr = 0, clk = 0, tape = 0, cyc = 0;
        double ncyc = 1;                          // sync: the engine cycles in the recording
        Grain grains[NG];
        float wobP = 0, wobL = 0, tgtP = 0, tgtL = 0, wobT = 0;   // life: pitch / level wander
        // orders: per-order working state
        std::vector<float> cr, ci, dcr, dci, zr, zi, wr, wi, og, og0;   // og: each order's gain (og0: last block's)
        CycleTable table;
        bool ogInit = false;
    };
    std::vector<Loop> loops;
    Param bite, mids, highs;
    float lastCycle = 0, nextCycle = 0, bass = 0, mid = 0;

    void renderTables(int n) {
        const float low = 1 - std::exp(-2 * kPi * 170 / sr);
        const float high = 1 - std::exp(-2 * kPi * 1150 / sr);
        for (int i = 0; i < n; ++i) {
            float t = (float)(i + 1) / n;
            float step = std::max(0.f, rpm.at(i,n) * pitch.at(i,n)) / (120.f * sr);
            float u = (float)phase;
            float drift = lastCycle + (nextCycle - lastCycle) * u*u*(3-2*u);
            float variation = .55f * clamp01(life.at(i,n)) * drift;
            float x = 0;
            for (const auto& L : loops) {
                float w = L.w0 + (L.w1 - L.w0) * t;
                if (w > 0) x += w * L.gain * L.table.read(phase, step, variation);
            }
            // Split after interpolation so the crossover frequencies stay fixed in Hz.
            bass += low * (x - bass);
            mid += high * (x - mid);
            float edge = clampf(bite.at(i,n), 0.f, 2.f) - 1;
            out[i] = (bass + (1 + .45f * edge) * std::max(0.f, mids.at(i,n)) * (mid - bass)
                           + (1 + edge) * std::max(0.f, highs.at(i,n)) * (x - mid)) * gain.at(i,n);
            phase += step;
            if (phase >= 1) {
                phase -= std::floor(phase);
                lastCycle = nextCycle;
                nextCycle = rnd.white();
            }
        }
    }

    static float cubic(const std::vector<float>& d, double pos) {
        const size_t n = d.size();
        double fl = std::floor(pos);
        long i = (long)fl;
        float t = (float)(pos - fl);
        auto at = [&](long k) { k %= (long)n; if (k < 0) k += (long)n; return d[(size_t)k]; };
        float xm = at(i - 1), x0 = at(i), x1 = at(i + 1), x2 = at(i + 2);
        float c1 = 0.5f * (x1 - xm), c2 = xm - 2.5f * x0 + 2.f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
        return ((c3 * t + c2) * t + c1) * t + x0;
    }

    void weights() {
        float lr = std::log(std::max(50.f, rpm.cur * std::max(0.01f, pitch.cur)));
        size_t n = loops.size();
        for (auto& L : loops) { L.w0 = L.w1; L.w1 = 0; }
        if (lr <= loops[0].lrpm) loops[0].w1 = 1;
        else if (lr >= loops[n - 1].lrpm) loops[n - 1].w1 = 1;
        else for (size_t i = 0; i + 1 < n; ++i) if (lr >= loops[i].lrpm && lr < loops[i + 1].lrpm) {
            float u = (lr - loops[i].lrpm) / (loops[i + 1].lrpm - loops[i].lrpm);
            // blend: how much of the gap the two share, about its middle (1: all of it; less: each
            // plays alone longer -- two takes at one pitch partly cancel each other's harmonics)
            const float bw = clampf(blend.cur, 0.02f, 1.f);
            u = clampf((u - 0.5f) / bw + 0.5f, 0.f, 1.f);
            if (mode == WAVETABLE) {
                loops[i].w1 = 1 - u;
                loops[i+1].w1 = u;
                break;
            }
            loops[i].w1 = std::cos(u * kPi * 0.5f);
            loops[i + 1].w1 = std::sin(u * kPi * 0.5f);
        }
    }

    void wander(Loop& L, int n) {   // a slow random glide of pitch (+-0.3 %) and level (+-10 %), scaled by life
        L.wobT -= (float)n / sr;
        if (L.wobT <= 0) { L.tgtP = wob.white(); L.tgtL = wob.white(); L.wobT = wob.uniform(0.8f, 2.0f); }
        float k = 1.f - std::exp(-(float)n / (sr * 0.6f));
        L.wobP += (L.tgtP - L.wobP) * k;
        L.wobL += (L.tgtL - L.wobL) * k;
    }

    void process(int n) override {
        std::fill(out.begin(), out.begin() + n, 0.f);
        weights();
        if (mode == WAVETABLE) return renderTables(n);
        const bool silent = gain.prev == 0.f && gain.cur == 0.f;
        // life: one wander for all the recordings (each its own would drift two neighbours apart in
        // pitch while they're crossfaded: a beat)
        if (!loops.empty()) wander(loops[0], n);
        if (sync) {   // the cycle count runs on whether anything is heard or not: every recording stays in step with it
            ph.resize(n);
            for (int i = 0; i < n; ++i) {
                ph[i] = phase;
                phase += std::max(0.f, rpm.at(i, n) * pitch.at(i, n)) / (120.0 * sr);
            }
        }
        for (auto& L : loops) {
            const LoopAnalysis& A = *L.a;
            const float lf = std::max(0.f, life.cur);
            const float pw = 1.f + 0.003f * lf * loops[0].wobP, lv = (1.f + 0.1f * lf * loops[0].wobL) * L.gain;
            const double srcStep = (double)A.rate / sr;
            const double L0 = (double)A.data.size();
            L.ptr += srcStep * n;
            L.ptr = std::fmod(L.ptr, L0);
            if (silent || (L.w0 < 1e-4f && L.w1 < 1e-4f)) {   // not heard: keep time, make nothing
                for (auto& g : L.grains) g.on = false;
                continue;
            }
            if (mode == TAPE && sync) {
                const double per = L0 / L.ncyc;   // source samples an engine cycle
                for (int i = 0; i < n; ++i) {
                    float t = (float)(i + 1) / n, w = (L.w0 + (L.w1 - L.w0) * t) * lv * gain.at(i, n);
                    out[i] += cubic(A.data, std::fmod(ph[i], L.ncyc) * per) * w;
                }
            } else if (mode == TAPE) {
                double ref = A.rpm;
                for (int i = 0; i < n; ++i) {
                    float t = (float)(i + 1) / n, w = (L.w0 + (L.w1 - L.w0) * t) * lv * gain.at(i, n);
                    out[i] += cubic(A.data, L.tape) * w;
                    L.tape += srcStep * ratio(std::max(0.f, rpm.at(i, n) * pitch.at(i, n)) * pw, ref, follow.at(i, n));
                    if (L.tape >= L0) L.tape -= L0;
                }
            } else if (mode == GRAINS) {
                const double T0 = A.firing;                       // source samples a firing
                const double fRec = A.rate / T0;                  // firings a second in the recording
                const float fm = clampf(formant.cur, 0.f, 1.f);
                for (int i = 0; i < n; ++i) {
                    float r = std::max(1.f, rpm.at(i, n) * pitch.at(i, n)) * pw;
                    double F = fRec * ratio(r, A.rpm, follow.at(i, n));   // firings a second now
                    double step = F / sr;
                    L.clk += step;
                    if (L.clk >= 1.0) {
                        L.clk -= 1.0;
                        double late = std::min(1.0, L.clk / step); // samples since the true start
                        double speed = srcStep * std::pow(F / fRec, 1.0 - fm);
                        double len = grainLen * T0 / speed;        // output samples
                        double overlap = len * step;
                        double sc = scatter.at(i, n) * rnd.white();
                        double p = std::round((L.ptr + sc * T0) / T0) * T0;
                        int slot = 0;
                        float oldest = -1;
                        for (int k = 0; k < NG; ++k) {
                            if (!L.grains[k].on) { slot = k; oldest = 1e30f; break; }
                            if (L.grains[k].age > oldest) { oldest = L.grains[k].age; slot = k; }
                        }
                        Grain& g = L.grains[slot];
                        g.on = true;
                        g.pos = std::fmod(p + late * speed, L0);
                        if (g.pos < 0) g.pos += L0;
                        g.speed = speed;
                        g.age = (float)late;
                        g.len = (float)len;
                        g.g = (float)(2.0 / std::max(0.5, overlap));
                    }
                    float s = 0;
                    for (auto& g : L.grains) {
                        if (!g.on) continue;
                        float u = g.age / g.len;
                        if (u >= 1.f) { g.on = false; continue; }
                        s += cubic(A.data, g.pos) * (0.5f - 0.5f * std::cos(2.f * kPi * u)) * g.g;
                        g.pos += g.speed;
                        if (g.pos >= L0) g.pos -= L0;
                        g.age += 1.f;
                    }
                    float t = (float)(i + 1) / n;
                    out[i] += s * (L.w0 + (L.w1 - L.w0) * t) * lv * gain.at(i, n);
                }
            } else {
                renderOrders(L, A, n, pw, lv);
            }
        }
    }

    // the recording's cycles, one after another, each as its Fourier series: order k at k x the
    // cycle rate. Coefficients glide from each cycle's middle to the next's.
    void renderOrders(Loop& L, const LoopAnalysis& A, int n, float pw, float lv) {
        const int K = A.K;
        const float fc = (float)(A.rpm / 120.0 * ratio(std::max(1.f, rpm.cur * pitch.cur) * pw, A.rpm, follow.cur));   // cycles a second
        const float ratio = fc / A.cycleHz();
        const float fm = clampf(formant.cur, 0.f, 1.f), stc = clamp01(steady.cur), hf = std::max(0.f, half.cur);
        int kPlay = std::min(K, (int)(0.45f * sr / fc));
        std::copy(L.og.begin(), L.og.end(), L.og0.begin());   // the gains glide from last block's
        // each order's gain: the recording's envelope where the order lands now, over where it was
        // (formant: the resonances stay put), half orders, and a fade before Nyquist
        for (int k = 0; k < kPlay; ++k) {
            float q = (k + 1) * ratio;
            float e;
            if (q >= K) e = A.env[K];
            else { int i0 = (int)q; float f = q - i0; e = A.env[i0] + (A.env[i0 + 1] - A.env[i0]) * f; }
            float g = fm > 0 ? std::pow(e / std::max(1e-9f, A.env[k + 1]), fm) : 1.f;
            g = std::min(g, 8.f);
            if ((k & 1) == 0) g *= hf;                                       // odd multiples of the cycle rate
            float fk = (k + 1) * fc / sr;
            if (fk > 0.40f) g *= clamp01((0.45f - fk) / 0.05f);
            L.og[k] = g;
        }
        for (int k = kPlay; k < K; ++k) L.og[k] = 0.f;
        if (!L.ogInit) { std::copy(L.og.begin(), L.og.end(), L.og0.begin()); L.ogInit = true; }
        const double dph = (double)fc / sr;
        auto coefAt = [&](double pos, int k) {
            double t = pos - 0.5;
            double fl = std::floor(t);
            int c0 = (int)fl % A.nCycles;
            if (c0 < 0) c0 += A.nCycles;
            int c1 = (c0 + 1) % A.nCycles;
            float w = (float)(t - fl);
            std::complex<float> v = A.coef[(size_t)c0 * K + k] * (1.f - w) + A.coef[(size_t)c1 * K + k] * w;
            return v * (1.f - stc) + A.mean[k] * stc;
        };
        for (int k = kPlay; k < K && L.og0[k] > 0.f; ++k) kPlay = k + 1;   // fading out
        constexpr int SUB = 32;
        for (int b = 0; b < n; b += SUB) {
            int m = std::min(SUB, n - b);
            double p0 = L.cyc, p1 = L.cyc + dph * m;
            std::complex<double> z1 = std::polar(1.0, 2 * M_PI * (p0 - std::floor(p0))), w1 = std::polar(1.0, 2 * M_PI * dph);
            std::complex<double> z = 1.0, w = 1.0;
            for (int k = 0; k < kPlay; ++k) {
                z *= z1;
                w *= w1;
                float g0 = L.og0[k] + (L.og[k] - L.og0[k]) * ((float)b / n), g1 = L.og0[k] + (L.og[k] - L.og0[k]) * ((float)(b + m) / n);
                std::complex<float> a = coefAt(p0, k) * g0, e = coefAt(p1, k) * g1;
                L.cr[k] = a.real(); L.ci[k] = a.imag();
                L.dcr[k] = (e.real() - a.real()) / m; L.dci[k] = (e.imag() - a.imag()) / m;
                L.zr[k] = (float)z.real(); L.zi[k] = (float)z.imag();
                L.wr[k] = (float)w.real(); L.wi[k] = (float)w.imag();
            }
            float* cr = L.cr.data(); float* ci = L.ci.data(); float* dcr = L.dcr.data(); float* dci = L.dci.data();
            float* zr = L.zr.data(); float* zi = L.zi.data(); const float* wr = L.wr.data(); const float* wi = L.wi.data();
            for (int i = 0; i < m; ++i) {
                float s = 0;
#pragma omp simd reduction(+ : s)
                for (int k = 0; k < kPlay; ++k) {
                    s += cr[k] * zr[k] - ci[k] * zi[k];
                    float nr = zr[k] * wr[k] - zi[k] * wi[k];
                    zi[k] = zr[k] * wi[k] + zi[k] * wr[k];
                    zr[k] = nr;
                    cr[k] += dcr[k];
                    ci[k] += dci[k];
                }
                int j = b + i;
                float t = (float)(j + 1) / n;
                out[j] += s * (L.w0 + (L.w1 - L.w0) * t) * lv * gain.at(j, n);
            }
            L.cyc = std::fmod(p1, (double)A.nCycles);
        }
    }
};

struct FilterN : Node {
    int mode = 0;   // lowpass, highpass, bandpass, peak, lowshelf, highshelf
    int stages = 1;
    Param freq, q, gain;
    Biq b[4];
    void process(int n) override {
        const float* x = in(0);
        for (int s = 0; s < n; s += RETUNE) {
            int e = std::min(n, s + RETUNE), mid = (s + e) / 2;
            float f = freq.at(mid, n), qq = std::max(0.05f, q.at(mid, n)), db = gain.at(mid, n);
            for (int k = 0; k < stages; ++k) {
                switch (mode) {
                    case 1: b[k].highPass(f, qq, sr); break;
                    case 2: b[k].bandPass(f, qq, sr); break;
                    case 3: b[k].peak(f, qq, db, sr); break;
                    case 4: b[k].lowShelf(f, qq, db, sr); break;
                    case 5: b[k].highShelf(f, qq, db, sr); break;
                    default: b[k].lowPass(f, qq, sr);
                }
            }
            for (int i = s; i < e; ++i) {
                float y = x ? x[i] : 0.f;
                for (int k = 0; k < stages; ++k) y = b[k].process(y);
                out[i] = y;
            }
        }
    }
};

// a bank of ringing modes at freq times each ratio (a pipe, a body, a bell)
struct ResonatorN : Node {
    std::vector<float> ratios{1.f}, levels;
    std::vector<Resonator> res;
    Param freq, decay, gain;
    void process(int n) override {
        const float* x = in(0);
        for (int s = 0; s < n; s += RETUNE) {
            int e = std::min(n, s + RETUNE), mid = (s + e) / 2;
            float f = freq.at(mid, n), d = std::max(1e-4f, decay.at(mid, n));
            for (size_t k = 0; k < res.size(); ++k) res[k].set(f * ratios[k], d, sr);
            for (int i = s; i < e; ++i) {
                float xi = x ? x[i] : 0.f, y = 0;
                for (size_t k = 0; k < res.size(); ++k) y += res[k].process(xi) * levels[k];
                out[i] = y * gain.at(i, n);
            }
        }
    }
};

// a shaper is only symmetric about zero, so its input loses its DC first (all-positive firing
// pulses through a lowpass would otherwise sit it far up one side: pinned, and deaf to its drive)
struct ShaperN : Node {
    int mode = 0;   // tanh, fold, asym, hard, soft
    bool dcBlock = true;
    float dcR = 0.999f, dcX = 0, dcY = 0;
    Param drive, bias, mix, gain;
    void process(int n) override {
        const float* x = in(0);
        for (int i = 0; i < n; ++i) {
            float xi = x ? x[i] : 0.f, d = drive.at(i, n), y;
            if (dcBlock) { float hp = xi - dcX + dcR * dcY; dcX = xi; dcY = hp; xi = hp; }
            switch (mode) {
                case 1: y = sin1(d * xi * 0.25f); break;
                case 2: { float bb = bias.at(i, n); y = std::tanh(d * xi + bb) - std::tanh(bb); break; }
                case 3: y = clampf(d * xi, -1.f, 1.f); break;
                case 4: {   // a game engine's distortion: drive is its level 0..1 (0.1 gentle, 0.9 hard)
                    float k = 2.f * clampf(d, 0.f, 0.99f) / (1.f - clampf(d, 0.f, 0.99f));
                    y = (1.f + k) * xi / (1.f + k * std::fabs(xi)); break;
                }
                default: y = std::tanh(d * xi);
            }
            float m = clamp01(mix.at(i, n));
            out[i] = (xi + (y - xi) * m) * gain.at(i, n);
        }
    }
};

// a compressor: above the threshold, the level rises only 1/ratio as fast. Fast settings (attack under a
// millisecond, release ~10 ms) work inside each engine cycle: every firing comes out as hard as the
// loudest, the dense, driven sound of a racing game's engine mix
struct CompressorN : Node {
    Param threshold, ratio, attack, release, makeup, gain;
    float env = 0;
    void process(int n) override {
        const float* x = in(0);
        for (int i = 0; i < n; ++i) {
            float xi = x ? x[i] : 0.f, a = std::fabs(xi);
            float t = (a > env ? attack.at(i, n) : release.at(i, n)) * 0.001f;
            float k = t > 0 ? std::exp(-1.f / (t * sr)) : 0.f;
            env = a + (env - a) * k;
            float over = 20.f * std::log10(env + 1e-9f) - threshold.at(i, n);
            float r = std::max(1.f, ratio.at(i, n));
            float gr = over > 0 ? over * (1.f - 1.f / r) : 0.f;
            out[i] = xi * std::pow(10.f, (makeup.at(i, n) - gr) / 20.f) * gain.at(i, n);
        }
    }
};

// a delay line with damped feedback: short times make combs (pipes, metallic rings), longer echoes
struct DelayN : Node {
    std::vector<float> buf;
    size_t w = 0;
    float z = 0;
    Param time, feedback, mix, damp, gain;
    void process(int n) override {
        const float* x = in(0);
        const size_t size = buf.size();
        float a = damp.cur >= sr * 0.45f ? 1.f : 1.f - std::exp(-2.f * kPi * std::max(10.f, damp.cur) / sr);
        for (int i = 0; i < n; ++i) {
            // the read position, in double and wrapped by its whole part: in float, a position a hair
            // below 0 plus the size rounds to the size itself -- one past the end
            double d = clampf(time.at(i, n) * 0.001f * sr, 1.f, (float)size - 2.f);
            double rp = (double)w - d;
            if (rp < 0) rp += (double)size;
            size_t r0 = (size_t)rp;
            float f = (float)(rp - (double)r0);
            if (r0 >= size) r0 -= size;
            size_t r1 = r0 + 1 < size ? r0 + 1 : 0;
            float y = buf[r0] + (buf[r1] - buf[r0]) * f;
            z += (y - z) * a;
            float xi = x ? x[i] : 0.f;
            buf[w] = xi + clampf(feedback.at(i, n), -0.99f, 0.99f) * z;
            w = w + 1 < buf.size() ? w + 1 : 0;
            float m = clamp01(mix.at(i, n));
            out[i] = (xi * (1 - m) + y * m) * gain.at(i, n);
        }
    }
};

// gain, and ring / amplitude modulation by its mod input: in * gain * (bias + mod)
struct AmpN : Node {
    Param gain, bias;
    void process(int n) override {
        const float* x = in(0);
        const float* m = in(1);
        for (int i = 0; i < n; ++i) {
            float xi = x ? x[i] : 0.f;
            out[i] = xi * gain.at(i, n) * (m ? bias.at(i, n) + m[i] : 1.f);
        }
    }
};

// a stack of partials at freq x each ratio, each a few detuned voices wide: chords, pads, the
// layered tones of an electric drive sound
struct StackN : Node {
    int shape = 0;   // sine, saw, triangle, square
    int voices = 1;
    std::vector<float> ratios{1.f}, levels;
    std::vector<double> ph;
    Param freq, spread, gain;
    void process(int n) override {
        const size_t np = ratios.size();
        float lsum = 0;
        for (float l : levels) lsum += std::fabs(l);
        const float norm = 1.f / std::max(1.f, lsum) / std::sqrt((float)voices);
        for (int i = 0; i < n; ++i) {
            const float f = std::max(0.f, freq.at(i, n)), sp = spread.at(i, n);
            float y = 0;
            for (size_t k = 0; k < np; ++k) {
                for (int u = 0; u < voices; ++u) {
                    // the voices spread evenly across +-spread/2 cents
                    float c = voices > 1 ? sp * ((float)u / (voices - 1) - 0.5f) : 0.f;
                    double dt = std::min(0.49, (double)f * ratios[k] * std::exp2(c / 1200.f) / sr);
                    double& p = ph[k * voices + u];
                    p += dt;
                    p -= std::floor(p);
                    float w;
                    switch (shape) {
                        case 1: w = saw(p, dt); break;
                        case 2: w = (float)(4 * std::fabs(p - 0.5) - 1); break;
                        case 3: { double p2 = p + 0.5; p2 -= std::floor(p2); w = saw(p, dt) - saw(p2, dt); break; }
                        default: w = sin1(p);
                    }
                    y += w * levels[k];
                }
            }
            out[i] = y * norm * gain.at(i, n);
        }
    }
};

// how loud its input is, as a signal: to feed an amp's mod (ducking, a swell that follows a layer)
struct FollowN : Node {
    float env = 0;
    Param attack, release, gain;
    void process(int n) override {
        const float* x = in(0);
        const float a = 1.f - std::exp(-1.f / (std::max(1e-4f, attack.cur) * sr));
        const float r = 1.f - std::exp(-1.f / (std::max(1e-4f, release.cur) * sr));
        for (int i = 0; i < n; ++i) {
            float v = std::fabs(x ? x[i] : 0.f);
            env += (v - env) * (v > env ? a : r);
            out[i] = env * gain.at(i, n);
        }
    }
};

// a small room or space: four damped delay lines feeding each other (a feedback delay network),
// size scaling their lengths and decay the time to fall 60 dB
struct SpaceN : Node {
    static constexpr int L = 4;
    static constexpr float BASE_MS[L] = {29.7f, 37.1f, 41.1f, 43.7f};
    std::vector<float> buf[L];
    size_t w[L] = {0, 0, 0, 0};
    float z[L] = {0, 0, 0, 0};
    float sizeMax = 2;
    Param size, decay, damp, mix, gain;
    void process(int n) override {
        const float* x = in(0);
        const float sz = clampf(size.cur, 0.05f, sizeMax);
        size_t d[L];
        float g[L];
        const float rt = std::max(0.05f, decay.cur);
        for (int k = 0; k < L; ++k) {
            d[k] = std::min(buf[k].size() - 1, (size_t)std::max(1.f, BASE_MS[k] * 0.001f * sr * sz));
            g[k] = std::pow(10.f, -3.f * ((float)d[k] / sr) / rt);   // -60 dB over decay seconds
        }
        const float a = damp.cur >= sr * 0.45f ? 1.f : 1.f - std::exp(-2.f * kPi * std::max(50.f, damp.cur) / sr);
        for (int i = 0; i < n; ++i) {
            float xi = x ? x[i] : 0.f, y[L];
            for (int k = 0; k < L; ++k) {
                size_t rp = w[k] >= d[k] ? w[k] - d[k] : w[k] + buf[k].size() - d[k];
                z[k] += (buf[k][rp] - z[k]) * a;
                y[k] = z[k] * g[k];
            }
            // a Householder mix: every line into every other, energy kept
            const float h = 0.5f * (y[0] + y[1] + y[2] + y[3]);
            for (int k = 0; k < L; ++k) {
                buf[k][w[k]] = xi + y[k] - h;
                w[k] = w[k] + 1 < buf[k].size() ? w[k] + 1 : 0;
            }
            float wet = 0.5f * (y[0] - y[1] + y[2] - y[3]);
            float m = clamp01(mix.at(i, n));
            out[i] = (xi * (1 - m) + wet * m) * gain.at(i, n);
        }
    }
};
constexpr float SpaceN::BASE_MS[SpaceN::L];

// into the stereo mix: pan -1 (left) .. 1 (right); centred it's full level in both
struct OutputN : Node {
    Param gain, pan;
    float* L = nullptr;
    float* R = nullptr;
    void process(int n) override {
        const float* x = in(0);
        if (!x) return;
        for (int i = 0; i < n; ++i) {
            float y = x[i] * gain.at(i, n), p = clampf(pan.at(i, n), -1.f, 1.f);
            L[i] += y * std::min(1.f, 1.f - p);
            R[i] += y * std::min(1.f, 1.f + p);
        }
    }
};

std::unique_ptr<Node> makeNode(const std::string& type, Builder& b, int sr, const std::string& id, const std::string& baseDir) {
    std::unique_ptr<Node> node;
    auto P = [&](Node& nd, Param& p, const char* k, float def) { b.param(nd.params, p, k, def); };
    if (type == "osc") {
        auto n = std::make_unique<OscN>();
        n->shape = (OscN::Shape)b.choice("shape", {"sine", "saw", "square", "pulse", "triangle"});
        P(*n, n->freq, "freq", 100); P(*n, n->ratio, "ratio", 1); P(*n, n->detune, "detune", 0);
        P(*n, n->gain, "gain", 1); P(*n, n->pw, "pw", 0.5f); P(*n, n->fm, "fmAmount", 0);
        n->ph = b.number("phase", 0);
        n->portNames = {"fm"};
        node = std::move(n);
    } else if (type == "noise") {
        auto n = std::make_unique<NoiseN>((int32_t)b.number("seed", seedOf(id)));
        n->color = b.choice("color", {"white", "pink", "brown"});
        P(*n, n->gain, "gain", 1);
        node = std::move(n);
    } else if (type == "pulses") {
        auto n = std::make_unique<PulsesN>((int32_t)b.number("seed", seedOf(id)));
        P(*n, n->freq, "freq", 50); P(*n, n->gain, "gain", 1); P(*n, n->decay, "decay", 0.004f); P(*n, n->attack, "attack", 0);
        P(*n, n->jitter, "jitter", 0); P(*n, n->ampJitter, "ampJitter", 0); P(*n, n->noise, "noise", 0);
        P(*n, n->skip, "skip", 0); P(*n, n->boost, "boost", 0); P(*n, n->boostGain, "boostGain", 4); P(*n, n->boostDecay, "boostDecay", 0);
        n->pattern = b.numbers("pattern", {1.f});
        node = std::move(n);
    } else if (type == "firings") {
        auto n = std::make_unique<FiringsN>((int32_t)b.number("seed", seedOf(id)));
        P(*n, n->freq, "freq", 50); P(*n, n->gain, "gain", 1); P(*n, n->jitter, "jitter", 0); P(*n, n->ampJitter, "ampJitter", 0);
        n->pattern = b.numbers("pattern", {1.f});
        node = std::move(n);
    } else if (type == "misfire") {
        auto n = std::make_unique<MisfireN>((int32_t)b.number("seed", seedOf(id)));
        P(*n, n->chance, "chance", 0.1f);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "pops") {
        auto n = std::make_unique<PopsN>((int32_t)b.number("seed", seedOf(id)));
        P(*n, n->chance, "chance", 0.05f); P(*n, n->gain, "gain", 4);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "burst") {
        auto n = std::make_unique<BurstN>((int32_t)b.number("seed", seedOf(id)));
        P(*n, n->gain, "gain", 1); P(*n, n->decay, "decay", 0.004f); P(*n, n->attack, "attack", 0); P(*n, n->noise, "noise", 0);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "sample") {
        auto n = std::make_unique<SamplerN>();
        std::string file = b.str("file");
        n->loop = b.flag("loop", true);
        n->on = b.events("on");
        n->playing = !n->on;   // triggered samples wait for their event
        P(*n, n->rate, "rate", 1); P(*n, n->gain, "gain", 1);
        if (file.empty()) b.fail("file: the WAV to play");
        else {
            std::vector<float> l, r;
            int rate = sr;
            std::string path = file[0] == '/' || baseDir.empty() ? file : baseDir + "/" + file;
            if (!readWavStereo(path, l, r, &rate) || l.empty()) b.fail("file: can't read '" + path + "' (a 16-bit PCM WAV)");
            n->data.resize(l.size());
            for (size_t i = 0; i < l.size(); ++i) n->data[i] = 0.5f * (l[i] + r[i]);
            n->rateScale = (double)rate / sr;
        }
        node = std::move(n);
    } else if (type == "loops") {
        auto n = std::make_unique<LoopsN>((int32_t)b.number("seed", seedOf(id)));
        n->mode = (LoopsN::Mode)b.choice("mode", {"grains", "orders", "tape", "wavetable"});
        int cyl = (int)clampf((float)b.number("cylinders", 2), 1, 16);
        n->grainLen = clampf((float)b.number("grain", 2), 1, 8);
        int maxOrders = (int)clampf((float)b.number("orders", 512), 8, 2048);
        b.paramSrc(n->params, n->rpm, "rpm", "rpm");
        P(*n, n->pitch, "pitch", 1); P(*n, n->gain, "gain", 1); P(*n, n->formant, "formant", 0.6f);
        P(*n, n->scatter, "scatter", 2); P(*n, n->life, "life", 1); P(*n, n->steady, "steady", 0); P(*n, n->half, "half", 1);
        P(*n, n->follow, "follow", 1); P(*n, n->blend, "blend", 1);
        LoopOptions opt;
        opt.cylinders = cyl;
        opt.maxOrders = n->mode == LoopsN::ORDERS ? maxOrders : 0;
        P(*n, n->bite, "bite", 1); P(*n, n->mids, "mids", 1); P(*n, n->highs, "highs", 1);
        if (n->mode == LoopsN::WAVETABLE) opt.maxOrders = std::min(maxOrders, CycleTable::orders);
        opt.findRevs = n->mode != LoopsN::TAPE;
        n->sync = b.flag("sync", false);
        if (n->sync && n->mode != LoopsN::TAPE) b.fail("sync: only for mode tape");
        opt.seam = !n->sync;
        opt.clean = clamp01((float)b.number("clean", 0));
        opt.near = b.flag("exact", false) ? 0.015f : 0.1f;
        const json::Value* set = b.raw("loops");
        if (!set || !set->isArr() || set->arr.empty()) b.fail("loops: a list of recordings, [{\"file\": \"on_3000.wav\", \"rpm\": 3000}, ...]");
        else {
            // check every entry, then measure the recordings side by side (each takes a while, once)
            std::vector<std::future<std::pair<std::shared_ptr<const LoopAnalysis>, std::string>>> jobs;
            std::vector<float> gains;
            for (size_t i = 0; i < set->arr.size() && b.ok(); ++i) {
                const json::Value& e = set->arr[i];
                std::string where = "loops[" + std::to_string(i) + "]: ";
                const json::Value* f = e.isObj() ? e.get("file") : nullptr;
                const json::Value* r = e.isObj() ? e.get("rpm") : nullptr;
                const json::Value* g = e.isObj() ? e.get("gain") : nullptr;
                if (!f || !f->isStr() || f->str.empty() || !r || !r->isNum()) { b.fail(where + "{\"file\": WAV, \"rpm\": the revs it was recorded at, \"gain\": optional}"); break; }
                for (auto& kv : e.obj) if (kv.first != "file" && kv.first != "rpm" && kv.first != "gain" && kv.first[0] != '_') { b.fail(where + "unknown field '" + kv.first + "' (it has: file, rpm, gain)"); break; }
                std::string path = f->str[0] == '/' || baseDir.empty() ? f->str : baseDir + "/" + f->str;
                float rpmLabel = (float)r->num;
                gains.push_back(g && g->isNum() ? (float)g->num : 1.f);
                jobs.push_back(std::async(std::launch::async, [path, rpmLabel, opt] {
                    std::string err;
                    auto a = analyseLoop(path, rpmLabel, opt, &err);
                    return std::make_pair(a, err);
                }));
            }
            std::vector<std::shared_ptr<const LoopAnalysis>> found;
            for (size_t i = 0; i < jobs.size(); ++i) {
                auto res = jobs[i].get();
                if (!res.first) b.fail("loops[" + std::to_string(i) + "]: " + res.second);
                found.push_back(res.first);
            }
            for (size_t i = 0; i < found.size() && b.ok(); ++i) {
            auto a = found[i];
            LoopsN::Loop L;
            L.a = a;
            if (n->mode == LoopsN::WAVETABLE) L.table.build(*a);
            L.gain = gains[i];
            L.lrpm = std::log(a->rpm);
            L.ncyc = std::max(1.0, std::round(a->rpm * ((double)a->data.size() / a->rate) / 120.0));
            L.ptr = rnd01(seedOf(id) + (int32_t)i) * a->data.size();
            int K = std::max(1, a->K);
            for (auto* v : {&L.cr, &L.ci, &L.dcr, &L.dci, &L.zr, &L.zi, &L.wr, &L.wi, &L.og, &L.og0}) v->assign(K, 0.f);
            n->loops.push_back(std::move(L));
            }
        }
        std::sort(n->loops.begin(), n->loops.end(), [](const LoopsN::Loop& x, const LoopsN::Loop& y) { return x.lrpm < y.lrpm; });
        node = std::move(n);
    } else if (type == "sweep") {
        auto n = std::make_unique<SweepN>((int32_t)b.number("seed", seedOf(id)));
        b.paramSrc(n->params, n->rpm, "rpm", "rpm");
        P(*n, n->gain, "gain", 1); P(*n, n->xfade, "xfade", 0.05f); P(*n, n->walk, "walk", 2);
        std::string file = b.str("file"), cycles = b.str("cycles");
        auto full = [&](const std::string& f) { return f[0] == '/' || baseDir.empty() ? f : baseDir + "/" + f; };
        if (file.empty()) b.fail("file: the sweep's WAV");
        else if (cycles.empty()) b.fail("cycles: a text file, the sample where each engine cycle starts, one a line");
        else {
            std::vector<float> l, r;
            int rate = sr;
            if (!readWavStereo(full(file), l, r, &rate) || l.size() < 4096) b.fail("file: can't read '" + full(file) + "' (a 16-bit PCM WAV)");
            else {
                n->data.resize(l.size());
                for (size_t i = 0; i < l.size(); ++i) n->data[i] = 0.5f * (l[i] + r[i]);
                n->rate = rate;
                std::ifstream in(full(cycles));
                std::vector<double> at;
                double v;
                while (in >> v) if (v >= 0 && v < (double)l.size()) at.push_back(v);
                if (at.size() < 8) b.fail("cycles: can't read '" + full(cycles) + "' (at least 8 positions, one a line)");
                else {
                    for (size_t i = 0; i + 1 < at.size(); ++i) {
                        n->start.push_back(at[i]);
                        n->len.push_back(at[i + 1] - at[i]);
                    }
                    // each cycle's revs, from its length and its neighbours' (a marker a sample out moves one)
                    const size_t C = n->len.size();
                    for (size_t i = 0; i < C; ++i) {
                        size_t a = i > 2 ? i - 2 : 0, z = std::min(C, i + 3);
                        double m = 0;
                        for (size_t k = a; k < z; ++k) m += n->len[k];
                        m /= (double)(z - a);
                        n->byRpm.push_back({(float)std::log(rate * 120.0 / m), (int)i});
                    }
                    std::sort(n->byRpm.begin(), n->byRpm.end());
                }
            }
        }
        node = std::move(n);
    } else if (type == "filter") {
        auto n = std::make_unique<FilterN>();
        n->mode = b.choice("mode", {"lowpass", "highpass", "bandpass", "peak", "lowshelf", "highshelf"});
        n->stages = (int)clampf((float)b.number("stages", 1), 1, 4);
        P(*n, n->freq, "freq", 1000); P(*n, n->q, "q", 0.707f); P(*n, n->gain, "gain", 0);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "resonator") {
        auto n = std::make_unique<ResonatorN>();
        n->ratios = b.numbers("ratios", {1.f});
        n->levels = b.numbers("levels", std::vector<float>(n->ratios.size(), 1.f));
        if (n->levels.size() != n->ratios.size()) b.fail("levels: one per ratio");
        n->levels.resize(n->ratios.size(), 1.f);
        n->res.resize(n->ratios.size());
        P(*n, n->freq, "freq", 200); P(*n, n->decay, "decay", 0.05f); P(*n, n->gain, "gain", 1);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "compressor") {
        auto n = std::make_unique<CompressorN>();
        P(*n, n->threshold, "threshold", -20); P(*n, n->ratio, "ratio", 4); P(*n, n->attack, "attack", 1);
        P(*n, n->release, "release", 50); P(*n, n->makeup, "makeup", 0); P(*n, n->gain, "gain", 1);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "shaper") {
        auto n = std::make_unique<ShaperN>();
        n->mode = b.choice("mode", {"tanh", "fold", "asym", "hard", "soft"});
        n->dcBlock = b.flag("dcblock", true);
        n->dcR = std::exp(-2.f * kPi * 10.f / sr);
        P(*n, n->drive, "drive", 1); P(*n, n->bias, "bias", 0.3f); P(*n, n->mix, "mix", 1); P(*n, n->gain, "gain", 1);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "delay") {
        auto n = std::make_unique<DelayN>();
        float maxMs = (float)b.number("max", 100);
        n->buf.assign((size_t)std::max(4.f, maxMs * 0.001f * sr + 4), 0.f);
        P(*n, n->time, "time", 10); P(*n, n->feedback, "feedback", 0); P(*n, n->mix, "mix", 1);
        P(*n, n->damp, "damp", 20000); P(*n, n->gain, "gain", 1);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "amp") {
        auto n = std::make_unique<AmpN>();
        P(*n, n->gain, "gain", 1); P(*n, n->bias, "bias", 0);
        n->portNames = {"in", "mod"};
        node = std::move(n);
    } else if (type == "stack") {
        auto n = std::make_unique<StackN>();
        n->shape = b.choice("shape", {"sine", "saw", "triangle", "square"});
        n->voices = (int)clampf((float)b.number("voices", 1), 1, 4);
        n->ratios = b.numbers("ratios", {1.f, 2.f, 3.f});
        if (n->ratios.empty() || n->ratios.size() > 16) b.fail("ratios: 1 to 16 of them");
        n->levels = b.numbers("levels", std::vector<float>(n->ratios.size(), 1.f));
        if (n->levels.size() != n->ratios.size()) b.fail("levels: one per ratio");
        n->levels.resize(n->ratios.size(), 1.f);
        n->ph.resize(n->ratios.size() * n->voices);
        // staggered starting phases, so the partials don't all start at once (a click, a buzz)
        uint32_t h = (uint32_t)seedOf(id);
        for (auto& p : n->ph) { h = h * 1664525u + 1013904223u; p = (h >> 8) / 16777216.0; }
        P(*n, n->freq, "freq", 110); P(*n, n->spread, "spread", 0); P(*n, n->gain, "gain", 1);
        node = std::move(n);
    } else if (type == "follow") {
        auto n = std::make_unique<FollowN>();
        P(*n, n->attack, "attack", 0.005f); P(*n, n->release, "release", 0.1f); P(*n, n->gain, "gain", 1);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "space") {
        auto n = std::make_unique<SpaceN>();
        n->sizeMax = clampf((float)b.number("maxSize", 2), 0.1f, 8);
        for (auto& bf : n->buf) bf.assign((size_t)(SpaceN::BASE_MS[3] * 0.001f * sr * n->sizeMax) + 4, 0.f);
        P(*n, n->size, "size", 0.5f); P(*n, n->decay, "decay", 0.8f); P(*n, n->damp, "damp", 6000);
        P(*n, n->mix, "mix", 0.3f); P(*n, n->gain, "gain", 1);
        n->portNames = {"in"};
        node = std::move(n);
    } else if (type == "output") {
        auto n = std::make_unique<OutputN>();
        P(*n, n->gain, "gain", 1); P(*n, n->pan, "pan", 0);
        n->portNames = {"in"};
        node = std::move(n);
    } else {
        b.fail("unknown type '" + type + "' (types: osc, stack, noise, firings, misfire, pops, burst, pulses, sample, loops, filter, resonator, shaper, delay, amp, follow, space, output)");
        return nullptr;
    }
    node->id = id;
    node->sr = sr;
    return node;
}

}  // namespace

// --- the graph -------------------------------------------------------------------------------

class PatchGraph {
public:
    PatchInfo info;
    std::vector<PatchKnob> knobs;
    std::unique_ptr<std::atomic<float>[]> knobVals;
    Scope scope;
    std::vector<float> vals;
    std::unique_ptr<std::atomic<float>[]> probes;
    std::vector<std::unique_ptr<Control>> controls;
    std::vector<std::unique_ptr<Node>> nodes;
    std::vector<Node*> order;        // live nodes, inputs before the nodes they feed
    Constants constants;             // plain-number fields, for setConstant
    Traces traces;                   // every field's value, and its terms' and steps', for plots
    float trim = 1, clip = 0, time = 0;
    Biq hp[2];
    bool hasHp = false;
    int sr = 48000, knobBase = NSOURCES;
    int lastShifts = -1, lastDown = -1, lastLift = -1, lastGear = -100;
    bool lastLimiter = false, lastCut = false;
    std::vector<float> L = std::vector<float>(MAXB), R = std::vector<float>(MAXB);
    // monitoring (the studio): a node heard alone, nodes silenced, a node copied out
    std::atomic<int> solo{-1}, tap{-1};
    std::unique_ptr<std::atomic<bool>[]> muted, bypassed;
    std::vector<float> tapBuf = std::vector<float>(MAXB, 0.f);
    bool tapped = false;
    int find(const std::string& id) const {
        for (auto& n : nodes) if (n->id == id) return n->index;
        return -1;
    }

    // the car's events, and events fired by hand (the studio), for the next block
    bool started = false, wasMoving = false, wasReversing = false;
    float regen = 0;
    std::atomic<unsigned> pending{0};

    void render(const EngineState& s, float pedal, float accel, float motorRpm, bool reversing, float yaw, float volume,
                float* outL, float* outR, int n) {
        const float dt = (float)n / sr;
        time += dt;
        float* v = vals.data();
        float range = std::max(1.f, info.redline - info.idle);
        float motor = motorRpm > 0.f ? motorRpm : s.speedKmh * 77.f;
        v[RPM] = s.rpm; v[RPMN] = clamp01((s.rpm - info.idle) / range); v[RPMHZ] = s.rpm / 60.f;
        v[LOAD] = clamp01(s.load); v[PEDAL] = clamp01(pedal); v[THROTTLE] = clamp01(s.throttle);
        v[KMH] = s.speedKmh; v[SPEEDN] = clamp01(s.speedKmh / 160.f); v[ACCEL] = accel;
        v[OVERRUN] = clamp01(s.overrun); v[SHIFTING] = clamp01(s.shifting); v[GEAR] = (float)s.gear;
        v[MOTORRPM] = motor; v[MOTORHZ] = motor / 60.f;
        v[LIMITER] = s.limiter ? 1.f : 0.f; v[CUT] = s.cut ? 1.f : 0.f; v[ENGAGED] = s.engaged ? 1.f : 0.f; v[TIME] = time;
        // regenerating: off the pedal and slowing (an EV's engine braking), eased over 0.1 s
        const float regenTo = s.speedKmh > 3.f ? clamp01((-accel - 0.3f) / 2.7f) * (1.f - clamp01(pedal / 0.08f)) : 0.f;
        if (s.recovery >= 0) regen = s.recovery;
        else regen += (regenTo - regen) * std::min(1.f, dt / 0.1f);
        const bool moving = s.speedKmh > (wasMoving ? 0.5f : 1.5f);
        v[REGEN] = regen; v[POWER] = clamp01(s.load) - regen; v[REVERSE] = reversing ? 1.f : 0.f;
        v[TURN] = clampf(yaw / 0.5f, -1.f, 1.f); v[MOVING] = moving ? 1.f : 0.f;
        for (size_t k = 0; k < knobs.size(); ++k) v[knobBase + k] = knobVals[k].load(std::memory_order_relaxed);

        Events ev = 0;
        if (lastShifts >= 0) {
            if (s.shifts != lastShifts) ev |= 1u << 0;
            if (s.downshifts != lastDown) ev |= 1u << 1;
            if (s.liftOffs != lastLift) ev |= 1u << 2;
            if (s.limiter && !lastLimiter) ev |= 1u << 3;
            if (s.cut && !lastCut) ev |= 1u << 4;
            if (s.gear != lastGear) ev |= 1u << 5;
        }
        lastShifts = s.shifts; lastDown = s.downshifts; lastLift = s.liftOffs; lastGear = s.gear;
        lastLimiter = s.limiter; lastCut = s.cut;
        if (!started) ev |= 1u << 6;
        if (started && wasMoving && !moving) ev |= 1u << 7;
        if (started && !wasMoving && moving) ev |= 1u << 8;
        if (started && reversing && !wasReversing) ev |= 1u << 9;
        started = true; wasMoving = moving; wasReversing = reversing;
        ev |= pending.exchange(0, std::memory_order_relaxed);

        EvalCtx c{v, dt};
        for (auto& ctl : controls) v[ctl->slot] = ctl->step(c, ev);
        for (size_t i = 0; i < vals.size(); ++i) probes[i].store(v[i], std::memory_order_relaxed);

        std::fill(L.begin(), L.begin() + n, 0.f);
        std::fill(R.begin(), R.begin() + n, 0.f);
        for (Node* nd : order) {
            for (Param* p : nd->params) p->update(c);
            nd->events(ev);
            for (size_t p = 0; p < nd->portSrc.size(); ++p) {
                if (nd->portSrc[p].empty()) continue;
                float* b = nd->portBuf[p].data();
                const auto& srcs = nd->portSrc[p];
                std::fill(b, b + n, 0.f);
                for (size_t k = 0; k < srcs.size(); ++k) {
                    // each wire at its own gain, glided across the block (turned live, it doesn't zip)
                    const float* o = nodes[srcs[k]]->out.data();
                    float& g0 = nd->portGainNow[p][k];
                    const float g1 = nd->portGain[p][k]->v.load(std::memory_order_relaxed);
                    if (g0 == 1.f && g1 == 1.f) for (int i = 0; i < n; ++i) b[i] += o[i];
                    else for (int i = 0; i < n; ++i) b[i] += o[i] * (g0 + (g1 - g0) * (float)(i + 1) / n);
                    g0 = g1;
                }
            }
            const int soloAt = solo.load(std::memory_order_relaxed);
            const bool isOut = dynamic_cast<OutputN*>(nd) != nullptr;
            const bool silenced = muted[nd->index].load(std::memory_order_relaxed);
            if (isOut && (silenced || (soloAt >= 0 && soloAt != nd->index && dynamic_cast<OutputN*>(nodes[soloAt].get())))) continue;
            nd->process(n);
            // bypassed: its input straight through instead (it runs on underneath, so letting it back in
            // finds it where it would be), crossfaded over ~10 ms either way
            const float byTo = bypassed[nd->index].load(std::memory_order_relaxed) ? 1.f : 0.f;
            if (byTo > 0.f || nd->bypassMix > 0.f) {
                const float* x = nd->in(0);
                const float step = 1.f / (0.01f * nd->sr);
                for (int i = 0; i < n; ++i) {
                    nd->bypassMix = byTo > nd->bypassMix ? std::min(byTo, nd->bypassMix + step) : std::max(byTo, nd->bypassMix - step);
                    nd->out[i] += ((x ? x[i] : 0.f) - nd->out[i]) * nd->bypassMix;
                }
            }
            if (silenced) std::fill(nd->out.begin(), nd->out.begin() + n, 0.f);
        }
        {
            const int soloAt = solo.load(std::memory_order_relaxed);
            if (soloAt >= 0 && !dynamic_cast<OutputN*>(nodes[soloAt].get())) {   // a node heard alone, centred
                const float* o = nodes[soloAt]->out.data();
                std::copy(o, o + n, L.begin());
                std::copy(o, o + n, R.begin());
            }
            const int tapAt = tap.load(std::memory_order_relaxed);
            tapped = tapAt >= 0;
            if (tapped) {
                Node* t = nodes[tapAt].get();
                if (auto* on = dynamic_cast<OutputN*>(t)) {   // an output: what goes into it
                    const float* x = on->in(0);
                    if (x) std::copy(x, x + n, tapBuf.begin()); else std::fill(tapBuf.begin(), tapBuf.begin() + n, 0.f);
                } else std::copy(t->out.begin(), t->out.begin() + n, tapBuf.begin());
            }
        }
        const float g = volume * trim;
        for (int i = 0; i < n; ++i) {
            float l = L[i], r = R[i];
            if (hasHp) { l = hp[0].process(l); r = hp[1].process(r); }
            if (clip > 0.f) { l = safeClip(l, clip); r = safeClip(r, clip); }
            outL[i] = l * g;
            outR[i] = r * g;
        }
    }
};

std::unique_ptr<PatchVoice> compilePatch(const std::string& text, int sr, const std::string& baseDir, std::string* errOut) {
    std::string err;
    auto fail = [&](const std::string& m) { if (errOut) *errOut = m; return nullptr; };
    json::Value root;
    if (!json::parse(text, root, &err)) return fail(err);
    if (!root.isObj()) return fail("a patch is a JSON object");

    auto g = std::make_unique<PatchGraph>();
    g->sr = sr;
    for (const char* s : SOURCES) g->scope.names.push_back(s);

    // the patch itself
    Scope none;
    Builder top(root, none, "patch", err);
    g->info.name = top.str("name");
    if (g->info.name.empty()) g->info.name = "Patch";
    g->info.idle = (float)top.number("idle", 900);
    g->info.redline = (float)top.number("redline", 7000);
    g->info.isEngine = top.flag("engine", false);
    g->info.hasGears = top.flag("gears", true);
    int launch = top.choice("launch", {"none", "ev", "boom"});
    g->info.launch = launch == 1 ? "ev" : launch == 2 ? "boom" : "";
    g->trim = (float)top.number("trim", 1);
    g->clip = (float)top.number("clip", 1.3);
    float hpHz = (float)top.number("highpass", 25);
    top.number("format", 1);
    const json::Value* knobs = top.raw("knobs");
    const json::Value* controls = top.raw("controls");
    const json::Value* nodes = top.raw("nodes");
    if (!top.finish()) return fail(err);
    if (g->info.redline <= g->info.idle) return fail("patch: redline must be above idle");
    if (hpHz > 0) { g->hasHp = true; for (auto& h : g->hp) h.highPass(hpHz, 0.707f, sr); }

    // knobs: "name": default, or "name": {"value", "min", "max"}
    if (knobs) {
        if (!knobs->isObj()) return fail("knobs: an object of \"name\": value");
        for (auto& kv : knobs->obj) {
            if (kv.first == "comment" || kv.first[0] == '_') continue;
            PatchKnob k;
            k.name = kv.first;
            if (kv.second.isNum()) k.def = (float)kv.second.num;
            else if (kv.second.isObj()) {
                Builder kb(kv.second, none, "knob '" + k.name + "'", err);
                k.def = (float)kb.number("value", 0);
                k.min = (float)kb.number("min", 0);
                k.max = (float)kb.number("max", 1);
                if (!kb.finish()) return fail(err);
            } else return fail("knob '" + k.name + "': a number or {\"value\", \"min\", \"max\"}");
            if (g->scope.find(k.name) >= 0) return fail("knob '" + k.name + "': that name is taken");
            g->scope.names.push_back(k.name);
            g->knobs.push_back(k);
        }
    }
    g->knobVals.reset(new std::atomic<float>[g->knobs.size()]);
    for (size_t k = 0; k < g->knobs.size(); ++k) g->knobVals[k].store(g->knobs[k].def);

    // controls, in order: each can use the sources, the knobs and the controls before it
    if (controls) {
        if (!controls->isArr()) return fail("controls: a list");
        for (auto& cv : controls->arr) {
            const json::Value* idv = cv.get("id");
            const json::Value* tv = cv.get("type");
            if (!cv.isObj() || !idv || !idv->isStr() || !tv || !tv->isStr()) return fail("controls: each needs an \"id\" and a \"type\"");
            const std::string& id = idv->str;
            if (g->scope.find(id) >= 0) return fail("control '" + id + "': that name is taken");
            Builder b(cv, g->scope, "control '" + id + "'", err);
            b.constants(&g->constants, "control:" + id, &g->traces);
            std::unique_ptr<Control> c;
            if (tv->str == "value") {
                auto x = std::make_unique<ValueC>();
                if (!b.raw("value")) b.fail("value: the expression it names");
                x->value = b.expr("value", 0);
                c = std::move(x);
            } else if (tv->str == "lfo") {
                auto x = std::make_unique<LfoC>();
                x->rate = b.expr("rate", 1);
                x->shape = b.choice("shape", {"sine", "triangle", "square", "saw"});
                x->ph = b.number("phase", 0);
                c = std::move(x);
            } else if (tv->str == "wander") {
                auto x = std::make_unique<WanderC>((int32_t)b.number("seed", seedOf(id)));
                x->rate = b.expr("rate", 1);
                c = std::move(x);
            } else if (tv->str == "env") {
                auto x = std::make_unique<EnvC>();
                x->on = b.events("on");
                if (b.raw("gate")) x->gate = b.expr("gate", 0);
                x->attack = b.expr("attack", 0.005f); x->hold = b.expr("hold", 0); x->decay = b.expr("decay", 0.3f);
                if (b.raw("sustain")) x->sustain = b.expr("sustain", 1);
                if (b.raw("release")) x->release = b.expr("release", 0.3f);
                if (!x->on && !x->gate) b.fail("an env needs 'on' (events) or a 'gate'");
                c = std::move(x);
            } else if (tv->str == "random") {
                auto x = std::make_unique<RandomC>((int32_t)b.number("seed", seedOf(id)));
                x->on = b.events("on");
                if (b.raw("rate")) x->rate = b.expr("rate", 1);
                if (!x->on && !x->rate) b.fail("a random needs 'on' (events) or a 'rate'");
                c = std::move(x);
            } else {
                b.fail("unknown type '" + tv->str + "' (controls: value, lfo, wander, env, random)");
            }
            if (!b.finish()) return fail(err);
            c->slot = (int)g->scope.names.size();
            g->scope.names.push_back(id);
            g->controls.push_back(std::move(c));
        }
    }
    g->vals.assign(g->scope.names.size(), 0.f);
    g->probes.reset(new std::atomic<float>[g->vals.size()]);
    for (size_t i = 0; i < g->vals.size(); ++i) g->probes[i].store(0.f);

    // nodes, then their wiring
    if (!nodes || !nodes->isArr() || nodes->arr.empty()) return fail("nodes: the patch's audio graph (a list)");
    std::vector<const json::Value*> defs;
    for (auto& nv : nodes->arr) {
        const json::Value* idv = nv.get("id");
        const json::Value* tv = nv.get("type");
        if (!nv.isObj() || !idv || !idv->isStr() || !tv || !tv->isStr()) return fail("nodes: each needs an \"id\" and a \"type\"");
        for (auto& other : g->nodes) if (other->id == idv->str) return fail("node '" + idv->str + "': there are two of that name");
        Builder b(nv, g->scope, "node '" + idv->str + "'", err);
        b.constants(&g->constants, "node:" + idv->str, &g->traces);
        auto node = makeNode(tv->str, b, sr, idv->str, baseDir);
        if (!node) return fail(err);
        for (auto& p : node->portNames) b.raw(p.c_str());
        if (!b.finish()) return fail(err);
        g->nodes.push_back(std::move(node));
        defs.push_back(&nv);
    }
    auto indexOf = [&](const std::string& id) {
        for (size_t i = 0; i < g->nodes.size(); ++i) if (g->nodes[i]->id == id) return (int)i;
        return -1;
    };
    for (size_t i = 0; i < g->nodes.size(); ++i) {
        Node& nd = *g->nodes[i];
        nd.portSrc.resize(nd.portNames.size());
        nd.portGain.resize(nd.portNames.size());
        nd.portGainNow.resize(nd.portNames.size());
        nd.portBuf.resize(nd.portNames.size());
        for (size_t p = 0; p < nd.portNames.size(); ++p) {
            const json::Value* w = defs[i]->get(nd.portNames[p]);
            if (!w) continue;
            std::vector<const json::Value*> ids;
            if (w->isStr()) ids.push_back(w);
            else if (w->isArr()) for (auto& a : w->arr) ids.push_back(&a);
            const std::string where = "node '" + nd.id + "' " + nd.portNames[p];
            if (ids.empty()) return fail(where + ": a node's id or a list of them");
            for (auto* e : ids) {
                // a wire: a node's id, or {"from": id, "gain": g} to set its level into the mix
                const json::Value* idv = e;
                float gain = 1.f;
                if (e->isObj()) {
                    idv = e->get("from");
                    if (const json::Value* gv = e->get("gain")) {
                        if (!gv->isNum()) return fail(where + ": a wire's gain is a number");
                        gain = (float)gv->num;
                    }
                    for (auto& kv : e->obj) if (kv.first != "from" && kv.first != "gain" && kv.first[0] != '_')
                        return fail(where + ": a wire has from and gain, not '" + kv.first + "'");
                }
                int j = idv && idv->isStr() ? indexOf(idv->str) : -1;
                if (j < 0) return fail(where + ": no node '" + (idv && idv->isStr() ? idv->str : "?") + "'");
                if (dynamic_cast<OutputN*>(g->nodes[j].get())) return fail("node '" + nd.id + "': an output can't feed another node");
                nd.portSrc[p].push_back(j);
                nd.portGain[p].push_back(std::make_unique<ConstE>(gain));
                nd.portGainNow[p].push_back(gain);
                g->constants.push_back({"wire:" + nd.id + "." + nd.portNames[p] + "." + idv->str, nd.portGain[p].back().get()});
            }
            nd.portBuf[p].assign(MAXB, 0.f);
        }
    }

    // only what reaches an output runs; inputs before the nodes they feed (no loops: feedback goes
    // through a delay's own feedback)
    std::vector<int> outputs;
    for (size_t i = 0; i < g->nodes.size(); ++i) if (dynamic_cast<OutputN*>(g->nodes[i].get())) outputs.push_back((int)i);
    if (outputs.empty()) return fail("nodes: there's no output (add {\"id\": \"out\", \"type\": \"output\", \"in\": ...})");
    std::vector<int> state(g->nodes.size(), 0);   // 0 new, 1 visiting, 2 done
    std::string loop;
    std::function<bool(int)> visit = [&](int i) {
        if (state[i] == 2) return true;
        if (state[i] == 1) { loop = g->nodes[i]->id; return false; }
        state[i] = 1;
        for (auto& srcs : g->nodes[i]->portSrc) for (int j : srcs) if (!visit(j)) return false;
        state[i] = 2;
        g->nodes[i]->live = true;
        g->order.push_back(g->nodes[i].get());
        return true;
    };
    for (int o : outputs) if (!visit(o)) return fail("nodes: '" + loop + "' feeds back into itself (use a delay's feedback for that)");
    for (Node* nd : g->order) if (auto* o = dynamic_cast<OutputN*>(nd)) { o->L = g->L.data(); o->R = g->R.data(); }
    for (size_t i = 0; i < g->nodes.size(); ++i) g->nodes[i]->index = (int)i;
    g->muted = std::make_unique<std::atomic<bool>[]>(g->nodes.size());
    g->bypassed = std::make_unique<std::atomic<bool>[]>(g->nodes.size());
    for (size_t i = 0; i < g->nodes.size(); ++i) { g->muted[i].store(false); g->bypassed[i].store(false); }

    return std::make_unique<PatchVoice>(sr, std::move(g));
}

std::unique_ptr<PatchVoice> loadPatch(const std::string& path, int sr, std::string* err) {
    std::ifstream f(path);
    if (!f) { if (err) *err = "can't open " + path + ": " + std::strerror(errno); return nullptr; }
    std::stringstream ss;
    ss << f.rdbuf();
    size_t slash = path.find_last_of('/');
    std::string dir = slash == std::string::npos ? "." : path.substr(0, slash);
    std::string e;
    auto v = compilePatch(ss.str(), sr, dir, &e);
    if (!v && err) *err = path + ": " + e;
    return v;
}

// --- the voice -------------------------------------------------------------------------------

PatchVoice::PatchVoice(int sr, std::unique_ptr<PatchGraph> g) : LayeredVoice(sr), g_(std::move(g)) {}
PatchVoice::~PatchVoice() = default;

const PatchInfo& PatchVoice::info() const { return g_->info; }
const std::vector<PatchKnob>& PatchVoice::knobs() const { return g_->knobs; }

bool PatchVoice::setSolo(const std::string& id) {
    if (!g_) return false;
    if (id.empty()) { g_->solo.store(-1); return true; }
    int i = g_->find(id);
    if (i < 0 || !g_->nodes[i]->live) return false;
    g_->solo.store(i);
    return true;
}

bool PatchVoice::setMute(const std::string& id, bool m) {
    if (!g_) return false;
    int i = g_->find(id);
    if (i < 0) return false;
    g_->muted[i].store(m);
    return true;
}

bool PatchVoice::setBypass(const std::string& id, bool on) {
    if (!g_) return false;
    int i = g_->find(id);
    if (i < 0) return false;
    Node* nd = g_->nodes[i].get();
    if (dynamic_cast<OutputN*>(nd) || nd->portNames.empty() || nd->portNames[0] != "in") return false;   // nothing to pass through
    g_->bypassed[i].store(on);
    return true;
}

bool PatchVoice::canBypass(const std::string& id) const {
    if (!g_) return false;
    int i = g_->find(id);
    if (i < 0) return false;
    Node* nd = g_->nodes[i].get();
    return !dynamic_cast<OutputN*>(nd) && !nd->portNames.empty() && nd->portNames[0] == "in";
}

bool PatchVoice::setTap(const std::string& id) {
    if (!g_) return false;
    if (id.empty()) { g_->tap.store(-1); return true; }
    int i = g_->find(id);
    if (i < 0 || !g_->nodes[i]->live) return false;
    g_->tap.store(i);
    return true;
}

bool PatchVoice::fire(const std::string& event) {
    for (int i = 0; i < NEVENTS; ++i)
        if (event == EVENTS[i]) { g_->pending.fetch_or(1u << i, std::memory_order_relaxed); return true; }
    return false;
}

const float* PatchVoice::tapped(int* n) const {
    if (n) *n = tapN_;
    return tapN_ > 0 ? tap_.data() : nullptr;
}

bool PatchVoice::setKnob(const std::string& name, float value) {
    for (size_t k = 0; k < g_->knobs.size(); ++k) {
        if (g_->knobs[k].name != name) continue;
        g_->knobVals[k].store(clampf(value, g_->knobs[k].min, g_->knobs[k].max), std::memory_order_relaxed);
        return true;
    }
    return false;
}

const std::vector<std::string>& PatchVoice::names() const { return g_->scope.names; }

bool PatchVoice::setConstant(const std::string& key, float value) {
    bool found = false;
    for (auto& c : g_->constants) if (c.first == key) { c.second->v.store(value, std::memory_order_relaxed); found = true; }
    return found;
}

float PatchVoice::trace(const std::string& path) const {
    auto it = g_->traces.find(path);
    if (it != g_->traces.end()) return it->second->load(std::memory_order_relaxed);
    return probe(path);
}

float PatchVoice::probe(const std::string& name) const {
    int i = g_->scope.find(name);
    return i < 0 ? NAN : g_->probes[i].load(std::memory_order_relaxed);
}

void PatchVoice::render(float* l, float* r, int frames) {
    if (!has_) { std::fill(l, l + frames, 0.f); std::fill(r, r + frames, 0.f); return; }
    tapN_ = 0;
    for (int off = 0; off < frames; off += MAXB) {
        int n = std::min(MAXB, frames - off);
        g_->render(st_, pedal_, accel_, motorRpm_, reversing_, yaw_, volume, l + off, r + off, n);
        if (g_->tapped && off + n <= (int)tap_.size()) { std::copy(g_->tapBuf.begin(), g_->tapBuf.begin() + n, tap_.begin() + off); tapN_ = off + n; }
    }
}

// --- the catalogue (for editors; the compiler above is the authority, the tests hold them together) ---

const std::vector<PatchType>& patchNodeTypes() {
    using F = PatchField;
    static const std::vector<PatchType> t = {
        {"osc", "an oscillator: freq x ratio, detuned in cents; phase-modulated by its fm input", {"fm"}, true, {
            {F::CHOICE, "shape", 0, "sine|saw|square|pulse|triangle", "waveform (band-limited saw / square / pulse)"},
            {F::EXPR, "freq", 100, nullptr, "Hz"},
            {F::EXPR, "ratio", 1, nullptr, "multiplies freq (harmonics, octaves)"},
            {F::EXPR, "detune", 0, nullptr, "cents"},
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::EXPR, "pw", 0.5f, nullptr, "pulse width 0..1 (pulse)"},
            {F::EXPR, "fmAmount", 0, nullptr, "phase modulation depth, in cycles per unit of fm input"},
            {F::NUMBER, "phase", 0, nullptr, "starting phase, cycles"}}},
        {"noise", "white, pink or brown noise", {}, true, {
            {F::CHOICE, "color", 0, "white|pink|brown", ""},
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"pulses", "firings, misfire, pops and burst in one block (as older patches have it)", {}, true, {
            {F::EXPR, "freq", 50, nullptr, "firings per second (rpm / 60 x cylinders / 2)"},
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::EXPR, "decay", 0.004f, nullptr, "seconds each pulse falls over"},
            {F::EXPR, "attack", 0, nullptr, "seconds each pulse rises over (0: an instant edge)"},
            {F::EXPR, "jitter", 0, nullptr, "timing wobble, fraction of a period"},
            {F::EXPR, "ampJitter", 0, nullptr, "level wobble"},
            {F::EXPR, "noise", 0, nullptr, "0 a click .. 1 a noise burst"},
            {F::EXPR, "skip", 0, nullptr, "chance a firing misses (burble)"},
            {F::EXPR, "boost", 0, nullptr, "chance a firing bangs (an overrun pop: fuel lighting in the exhaust)"},
            {F::EXPR, "boostGain", 4, nullptr, "how much louder a bang is (x 0.7..1)"},
            {F::EXPR, "boostDecay", 0, nullptr, "seconds a bang falls over (0: as the others); shorter is sharper"},
            {F::NUMBERS, "pattern", 0, "1", "the firings' levels in turn (firing order, bank imbalance)"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"firings", "the engine's firings, as a firing stream: freq times a second, the pattern's levels in turn (feed misfire, pops, burst)", {}, true, {
            {F::EXPR, "freq", 50, nullptr, "firings per second: the revs x cylinders / 120 (rpmHz x cylinders / 2)"},
            {F::EXPR, "gain", 1, nullptr, "every firing's level"},
            {F::EXPR, "jitter", 0, nullptr, "timing wobble, a fraction of the gap between firings"},
            {F::EXPR, "ampJitter", 0, nullptr, "level wobble, firing to firing"},
            {F::NUMBERS, "pattern", 0, "1", "the firings' levels in turn (firing order, one bank stronger)"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"misfire", "drops firings by chance (the burble off the pedal); a firing stream in and out", {"in"}, true, {
            {F::EXPR, "chance", 0.1f, nullptr, "0..1: the chance each firing doesn't happen"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"pops", "bangs by chance on the firings (fuel lighting in the exhaust); passes only the bangs, louder", {"in"}, true, {
            {F::EXPR, "chance", 0.05f, nullptr, "0..1: the chance each firing bangs"},
            {F::EXPR, "gain", 4, nullptr, "how much louder a bang is than the firing (x 0.7..1)"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"burst", "makes each firing in a sound: a click or a burst of noise, rising and falling", {"in"}, true, {
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::EXPR, "decay", 0.004f, nullptr, "seconds each one falls over: shorter is sharper, longer is fuller"},
            {F::EXPR, "attack", 0, nullptr, "seconds each one rises over (0: an instant edge, the brightest)"},
            {F::EXPR, "noise", 0, nullptr, "0 a click .. 1 a burst of noise"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"sample", "a WAV, looped or fired by events", {}, true, {
            {F::TEXT, "file", 0, nullptr, "16-bit PCM WAV, relative to the patch"},
            {F::FLAG, "loop", 1, nullptr, ""},
            {F::EVENTS, "on", 0, nullptr, "restart on these events (and wait for the first)"},
            {F::EXPR, "rate", 1, nullptr, "playback speed (pitch)"},
            {F::EXPR, "gain", 1, nullptr, ""}}},
        {"loops", "recordings of the engine at several revs, crossfaded by the revs: as grains, resynthesised as oscillators, or like tape", {}, true, {
            {F::LOOPS, "loops", 0, nullptr, "the recordings and the revs each was made at (the measured revs are used)"},
            {F::CHOICE, "mode", 0, "grains|orders|tape|wavetable", "grains: firing-synced grains (resonances stay); orders: each engine cycle resynthesised as oscillators; tape: sped up / slowed down; wavetable: phase-aligned cycle spectra"},
            {F::EXPR, "bite", 1, nullptr, "wavetable: mid and upper harmonics, 0..2 (1 neutral)"},
            {F::EXPR, "mids", 1, nullptr, "wavetable: level of 170 Hz to 1.15 kHz"},
            {F::EXPR, "highs", 1, nullptr, "wavetable: level above 1.15 kHz"},
            {F::EXPR, "rpm", 0, "rpm", "the revs to play at (default: the engine's)"},
            {F::EXPR, "pitch", 1, nullptr, "multiplies the revs"},
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::EXPR, "formant", 0.6f, nullptr, "1: the recording's resonances stay where they are; 0: they move with the pitch, like tape (grains, orders)"},
            {F::EXPR, "scatter", 2, nullptr, "grains: how far (in firings) each grain is taken from the read position, at random"},
            {F::EXPR, "life", 1, nullptr, "wavetable: cycle variation (0..1); other modes: slow pitch and level wander"},
            {F::FLAG, "sync", 0, nullptr, "tape: each recording is a whole number of engine cycles (its rpm exact) and already loops; all are played off one cycle count, so two crossfading stay in step, cycle for cycle, and with a sweep node on the same revs (a game's loop set)"},
            {F::FLAG, "exact", 0, nullptr, "the loops' rpm labels are exact (a game's loop set): their revs are looked for within 1.5 % of the label, not 10 % (an engine with many cylinders repeats at several nearby lengths, and the wrong one can win)"},
            {F::EXPR, "blend", 1, nullptr, "how much of the gap between two recordings they're crossfaded over, about its middle: 1 all of it; 0.3 each plays alone longer (two takes heard together partly cancel: hollow)"},
            {F::EXPR, "steady", 0, nullptr, "orders: 0 every cycle as recorded .. 1 one average cycle, over and over (an organ)"},
            {F::EXPR, "half", 1, nullptr, "orders: the half orders' level (the uneven, lumpy part)"},
            {F::EXPR, "follow", 1, nullptr, "how far the pitch follows: the ratio to a recording's revs, to this power (0.5: half as far, in octaves)"},
            {F::NUMBER, "clean", 0, nullptr, "0..1: turn down everything but the steady tones (hiss, crackle in a tonal recording: EV whines; not combustion)"},
            {F::NUMBER, "cylinders", 2, nullptr, "firings per two turns, for the grains (2: once a turn, safe for any engine)"},
            {F::NUMBER, "grain", 2, nullptr, "grains: length, in firings"},
            {F::NUMBER, "orders", 512, nullptr, "orders: the most oscillators per recording"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"filter", "a biquad filter (stages cascade it for a steeper slope)", {"in"}, true, {
            {F::CHOICE, "mode", 0, "lowpass|highpass|bandpass|peak|lowshelf|highshelf", ""},
            {F::NUMBER, "stages", 1, nullptr, "1..4"},
            {F::EXPR, "freq", 1000, nullptr, "Hz"},
            {F::EXPR, "q", 0.707f, nullptr, "resonance"},
            {F::EXPR, "gain", 0, nullptr, "dB (peak, shelves)"}}},
        {"sweep", "a recorded rev sweep played cycle by cycle at the engine's revs, as racing games do: each grain one engine cycle, from where the sweep was at those revs", {}, true, {
            {F::TEXT, "file", 0, nullptr, "the sweep: a 16-bit PCM WAV of the revs climbing (or falling), relative to the patch"},
            {F::TEXT, "cycles", 0, nullptr, "a text file: the sample where each engine cycle starts in it, one a line"},
            {F::EXPR, "rpm", 0, "rpm", "the revs to play at (default: the engine's)"},
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::EXPR, "xfade", 0.05f, nullptr, "how much of a cycle each one overlaps the next by (0.05: 5 %)"},
            {F::EXPR, "walk", 2, nullptr, "how many cycles either side of the right one it may take, at random (0: always the same one, a buzz)"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the node's id"}}},
        {"resonator", "a bank of ringing modes at freq x each ratio (pipes, bodies, bells)", {"in"}, true, {
            {F::NUMBERS, "ratios", 0, "1", "the modes, as multiples of freq"},
            {F::NUMBERS, "levels", 0, "1", "each mode's level"},
            {F::EXPR, "freq", 200, nullptr, "Hz"},
            {F::EXPR, "decay", 0.05f, nullptr, "seconds the modes ring"},
            {F::EXPR, "gain", 1, nullptr, ""}}},
        {"shaper", "waveshaping distortion", {"in"}, true, {
            {F::CHOICE, "mode", 0, "tanh|fold|asym|hard|soft", "soft: as games' distortion, drive its level 0..1"},
            {F::FLAG, "dcblock", 1, nullptr, "take the input's DC off first (10 Hz)"},
            {F::EXPR, "drive", 1, nullptr, ""},
            {F::EXPR, "bias", 0.3f, nullptr, "asym: even harmonics"},
            {F::EXPR, "mix", 1, nullptr, "dry 0 .. wet 1"},
            {F::EXPR, "gain", 1, nullptr, ""}}},
        {"compressor", "evens out the level: above the threshold it rises only 1/ratio as fast (fast: every firing as hard as the loudest)", {"in"}, true, {
            {F::EXPR, "threshold", -20, nullptr, "dBFS where it starts"},
            {F::EXPR, "ratio", 4, nullptr, "4: 4 dB in over the threshold, 1 dB out"},
            {F::EXPR, "attack", 1, nullptr, "ms to clamp down"},
            {F::EXPR, "release", 50, nullptr, "ms to let go"},
            {F::EXPR, "makeup", 0, nullptr, "dB added after"},
            {F::EXPR, "gain", 1, nullptr, ""}}},
        {"delay", "a delay line with damped feedback (short: a comb; long: echoes)", {"in"}, true, {
            {F::NUMBER, "max", 100, nullptr, "longest time, ms"},
            {F::EXPR, "time", 10, nullptr, "ms"},
            {F::EXPR, "feedback", 0, nullptr, "-0.99..0.99"},
            {F::EXPR, "mix", 1, nullptr, "dry 0 .. wet 1"},
            {F::EXPR, "damp", 20000, nullptr, "Hz: lowpass in the feedback"},
            {F::EXPR, "gain", 1, nullptr, ""}}},
        {"amp", "gain; with a mod input, ring / amplitude modulation: in x gain x (bias + mod)", {"in", "mod"}, true, {
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::EXPR, "bias", 0, nullptr, "0 ring mod, 1 amplitude mod"}}},
        {"stack", "partials at freq x each ratio, each a few detuned voices wide (chords, pads, layered tones)", {}, true, {
            {F::CHOICE, "shape", 0, "sine|saw|triangle|square", ""},
            {F::NUMBERS, "ratios", 0, "1, 2, 3", "the partials, as multiples of freq (1, 1.5, 2: a fifth and an octave)"},
            {F::NUMBERS, "levels", 0, "1, 1, 1", "each partial's level"},
            {F::NUMBER, "voices", 1, nullptr, "1..4 detuned voices a partial"},
            {F::EXPR, "freq", 110, nullptr, "Hz"},
            {F::EXPR, "spread", 0, nullptr, "cents between the outermost voices"},
            {F::EXPR, "gain", 1, nullptr, ""}}},
        {"follow", "an envelope follower: how loud its input is, as a signal (for an amp's mod)", {"in"}, true, {
            {F::EXPR, "attack", 0.005f, nullptr, "s to rise"},
            {F::EXPR, "release", 0.1f, nullptr, "s to fall"},
            {F::EXPR, "gain", 1, nullptr, "-1 to duck (into an amp with bias 1)"}}},
        {"space", "a small room or space (a feedback delay network)", {"in"}, true, {
            {F::NUMBER, "maxSize", 2, nullptr, "the largest size it can grow to"},
            {F::EXPR, "size", 0.5f, nullptr, "0.1 a cabin .. 1 a room .. 2 a hall"},
            {F::EXPR, "decay", 0.8f, nullptr, "s to fall 60 dB"},
            {F::EXPR, "damp", 6000, nullptr, "Hz: darker each time round"},
            {F::EXPR, "mix", 0.3f, nullptr, "dry 0 .. wet 1"},
            {F::EXPR, "gain", 1, nullptr, ""}}},
        {"output", "into the stereo mix", {"in"}, false, {
            {F::EXPR, "gain", 1, nullptr, ""},
            {F::EXPR, "pan", 0, nullptr, "-1 left .. 1 right; centred is full level in both"}}},
    };
    return t;
}

const std::vector<PatchType>& patchControlTypes() {
    using F = PatchField;
    static const std::vector<PatchType> t = {
        {"value", "a named expression: say it once, use it everywhere", {}, false, {
            {F::EXPR, "value", 0, nullptr, ""}}},
        {"lfo", "a low-frequency oscillator, -1..1", {}, false, {
            {F::EXPR, "rate", 1, nullptr, "Hz"},
            {F::CHOICE, "shape", 0, "sine|triangle|square|saw", ""},
            {F::NUMBER, "phase", 0, nullptr, "cycles"}}},
        {"wander", "-1..1, gliding to a new random place rate times a second", {}, false, {
            {F::EXPR, "rate", 1, nullptr, "Hz"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the id"}}},
        {"env", "an ADSR envelope 0..1, opened by events (for hold s) or held open by a gate", {}, false, {
            {F::EVENTS, "on", 0, nullptr, "open on these events, for hold seconds"},
            {F::EXPR, "gate", 0, nullptr, "> 0.5 holds it open (the pedal, load...)"},
            {F::EXPR, "attack", 0.005f, nullptr, "s to rise to full"},
            {F::EXPR, "hold", 0, nullptr, "s it stays open after an event"},
            {F::EXPR, "decay", 0.3f, nullptr, "s to fall from full to the sustain level (no sustain: to silence)"},
            {F::EXPR, "sustain", 1, nullptr, "0..1, the level it holds while open (1: no decay stage)"},
            {F::EXPR, "release", 0.3f, nullptr, "s to fall to silence once closed (default: decay)"}}},
        {"random", "a new random 0..1 on each event and/or rate times a second", {}, false, {
            {F::EVENTS, "on", 0, nullptr, ""},
            {F::EXPR, "rate", 1, nullptr, "Hz"},
            {F::NUMBER, "seed", 0, nullptr, "0: from the id"}}},
    };
    return t;
}

const std::vector<PatchSource>& patchSources() {
    static const std::vector<PatchSource> s = {
        {"rpm", "the engine's revs"}, {"rpmN", "0 at idle .. 1 at the redline"}, {"rpmHz", "revs per second"},
        {"load", "0..1 how hard it's working"}, {"pedal", "the car's pedal 0..1"}, {"throttle", "the pedal as the gearbox read it"},
        {"kmh", "road speed"}, {"speedN", "0..1 up to 160 km/h"}, {"accel", "m/s^2"},
        {"overrun", "0..1 engine braking off the pedal"}, {"shifting", "0..1 through a shift's torque cut"},
        {"gear", "1..7; -1 one fixed gear; 0 revving in place"}, {"motorRpm", "the car's real motor"},
        {"motorHz", "the real motor, per second"}, {"limiter", "1 on the rev limiter"}, {"cut", "1 while its fuel cut is on"},
        {"engaged", "1 with the clutch engaged"}, {"time", "seconds since the patch started"},
        {"regen", "0..1 off the pedal and slowing (an EV's regenerative braking)"},
        {"power", "-1..1: load pushing, -regen slowing"}, {"reverse", "1 in reverse"},
        {"turn", "-1..1 cornering (+ left), full at 0.5 rad/s"}, {"moving", "1 once rolling (over 1.5 km/h)"}};
    return s;
}

const std::vector<const char*>& patchEvents() {
    static const std::vector<const char*> e(EVENTS, EVENTS + NEVENTS);
    return e;
}

}  // namespace sc
