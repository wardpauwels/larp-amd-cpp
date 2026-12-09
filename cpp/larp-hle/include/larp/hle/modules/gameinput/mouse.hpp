#pragma once

#include "larp/hle/hle.hpp"

namespace larp::hle::gameinput::mouse {

bool handle_window_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

} // namespace larp::hle::gameinput::mouse
