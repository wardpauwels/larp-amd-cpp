#include "larp/core/config.hpp"

#include "larp/core/path.hpp"
#include "larp/core/policy.hpp"
#include "larp/core/rust.hpp"

namespace larp::core {

namespace {

namespace fs = std::filesystem;

std::optional<fs::path> env_path(std::wstring_view key) {
    auto v = rust::env_var_os(key);
    if (!v || v->empty()) {
        return std::nullopt;
    }
    return fs::path(std::move(*v));
}

std::expected<fs::path, Error> default_dir(std::string_view name) {
    std::optional<fs::path> base;
    if (auto v = rust::env_var_os(L"LOCALAPPDATA")) {
        base = fs::path(std::move(*v));
    } else if (auto x = rust::env_var_os(L"XDG_CACHE_HOME")) {
        base = fs::path(std::move(*x));
    } else if (auto h = rust::env_var_os(L"HOME")) {
        base = path::join(fs::path(std::move(*h)), L".cache");
    }
    if (!base) {
        return std::unexpected(Error("cannot determine a user directory; set LARP_CACHE_DIR and LARP_DATA_DIR"));
    }
    return path::join(path::join(*base, L"larp"), name);
}

std::expected<fs::path, Error> subdir(const fs::path& root, std::string_view sub) {
    fs::path dir = path::join(root, sub);
    if (auto ok = policy::ensure_outside_repo(dir); !ok) {
        return std::unexpected(ok.error().to_error());
    }
    if (std::uint32_t e = path::create_dir_all(dir)) {
        Error err(path::io_error(e));
        return std::unexpected(std::move(err).context("creating " + path::display(dir)));
    }
    return dir;
}

} // namespace

std::expected<Config, Error> Config::load() {
    Config c;
    if (auto v = env_path(L"LARP_CACHE_DIR")) {
        c.cache_dir = std::move(*v);
    } else if (auto d = default_dir("cache")) {
        c.cache_dir = std::move(*d);
    } else {
        return std::unexpected(d.error());
    }
    if (auto v = env_path(L"LARP_DATA_DIR")) {
        c.data_dir = std::move(*v);
    } else if (auto d = default_dir("data")) {
        c.data_dir = std::move(*d);
    } else {
        return std::unexpected(d.error());
    }
    c.game_dir = env_path(L"LARP_GAME_DIR");
    return c;
}

std::expected<std::filesystem::path, Error> Config::cache_subdir(std::string_view sub) const {
    return subdir(cache_dir, sub);
}

std::expected<std::filesystem::path, Error> Config::data_subdir(std::string_view sub) const {
    return subdir(data_dir, sub);
}

} // namespace larp::core
