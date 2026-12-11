// The curve editor's data: an expression's "curve" / "range" as points, and back (no UI: tested).
#include "curvedata.h"

#include <cmath>

namespace curves {

// a value rounded to what a drag can mean: 4 significant figures of the view's span
float tidy(float v, float span) {
    if (span <= 0) return v;
    float step = std::pow(10.f, std::floor(std::log10(span)) - 3);
    return std::round(v / step) * step;
}

bool readPoints(const Value& e, std::vector<Pt>& pts) {
    pts.clear();
    if (const Value* c = e.get("curve"); c && c->isArr()) {
        for (auto& p : c->arr)
            if (p.isArr() && p.arr.size() == 2 && p.arr[0].isNum() && p.arr[1].isNum()) pts.push_back({(float)p.arr[0].num, (float)p.arr[1].num});
        return !pts.empty();
    }
    if (const Value* r = e.get("range"); r && r->isArr() && r->arr.size() == 2 && r->arr[0].isNum() && r->arr[1].isNum()) {
        pts = {{0.f, (float)r->arr[0].num}, {1.f, (float)r->arr[1].num}};
        return true;
    }
    return false;
}

// back into the expression: two points at x 0 and 1 stay a "range", anything else is a "curve"
void writePoints(Value& e, const std::vector<Pt>& pts) {
    const bool wasRange = e.get("range") != nullptr;
    jerase(e, "range");
    jerase(e, "curve");
    if (wasRange && pts.size() == 2 && pts[0].x == 0.f && pts[1].x == 1.f) {
        Value r = jarr();
        r.arr = {jnum(pts[0].y), jnum(pts[1].y)};
        jset(e, "range", r);
        return;
    }
    Value c = jarr();
    for (auto& p : pts) { Value q = jarr(); q.arr = {jnum(p.x), jnum(p.y)}; c.arr.push_back(q); }
    jset(e, "curve", c);
}

float curveAt(const std::vector<Pt>& p, float x) {
    if (x <= p.front().x) return p.front().y;
    if (x >= p.back().x) return p.back().y;
    size_t k = 1;
    while (p[k].x < x) k++;
    float t = (x - p[k - 1].x) / std::max(1e-9f, p[k].x - p[k - 1].x);
    return p[k - 1].y + (p[k].y - p[k - 1].y) * t;
}

// the span a source usually covers, for a new curve on it
void sourceSpan(const Value& root, const std::string& src, float& lo, float& hi) {
    lo = 0; hi = 1;
    auto num = [&](const char* k, float d) { const Value* v = root.get(k); return v && v->isNum() ? (float)v->num : d; };
    if (src == "rpm") { lo = num("idle", 800); hi = num("redline", 7000); }
    else if (src == "kmh") hi = 200;
    else if (src == "fireHz") { lo = num("idle", 800) / 60.f * 2.5f; hi = num("redline", 7000) / 60.f * 2.5f; }
    else if (src == "motorRpm") hi = 15000;
}

// a curve to edit for this expression: a plain source name becomes {"src": name, "curve": ...};
// a mapping without one gets a straight line over its source's usual span (holding its ends)
bool addCurve(Value& obj, const char* field, const Value& root) {
    Value* v = jget(obj, field);
    if (!v) return false;
    std::string src = v->isStr() ? v->str : "";
    if (v->isObj()) if (const Value* sv = v->get("src"); sv && sv->isStr()) src = sv->str;
    if (v->isObj() && (v->get("curve") || v->get("range"))) return false;
    float lo, hi;
    sourceSpan(root, src, lo, hi);
    if (v->isNum()) {   // a constant: a flat line over load, to shape from there
        float k = (float)v->num;
        Value e = jobj();
        jset(e, "src", jstr("load"));
        writePoints(e, {{0.f, k}, {1.f, k}});
        jset(obj, field, e);
    } else if (v->isStr()) {
        Value e = jobj();
        jset(e, "src", jstr(src));
        writePoints(e, {{lo, lo}, {hi, hi}});
        jset(obj, field, e);
    } else if (v->isObj()) {
        // after pow, if there is one: pow of a span 0..1 stays 0..1
        writePoints(*v, {{lo, lo}, {hi, hi}});
    } else return false;
    return true;
}

bool hasCurve(const Value* v) { return v && v->isObj() && (v->get("curve") || v->get("range")); }

}  // namespace curves
