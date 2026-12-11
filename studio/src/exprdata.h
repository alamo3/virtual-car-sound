// An expression as the visual editor sees it (no UI here: tested). Every expression is
//   a base:  a number, a source's name ("load", a knob, a control), a combination
//            ({"mul": [terms]}, add, sub, div, min, max) or another expression ({"src": ...})
//   then steps, applied in this order: pow, curve (or range), scale, offset, clamp, smooth.
// The editor changes the base or the steps; these keep the JSON as small as it can be ("load"
// rather than {"src": "load"}).
#pragma once

#include <string>
#include <vector>

#include "document.h"

namespace exprs {

struct Op { const char* key; const char* name; const char* sym; const char* help; };
const std::vector<Op>& ops();                     // mul, add, sub, div, min, max
struct Step { const char* key; const char* name; const char* help; };
const std::vector<Step>& steps();                 // in the order they're applied ("curve" stands for curve / range)

const char* opKey(const Value& e);                // the combination it is, or nullptr
bool isStepKey(const std::string& k);             // pow, curve, range, scale, offset, clamp, smooth
bool hasStep(const Value& e, const char* key);    // "curve" is true for a range too
bool hasSteps(const Value& e);

Value baseOf(const Value& e);                     // its base, as an expression of its own
void setBase(Value& e, Value base);               // its steps kept
// adds a step at its starting value (src: the base's source name, for a curve's span)
void addStep(Value& e, const char* key, const Value& root);
void removeStep(Value& e, const char* key);       // "curve" removes a range too
Value* steppedSlot(Value& e);                     // the object the steps live in (nullptr: none yet)

std::string describe(const Value& e);             // one line: "load -> 10..2", "rpm * 0.45, in 300..3200"

}  // namespace exprs
