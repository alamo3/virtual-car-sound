// Checks for the studio's document: every patch survives load -> save text -> compile unchanged,
// undo / redo restore exactly, the header comment block is kept, inline comments are counted.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "curvedata.h"
#include "exprdata.h"
#include "wires.h"
#include "character.h"
#include "automation.h"
#include "lessons.h"
#include "fieldhelp.h"
#include <unistd.h>
#include "assistant.h"
#include "listen.h"
#include <atomic>
#include <thread>
#include <random>
#include "document.h"
#include "patch.h"

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); failures++; } } while (0)

// the curve editor's data: every kind of field gets a curve that compiles and means what it says
static void curves_() {
    Document d;
    std::string err;
    CHECK(d.loadText(R"({"idle": 1000, "redline": 6000, "nodes": [
        {"id": "a", "type": "osc", "freq": 220, "gain": "load"},
        {"id": "b", "type": "osc", "freq": "rpm", "gain": {"src": "load", "range": [0.2, 0.8]}},
        {"id": "c", "type": "osc", "freq": {"mul": ["rpm", 0.1]}},
        {"id": "o", "type": "output", "in": ["a", "b", "c"]}]})", &err), "%s", err.c_str());
    Value& a = *d.node("a");
    Value& b = *d.node("b");
    Value& c = *d.node("c");
    CHECK(curves::addCurve(a, "freq", d.root) && curves::addCurve(a, "gain", d.root) && curves::addCurve(b, "freq", d.root) &&
          curves::addCurve(c, "freq", d.root), "addCurve");
    CHECK(!curves::addCurve(b, "gain", d.root), "addCurve: it has one already");
    std::vector<curves::Pt> p;
    CHECK(curves::readPoints(*jget(a, "freq"), p) && p.size() == 2 && p[0].y == 220 && p[1].y == 220, "a number: a flat line");
    CHECK(curves::readPoints(*jget(b, "freq"), p) && p[0].x == 1000 && p[1].x == 6000 && p[1].y == 6000, "rpm: over idle..redline, unchanged");
    CHECK(curves::readPoints(*jget(b, "gain"), p) && p[0].x == 0 && p[1].y == 0.8f, "a range read as a curve");
    // a range edited stays a range while it can; a third point makes it a curve
    p[1].y = 0.9f;
    curves::writePoints(*jget(b, "gain"), p);
    CHECK(jget(*jget(b, "gain"), "range") && !jget(*jget(b, "gain"), "curve"), "a range stays a range");
    p.insert(p.begin() + 1, {0.5f, 0.3f});
    curves::writePoints(*jget(b, "gain"), p);
    CHECK(!jget(*jget(b, "gain"), "range") && jget(*jget(b, "gain"), "curve"), "three points: a curve");
    CHECK(std::fabs(curves::curveAt(p, 0.25f) - 0.25f) < 1e-6f && curves::curveAt(p, -1) == 0.2f && curves::curveAt(p, 5) == 0.9f, "curveAt");
    CHECK(sc::compilePatch(d.text(), 48000, "", &err) != nullptr, "with curves: %s", err.c_str());
    CHECK(curves::tidy(0.123456f, 1.f) == 0.123f && curves::tidy(1234.567f, 5000.f) == 1235.f, "tidy: %g %g", curves::tidy(0.123456f, 1.f), curves::tidy(1234.567f, 5000.f));
}

// the visual editor's model: each change it can make gives the expression it says, and compiles
static void exprs_() {
    std::string err;
    auto parse = [](const char* t) { Value v; sc::json::parse(t, v, nullptr); return v; };
    auto same = [](const Value& a, const char* t) { Value b; sc::json::parse(t, b, nullptr); return sc::json::write(a) == sc::json::write(b); };
    Document root;
    root.loadText(R"({"idle": 800, "redline": 7000, "nodes": []})", &err);
    // a source given a step becomes a mapping; the step removed, the source again
    Value e = jstr("load");
    exprs::addStep(e, "scale", root.root);
    CHECK(same(e, R"({"src": "load", "scale": 1})"), "load, times: %s", sc::json::write(e).c_str());
    exprs::removeStep(e, "scale");
    CHECK(same(e, R"("load")"), "load again: %s", sc::json::write(e).c_str());
    // the base changed under its steps; to a combination, which carries them itself
    e = parse(R"({"src": "rpm", "scale": 0.45, "clamp": [300, 3200]})");
    exprs::setBase(e, jstr("motorRpm"));
    CHECK(same(e, R"({"src": "motorRpm", "scale": 0.45, "clamp": [300, 3200]})"), "a new source: %s", sc::json::write(e).c_str());
    Value m = jobj();
    { Value t = jarr(); t.arr = {jstr("rpm"), jstr("load")}; jset(m, "mul", t); }
    exprs::setBase(e, m);
    CHECK(same(e, R"({"mul": ["rpm", "load"], "scale": 0.45, "clamp": [300, 3200]})"), "a combination: %s", sc::json::write(e).c_str());
    CHECK(exprs::describe(e) == "(rpm * load) * 0.45, in 300..3200", "describe: %s", exprs::describe(e).c_str());
    // no steps: the base is all there is
    e = jstr("load");
    exprs::setBase(e, jnum(0.3));
    CHECK(same(e, "0.3"), "a number: %s", sc::json::write(e).c_str());
    // a curve on rpm spans the patch's revs; on a number it's flat over load
    e = jstr("rpm");
    exprs::addStep(e, "curve", root.root);
    CHECK(same(e, R"({"src": "rpm", "curve": [[800, 800], [7000, 7000]]})"), "a curve on rpm: %s", sc::json::write(e).c_str());
    e = jnum(0.5);
    exprs::addStep(e, "curve", root.root);
    CHECK(same(e, R"({"src": "load", "curve": [[0, 0.5], [1, 0.5]]})"), "a curve on a number: %s", sc::json::write(e).c_str());
    CHECK(exprs::describe(parse(R"({"src": "load", "range": [10, 2]})")) == "load -> 10..2", "describe a range");
    // every step added to every kind of base compiles
    for (const char* base : {R"("load")", "2", R"({"add": ["load", "rpmN"]})", R"({"src": {"src": "kmh", "scale": 0.01}})"}) {
        Value x = parse(base);
        for (auto& st : exprs::steps()) exprs::addStep(x, st.key, root.root);
        std::string text = std::string(R"({"nodes": [{"id": "o", "type": "osc", "gain": )") + sc::json::write(x) + R"(}, {"id": "out", "type": "output", "in": "o"}]})";
        CHECK(sc::compilePatch(text, 48000, "", &err) != nullptr, "every step on %s: %s (%s)", base, err.c_str(), sc::json::write(x).c_str());
        for (auto& st : exprs::steps()) exprs::removeStep(x, st.key);
        // (a number given a curve became a line over load; a wrapper with no steps of its own drops away)
        if (base[0] == '"' || std::string(base).rfind("{\"add", 0) == 0) CHECK(sc::json::write(x) == sc::json::write(parse(base)), "every step off %s again: %s", base, sc::json::write(x).c_str());
    }
}

