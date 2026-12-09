// The keyboard's stand-in gamepad: which key drives each gamepad control.
//
// Input reads the keys through it, and anything that shows a control to
// the player names the key from it, so both agree. It knows nothing of
// readings or devices.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace larp::core::pad {

// Rust names these VK_*; renamed so they survive <windows.h> and its VK_* macros.
inline constexpr std::uint8_t KEY_BACK = 0x08;
inline constexpr std::uint8_t KEY_TAB = 0x09;
inline constexpr std::uint8_t KEY_RETURN = 0x0D;
inline constexpr std::uint8_t KEY_ESCAPE = 0x1B;
inline constexpr std::uint8_t KEY_LEFT = 0x25;
inline constexpr std::uint8_t KEY_UP = 0x26;
inline constexpr std::uint8_t KEY_RIGHT = 0x27;
inline constexpr std::uint8_t KEY_DOWN = 0x28;

enum class PadControl : std::uint8_t {
    Menu,
    View,
    A,
    B,
    X,
    Y,
    Up,
    Down,
    Left,
    Right,
    LeftShoulder,
    RightShoulder,
    LeftStick,
    RightStick,
    LeftTrigger,
    RightTrigger,
    LeftStickUp,
    LeftStickDown,
    LeftStickLeft,
    LeftStickRight,
    RightStickUp,
    RightStickDown,
    RightStickLeft,
    RightStickRight,
};

inline constexpr std::array<PadControl, 24> ALL = {
    PadControl::Menu,           PadControl::View,          PadControl::A,
    PadControl::B,              PadControl::X,             PadControl::Y,
    PadControl::Up,             PadControl::Down,          PadControl::Left,
    PadControl::Right,          PadControl::LeftShoulder,  PadControl::RightShoulder,
    PadControl::LeftStick,      PadControl::RightStick,    PadControl::LeftTrigger,
    PadControl::RightTrigger,   PadControl::LeftStickUp,   PadControl::LeftStickDown,
    PadControl::LeftStickLeft,  PadControl::LeftStickRight, PadControl::RightStickUp,
    PadControl::RightStickDown, PadControl::RightStickLeft, PadControl::RightStickRight,
};

// The control's name, as Rust's `{:?}` writes it.
constexpr std::string_view name(PadControl c) {
    constexpr std::string_view names[] = {
        "Menu",          "View",           "A",           "B",             "X",
        "Y",             "Up",             "Down",        "Left",          "Right",
        "LeftShoulder",  "RightShoulder",  "LeftStick",   "RightStick",    "LeftTrigger",
        "RightTrigger",  "LeftStickUp",    "LeftStickDown", "LeftStickLeft", "LeftStickRight",
        "RightStickUp",  "RightStickDown", "RightStickLeft", "RightStickRight",
    };
    return names[static_cast<std::size_t>(c)];
}

// The virtual key that stands in for a control.
[[nodiscard]] constexpr std::uint8_t fallback_key(PadControl control) {
    switch (control) {
    case PadControl::Menu: return KEY_ESCAPE;
    case PadControl::View: return KEY_TAB;
    case PadControl::A: return KEY_RETURN;
    case PadControl::B: return KEY_BACK;
    case PadControl::X: return 'X';
    case PadControl::Y: return 'Y';
    case PadControl::Up: return KEY_UP;
    case PadControl::Down: return KEY_DOWN;
    case PadControl::Left: return KEY_LEFT;
    case PadControl::Right: return KEY_RIGHT;
    case PadControl::LeftShoulder: return 'Q';
    case PadControl::RightShoulder: return 'E';
    case PadControl::LeftStick: return 'F';
    case PadControl::RightStick: return 'H';
    case PadControl::LeftTrigger: return 'Z';
    case PadControl::RightTrigger: return 'C';
    case PadControl::LeftStickUp: return 'W';
    case PadControl::LeftStickDown: return 'S';
    case PadControl::LeftStickLeft: return 'A';
    case PadControl::LeftStickRight: return 'D';
    case PadControl::RightStickUp: return 'I';
    case PadControl::RightStickDown: return 'K';
    case PadControl::RightStickLeft: return 'J';
    case PadControl::RightStickRight: return 'L';
    }
    return 0;
}

// The letters read by place, not by name: (scan code, the US letter there).
inline constexpr std::array<std::pair<std::uint32_t, std::uint8_t>, 17> LETTER_POSITIONS = {{
    {0x10, 'Q'},
    {0x11, 'W'},
    {0x12, 'E'},
    {0x13, 'R'},
    {0x15, 'Y'},
    {0x17, 'I'},
    {0x1E, 'A'},
    {0x1F, 'S'},
    {0x20, 'D'},
    {0x21, 'F'},
    {0x23, 'H'},
    {0x24, 'J'},
    {0x25, 'K'},
    {0x26, 'L'},
    {0x2C, 'Z'},
    {0x2D, 'X'},
    {0x2E, 'C'},
}};

// The scan code a fallback letter is read at, if it is read by place.
[[nodiscard]] constexpr std::optional<std::uint32_t> letter_position(std::uint8_t vk) {
    for (const auto& [scan, letter] : LETTER_POSITIONS) {
        if (letter == vk) {
            return scan;
        }
    }
    return std::nullopt;
}

// The letter the keyboard layout prints at a letter's place, given the
// layout's scan code to virtual key map; the letter itself if not a letter.
template <class F>
[[nodiscard]] std::uint8_t letter_in_layout(std::uint8_t letter, F&& scan_to_vk) {
    if (auto scan = letter_position(letter)) {
        std::uint32_t vk = scan_to_vk(*scan);
        if (vk >= 0x41 && vk <= 0x5A) {
            return static_cast<std::uint8_t>(vk);
        }
    }
    return letter;
}

} // namespace larp::core::pad
