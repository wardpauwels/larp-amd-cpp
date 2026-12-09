// Rule #1, enforced at runtime: game-derived data never lands in the repo.
//
// Everything larp produces from the user's files (converted assets,
// prepared images, shader caches, crash dumps) is as much "from the game"
// as the files themselves. Every tool that writes such output must call
// `ensure_outside_repo` on the destination first.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

#include "larp/core/error.hpp"

namespace larp::core::policy {

// A file at the root of the larp source tree, marking it.
inline constexpr std::string_view ROOT_MARKER = ".larp-root";

struct PolicyError {
    enum class Kind : std::uint8_t {
        // `path` is inside the source tree at `root`.
        InsideRepo,
        // `path` could not be resolved: Windows error `code`.
        Io,
    };
    Kind kind;
    std::filesystem::path path;
    std::filesystem::path root;
    std::uint32_t code = 0;

    // As the Rust error's `{}`.
    std::string message() const;
    // As an anyhow error made from it: the Io error's cause follows.
    Error to_error() const;
};

// Refuses a path inside the larp source tree: the tree this was built from,
// or any directory holding `ROOT_MARKER`. The path need not exist.
std::expected<void, PolicyError> ensure_outside_repo(const std::filesystem::path& path);

} // namespace larp::core::policy

namespace larp::core {
using policy::ensure_outside_repo;
using policy::PolicyError;
} // namespace larp::core
