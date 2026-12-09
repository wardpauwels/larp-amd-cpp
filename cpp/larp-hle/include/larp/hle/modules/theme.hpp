// A title bar that follows the Windows dark/light system theme.
//
// `LARP_DARK_TITLE`: unset or `auto` follows the system theme, `1` is always
// dark, `0` leaves the window alone.
#pragma once

#include <optional>
#include <string_view>

#include "larp/hle/hle.hpp"

namespace larp::hle::theme {

enum class Mode { Auto, Dark, Off };

Mode parse_mode(std::optional<std::string_view> text);
std::optional<bool> wants_dark(Mode mode, std::optional<std::uint32_t> apps_use_light_theme);

void apply(HWND hwnd);
void apply_for_setting(HWND hwnd, LPARAM lparam);

} // namespace larp::hle::theme
