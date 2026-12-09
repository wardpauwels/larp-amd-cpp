// Native Hor+ ultrawide output (`3440x1440`, etc.), sub-4K UI root scaling,
// and pause-map cursor alignment patches ported from ReVIctory (`resolution.rs`,
// GPL-3.0-or-later) for the retail Xbox Series title (`game_scarlett_master.exe`
// 1.0.2.1).
//
// Every patch checks its exact stock bytes via `larp::loader::patch` before
// writing so another build is never corrupted.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace larp::app::ultrawide {

// True when `(w, h)` differs meaningfully from 16:9 (e.g. 21:9 `3440x1440`).
bool is_non_16_9(std::uint32_t w, std::uint32_t h);

// Applies native Hor+ ultrawide mode, aspect-ratio, pool-check, UI-root, and
// pause-map cursor patches for a non-16:9 output `(w, h)` on the retail build.
void apply(std::size_t base, bool series_s, std::uint32_t w, std::uint32_t h);

// Adjusts the retail title's UI pool or applies its Hor+ patches.
void ui_pool_for_resolution(std::string_view hash, std::size_t base, bool series_s,
                            std::uint32_t w, std::uint32_t h);

// What the checks reach.
struct Site {
    std::size_t at;
    const char* what;
    std::vector<std::uint8_t> bytes;
};
// Every site the patches may touch, with the bytes the stock build has there.
std::vector<Site> stock_sites();

namespace detail {
inline constexpr std::size_t UI_ROOT_SIZE = 0x092D7924;
inline constexpr std::size_t OUTPUT_WIDTH_KEPT = 0x08FDC560;
inline constexpr std::size_t OUTPUT_HEIGHT_KEPT = 0x091AC9FC;
std::vector<std::uint8_t> ui_root_code(std::uint32_t width, std::uint32_t height);
bool map_cursor_ui_transform(std::uint32_t width, std::uint32_t height, float& inv_scale, float& off_x, float& off_y);
std::vector<std::uint8_t> map_cursor_norm_code(std::uint32_t width, std::uint32_t height);
std::vector<std::uint8_t> map_cursor_norm_to_px_code(float inv_scale, float off_x, float off_y);
std::vector<std::uint8_t> map_cursor_set_ui_code();
// The repointed load at the map size height/width sites.
std::vector<std::uint8_t> map_size_height_repoint();
std::vector<std::uint8_t> map_size_width_repoint();
std::size_t ui_root_site_at();
std::size_t ui_root_site_len();
std::size_t map_cursor_norm_len();
std::size_t map_cursor_norm_to_px_len();
std::size_t map_cursor_set_ui_len();
} // namespace detail

} // namespace larp::app::ultrawide