// a wire's own gain: written as {"from", "gain"}, back to a plain id at 1, read whichever way
static void wires_() {
    Document d;
    std::string err;
    CHECK(d.loadText(R"({"nodes": [{"id": "a", "type": "osc"}, {"id": "b", "type": "osc"},
        {"id": "o", "type": "output", "in": ["a", {"from": "b", "gain": 0.5}]}]})", &err), "%s", err.c_str());
    Value& o = d.nodes().arr[2];
    CHECK((wiredTo(o, "in") == std::vector<std::string>{"a", "b"}), "wires: both ids");
    CHECK(wireGain(o, "in", "a") == 1.f && wireGain(o, "in", "b") == 0.5f, "wires: gains");
    CHECK(wireLabel(o, "in", "b") == "b -6 dB" && wireLabel(o, "in", "a") == "a", "wires: labels '%s'", wireLabel(o, "in", "b").c_str());
    setWireGain(o, "in", "a", 0.25f);
    setWireGain(o, "in", "b", 1.f);
    CHECK(wireGain(o, "in", "a") == 0.25f && jget(o, "in")->arr[1].isStr(), "wires: set, and back to a plain id at 1");
    CHECK(sc::compilePatch(d.text(), 48000, "", &err) != nullptr, "wires: compiles: %s", err.c_str());
}

// the qualities measure what they say, and the effects analysis finds the Inline-5's macro knobs
static void character_() {
    using namespace character;
    const int sr = 48000, n = sr * 2;
    std::mt19937 rng(1);
    std::normal_distribution<float> g;
    auto pulses = [&](float uneven, float click) {   // 40 firings a second, each a decaying burst
        std::vector<float> x(n, 0.f);
        for (int f = 0; f * sr / 40 < n; ++f) {
            float a = 1.f + uneven * g(rng);
            for (int i = 0; i < 600 && f * sr / 40 + i < n; ++i) x[f * sr / 40 + i] += a * std::exp(-i / 120.f) * std::sin(i * 0.15f);
            if (click > 0 && f % 7 == 3) x[f * sr / 40 + 300] += click;
        }
        return x;
    };
    auto m0 = measure(pulses(0, 0).data(), n, sr), m1 = measure(pulses(0.3f, 0).data(), n, sr), m2 = measure(pulses(0, 6).data(), n, sr);
    CHECK(m0.valid && m1.v[ROUGH] > m0.v[ROUGH] + 6, "character: rough %.1f vs even %.1f", m1.v[ROUGH], m0.v[ROUGH]);
    CHECK(m2.v[CRACKLE] > m0.v[CRACKLE] + 3, "character: crackle %.1f vs %.1f", m2.v[CRACKLE], m0.v[CRACKLE]);
    std::vector<float> lo(n), hi(n), tone(n);
    float z = 0;
    for (int i = 0; i < n; ++i) { float w = g(rng); z += (w - z) * 0.02f; lo[i] = z; hi[i] = w - z; tone[i] = 0.1f * g(rng) + 0.3f * std::sin(i * 2 * 3.14159f * 1000 / sr); }
    auto ml = measure(lo.data(), n, sr), mh = measure(hi.data(), n, sr), mt = measure(tone.data(), n, sr), mn = measure(hi.data(), n, sr);
    CHECK(ml.v[DEPTH] > mh.v[DEPTH] + 10 && mh.v[BRIGHT] > ml.v[BRIGHT] + 10, "character: depth / brightness");
    CHECK(mt.v[WHINE] > mn.v[WHINE] + 15, "character: whine %.1f vs %.1f", mt.v[WHINE], mn.v[WHINE]);

    // nudging: a number x1.25; an expression wrapped, its wrapper's factor changed, unwrapped at 1
    Document d;
    std::string err;
    CHECK(d.load(std::string(STUDIO_PATCH_DIR) + "/inline5.json", &err), "%s", err.c_str());
    auto cs = candidates(d.root);
    auto find = [&](const std::string& l) -> const Candidate* { for (auto& c : cs) if (c.label == l) return &c; return nullptr; };
    CHECK(find("knob depth") && find("fire.decay") && find("tube.time") && !find("firings.freq") && !find("exhaust.pan"), "character: candidates (%zu)", cs.size());
    Value r = d.root;
    const std::string before = sc::json::write(*d.node("fire")->get("decay"));
    nudge(r, *find("fire.decay"), 1);
    CHECK(sc::json::write(*r.get("nodes")->arr[2].get("decay")).find("1.25]") != std::string::npos, "character: wrapped");
    nudge(r, *find("fire.decay"), -1);
    CHECK(sc::json::write(*r.get("nodes")->arr[2].get("decay")) == before, "character: unwrapped at 1");

    // the Inline-5's macro knobs do what they're called (and the analysis finds it)
    DriveMeasure base;
    std::vector<Effect> fx;
    CHECK(measureEffects(d.root, d.dir(), &base, &fx, &err), "%s", err.c_str());
    auto eff = [&](const std::string& l, int w, int q) { for (auto& e : fx) if (e.c.label == l) return e.delta[w][q]; return 0.f; };
    std::printf("character: knob depth %+.2f dB depth, brightness %+.2f dB bright, roughness %+.2f dB rough, induction %+.2f dB loud (pulling)\n",
                eff("knob depth", CRUISE, DEPTH), eff("knob brightness", PULL, BRIGHT), eff("knob roughness", CRUISE, ROUGH), eff("knob induction", PULL, LOUD));
    CHECK(eff("knob depth", CRUISE, DEPTH) > 0.3f && eff("knob brightness", PULL, BRIGHT) > 0.5f && eff("knob roughness", CRUISE, ROUGH) > 0.3f &&
          eff("knob induction", PULL, LOUD) > 0.05f, "character: the macro knobs");
}

