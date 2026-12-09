// Where the user's files live: each from its environment variable, else
// the default.
#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string_view>

#include "larp/core/error.hpp"

namespace larp::core {

struct Config {
    std::optional<std::filesystem::path> game_dir;
    std::filesystem::path cache_dir;
    std::filesystem::path data_dir;

    // `LARP_GAME_DIR`, `LARP_CACHE_DIR` and `LARP_DATA_DIR` (empty counts as
    // unset); the defaults are under %LOCALAPPDATA%\larp.
    static std::expected<Config, Error> load();

    // A directory under the cache or data directory, made if missing;
    // refused inside the source tree.
    std::expected<std::filesystem::path, Error> cache_subdir(std::string_view sub) const;
    std::expected<std::filesystem::path, Error> data_subdir(std::string_view sub) const;
};

} // namespace larp::core
