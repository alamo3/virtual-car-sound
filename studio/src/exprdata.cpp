#include "exprdata.h"

#include <cstdio>

#include "curvedata.h"

namespace exprs {

const std::vector<Op>& ops() {
    static const std::vector<Op> o = {
        {"mul", "multiply", " * ", "multiplied together (a level times a level: both have to be up)"},
        {"add", "add", " + ", "added together"},
        {"sub", "subtract", " - ", "the first minus the rest"},
        {"div", "divide", " / ", "the first divided by the rest"},
        {"min", "smallest of", ", ", "whichever is lowest"},
        {"max", "largest of", ", ", "whichever is highest"}};
    return o;
}

const std::vector<Step>& steps() {
    static const std::vector<Step> s = {
        {"pow", "power", "bends it (of 0..1): under 1 it rises fast then levels off, over 1 it starts slow and rises late"},
        {"curve", "shape", "a curve you draw: how the output follows its input, point by point (holding its ends)"},
        {"scale", "times", "multiplied by this"},
        {"offset", "plus", "this added"},
        {"clamp", "keep within", "never below the first, never above the second"},
        {"smooth", "smooth", "glides to changes over this many seconds (two: rising, falling)"}};
    return s;
}

const char* opKey(const Value& e) {
    if (!e.isObj()) return nullptr;
    for (auto& o : ops()) if (e.get(o.key)) return o.key;
    return nullptr;
}

bool isStepKey(const std::string& k) {
    return k == "pow" || k == "curve" || k == "range" || k == "scale" || k == "offset" || k == "clamp" || k == "smooth";
}

bool hasStep(const Value& e, const char* key) {
    if (!e.isObj()) return false;
    if (std::string(key) == "curve") return e.get("curve") || e.get("range");
    return e.get(key) != nullptr;
}

bool hasSteps(const Value& e) {
    if (!e.isObj()) return false;
    for (auto& kv : e.obj) if (isStepKey(kv.first)) return true;
    return false;
}

Value baseOf(const Value& e) {
    if (!e.isObj()) return e;
    if (const Value* s = e.get("src")) return *s;
    if (const char* k = opKey(e)) { Value o = jobj(); jset(o, k, *e.get(k)); return o; }
    return jnum(0);
}

void setBase(Value& e, Value base) {
    std::vector<std::pair<std::string, Value>> kept;
    if (e.isObj()) for (auto& kv : e.obj) if (isStepKey(kv.first) || kv.first == "comment") kept.push_back(kv);
    bool stepped = false;
    for (auto& kv : kept) stepped |= isStepKey(kv.first);
    if (!stepped) { e = base; return; }
    Value out;
    if (opKey(base) && !hasSteps(base)) out = base;   // a combination carries the steps itself
    else { out = jobj(); jset(out, "src", base); }
    for (auto& kv : kept) jset(out, kv.first, kv.second);
    e = out;
}

Value* steppedSlot(Value& e) { return e.isObj() ? &e : nullptr; }

static std::string sourceName(const Value& e) {
    if (e.isStr()) return e.str;
    if (e.isObj()) if (const Value* s = e.get("src")) return sourceName(*s);
    return "";
}

void addStep(Value& e, const char* key, const Value& root) {
    const std::string k = key;
    if (hasStep(e, key)) return;
    if (!e.isObj() || (!e.get("src") && !opKey(e))) { Value o = jobj(); jset(o, "src", e); e = o; }
    if (k == "pow") jset(e, "pow", jnum(2));
    else if (k == "scale") jset(e, "scale", jnum(1));
    else if (k == "offset") jset(e, "offset", jnum(0));
    else if (k == "smooth") jset(e, "smooth", jnum(0.05));
    else if (k == "clamp") { Value a = jarr(); a.arr = {jnum(0), jnum(1)}; jset(e, "clamp", a); }
    else if (k == "curve") {
        // a straight line over the source's usual span, as it was (after pow: 0..1 stays 0..1)
        float lo, hi;
        curves::sourceSpan(root, sourceName(e), lo, hi);
        const Value* b = e.get("src");
        if (b && b->isNum()) { float c = (float)b->num; curves::writePoints(e, {{0.f, c}, {1.f, c}}); jset(e, "src", jstr("load")); }
        else curves::writePoints(e, {{lo, lo}, {hi, hi}});
    }
}

void removeStep(Value& e, const char* key) {
    if (!e.isObj()) return;
    if (std::string(key) == "curve") { jerase(e, "curve"); jerase(e, "range"); }
    else jerase(e, key);
    // nothing left but its source: just the source
    if (!hasSteps(e) && e.get("src")) {
        bool other = false;
        for (auto& kv : e.obj) other |= kv.first != "src";
        if (!other) { Value s = *e.get("src"); e = s; }
    }
}

static std::string fmt(double x) {
    char b[32];
    std::snprintf(b, sizeof b, "%.4g", x);
    return b;
}

std::string describe(const Value& e) {
    if (e.isNum()) return fmt(e.num);
    if (e.isStr()) return e.str;
    if (e.type == Value::Bool) return e.b ? "1" : "0";
    if (!e.isObj()) return "?";
    std::string out;
    if (const Value* s = e.get("src")) {
        out = describe(*s);
        if (s->isObj() && hasSteps(*s)) out = "(" + out + ")";
    } else if (const char* k = opKey(e)) {
        const Op* op = nullptr;
        for (auto& o : ops()) if (std::string(o.key) == k) op = &o;
        std::string terms;
        const Value* a = e.get(k);
        if (a && a->isArr()) for (size_t i = 0; i < a->arr.size(); ++i) {
            std::string t = describe(a->arr[i]);
            if (a->arr[i].isObj() && (hasSteps(a->arr[i]) || opKey(a->arr[i]))) t = "(" + t + ")";
            terms += (i ? op->sym : "") + t;
        }
        out = (std::string(k) == "min" || std::string(k) == "max") ? std::string(k) + "(" + terms + ")" : terms;
        if (hasSteps(e)) out = "(" + out + ")";
    }
    auto pair = [](const Value* v) { return v && v->isArr() && v->arr.size() == 2 ? fmt(v->arr[0].num) + ".." + fmt(v->arr[1].num) : std::string("?"); };
    if (const Value* p = e.get("pow")) out += " ^" + fmt(p->num);
    if (const Value* r = e.get("range")) out += " -> " + pair(r);
    if (const Value* c = e.get("curve"); c && c->isArr()) out += " -> a curve (" + std::to_string(c->arr.size()) + " points)";
    if (const Value* x = e.get("scale")) out += " * " + fmt(x->num);
    if (const Value* x = e.get("offset")) out += (x->num < 0 ? " - " : " + ") + fmt(x->num < 0 ? -x->num : x->num);
    if (const Value* x = e.get("clamp")) out += ", in " + pair(x);
    if (const Value* x = e.get("smooth")) out += ", smoothed " + (x->isNum() ? fmt(x->num) : pair(x)) + " s";
    return out;
}

}  // namespace exprs
