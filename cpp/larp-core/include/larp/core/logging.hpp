// One logging setup for every binary, writing what tracing-subscriber's fmt
// layer wrote in Rust.
//
// Filter with `LARP_LOG` (falls back to `RUST_LOG`), e.g.
// `LARP_LOG=larp_loader=trace,info`: the directives of tracing-subscriber's
// EnvFilter. A plain release build logs info and above whatever the filter
// asks for; a build with `LARP_DIAGNOSTICS` defined can log every level and
// by default logs the layer's own debug lines too. `NO_COLOR` turns colour
// off. Nothing is logged before `init`.
//
// An event has a target (in Rust the module, e.g. `larp_gpu::frame`), an
// optional message and fields:
//
//   logging::info("larp_gpu::frame", "frame: {} presents", n);
//   logging::warn("larp_loader", {field("hash", h), display("path", p)}, "import: missing");
//
// `field` writes a value as Rust's `name = value` did (`{:?}`: strings
// quoted, floats as Rust prints them), `display` as `%value` (`{}`), and
// `debug_field` takes text already written as `?value`. Message arguments are
// formatted by std::format; a float that must read as Rust's `{}` goes
// through `rust::display_f64`.
//
// See logging.rs for the levels and the form of a message.
#pragma once

#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "larp/core/rust.hpp"

namespace larp::core::logging {

enum class Level : std::uint8_t { Error = 1, Warn = 2, Info = 3, Debug = 4, Trace = 5 };

struct Field {
    std::string_view name;
    std::string value; // as written after `name=`
};

// `name = value`.
template <class T>
Field field(std::string_view name, const T& value) {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<U, bool>) {
        return {name, value ? "true" : "false"};
    } else if constexpr (std::is_same_v<U, double>) {
        return {name, rust::debug_f64(value)};
    } else if constexpr (std::is_same_v<U, float>) {
        // tracing records an f32 as an f64.
        return {name, rust::debug_f64(static_cast<double>(value))};
    } else if constexpr (std::is_integral_v<U>) {
        return {name, std::to_string(value)};
    } else {
        return {name, rust::debug_str(std::string_view(value))};
    }
}

// `name = %value`.
template <class T>
Field display(std::string_view name, const T& value) {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<U, bool>) {
        return {name, value ? "true" : "false"};
    } else if constexpr (std::is_same_v<U, double>) {
        return {name, rust::display_f64(value)};
    } else if constexpr (std::is_same_v<U, float>) {
        return {name, rust::display_f32(value)};
    } else if constexpr (std::is_integral_v<U>) {
        return {name, std::to_string(value)};
    } else {
        return {name, std::string(std::string_view(value))};
    }
}

// `name = ?value`, with the value already written.
inline Field debug_field(std::string_view name, std::string written) {
    return {name, std::move(written)};
}

// Reads `LARP_LOG`/`RUST_LOG` and `NO_COLOR` and starts logging to stderr.
// Later calls do nothing.
void init();

// Whether an event at `level` for `target`, with the named fields, would
// be written. An event with a message also has a field named "message".
bool enabled(Level level, std::string_view target, std::span<const std::string_view> field_names = {});

// Writes an event: if it is enabled, `message` (if any) then the fields.
void emit(Level level, std::string_view target, const std::optional<std::string>& message,
          std::span<const Field> fields);

namespace detail {

bool enabled_with(Level level, std::string_view target, bool has_message, std::initializer_list<Field> fields);

template <class... A>
void event(Level level, std::string_view target, std::initializer_list<Field> fields, std::format_string<A...> fmt,
           A&&... args) {
    if (enabled_with(level, target, true, fields)) {
        emit(level, target, std::format(fmt, std::forward<A>(args)...),
             std::span<const Field>(fields.begin(), fields.size()));
    }
}

inline void event_fields(Level level, std::string_view target, std::initializer_list<Field> fields) {
    if (enabled_with(level, target, false, fields)) {
        emit(level, target, std::nullopt, std::span<const Field>(fields.begin(), fields.size()));
    }
}

} // namespace detail

#define LARP_CORE_LOG_LEVEL(fn, level)                                                                            \
    template <class... A>                                                                                         \
    void fn(std::string_view target, std::format_string<A...> fmt, A&&... args) {                                 \
        detail::event(level, target, {}, fmt, std::forward<A>(args)...);                                         \
    }                                                                                                             \
    template <class... A>                                                                                         \
    void fn(std::string_view target, std::initializer_list<Field> fields, std::format_string<A...> fmt,           \
            A&&... args) {                                                                                        \
        detail::event(level, target, fields, fmt, std::forward<A>(args)...);                                     \
    }                                                                                                             \
    inline void fn(std::string_view target, std::initializer_list<Field> fields) {                                \
        detail::event_fields(level, target, fields);                                                              \
    }

LARP_CORE_LOG_LEVEL(trace, Level::Trace)
LARP_CORE_LOG_LEVEL(debug, Level::Debug)
LARP_CORE_LOG_LEVEL(info, Level::Info)
LARP_CORE_LOG_LEVEL(warn, Level::Warn)
LARP_CORE_LOG_LEVEL(error, Level::Error)

#undef LARP_CORE_LOG_LEVEL

} // namespace larp::core::logging
