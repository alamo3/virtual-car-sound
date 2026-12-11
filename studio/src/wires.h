// The wires into a node's input: each a node's id, or {"from": id, "gain": g} -- its own level
// into the input, where several wires are added together (a mix).
#pragma once

#include <string>
#include <vector>

#include "document.h"

std::vector<std::string> wiredTo(const Value& node, const char* port);   // the ids wired to a node's input
float wireGain(const Value& node, const char* port, const std::string& from);   // 1: as it comes
void setWireGain(Value& node, const char* port, const std::string& from, float gain);   // 1 writes a plain id
std::string wireLabel(const Value& node, const char* port, const std::string& from);    // "duck -6 dB", or "hum"
void setWired(Value& node, const char* port, const std::vector<std::string>& ids);      // the wires that stay keep their gains
// deletes the node `id` from the patch's nodes and every wire from it (else what it fed won't compile)
void deleteNode(Value& root, const std::string& id);
