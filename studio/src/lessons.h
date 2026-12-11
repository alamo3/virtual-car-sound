// The guided course: lessons for a beginner, each a small patch to start from and steps that say
// what to do and why, what to listen for, check that it's done (by reading the patch), and can do
// it for you ("show me"). No UI here: tested -- every lesson's patch compiles, and every step's
// "show me" makes its own check pass, in order.
#pragma once

#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include "document.h"

namespace learn {

struct Step {
    std::string title;
    std::string text;                              // why: paragraphs, separated by blank lines
    std::string task;                              // what to do ("": read, listen, then Next)
    std::string listen;                            // what to listen for
    std::string select;                            // the block to select when it opens
    std::string widget;                            // "waves": the waveform explorer
    std::function<bool(Document&)> done;           // is it done? (null: nothing to check)
    std::function<void(Document&)> show;           // does it
};
struct Lesson {
    std::string title, goal;
    std::string patch;                             // its starting patch (JSON)
    std::vector<Step> steps;
};
const std::vector<Lesson>& lessons();

// for the checks
std::string str(Document& d, const std::string& id, const char* field);
float num(Document& d, const std::string& id, const char* field, float def = NAN);
bool follows(Document& d, const std::string& id, const char* field, const std::string& src);   // the field mentions src
bool modulatedBy(Document& d, const std::string& id, const char* field, const std::string& ctrlType);   // by a control of this type
bool wired(Document& d, const std::string& id, const char* port, const std::string& from);

}  // namespace learn