// a field as automations: read as rows, rows added and removed, modulators made -- and the patch
// still compiles each time, the field's value where it should be
static void automation_() {
    using namespace autom;
    Document d;
    std::string err;
    CHECK(d.load(std::string(STUDIO_PATCH_DIR) + "/inline5.json", &err), "%s", err.c_str());
    // the body's freq: a formula, rpmN through a range, the control "air", multiplied
    View v = read(*d.node("body")->get("freq"));
    CHECK(v.op == "mul" && v.rows.size() == 3 && v.rows[0].kind == FORMULA && v.rows[1].kind == SOURCE && v.rows[1].src == "rpmN" &&
          v.rows[1].curve && v.rows[2].kind == SOURCE && !v.rows[2].curve, "automation: body.freq's rows");
    CHECK(read(jnum(3)).rows[0].kind == NUMBER && read(jstr("load")).rows[0].kind == SOURCE, "automation: a number, a name");

    auto compiles = [&](const char* what) {
        std::string e;
        auto voice = sc::compilePatch(d.text(), 48000, d.dir(), &e);
        CHECK(voice != nullptr, "automation: %s doesn't compile: %s", what, e.c_str());
    };
    // a number automated: the curve is the value, flat where it was
    Value* boxy = d.node("boxy");
    jset(*boxy, "q", jnum(0.8));
    addAutomation(*boxy, "q", "rpm", d.root);
    v = read(*boxy->get("q"));
    std::vector<curves::Pt> pts;
    CHECK(v.op.empty() && v.rows[0].kind == SOURCE && v.rows[0].src == "rpm" && curves::readPoints(*boxy->get("q"), pts) &&
          pts.size() == 2 && pts[0].y == 0.8f && pts[1].y == 0.8f && pts[0].x == (float)d.root.get("idle")->num && pts[1].x == (float)d.root.get("redline")->num, "automation: a number over rpm (%g..%g)", pts[0].x, pts[1].x);
    compiles("one curve");
    // a second: a factor, flat at 1
    addAutomation(*boxy, "q", "brightness", d.root);
    v = read(*boxy->get("q"));
    CHECK(v.op == "mul" && v.rows.size() == 2 && curves::readPoints(*term(*jget(*boxy, "q"), v, 1), pts) && pts[0].y == 1 && pts[1].y == 1 && pts[1].x == 1,
          "automation: a factor over a knob");
    compiles("two rows");
    // a modulator: an LFO, swinging it 15 % either way
    const std::string id = newModulator(d.root, "lfo", "boxy_q");
    CHECK(id == "boxy_q_lfo" && d.control(id) && newModulator(d.root, "lfo", "boxy_q") == "boxy_q_lfo2", "automation: modulator ids");
    addModulation(*boxy, "q", id, d.root);
    v = read(*boxy->get("q"));
    CHECK(v.rows.size() == 3 && curves::readPoints(*term(*jget(*boxy, "q"), v, 2), pts) && pts[0].x == -1 && pts[0].y == 0.85f && pts[1].y == 1.15f,
          "automation: an LFO's swing");
    const std::string env = newModulator(d.root, "env", "boxy_gain");
    addModulation(*boxy, "freq", env, d.root);   // freq is {"src": "deepen", "scale": 450}: a formula row, then the envelope
    v = read(*boxy->get("freq"));
    CHECK(v.op == "mul" && v.rows.size() == 2 && v.rows[0].kind == FORMULA && v.rows[1].src == env, "automation: an envelope on a formula");
    compiles("modulators");
    // removing: down to the one row, then a number
    removeRow(*boxy, "q", 2, 0);
    removeRow(*boxy, "q", 1, 0);
    CHECK(read(*boxy->get("q")).op.empty() && read(*boxy->get("q")).rows[0].src == "rpm", "automation: back to one row");
    removeRow(*boxy, "q", 0, 0.8f);
    CHECK(boxy->get("q")->isNum() && boxy->get("q")->num == 0.8f, "automation: back to a number");
    // a source as it is, given a curve: the identity over its span
    Value* body = d.node("body");
    v = read(*body->get("freq"));
    CHECK(giveCurve(*jget(*body, "freq"), v, 2, d.root) && read(*body->get("freq")).rows[2].curve, "automation: air given a curve");
    compiles("a given curve");
    // a volume envelope: an ADSR on the gain, silent at 0, the gain's level at 1
    jset(*d.node("pre"), "gain", jnum(0.7));
    d.controls();
    const std::string venv = addVolumeEnvelope(d.root, *d.node("pre"));
    v = read(*d.node("pre")->get("gain"));
    CHECK(venv == "pre_env" && volumeEnvelope(d.root, *d.node("pre")) == venv && v.rows.size() == 1 && v.rows[0].src == venv &&
          curves::readPoints(*d.node("pre")->get("gain"), pts) && pts[0].y == 0 && pts[1].y == 0.7f && d.control(venv)->get("sustain"),
          "automation: a volume envelope");
    compiles("a volume envelope");
}

