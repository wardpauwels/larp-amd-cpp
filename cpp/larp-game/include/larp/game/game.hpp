// Everything specific to the title: its container formats, build identities,
// and the hooks we place in its code (located by per-build offsets or
// byte-pattern signatures).
//
// C++ port of crates/larp-game/src/lib.rs. The modules are hooks.hpp,
// mips.hpp, prompts.hpp, settings.hpp, sgd5.hpp and subrender.hpp.
#pragma once

#include <string_view>
#include <vector>

#include "larp/game/prompts.hpp"

namespace larp::game {

// A specific build of the title executable we know how to run.
struct KnownBuild {
    // Our own label, e.g. "1.0.0 retail".
    std::string_view label;
    // BLAKE3 of the original executable, hex.
    std::string_view blake3;
    // Checked offsets for the button prompt hook.
    prompts::HookOffsets key_prompts;
};

// Builds we support.
extern const std::vector<KnownBuild> KNOWN_BUILDS;

// Looks up a build by the BLAKE3 hash of its executable; null when unknown.
const KnownBuild* identify(std::string_view blake3_hex);

}  // namespace larp::game
