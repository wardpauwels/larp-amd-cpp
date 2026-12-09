// The modules of the `larp` command-line front end, one per Rust module of
// apps/larp/src, as the other modules and main call them.
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "out.hpp"

namespace larp::app {

using Result = std::expected<void, Error>;

// The build the command line and `zip-logs` name: the tag the checkout was
// at (`LARP_VERSION`, set by the build), or nothing.
std::optional<std::string_view> larp_version();

// main.cpp
// Paths given on the command line, or the game directory (`LARP_GAME_DIR`).
std::expected<std::vector<path>, Error> default_paths(std::vector<path> paths);
// The diagnostic null-slot override (`LARP_VIEW_LIMIT`), trimmed as other
// switches are.
std::optional<std::uint32_t> view_limit_from_env(std::optional<std::string_view> value);
std::uint32_t ui_pool_bytes_for(std::uint32_t width, std::uint32_t height);

// inspect.cpp
Result inspect_run(const path& file, bool list_imports, bool list_exports);
Result lib_exports(const path& lib, bool list);

// census.cpp
Result census_run(std::vector<path> paths, bool strict, bool list_missing);

// shader.cpp
Result shader_run(std::vector<path> paths, bool verbose, bool disasm);

// ziplogs.cpp
Result ziplogs_run();

// nvprofile.cpp
namespace nvprofile {
inline constexpr std::uint32_t SHADER_HEAP_SETTING = 0x001ABC0F;
inline constexpr std::string_view PROFILE = "Larp (shader heap)";
inline constexpr std::uint32_t SIZES_MB[2] = {1024, 2048};
std::uint32_t bytes_of(std::uint32_t mb);
std::vector<std::string> exe_names(std::optional<std::string_view> own, const std::vector<std::string>& extra);
Result status(const std::vector<std::string>& exes);
// `Some(Some(mb))`: a driver and the heap set; `Some(None)`: a driver and
// the default; `None`: no NVIDIA driver.
std::optional<std::optional<std::uint32_t>> query_heap_mb(std::string_view exe);
Result install(std::uint32_t mb, const std::vector<std::string>& exes);
Result remove();
} // namespace nvprofile

// advisor.cpp
namespace advisor {
void check();
// The slowest populated memory device that runs below its rated speed:
// (configured, rated) in MT/s.
std::optional<std::pair<std::uint16_t, std::uint16_t>> parse_smbios_ram_below_rated(
    const std::uint8_t* data, std::size_t size);
} // namespace advisor

// mods.cpp
namespace mods {
bool mfg_loaded();
void load_mfg();
void load_mods();
} // namespace mods

} // namespace larp::app
