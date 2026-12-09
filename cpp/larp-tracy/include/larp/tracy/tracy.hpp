// Instrumentation for the Tracy profiler, in one place (the port of the Rust
// crate larp-tracy).
//
// Built with LARP_TRACY defined (the Rust crate's `tracy` feature) the
// process is a Tracy client: it listens on 127.0.0.1 (port 8086, TRACY_PORT
// to change it) and gathers nothing until a profiler (`tracy-profiler`,
// `tracy-capture -a 127.0.0.1`) connects. LARP_TRACY must then be defined for
// every file of the program, with Tracy's own defines (cpp\build.cmd sets
// them), and the program linked with the Tracy client. Without it every
// macro and function here does nothing: the arguments of a text are checked
// when compiled and never formatted.
//
// - LARP_TRACY_ZONE("name"), LARP_TRACY_ZONE_TEXT("name", "{} {}", a, b): a
//   timed zone until the value is destroyed, made only while a profiler is
//   connected.
// - LARP_TRACY_ZONE_FINE, LARP_TRACY_ZONE_FINE_TEXT: the same in paths that
//   run thousands of times a frame; recorded only with LARP_TRACY_FINE=1,
//   read once.
// - LARP_TRACY_LOCATION("name") and Zone::at: a zone whose name is picked at
//   run time from a fixed set; Zone::named: one whose name is made at run
//   time.
// - frame_mark(), LARP_TRACY_FRAME_MARK_NAMED("name"): the end of a frame
//   (the present) and of other periodic work.
// - LARP_TRACY_PLOT("name", value): a value over time.
// - LARP_TRACY_MESSAGE("{}", ...): a line on the timeline.
// - CardRow: zones timed by the graphics card's clock, a row per queue.
// - thread_name: names this thread in the profiler; title_thread_name only
//   if it has no name yet.
//
// Texts are std::format strings. A zone's text keeps at most 255 bytes,
// cut at a character boundary.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#ifdef LARP_TRACY
#ifndef TRACY_ENABLE
#error "LARP_TRACY needs Tracy's defines (TRACY_ENABLE and the rest; see cpp\\build.cmd)"
#endif
#include "tracy/TracyC.h"
#endif

namespace larp::tracy {

// Whether this build is a Tracy client: code that gathers figures only for a
// plot is put under `if constexpr (larp::tracy::ON)`.
#ifdef LARP_TRACY
inline constexpr bool ON = true;
#else
inline constexpr bool ON = false;
#endif

// Whether a profiler is connected now (always false without LARP_TRACY).
inline bool connected() {
#ifdef LARP_TRACY
    return ___tracy_connected() != 0;
#else
    return false;
#endif
}

// With LARP_TRACY_WAIT=<seconds>, waits until a profiler connects or that
// long has passed: nothing is gathered before a connection, so a short
// program or the start of a run is recorded only if the profiler is there
// first. Says so on stderr.
void wait_for_profiler();

namespace detail {
// 0: not read yet, 1: off, 2: on.
extern std::atomic<std::uint8_t> fine_state;
bool fine_read();
} // namespace detail

// Whether the zones in the hottest paths are recorded (LARP_TRACY_FINE=1,
// read once).
inline bool fine() {
#ifdef LARP_TRACY
    std::uint8_t v = detail::fine_state.load(std::memory_order_relaxed);
    return v == 0 ? detail::fine_read() : v == 2;
#else
    return false;
#endif
}

// A zone's name, function, file and line (LARP_TRACY_LOCATION).
struct Location {
#ifdef LARP_TRACY
    ___tracy_source_location_data data;
#endif
};

namespace detail {

// Appends `s` to the zone text in `out` as Rust's 255-byte buffer does: as
// much as fits, cut back to a character boundary.
void push_text(std::string& out, std::string_view s);

// Formats `args` into a zone text piece by piece: each run of literal text
// and each field on its own, as Rust's formatter writes them.
void format_text(std::string& out, std::string_view fmt, std::format_args args);

void message(std::string_view text);

} // namespace detail

// A timed zone: from its making to its destruction, on the thread that made
// it.
class [[nodiscard]] Zone {
public:
    // A zone that records nothing.
    static Zone off() { return Zone(); }

    // A zone at `location` if a profiler is connected.
    static Zone at(const Location* location) {
#ifdef LARP_TRACY
        if (connected()) {
            Zone z;
            z.ctx_ = ___tracy_emit_zone_begin(&location->data, 1);
            z.on_ = true;
            return z;
        }
#endif
        (void)location;
        return Zone();
    }