// deleting a block takes the wires from it too (an output left wired to nothing doesn't compile)
static void deleting_() {
    Document d;
    std::string err;
    CHECK(d.loadText(R"({"nodes": [{"id": "tone", "type": "osc"}, {"id": "lp", "type": "filter", "in": "tone"},
        {"id": "out", "type": "output", "in": [{"from": "lp", "gain": 0}, {"from": "tone", "gain": 0.5}]}]})", &err), "%s", err.c_str());
    deleteNode(d.root, "lp");
    CHECK(!d.node("lp") && wiredTo(*d.node("out"), "in") == std::vector<std::string>{"tone"} && wireGain(*d.node("out"), "in", "tone") == 0.5f,
          "deleting: the wire from it gone, the other kept at its level");
    CHECK(sc::compilePatch(d.text(), 48000, "", &err) != nullptr, "deleting: compiles: %s", err.c_str());
}

// the course: every lesson's patch compiles; every step's "show me" passes its own check, in order,
// and leaves a patch that still compiles
static void lessons_() {
    int steps = 0;
    for (auto& l : learn::lessons()) {
        Document d;
        std::string err;
        CHECK(d.loadText(l.patch, &err), "lesson '%s': %s", l.title.c_str(), err.c_str());
        CHECK(sc::compilePatch(d.text(), 48000, "", &err) != nullptr, "lesson '%s' doesn't compile: %s", l.title.c_str(), err.c_str());
        for (auto& st : l.steps) {
            ++steps;
            if (!st.done) continue;
            if (!st.done(d)) {
                CHECK(st.show != nullptr, "lesson '%s', step '%s': no show me", l.title.c_str(), st.title.c_str());
                if (st.show) st.show(d);
            }
            CHECK(st.done(d), "lesson '%s', step '%s': show me doesn't pass its check", l.title.c_str(), st.title.c_str());
            CHECK(sc::compilePatch(d.text(), 48000, "", &err) != nullptr, "lesson '%s', step '%s': %s", l.title.c_str(), st.title.c_str(), err.c_str());
        }
    }
    std::printf("lessons: %zu, %d steps\n", learn::lessons().size(), steps);
}


