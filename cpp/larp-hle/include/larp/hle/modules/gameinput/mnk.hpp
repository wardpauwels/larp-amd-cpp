#pragma once

#include "larp/hle/hle.hpp"

namespace larp::hle::gameinput::mnk {

inline constexpr std::uint32_t VK_TOGGLE = 0x75;
inline constexpr std::uint32_t VK_SENS_DOWN = 0xdb;
inline constexpr std::uint32_t VK_SENS_UP = 0xdd;

bool enabled();
bool native_mouse_enabled();
float adjust_mouse_sensitivity(float factor);
bool mouse_captured();
void register_raw_mouse(HWND hwnd);
void on_raw_input(LPARAM lparam);
void refresh_cursor_clip(HWND hwnd);
bool on_button(UINT message);
void on_focus_lost();
void toggle_capture();

} // namespace larp::hle::gameinput::mnk
