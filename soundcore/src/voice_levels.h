#pragma once
#include <cstring>

namespace sc {
inline float voiceTrimDb(const char* name) {
    static constexpr struct { const char* name; float db; } levels[] = {
#include "voice_trims.h"
    };
    for (const auto& v : levels) if (std::strcmp(name, v.name) == 0) return v.db;
    return 0;
}
}  // namespace sc
