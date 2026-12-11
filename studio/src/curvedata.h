// An expression's curve as points: read from its "curve" or "range", written back (a range stays a
// range while it's two points at 0 and 1), evaluated as the patch does (piecewise linear, holding its ends).
#pragma once

#include <string>
#include <vector>

#include "document.h"

namespace curves {

struct Pt { float x, y; };

float tidy(float v, float span);                           // rounded to 4 significant figures of span
bool readPoints(const Value& expr, std::vector<Pt>& pts);  // false: it has neither
void writePoints(Value& expr, const std::vector<Pt>& pts);
float curveAt(const std::vector<Pt>& pts, float x);
// the span a source usually covers (rpm: the patch's idle..redline; kmh: 0..200; else 0..1)
void sourceSpan(const Value& root, const std::string& src, float& lo, float& hi);
// gives obj[field] a curve: a number becomes a flat line over load, a source's name a straight
// line over its span, a mapping gets one added. False if it has one already (or isn't there).
bool addCurve(Value& obj, const char* field, const Value& root);
bool hasCurve(const Value* expr);

}  // namespace curves
