#include "automation.h"

#include <cmath>

#include "curvedata.h"
#include "exprdata.h"

namespace autom {

namespace {

// open on any touch of the pedal (5 % reads as 0.5)
Value parseGate() { Value g = jobj(); jset(g, "src", jstr("pedal")); jset(g, "scale", jnum(10)); return g; }

Row classify(const Value& t) {
    if (t.isNum()) return {NUMBER, "", false};
    if (t.isStr()) return {SOURCE, t.str, false};
    if (t.isObj() && !exprs::opKey(t)) {
        const Value* s = t.get("src");
        if (s && s->isStr()) {
            // a source, through a curve or range (pow before it is part of the drawing); other steps:
            // it's still one parameter, but a formula to show it whole
            bool other = false;
            for (auto& kv : t.obj) if (exprs::isStepKey(kv.first) && kv.first != "curve" && kv.first != "range" && kv.first != "pow" && kv.first != "smooth") other = true;
            if (!other) return {SOURCE, s->str, t.get("curve") || t.get("range")};
        }
    }
    return {FORMULA, "", false};
}

Value flat(const Value& root, const std::string& src, float y) {
    float lo, hi;
    span(root, src, lo, hi);
    Value e = jobj();
    jset(e, "src", jstr(src));
    curves::writePoints(e, {{lo, y}, {hi, y}});
    return e;
}

}  // namespace

View read(const Value& f) {
    View v;
    if (const char* k = exprs::opKey(f); k && (std::string(k) == "mul" || std::string(k) == "add")) {
        const Value* terms = f.get(k);
        if (terms && terms->isArr() && !terms->arr.empty()) {
            v.op = k;
            for (auto& t : terms->arr) v.rows.push_back(classify(t));
            for (auto& kv : f.obj) if (exprs::isStepKey(kv.first)) v.steps.push_back(kv.first);
            return v;
        }
    }
    v.rows.push_back(classify(f));
    return v;
}

Value* term(Value& f, const View& v, int row) {
    if (v.op.empty()) return row == 0 ? &f : nullptr;
    Value* t = jget(f, v.op);
    return t && row < (int)t->arr.size() ? &t->arr[row] : nullptr;
}

std::string termPath(const View& v, int row) { return v.op.empty() ? "" : "/" + std::to_string(row); }

bool isModulator(const Value& root, const std::string& src, std::string* type) {
    const Value* cs = root.get("controls");
    if (!cs || !cs->isArr()) return false;
    for (auto& c : cs->arr) {
        const Value* id = c.get("id");
        const Value* ty = c.get("type");
        if (id && id->isStr() && id->str == src && ty && ty->isStr()) {
            if (type) *type = ty->str;
            return ty->str == "env" || ty->str == "lfo" || ty->str == "random" || ty->str == "wander";
        }
    }
    return false;
}

void span(const Value& root, const std::string& src, float& lo, float& hi) {
    curves::sourceSpan(root, src, lo, hi);
    if (const Value* ks = root.get("knobs"); ks && ks->isObj())
        if (const Value* k = ks->get(src)) {
            lo = 0; hi = 1;
            if (k->isObj()) {
                if (const Value* a = k->get("min"); a && a->isNum()) lo = (float)a->num;
                if (const Value* b = k->get("max"); b && b->isNum()) hi = (float)b->num;
            }
            return;
        }
    std::string type;
    if (isModulator(root, src, &type) && (type == "lfo" || type == "wander")) { lo = -1; hi = 1; }
    if (src == "power" || src == "turn") lo = -1;
    if (src == "gear") { lo = 1; hi = 7; }
}

void addAutomation(Value& obj, const char* field, const std::string& src, const Value& root) {
    Value* f = jget(obj, field);
    if (!f) { jset(obj, field, jnum(1)); f = jget(obj, field); }
    if (f->isNum()) { *f = flat(root, src, (float)f->num); return; }
    View v = read(*f);
    if (v.op.empty()) {
        Value m = jobj(), terms = jarr();
        terms.arr = {*f, flat(root, src, 1.f)};
        jset(m, "mul", terms);
        *f = m;
        return;
    }
    jget(*f, v.op)->arr.push_back(flat(root, src, v.op == "add" ? 0.f : 1.f));
}

void addModulation(Value& obj, const char* field, const std::string& src, const Value& root) {
    const Value* f0 = obj.get(field);
    const bool number = !f0 || f0->isNum();
    const float k = number ? (f0 ? (float)f0->num : 1.f) : 1.f;
    addAutomation(obj, field, src, root);
    Value* f = jget(obj, field);
    View v = read(*f);
    const bool added = v.op == "add";
    Value* t = term(*f, v, (int)v.rows.size() - 1);
    float lo, hi;
    span(root, src, lo, hi);
    // an envelope on a level: silence until it opens, up to the level (a synth's amp envelope)
    std::string type;
    isModulator(root, src, &type);
    if (type == "env" && std::string(field) == "gain") {
        curves::writePoints(*t, {{0, 0}, {1, number ? k : 1.f}});
        return;
    }
    // the swing: around the value for a modulator that goes both ways, up from it for one from 0
    const float c = added ? 0.f : 1.f, d = 0.15f;
    float a = lo < 0 ? c - d : c, b = lo < 0 ? c + d : c + 2 * d;
    if (number) { a = k * (lo < 0 ? 1 - d : 1); b = k * (lo < 0 ? 1 + d : 1 + 2 * d); }
    curves::writePoints(*t, {{lo, a}, {hi, b}});
}

void removeRow(Value& obj, const char* field, int row, float fallback) {
    Value* f = jget(obj, field);
    if (!f) return;
    View v = read(*f);
    if (v.op.empty()) { *f = jnum(fallback); return; }
    Value* terms = jget(*f, v.op);
    terms->arr.erase(terms->arr.begin() + row);
    if (terms->arr.empty()) { *f = jnum(fallback); return; }
    if (terms->arr.size() == 1 && v.steps.empty()) { Value only = terms->arr[0]; *f = only; }
}

bool giveCurve(Value& f, const View& v, int row, const Value& root) {
    Value* t = term(f, v, row);
    if (!t || row >= (int)v.rows.size() || v.rows[row].kind != SOURCE || v.rows[row].curve) return false;
    float lo, hi;
    span(root, v.rows[row].src, lo, hi);
    if (t->isStr()) { Value e = jobj(); jset(e, "src", *t); *t = e; }
    curves::writePoints(*t, {{lo, lo}, {hi, hi}});
    return true;
}

std::string newModulator(Value& root, const std::string& type, const std::string& base) {
    Value* cs = jget(root, "controls");
    if (!cs) { jset(root, "controls", jarr()); cs = jget(root, "controls"); }
    auto taken = [&](const std::string& id) {
        for (const char* list : {"controls", "nodes"})
            if (const Value* l = root.get(list); l && l->isArr())
                for (auto& o : l->arr) if (const Value* i = o.get("id"); i && i->isStr() && i->str == id) return true;
        if (const Value* ks = root.get("knobs"); ks && ks->get(id)) return true;
        return false;
    };
    std::string id = base + "_" + type;
    for (int n = 2; taken(id); ++n) id = base + "_" + type + std::to_string(n);
    Value c = jobj();
    jset(c, "id", jstr(id));
    jset(c, "type", jstr(type));
    if (type == "env") { Value on = jarr(); on.arr.push_back(jstr("shift")); jset(c, "on", on); jset(c, "attack", jnum(0.01)); jset(c, "hold", jnum(0.05)); jset(c, "decay", jnum(0.4)); }
    else if (type == "lfo") jset(c, "rate", jnum(2));
    else if (type == "random") { Value on = jarr(); on.arr.push_back(jstr("shift")); jset(c, "on", on); jset(c, "rate", jnum(0)); }
    else if (type == "wander") jset(c, "rate", jnum(1));
    cs->arr.push_back(c);
    return id;
}

std::string volumeEnvelope(const Value& root, const Value& node) {
    const Value* g = node.get("gain");
    if (!g) return "";
    const std::string j = sc::json::write(*g);
    if (const Value* cs = root.get("controls"); cs && cs->isArr())
        for (auto& c : cs->arr) {
            const Value* i = c.get("id");
            const Value* t = c.get("type");
            if (i && i->isStr() && t && t->isStr() && t->str == "env" && j.find("\"" + i->str + "\"") != std::string::npos) return i->str;
        }
    return "";
}

std::string addVolumeEnvelope(Value& root, Value& node) {
    const Value* idv = node.get("id");
    if (!idv || !idv->isStr()) return "";
    const std::string id = idv->str;
    const std::string env = newModulator(root, "env", id);
    // find it again: newModulator may have moved the controls list
    Value* cs = jget(root, "controls");
    for (auto& c : cs->arr)
        if (const Value* i = c.get("id"); i && i->isStr() && i->str == env) {
            jerase(c, "on");
            jset(c, "gate", parseGate());
            jset(c, "attack", jnum(0.05));
            jset(c, "hold", jnum(0));
            jset(c, "decay", jnum(0.3));
            jset(c, "sustain", jnum(0.6));
            jset(c, "release", jnum(0.5));
        }
    addModulation(node, "gain", env, root);
    return env;
}

}  // namespace autom
