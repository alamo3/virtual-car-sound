// What every setting of every block does, in words: what it changes, what that sounds like as you
// turn it, and a sensible range. Shown in the Inspector (hover a setting's name, or "explain every
// setting") and printed in the guide. Type "patch" is the patch's own settings.
#pragma once

#include <string>
#include <vector>

const char* fieldHelp(const std::string& type, const std::string& field);   // nullptr: none written

#include "json.h"
// a field a block has but ignores in its current mode (a saw's pw, a lowpass's gain): why, or nullptr
const char* fieldUnused(const sc::json::Value& obj, const std::string& field);
// what's set but does nothing in a patch, one line each: fields a block ignores in its mode, fields
// it doesn't have, blocks that don't reach an output. Empty: nothing.
std::vector<std::string> lintPatch(const sc::json::Value& root);