// the assistant's tools measure what's there, and its loop runs tools and applies a change
static void assistant_() {
    using assistant::Value;
    // a 440 Hz sine: one tone at 440; two sines 8 Hz apart: the level throbs at 8 Hz
    const std::string one = R"({"name": "t", "idle": 900, "redline": 7000, "gears": false,
        "nodes": [{"id": "a", "type": "osc", "shape": "sine", "freq": 440, "gain": 0.3}, {"id": "out", "type": "output", "in": "a"}]})";
    Value args;
    sc::json::parse(R"({"states": [{"rpm": 3000, "load": 0.3, "kmh": 60}]})", args);
    std::string m = assistant::measure(one, "", args);
    CHECK(m.find("strongest tones (Hz, dB below the strongest): 440.0") != std::string::npos, "the sine's tone: %s", m.c_str());
    const std::string two = R"({"name": "t", "idle": 900, "redline": 7000, "gears": false,
        "nodes": [{"id": "a", "type": "osc", "shape": "sine", "freq": 300, "gain": 0.3},
                  {"id": "b", "type": "osc", "shape": "sine", "freq": 308, "gain": 0.3},
                  {"id": "out", "type": "output", "in": ["a", "b"]}]})";
    m = assistant::measure(two, "", args);
    CHECK(m.find("strongest throb at 8.00 Hz") != std::string::npos, "the beat: %s", m.c_str());
    Value solo;
    sc::json::parse(R"({"states": [{"rpm": 3000, "load": 0.3, "kmh": 60}], "solo": "a"})", solo);
    m = assistant::measure(two, "", solo);
    CHECK(m.find("Soloing 'a'") != std::string::npos && m.find("308") == std::string::npos, "solo: %s", m.c_str());
    CHECK(assistant::describeBlocks(Value{}).find("- filter:") != std::string::npos, "the block list");
    Value ty;
    sc::json::parse(R"({"types": ["env"]})", ty);
    CHECK(assistant::describeBlocks(ty).find("- sustain (expression") != std::string::npos, "env's fields");
    CHECK(assistant::systemPrompt(assistant::Settings{}).size() > 5000, "the instructions carry the format");

    // the loop, against a scripted model: measure, change the patch, then report
    Document doc;
    std::string err;
    CHECK(doc.loadText(two, &err), "%s", err.c_str());
    assistant::Agent a;
    a.settings.key = "test";
    a.settings.model = "test/model";
    int call = 0;
    std::string lastBody;
    a.transport = [&](const std::string& body, std::string* resp, std::string*, std::atomic<bool>*, const assistant::OnData&) {
        lastBody = body;
        ++call;
        if (call == 1)
            *resp = R"({"choices": [{"message": {"role": "assistant", "content": "Measuring first.", "tool_calls": [
                {"id": "c1", "type": "function", "function": {"name": "measure", "arguments": "{\"states\": [{\"rpm\": 3000, \"load\": 0.3, \"kmh\": 60}]}"}},
                {"id": "c2", "type": "function", "function": {"name": "get_patch", "arguments": "{}"}}]}}]})";
        else if (call == 2) {
            Value p = doc.root;   // b moved a fifth up: no more beating
            for (auto& n : jget(p, "nodes")->arr) if (n.get("id")->str == "b") jset(n, "freq", jnum(450));
            Value argsV = jobj();
            jset(argsV, "patch", jstr(sc::json::write(p)));
            Value fn = jobj();
            jset(fn, "name", jstr("set_patch"));
            jset(fn, "arguments", jstr(sc::json::write(argsV)));
            Value tc = jobj();
            jset(tc, "id", jstr("c3"));
            jset(tc, "type", jstr("function"));
            jset(tc, "function", fn);
            Value tcs = jarr();
            tcs.arr.push_back(tc);
            Value msg = jobj();
            jset(msg, "role", jstr("assistant"));
            jset(msg, "content", jstr(""));
            jset(msg, "tool_calls", tcs);
            Value ch = jobj();
            jset(ch, "message", msg);
            Value chs = jarr();
            chs.arr.push_back(ch);
            Value r = jobj();
            jset(r, "choices", chs);
            *resp = sc::json::write(r);
        } else
            *resp = R"({"choices": [{"message": {"role": "assistant", "content": "Moved b to 450 Hz: the throb is gone."}}]})";
        return true;
    };
    a.uiTool = [&](const std::string& name, const Value& args, std::string*) -> std::string {
        if (name == "get_patch") return doc.text();
        Document d;
        std::string e;
        if (!d.loadText(args.get("patch")->str, &e)) return e;
        doc.checkpoint();
        doc.root = d.root;
        return "";
    };
    a.send("it throbs, fix it");
    for (int i = 0; i < 4000 && (a.busy() || i == 0); ++i) { a.pump(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    CHECK(!a.busy(), "the loop ended");
    CHECK(call == 3, "three model calls (%d)", call);
    CHECK(a.changes() == 1, "one change");
    CHECK(sc::json::write(*doc.node("b")->get("freq")) == "450", "the change applied");
    CHECK(lastBody.find("strongest throb at 8.00 Hz") != std::string::npos, "the measurement went back to the model");
    CHECK(lastBody.find("\"reasoning\": {\"effort\": \"low\"}") != std::string::npos, "thinking kept short by default");
    CHECK(lastBody.find("cache_control") == std::string::npos, "no cache marks for a model that caches by itself");
    {   // a Claude model: the instructions marked, and the automatic mark at the top
        assistant::Agent c;
        c.settings.key = "test";
        c.settings.model = "anthropic/claude-haiku-5.5";
        std::string body;
        c.transport = [&](const std::string& b, std::string* resp, std::string*, std::atomic<bool>*, const assistant::OnData&) {
            body = b;
            *resp = R"({"choices": [{"message": {"role": "assistant", "content": "Hello."}}]})";
            return true;
        };
        c.send("hi");
        for (int i = 0; i < 2000 && (c.busy() || i == 0); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        Value v;
        std::string perr;
        CHECK(sc::json::parse(body, v, &perr), "the body parses: %s (%zu bytes)", perr.c_str(), body.size());
        if (!v.get("messages")) return;
        const Value* sys = &v.get("messages")->arr[0];
        CHECK(sys->get("content")->isArr() && sys->get("content")->arr[0].get("cache_control"), "the instructions are marked");
        CHECK(v.get("cache_control") != nullptr, "the automatic mark");
    }
    CHECK(lastBody.find("\"tool_call_id\": \"c3\"") != std::string::npos, "tool results answer their calls");
    auto es = a.entries();
    CHECK(!es.empty() && es.back().text == "Moved b to 450 Hz: the throb is gone.", "the summary is shown");
    CHECK(doc.undo() && sc::json::write(*doc.node("b")->get("freq")) == "308", "one undo takes it back");
    // small edits: all or none
    {
        Value root = doc.root;
        Value ops;
        sc::json::parse(R"({"ops": [{"op": "set", "target": "node:a", "field": "gain", "value": 0.1},
                                    {"op": "add_node", "node": {"id": "lp", "type": "filter", "in": "a", "freq": 800}},
                                    {"op": "set", "target": "node:out", "field": "in", "value": ["lp", "b"]},
                                    {"op": "remove", "id": "b"}]})", ops);
        std::string e;
        CHECK(assistant::applyEdits(root, ops, &e), "edits: %s", e.c_str());
        Document d;
        d.root = root;
        CHECK(sc::compilePatch(d.text(), 48000, "", &e) != nullptr, "edited patch compiles: %s", e.c_str());
        CHECK(d.node("lp") && !d.node("b") && sc::json::write(*d.node("a")->get("gain")) == "0.1", "edits applied");
        CHECK(sc::json::write(*d.node("out")->get("in")) == "\"lp\"", "a removed node's wires go: %s", sc::json::write(*d.node("out")->get("in")).c_str());
        Value bad;
        sc::json::parse(R"({"ops": [{"op": "set", "target": "node:nope", "field": "gain", "value": 1}]})", bad);
        CHECK(!assistant::applyEdits(root, bad, &e) && e.find("no such target") != std::string::npos, "a bad target is refused: %s", e.c_str());
    }

    // a streamed answer, a tool call's arguments in pieces: progress shows, the edit applies
    {
        Document d2;
        std::string e;
        CHECK(d2.loadText(two, &e), "%s", e.c_str());
        assistant::Agent b;
        b.settings.key = "test";
        b.settings.model = "test/model";
        int n = 0;
        std::string seenStatus;
        b.transport = [&](const std::string&, std::string* resp, std::string*, std::atomic<bool>*, const assistant::OnData& on) {
            ++n;
            std::vector<std::string> pieces;
            if (n == 1)
                pieces = {": OPENROUTER PROCESSING\n\n",
                          "data: {\"choices\": [{\"delta\": {\"reasoning\": \"Two tones 8 Hz apart.\"}}]}\n\n",
                          "data: {\"choices\": [{\"delta\": {\"tool_calls\": [{\"index\": 0, \"id\": \"e1\", \"function\": {\"name\": \"edit_patch\", \"arguments\": \"{\\\"ops\\\": [{\\\"op\\\": \\\"set\\\", \"}}]}}]}\n\n",
                          "data: {\"choices\": [{\"delta\": {\"tool_calls\": [{\"index\": 0, \"function\": {\"arguments\": \"\\\"target\\\": \\\"node:b\\\", \\\"field\\\": \\\"freq\\\", \\\"value\\\": 450}]}\"}}]}}]}\n\n",
                          "data: {\"choices\": [], \"usage\": {\"cost\": 0.012, \"prompt_tokens\": 20000, \"prompt_tokens_details\": {\"cached_tokens\": 15000}}}\n\n", "data: [DONE]\n\n"};
            else
                pieces = {"data: {\"choices\": [{\"delta\": {\"content\": \"Moved b \"}}]}\n\n",
                          "data: {\"choices\": [{\"delta\": {\"content\": \"to 450 Hz.\"}}]}\n\n", "data: {\"choices\": [], \"usage\": {\"cost\": 0.003}}\n\n", "data: [DONE]\n\n"};
            for (auto& p : pieces) {
                on(p);
                resp->append(p);
                if (seenStatus.empty()) seenStatus = b.status();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return true;
        };
        b.uiTool = [&](const std::string& name, const Value& args, std::string*) -> std::string {
            if (name == "get_patch") return d2.text();
            Document x;
            std::string er;
            if (!x.loadText(args.get("patch")->str, &er)) return er;
            d2.checkpoint();
            d2.root = x.root;
            return "";
        };
        b.send("it throbs");
        for (int i = 0; i < 4000 && (b.busy() || i == 0); ++i) { b.pump(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        CHECK(n == 2 && b.changes() == 1, "streamed: %d calls, %d changes", n, b.changes());
        CHECK(sc::json::write(*d2.node("b")->get("freq")) == "450", "the streamed edit applied");
        CHECK(b.entries().back().text == "Moved b to 450 Hz.", "the streamed text: %s", b.entries().back().text.c_str());
        CHECK(std::fabs(b.cost() - 0.015) < 1e-6, "the cost adds up: %g", b.cost());
        CHECK(b.promptTokens() == 20000 && b.cachedTokens() == 15000, "cache use counted");
        CHECK(!seenStatus.empty(), "a status while it works");
    }
    // an empty answer, or one cut off, is said, not silently taken as done
    for (const char* answer : {R"({"choices": [{"message": {"role": "assistant", "content": ""}, "finish_reason": "stop"}]})",
                               R"({"choices": [{"message": {"role": "assistant", "content": ""}, "finish_reason": "length"}]})"}) {
        assistant::Agent c;
        c.settings.key = "test";
        c.settings.model = "test/model";
        c.transport = [&](const std::string&, std::string* resp, std::string*, std::atomic<bool>*, const assistant::OnData&) { *resp = answer; return true; };
        c.send("hello");
        for (int i = 0; i < 2000 && (c.busy() || i == 0); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(c.entries().back().kind == assistant::Entry::ERROR, "an empty answer is reported: %s", c.entries().back().text.c_str());
    }
    // the ears: a timeline row every 2 s of the drive, a sine's waveform, a picture
    {
        Value none;
        std::string tl = listen::timeline(one, "", none);
        int rows = 0;
        for (size_t at = tl.find("\n"); at != std::string::npos; at = tl.find("\n", at + 1)) rows++;
        CHECK(rows >= 27 && tl.find(" 440") != std::string::npos, "the timeline (%d lines): %s", rows, tl.substr(0, 900).c_str());
        Value tr;
        sc::json::parse(R"({"course": {"from_rpm": 1000, "to_rpm": 6000, "load": 1, "seconds": 4}, "every": 1, "trace": ["rpm", "node:a.freq"]})", tr);
        tl = listen::timeline(two, "", tr);
        CHECK(tl.find("A sweep from 1000 to 6000") != std::string::npos && tl.find("| 440") == std::string::npos && tl.find("| 300") != std::string::npos,
              "a sweep with traces: %s", tl.c_str());
        Value w;
        sc::json::parse(R"({"rpm": 3000, "load": 0.3})", w);
        std::string wf = listen::waveform(one, "", w);
        // 40 ms of 440 Hz: ~17.6 periods, ~35 zero crossings, symmetric
        CHECK(wf.find("asymmetry 1.00") != std::string::npos && (wf.find("35 zero") != std::string::npos || wf.find("36 zero") != std::string::npos),
              "a sine's waveform: %s", wf.c_str());
        sc::json::parse(R"({"rpm": 3000, "node": "a"})", w);
        CHECK(listen::waveform(two, "", w).find("Block 'a'") != std::string::npos, "a block's own signal");
        std::string png, cap, e;
        CHECK(listen::look(one, "", none, &png, &cap, &e) && png.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0 && png.size() < 400000,
              "the picture: %zu bytes %s", png.size(), e.c_str());
        CHECK(listen::base64("Man") == "TWFu" && listen::base64("Ma") == "TWE=", "base64");
    }

    // clips to hear: a WAV of the right length, a tone still at its pitch after going down to 16 kHz
    {
        Value held;
        sc::json::parse(R"({"what": "held", "rpm": 3000, "seconds": 2})", held);
        std::string wav, cap, e;
        CHECK(listen::clip(one, "", held, &wav, &cap, &e), "a clip: %s", e.c_str());
        CHECK(wav.compare(0, 4, "RIFF") == 0 && wav.size() == 44 + 2 * 32000, "a 2 s 16 kHz WAV: %zu bytes", wav.size());
        int zc = 0;
        for (size_t i = 46; i + 2 <= wav.size(); i += 2) {
            int16_t a0 = (int16_t)((uint8_t)wav[i - 2] | (uint8_t)wav[i - 1] << 8), a1 = (int16_t)((uint8_t)wav[i] | (uint8_t)wav[i + 1] << 8);
            zc += (a0 < 0) != (a1 < 0);
        }
        CHECK(std::abs(zc - 1760) < 10, "440 Hz still 440 Hz: %d crossings in 2 s", zc);
        Value drv;
        sc::json::parse(R"({"what": "drive", "from": 17, "to": 21})", drv);
        CHECK(listen::clip(two, "", drv, &wav, &cap, &e) && wav.size() == 44 + 2 * 64000 && cap.find("17.0 to 21.0") != std::string::npos,
              "a stretch of the drive: %zu bytes, %s %s", wav.size(), cap.c_str(), e.c_str());
    }

    // a model that hears: it gets listen, its clip follows the tool result, only the last two clips are kept
    {
        Document d3;
        std::string e;
        CHECK(d3.loadText(one, &e), "%s", e.c_str());
        assistant::Agent h;
        h.settings.key = "test";
        h.settings.model = "google/gemini-3.8-flash";
        h.settings.audio = true;
        int n = 0;
        std::vector<std::string> bodies;
        h.transport = [&](const std::string& body, std::string* resp, std::string*, std::atomic<bool>*, const assistant::OnData&) {
            bodies.push_back(body);
            ++n;
            if (n <= 3)
                *resp = R"({"choices": [{"message": {"role": "assistant", "content": "", "tool_calls": [{"id": "l)" + std::to_string(n) +
                        R"(", "type": "function", "function": {"name": "listen", "arguments": "{\"what\": \"held\", \"rpm\": 3000, \"seconds\": 1}"}}]}}]})";
            else
                *resp = R"({"choices": [{"message": {"role": "assistant", "content": "A pure, steady tone."}}]})";
            return true;
        };
        h.uiTool = [&](const std::string& name, const Value&, std::string*) -> std::string { return name == "get_patch" ? d3.text() : "no"; };
        h.send("what does it sound like?");
        for (int i = 0; i < 4000 && (h.busy() || i == 0); ++i) { h.pump(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        CHECK(n == 4, "four calls (%d)", n);
        CHECK(bodies[0].find("\"name\": \"listen\"") != std::string::npos, "a model that hears gets listen");
        CHECK(bodies[1].find("\"type\": \"input_audio\"") != std::string::npos && bodies[1].find("\"format\": \"wav\"") != std::string::npos,
              "the clip goes to the model");
        size_t clips = 0;
        for (size_t at = bodies[3].find("input_audio\", \"input_audio"); at != std::string::npos; at = bodies[3].find("input_audio\", \"input_audio", at + 1)) clips++;
        CHECK(clips == 2 && bodies[3].find("removed to save cost") != std::string::npos, "only the last two clips are sent (%zu)", clips);
        assistant::Agent q;
        q.settings.model = "x/y";
        CHECK(assistant::toolDefinitions(false, false).arr.size() == 8, "a model that doesn't hear: no listen (%zu tools)",
              assistant::toolDefinitions(false, false).arr.size());
    }

    // settings that do nothing are found: a lowpass's gain, a field a block doesn't have, a block no output hears
    {
        Value root;
        sc::json::parse(R"({"nodes": [{"id": "n", "type": "noise"}, {"id": "f", "type": "filter", "in": "n", "gain": 0.3, "colour": 1},
            {"id": "lost", "type": "osc"}, {"id": "out", "type": "output", "in": [{"from": "f", "gain": 0.5}]}]})", root);
        auto w = lintPatch(root);
        std::string all;
        for (auto& x : w) all += x + "\n";
        CHECK(w.size() == 3 && all.find("f.gain does nothing") != std::string::npos && all.find("no setting 'colour'") != std::string::npos &&
              all.find("lost isn't heard") != std::string::npos, "lint: %s", all.c_str());
        for (auto* p : {"inline5.json", "noise_roar.json"}) {
            Document d;
            std::string e;
            CHECK(d.load(std::string(STUDIO_PATCH_DIR) + "/" + p, &e), "%s", e.c_str());
            auto lw = lintPatch(d.root);
            CHECK(lw.empty(), "%s: %s", p, lw.empty() ? "" : lw[0].c_str());
        }
    }

    // sessions: saved as it goes, listed, loaded back
    {
        auto list = assistant::listSessions();
        CHECK(!list.empty(), "conversations are saved");
        bool found = false;
        for (auto& se : list) found |= se.title == "it throbs, fix it";
        CHECK(found, "with their first request as the title");
        assistant::Agent d;
        std::string e;
        for (auto& se : list)
            if (se.title == "it throbs, fix it") {
                CHECK(d.load(se.id, &e), "load: %s", e.c_str());
                CHECK(d.entries().back().text == "Moved b to 450 Hz: the throb is gone." && d.changes() == 1, "it comes back as it was");
            }
        CHECK(assistant::deleteSession(list[0].id) && assistant::listSessions().size() == list.size() - 1, "and can be deleted");
    }
    std::printf("assistant: tools and loop ok\n");
}

