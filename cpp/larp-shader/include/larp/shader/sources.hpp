#pragma once
#include <string_view>

namespace larp::shader {
// The digest of the translator's C++ sources (generated at build time by gen-sources.ps1): the
// shader cache keys on it, so every change to the code translates every shader again.
extern const std::string_view SOURCES;
extern const unsigned SOURCE_FILES;
}  // namespace larp::shader
