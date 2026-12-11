// The wires into a node's inputs, as the patch has them: a node's id, or {"from": id, "gain": g}
// for a wire at its own level (no UI here: tested).
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "wires.h"

#include "patch.h"

namespace {
const std::string* wireFrom(const Value& e) {
    if (e.isStr()) return &e.str;
    const Value* f = e.isObj() ? e.get("from") : nullptr;
    return f && f->isStr() ? &f->str : nullptr;
}
}  // namespace

std::vector<std::string> wiredTo(const Value& n, const char* port) {
    std::vector<std::string> ids;
    const Value* w = jget(const_cast<Value&>(n), port);
    if (!w) return ids;
    if (w->isArr()) { for (auto& a : w->arr) if (auto* f = wireFrom(a)) ids.push_back(*f); }
    else if (auto* f = wireFrom(*w)) ids.push_back(*f);
    return ids;
}

float wireGain(const Value& n, const char* port, const std::string& from) {
    const Value* w = jget(const_cast<Value&>(n), port);
    if (!w) return 1.f;
    auto of = [&](const Value& e) -> const Value* {
        const std::string* f = wireFrom(e);
        if (!f || *f != from || !e.isObj()) return nullptr;
        const Value* g = e.get("gain");
        return g && g->isNum() ? g : nullptr;
    };
    if (w->isArr()) { for (auto& a : w->arr) if (const Value* g = of(a)) return (float)g->num; }
    else if (const Value* g = of(*w)) return (float)g->num;
    return 1.f;
}

void setWireGain(Value& n, const char* port, const std::string& from, float gain) {
    Value* w = jget(n, port);
    if (!w) return;
    auto fix = [&](Value& e) {
        const std::string* f = wireFrom(e);
        if (!f || *f != from) return;
        const std::string id = *f;
        if (std::fabs(gain - 1.f) < 1e-4f) { e = jstr(id); return; }   // at 1, back to a plain id
        Value o = jobj();
        jset(o, "from", jstr(id));
        jset(o, "gain", jnum(std::round(gain * 10000.f) / 10000.f));
        e = o;
    };
    if (w->isArr()) for (auto& a : w->arr) fix(a);
    else {
        fix(*w);
        // the patch takes a wire with its own level only in a list: [{"from": "lp", "gain": 0.5}]
        if (w->isObj()) { Value l = jarr(); l.arr.push_back(*w); *w = l; }
    }
}

std::string wireLabel(const Value& n, const char* port, const std::string& from) {
    const float g = wireGain(n, port, from);
    if (std::fabs(g - 1.f) < 1e-4f) return from;
    char b[32];
    if (g <= 0.f) std::snprintf(b, sizeof b, " off");
    else std::snprintf(b, sizeof b, " %+.0f dB", 20.f * std::log10(g));
    return from + b;
}


void setWired(Value& n, const char* port, const std::vector<std::string>& ids) {
    std::vector<float> gains;
    for (auto& i : ids) gains.push_back(wireGain(n, port, i));
    if (ids.empty()) jerase(n, port);
    else if (ids.size() == 1) jset(n, port, jstr(ids[0]));
    else { Value a = jarr(); for (auto& i : ids) a.arr.push_back(jstr(i)); jset(n, port, a); }
    for (size_t k = 0; k < ids.size(); ++k) setWireGain(n, port, ids[k], gains[k]);
}

void deleteNode(Value& root, const std::string& id) {
    Value* nodes = jget(root, "nodes");
    if (!nodes || !nodes->isArr()) return;
    for (size_t i = 0; i < nodes->arr.size(); ++i)
        if (const Value* v = nodes->arr[i].get("id"); v && v->isStr() && v->str == id) { nodes->arr.erase(nodes->arr.begin() + (long)i); break; }
    for (auto& n : nodes->arr) {
        const Value* ty = n.get("type");
        if (!ty || !ty->isStr()) continue;
        for (auto& t : sc::patchNodeTypes()) {
            if (ty->str != t.type) continue;
            for (const char* p : t.inputs) {
                auto ids = wiredTo(n, p);
                auto e = std::remove(ids.begin(), ids.end(), id);
                if (e != ids.end()) { ids.erase(e, ids.end()); setWired(n, p, ids); }
            }
        }
    }
}
