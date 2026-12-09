// The small pieces of logic of apps/larp that are neither a command nor the
// command line: the build name, the default paths, the diagnostic override.
#include "app.hpp"
#include "larp/core/config.hpp"
#include "larp/core/rust.hpp"

#ifndef LARP_VERSION
#define LARP_VERSION_TEXT nullptr
#else
#define LARP_VERSION_TEXT LARP_VERSION
#endif

namespace larp::app {

namespace rust = core::rust;

std::optional<std::string_view> larp_version() {
    const char* v = LARP_VERSION_TEXT;
    if (v == nullptr) {
        return std::nullopt;
    }
    return std::string_view(v);
}

// Paths given on the command line, or the game directory (`LARP_GAME_DIR`).
std::expected<std::vector<path>, Error> default_paths(std::vector<path> paths) {
    if (!paths.empty()) {
        return paths;
    }
    auto cfg = core::Config::load();
    if (!cfg) {
        return std::unexpected(cfg.error());
    }
    if (!cfg->game_dir) {
        return std::unexpected(Error("no paths given and LARP_GAME_DIR is not set"));
    }
    return std::vector<path>{*cfg->game_dir};
}


// Parses the diagnostic null-slot override. Trim shell-added whitespace, as
// other LARP switches do.
std::optional<std::uint32_t> view_limit_from_env(std::optional<std::string_view> value) {
    if (!value) {
        return std::nullopt;
    }
    std::string_view t = rust::trim(*value);
    if (t.empty()) {
        return std::nullopt;
    }
    if (t[0] == '+') {
        t.remove_prefix(1);
    }
    if (t.empty()) {
        return std::nullopt;
    }
    std::uint64_t n = 0;
    for (char c : t) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        n = n * 10 + static_cast<unsigned>(c - '0');
        if (n > 0xFFFFFFFFull) {
            return std::nullopt;
        }
    }
    return static_cast<std::uint32_t>(n);
}

std::uint32_t ui_pool_bytes_for(std::uint32_t width, std::uint32_t height) {
    auto surface = [](std::uint64_t w, std::uint64_t h) {
        return ((w + 127) / 128) * ((h + 127) / 128) * 65536;
    };
    constexpr std::uint64_t alignment = 2ULL << 20;
    const auto bytes = 2 * (surface(3840, 2160) + surface(width, height));
    return static_cast<std::uint32_t>((bytes + alignment - 1) & ~(alignment - 1));
}

} // namespace larp::app