    // A zone whose name is made at run time, if a profiler is connected: for
    // a set of names not known when this is compiled. The profiler keeps a
    // copy of the name with every such zone.
    static Zone named(std::string_view name) {
#ifdef LARP_TRACY
        if (connected()) {
            std::uint64_t srcloc = ___tracy_alloc_srcloc_name(0, "", 0, "", 0, name.data(), name.size(), 0);
            Zone z;
            z.ctx_ = ___tracy_emit_zone_begin_alloc(srcloc, 1);
            z.on_ = true;
            return z;
        }
#endif
        (void)name;
        return Zone();
    }

    // Zone::at if the fine zones are on (fine()).
    static Zone fine_at(const Location* location) { return fine() ? at(location) : off(); }

    Zone(Zone&& other) noexcept { take(other); }
    Zone& operator=(Zone&& other) noexcept {
        if (this != &other) {
            end();
            take(other);
        }
        return *this;
    }
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;
    ~Zone() { end(); }

    // Whether the zone is being recorded (a text for it is worth making).
    bool on() const { return on_; }

    // Adds a text to the zone (formatted only if it is recorded; at most 255
    // bytes are kept).
    template <class... Args>
    void text(std::format_string<Args...> fmt, Args&&... args) const {
#ifdef LARP_TRACY
        if (on_) {
            std::string out;
            detail::format_text(out, fmt.get(), std::make_format_args(args...));
            ___tracy_emit_zone_text(ctx_, out.data(), out.size());
        }
#else
        (void)fmt;
        ((void)args, ...);
#endif
    }

    // Adds a number to the zone.
    void value(std::uint64_t v) const {
#ifdef LARP_TRACY
        if (on_) {
            ___tracy_emit_zone_value(ctx_, v);
        }
#else
        (void)v;
#endif
    }

private:
    Zone() = default;

    void end() {
#ifdef LARP_TRACY
        if (on_) {
            ___tracy_emit_zone_end(ctx_);
            on_ = false;
        }
#endif
    }
    void take(Zone& other) {
#ifdef LARP_TRACY
        ctx_ = other.ctx_;
#endif
        on_ = std::exchange(other.on_, false);
    }

#ifdef LARP_TRACY
    TracyCZoneCtx ctx_{};
#endif
    bool on_ = false;
};

// The end of a frame: the main frame mark (the present).
inline void frame_mark() {
#ifdef LARP_TRACY
    if (connected()) {
        ___tracy_emit_frame_mark(nullptr);
    }
#endif
}

// Names this thread in the profiler (and, as Tracy does on Windows, in its
// description). For threads the layer starts. The name ends at a NUL (Rust
// stops with a panic there).
void thread_name(std::string_view name);

// Names this thread as thread_name does, but only the first time it is asked
// on the thread and only if the thread has no description yet: for the
// title's threads, which the layer's calls run on, so a name the title gave
// its thread stays.
void title_thread_name(std::string_view name);

// A row of zones timed by a clock that is not this process's: a queue of the
// graphics card. Zones are given whole, with their start and end by that
// clock, once both are known; a zone begun inside another's begin and end is
// drawn inside it.
//
// The profiler keeps the open zones of the thread that gives them, so one
// flight's zones are given by one thread without a break, in the order the
// card ran them: it takes a time more than two seconds before the last one
// given for a clock that wrapped.
class CardRow {
public:
    // A row named `name` for a clock that reads `now` at this call and ticks
    // every `tick_ns` nanoseconds. Nothing without LARP_TRACY, or once 255
    // rows have been made in the process.
    static std::optional<CardRow> make(std::string_view name, std::int64_t now, float tick_ns);

    CardRow(CardRow&& other) noexcept
        : context_(other.context_), next_(other.next_.load(std::memory_order_relaxed)) {}
    CardRow& operator=(CardRow&&) = delete;
    CardRow(const CardRow&) = delete;
    CardRow& operator=(const CardRow&) = delete;

    // Tells the profiler the clock reads `now` at this call: the two clocks
    // drift apart otherwise.
    void sync(std::int64_t now) const;

    // A zone named `name` that the card began at `at` by its clock.
    void begin(std::string_view name, std::int64_t at);

    // The zone begun last and not ended ended at `at`.
    void end(std::int64_t at);

private:
    explicit CardRow(std::uint8_t context) : context_(context) {}

