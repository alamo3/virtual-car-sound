// A field as FMOD Studio shows a property: a list of automations -- each a curve drawn over one of
// the car's parameters (rpm, load, a knob, a modulator) -- combined. Over the patch's expressions
// (no new format, no UI here: tested):
//   a number                           one row: the value
//   "load" / {"src": "load", curve}    one row: the curve gives the field's value
//   {"mul": [a, b, ...], steps}        a row a term, multiplied (add: added); steps after (smooth...)
//   anything else                      one row: a formula
#pragma once

#include <string>
#include <vector>

#include "document.h"

namespace autom {

enum Kind { NUMBER, SOURCE, FORMULA };
struct Row {
    Kind kind;
    std::string src;     // SOURCE: the parameter it follows
    bool curve = false;  // SOURCE: drawn as a curve (else the parameter as it is)
};
struct View {
    std::string op;              // "mul", "add", or "" (one row)
    std::vector<Row> rows;
    std::vector<std::string> steps;   // the combination's own steps (smooth, clamp...), applied after
};
View read(const Value& field);
Value* term(Value& field, const View& v, int row);   // the row's expression
std::string termPath(const View& v, int row);        // its trace suffix ("" or "/k")

// the span a parameter covers: the car's (rpm idle..redline), a knob's min..max, a modulator's
// (an LFO / wander -1..1), else 0..1
void span(const Value& root, const std::string& src, float& lo, float& hi);
bool isModulator(const Value& root, const std::string& src, std::string* type = nullptr);   // env, lfo, random, wander

// adds an automation over src. A number k becomes the curve itself (flat at k: shape it from there);
// otherwise a new factor (flat at 1, so nothing changes until it's drawn) -- or, added, at 0.
void addAutomation(Value& obj, const char* field, const std::string& src, const Value& root);
// the same, the curve with some depth: a modulator's swing (x0.85..x1.15 around the value)
void addModulation(Value& obj, const char* field, const std::string& src, const Value& root);
// removes a row; the last one leaves the number `fallback`
void removeRow(Value& obj, const char* field, int row, float fallback);
// gives a row that follows a parameter as it is a curve to draw (identity over its span)
bool giveCurve(Value& field, const View& v, int row, const Value& root);
// a new modulator control (type env / lfo / random / wander) with a free id from base; its id
std::string newModulator(Value& root, const std::string& type, const std::string& base);
// a volume envelope on a block, as a synth has on its notes: a new ADSR (opened by any touch of the
// pedal, to start from) on its gain, silent until it opens, up to the gain's level. Its id ("" if the
// block has no gain).
std::string addVolumeEnvelope(Value& root, Value& node);
// the envelope already on its gain, if any
std::string volumeEnvelope(const Value& root, const Value& node);

}  // namespace autom
