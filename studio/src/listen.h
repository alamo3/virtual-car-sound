// The assistant's ears: ways to look at what a patch sounds like that a language model can read.
// A timeline (the standard drive or a rev sweep, second by second: revs, load, level, the spectrum
// by octave, the strongest tone, any field's value), a waveform (the shape of an engine cycle at a
// held state, from the output or any block), and a picture (a spectrogram of the timeline with the
// revs and level drawn over it, as a PNG, for models that see images). No UI; tested.
#pragma once

#include <string>
#include <vector>

#include "json.h"

namespace listen {

using Value = sc::json::Value;

// args {"course": "drive" | {"from_rpm", "to_rpm", "load", "seconds"}, "every": s, "trace": [paths],
// "solo": id, "mute": [ids]}
std::string timeline(const std::string& patchText, const std::string& baseDir, const Value& args);
// args {"rpm", "load", "kmh", "node" (a block's own signal; default: what's heard), "cycles"}
std::string waveform(const std::string& patchText, const std::string& baseDir, const Value& args);
// timeline's args: a PNG (bytes) and what it shows
bool look(const std::string& patchText, const std::string& baseDir, const Value& args, std::string* png,
          std::string* caption, std::string* err);

// a clip to hear: args {"what": "held" | "sweep" | "drive", "rpm", "load", "kmh" (held), "from_rpm",
// "to_rpm", "seconds" (sweep), "from", "to" (seconds into the standard drive), "solo"}. A WAV
// (mono, 16 kHz, 16-bit; at most 15 s) and what it is.
bool clip(const std::string& patchText, const std::string& baseDir, const Value& args, std::string* wav, std::string* caption,
          std::string* err);
// mono 48 kHz samples -> a 16 kHz 16-bit WAV, raised so its peak is at -1 dBFS (*gainDb: by how much)
std::string wav16k(const std::vector<float>& x48, float* gainDb);

std::string base64(const std::string& bytes);
// rgb: w x h pixels, top row first; zlib-compressed
std::string encodePng(const std::vector<unsigned char>& rgb, int w, int h);

}  // namespace listen