    std::uint8_t context_;
    // The profiler's name for one end of a zone: taken up by the time given
    // right after it, so none is ever open.
    std::atomic<std::uint16_t> next_{0};
};

} // namespace larp::tracy

#ifdef LARP_TRACY

// A `const Location*` for a zone named `name` (a string literal).
#define LARP_TRACY_LOCATION(name)                                                                          \
    ([](const char* larp_tracy_function) -> const ::larp::tracy::Location* {                              \
        static const ::larp::tracy::Location larp_tracy_location{{name, larp_tracy_function, __FILE__,     \
                                                                  static_cast<std::uint32_t>(__LINE__), 0}}; \
        return &larp_tracy_location;                                                                       \
    }(__FUNCTION__))

// A Zone named `name`, recorded while a profiler is connected.
#define LARP_TRACY_ZONE(name)                                                                              \
    (::larp::tracy::connected() ? ::larp::tracy::Zone::at(LARP_TRACY_LOCATION(name)) : ::larp::tracy::Zone::off())

// The same with a text in std::format form.
#define LARP_TRACY_ZONE_TEXT(name, ...)                                                                    \
    ([&](::larp::tracy::Zone larp_tracy_zone) {                                                            \
        larp_tracy_zone.text(__VA_ARGS__);                                                                 \
        return larp_tracy_zone;                                                                            \
    }(LARP_TRACY_ZONE(name)))

// LARP_TRACY_ZONE in a path that runs thousands of times a frame: recorded
// only with LARP_TRACY_FINE=1.
#define LARP_TRACY_ZONE_FINE(name) (::larp::tracy::fine() ? LARP_TRACY_ZONE(name) : ::larp::tracy::Zone::off())
#define LARP_TRACY_ZONE_FINE_TEXT(name, ...)                                                               \
    (::larp::tracy::fine() ? LARP_TRACY_ZONE_TEXT(name, __VA_ARGS__) : ::larp::tracy::Zone::off())

// The end of one round of other periodic work, a frame set of its own named
// `name` (a string literal).
#define LARP_TRACY_FRAME_MARK_NAMED(name)                                                                  \
    do {                                                                                                   \
        if (::larp::tracy::connected()) {                                                                  \
            ___tracy_emit_frame_mark(name);                                                                \
        }                                                                                                  \
    } while (false)

// Adds `value` (any number, as a double) to the plot named `name` (a string
// literal); evaluated only while a profiler is connected.
#define LARP_TRACY_PLOT(name, value)                                                                       \
    do {                                                                                                   \
        if (::larp::tracy::connected()) {                                                                  \
            ___tracy_emit_plot(name, static_cast<double>(value));                                          \
        }                                                                                                  \
    } while (false)

// A line on the profiler's timeline, in std::format form; formatted only
// while a profiler is connected.
#define LARP_TRACY_MESSAGE(...)                                                                            \
    do {                                                                                                   \
        if (::larp::tracy::connected()) {                                                                  \
            ::larp::tracy::detail::message(std::format(__VA_ARGS__));                                      \
        }                                                                                                  \
    } while (false)

#else

#define LARP_TRACY_LOCATION(name) (static_cast<const ::larp::tracy::Location*>(nullptr))
#define LARP_TRACY_ZONE(name) (::larp::tracy::Zone::off())
// The text is checked when compiled, never formatted.
#define LARP_TRACY_ZONE_TEXT(name, ...)                                                                    \
    ([&] {                                                                                                 \
        if (false) {                                                                                       \
            (void)std::format(__VA_ARGS__);                                                                \
        }                                                                                                  \
        return ::larp::tracy::Zone::off();                                                                 \
    }())
#define LARP_TRACY_ZONE_FINE(name) LARP_TRACY_ZONE(name)
#define LARP_TRACY_ZONE_FINE_TEXT(name, ...) LARP_TRACY_ZONE_TEXT(name, __VA_ARGS__)
#define LARP_TRACY_FRAME_MARK_NAMED(name)                                                                  \
    do {                                                                                                   \
    } while (false)
#define LARP_TRACY_PLOT(name, value)                                                                       \
    do {                                                                                                   \
        if (false) {                                                                                       \
            (void)(value);                                                                                 \
        }                                                                                                  \
    } while (false)
#define LARP_TRACY_MESSAGE(...)                                                                            \
    do {                                                                                                   \
        if (false) {                                                                                       \
            (void)std::format(__VA_ARGS__);                                                                \
        }                                                                                                  \
    } while (false)

#endif
