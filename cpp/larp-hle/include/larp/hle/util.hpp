// Small things the Rust code gets from its standard library, which the
// modules share.
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "larp/core/rust.hpp"

namespace larp::hle::util {

// `<f32 as FromStr>`, for what a finite number is written as: an optional
// sign, digits with an optional point and exponent. (Nothing for a text that
// is not a number; infinities and NaN come back as such.)
inline std::optional<float> parse_f32(std::string_view s) {
    if (s.empty()) {
        return std::nullopt;
    }
    bool negative = false;
    std::string_view body = s;
    if (body.front() == '+' || body.front() == '-') {
        negative = body.front() == '-';
        body.remove_prefix(1);
    }
    if (body.empty() || body.front() == '-' || body.front() == '+') {
        return std::nullopt;
    }
    float value = 0;
    auto [end, ec] = std::from_chars(body.data(), body.data() + body.size(), value, std::chars_format::general);
    if (ec == std::errc::result_out_of_range) {
        // Too large is infinity, too small is zero: only the former matters.
        bool tiny = body.find("e-") != std::string_view::npos || body.find("E-") != std::string_view::npos;
        // The whole text must still be a number.
        std::size_t i = 0;
        while (i < body.size() && (body[i] == '.' || (body[i] >= '0' && body[i] <= '9'))) {
            ++i;
        }
        if (i == 0) {
            return std::nullopt;
        }
        if (i < body.size()) {
            if (body[i] != 'e' && body[i] != 'E') {
                return std::nullopt;
            }
            ++i;
            if (i < body.size() && (body[i] == '+' || body[i] == '-')) {
                ++i;
            }
            std::size_t digits = i;
            while (i < body.size() && body[i] >= '0' && body[i] <= '9') {
                ++i;
            }
            if (i == digits || i != body.size()) {
                return std::nullopt;
            }
        }
        value = tiny ? 0.0f : std::numeric_limits<float>::infinity();
    } else if (ec != std::errc() || end != body.data() + body.size()) {
        return std::nullopt;
    }
    return negative ? -value : value;
}

// `std::env::var_os(name)`.
inline std::optional<std::wstring> env_os(std::string_view name) {
    return core::rust::env_var_os(core::rust::to_utf16(name));
}

// `std::env::var_os(name).is_some_and(|v| v == "1")`.
inline bool env_is_one(std::string_view name) {
    auto v = env_os(name);
    return v && *v == L"1";
}

} // namespace larp::hle::util