// every setting of every block and control is explained in words
static void fieldHelp_() {
    int n = 0;
    for (auto* list : {&sc::patchNodeTypes(), &sc::patchControlTypes()})
        for (auto& t : *list)
            for (auto& f : t.fields) {
                ++n;
                CHECK(fieldHelp(t.type, f.name) != nullptr, "no explanation for %s.%s", t.type, f.name);
            }
    for (const char* f : {"name", "idle", "redline", "engine", "gears", "launch", "trim", "clip", "highpass"})
        CHECK(fieldHelp("patch", f) != nullptr, "no explanation for the patch's %s", f);
    std::printf("explained: %d settings\n", n);
}

int main() {
    {   // the assistant's settings and sessions: a folder of the tests' own, never the user's
        char tmpl[] = "/tmp/studio-tests-XXXXXX";
        if (::mkdtemp(tmpl)) ::setenv("XDG_CONFIG_HOME", tmpl, 1);
    }
    fieldHelp_();
    assistant_();
    lessons_();
    deleting_();
    automation_();
    character_();
    wires_();
    curves_();
    exprs_();
    int n = 0;
    std::vector<std::filesystem::directory_entry> files;
    for (const char* dir : {"", "/templates"})
        for (auto& f : std::filesystem::directory_iterator(std::string(STUDIO_PATCH_DIR) + dir)) files.push_back(f);
    for (auto& f : files) {
        if (f.path().extension() != ".json") continue;
        n++;
        const std::string p = f.path().string();
        Document d;
        std::string err;
        CHECK(d.load(p, &err), "%s", err.c_str());
        std::string text = d.text();
        {   // a header of comments survives (a patch that has one)
            std::ifstream in(p);
            std::string first;
            std::getline(in, first);
            if (first.rfind("//", 0) == 0) CHECK(text.rfind("//", 0) == 0, "%s: the header comments are gone", p.c_str());
        }
        Document again;
        CHECK(again.loadText(text, &err), "%s: saved text doesn't parse: %s", p.c_str(), err.c_str());
        CHECK(sc::json::write(again.root) == sc::json::write(d.root), "%s: changed on the way through", p.c_str());
        CHECK(again.text() == text, "%s: text isn't stable", p.c_str());
        CHECK(sc::compilePatch(text, 48000, d.dir(), &err) != nullptr, "%s: saved text doesn't compile: %s", p.c_str(), err.c_str());

        // an edit, undone and redone
        const std::string before = sc::json::write(d.root);
        d.checkpoint();
        jset(*d.node(sc::json::write(*jget(d.nodes().arr[0], "id")).substr(1, sc::json::write(*jget(d.nodes().arr[0], "id")).size() - 2)), "gain", jnum(0.123));
        const std::string after = sc::json::write(d.root);
        CHECK(after != before && d.dirty, "%s: the edit didn't land", p.c_str());
        CHECK(d.undo() && sc::json::write(d.root) == before, "%s: undo", p.c_str());
        CHECK(d.redo() && sc::json::write(d.root) == after, "%s: redo", p.c_str());
        CHECK(!d.redo(), "%s: redo past the end", p.c_str());
        CHECK(!d.freshId("osc").empty() && !d.idTaken(d.freshId("osc")) && d.idTaken("rpm"), "%s: ids", p.c_str());
    }
    // comments: the header block is kept; those inside are counted (saving drops them), and a
    // "//" inside a string isn't one
    {
        Document c;
        c.loadText("// head\n{\n  // inside\n  \"name\": \"a // b\", // after\n  \"nodes\": []\n}\n", nullptr);
        CHECK(c.inlineComments == 2, "counted %d inline comments", c.inlineComments);
        CHECK(c.text().rfind("// head\n{", 0) == 0, "header not kept");
    }
    // a control list made where there was none goes before the nodes
    Document d;
    d.loadText(R"({"name": "x", "nodes": [{"id": "o", "type": "osc"}, {"id": "out", "type": "output", "in": "o"}]})", nullptr);
    d.controls();
    CHECK(d.root.obj[1].first == "controls", "controls placed at %s", d.root.obj[1].first.c_str());
    CHECK(n > 0, "no patches");
    if (failures) std::printf("%d FAILED\n", failures); else std::printf("studio: all passed (%d patches)\n", n);
    return failures ? 1 : 0;
}
