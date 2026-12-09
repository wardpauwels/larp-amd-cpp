// tracing-subscriber 0.3's EnvFilter (its directive parser and the static
// directives' matching) and fmt layer (the Full format, with and without
// ANSI colour), as larp-core's logging.rs puts them together.
//
// Not ported: span directives (`[span]`) and directives on field values
// (`{field=value}`) match events only inside spans, which larp does not
// open, so they are parsed and then ignored as there; a field value is not
// checked to be a valid regex (an invalid one made the Rust filter fall back
// to the default).
#include "larp/core/logging.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::core::logging {

namespace {

// tracing's LevelFilter: OFF is 0, then ERROR (1) up to TRACE (5).
using Filter = std::uint8_t;
constexpr Filter OFF = 0;
constexpr Filter TRACE = 5;

#ifdef LARP_DIAGNOSTICS
constexpr Filter CAP = TRACE;
constexpr std::string_view DEFAULT = "info,larp=debug";
#else
constexpr Filter CAP = 3;
constexpr std::string_view DEFAULT = "info";
#endif

struct FieldMatch {
    std::string name;
    bool has_value;
};

struct Directive {
    std::optional<std::string> target;
    std::optional<std::string> in_span;
    std::vector<FieldMatch> fields;
    Filter level = TRACE;

    bool is_static() const {
        return !in_span && std::none_of(fields.begin(), fields.end(), [](const FieldMatch& f) { return f.has_value; });
    }
};

struct StaticDirective {
    std::optional<std::string> target;
    std::vector<std::string> field_names;
    Filter level;
};

// `<StaticDirective as Ord>::cmp`: the most specific first.
int compare(const StaticDirective& a, const StaticDirective& b) {
    auto three = [](auto x, auto y) { return x < y ? -1 : (y < x ? 1 : 0); };
    // Option<usize>: None before Some.
    auto len = [](const StaticDirective& d) -> std::optional<std::size_t> {
        return d.target ? std::optional(d.target->size()) : std::nullopt;
    };
    int c = three(len(a), len(b));
    if (c == 0) {
        c = three(a.field_names.size(), b.field_names.size());
    }
    if (c == 0) {
        c = three(a.target, b.target);
    }
    if (c == 0) {
        c = three(a.field_names, b.field_names);
    }
    return -c;
}

struct Statics {
    std::vector<StaticDirective> directives;
    Filter max_level = OFF;

    void add(StaticDirective d) {
        max_level = std::max(max_level, d.level);
        // Rust's binary_search: replace an equal one, else insert in order.
        std::size_t lo = 0;
        std::size_t hi = directives.size();
        while (lo < hi) {
            std::size_t mid = lo + (hi - lo) / 2;
            int c = compare(directives[mid], d);
            if (c == 0) {
                directives[mid] = std::move(d);
                return;
            }
            if (c < 0) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        directives.insert(directives.begin() + static_cast<std::ptrdiff_t>(lo), std::move(d));
    }
};

struct ParseError {};

// `LevelFilter::from_str`.
std::optional<Filter> parse_level(std::string_view s) {
    if (auto n = rust::parse_usize(s); n && *n <= 5) {
        return static_cast<Filter>(*n);
    }
    if (s.empty()) {
        return Filter{1};
    }
    constexpr std::string_view names[] = {"off", "error", "warn", "info", "debug", "trace"};
    for (Filter i = 0; i < 6; ++i) {
        if (rust::eq_ignore_ascii_case(s, names[i])) {
            return i;
        }
    }
    return std::nullopt;
}

bool is_alphanumeric(char32_t c) {
    // Rust's `char::is_alphanumeric`; past ASCII every character is taken as
    // a letter, which targets are.
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
}

FieldMatch parse_field(std::string_view s) {
    std::size_t eq = s.find('=');
    return FieldMatch{std::string(s.substr(0, eq)), eq != std::string_view::npos};
}

// `Directive::parse`: it walks the trimmed text but cuts pieces from the
// untrimmed one, offsets and all.
Directive parse_directive(std::string_view from) {
    Directive cur;
    enum class S { Start, LevelOrTarget, Span, Field, Fields, Target, Level, Complete };
    S state = S::Start;
    std::size_t mark = 0;
    auto slice = [&](std::size_t a, std::size_t b) -> std::string_view {
        auto boundary = [&](std::size_t i) {
            return i == from.size() || (static_cast<unsigned char>(from[i]) & 0xC0) != 0x80;
        };
        if (a > b || b > from.size() || !boundary(a) || !boundary(b)) {
            std::abort(); // Rust panics on a slice off a char boundary.
        }
        return from.substr(a, b - a);
    };
    auto level_or_target = [&](std::string_view text) {
        if (text.empty()) {
            cur.level = TRACE;
            cur.target.reset();
        } else if (auto level = parse_level(text)) {
            cur.level = *level;
            cur.target.reset();
        } else {
            cur.level = TRACE;
            cur.target = std::string(text);
        }
    };
    auto level = [&](std::string_view text) {
        if (text.empty()) {
            cur.level = TRACE;
        } else if (auto l = parse_level(text)) {
            cur.level = *l;
        } else {
            throw ParseError{};
        }
    };
    auto push_field = [&](std::string_view text) {
        if (text.empty()) {
            throw ParseError{};
        }
        cur.fields.push_back(parse_field(text));
    };

    std::string_view trimmed = rust::trim(from);
    std::size_t pos = 0;
    while (pos < trimmed.size()) {
        std::size_t i = pos;
        char32_t c = rust::next_char(trimmed, pos);
        switch (state) {
        case S::Start:
            if (c == '[') {
                state = S::Span, mark = i + 1;
            } else if (c != '-' && c != ':' && c != '_' && !is_alphanumeric(c)) {
                throw ParseError{};
            } else {
                state = S::LevelOrTarget, mark = i;
            }
            break;
        case S::LevelOrTarget:
            if (c == '=') {
                cur.target = std::string(slice(mark, i));
                state = S::Level, mark = i + 1;
            } else if (c == '[') {
                cur.target = std::string(slice(mark, i));
                state = S::Span, mark = i + 1;
            } else if (c == ',') {
                level_or_target(slice(mark, from.size()));
                state = S::Complete;
            }
            break;
        case S::Target:
            if (c != '=') {
                throw ParseError{};
            }
            state = S::Level, mark = i + 1;
            break;
        case S::Span:
            if (c == ']') {
                cur.in_span = std::string(slice(mark, i));
                state = S::Target;
            } else if (c == '{') {
                std::string_view span = slice(mark, i);
                if (span.empty()) {
                    cur.in_span.reset();
                } else {
                    cur.in_span = std::string(span);
                }
                state = S::Field, mark = i + 1;
            }
            break;
        case S::Field:
            if (c == '}') {
                push_field(slice(mark, i));
                state = S::Fields;
            } else if (c == ',') {
                push_field(slice(mark, i));
                mark = i + 1;
            }
            break;
        case S::Fields:
            if (c != ']') {
                throw ParseError{};
            }
            state = S::Target;
            break;
        case S::Level:
            if (c == ',') {
                level(slice(mark, i));
                state = S::Complete;
            }
            break;
        case S::Complete: throw ParseError{};
        }
    }
    switch (state) {
    case S::LevelOrTarget: level_or_target(slice(mark, from.size())); break;
    case S::Level: level(slice(mark, from.size())); break;
    case S::Target:
    case S::Complete: break;
    default: throw ParseError{};
    }
    return cur;
}

// `EnvFilter::try_new`: the static directives, or nothing if one is bad.
std::optional<Statics> parse_filter(std::string_view dirs) {
    std::vector<Directive> directives;
    try {
        while (!dirs.empty()) {
            std::size_t comma = dirs.find(',');
            std::string_view piece = dirs.substr(0, comma);
            if (!piece.empty()) {
                directives.push_back(parse_directive(piece));
            }
            if (comma == std::string_view::npos) {
                break;
            }
            dirs.remove_prefix(comma + 1);
        }
    } catch (const ParseError&) {
        return std::nullopt;
    }
    auto to_static = [](const Directive& d) {
        std::vector<std::string> names;
        for (const auto& f : d.fields) {
            names.push_back(f.name);
        }
        return StaticDirective{d.target, std::move(names), d.level};
    };
    auto dynamic = [](const Directive& d) { return d.in_span.has_value() || !d.fields.empty(); };
    Statics statics;
    for (const auto& d : directives) {
        if (!dynamic(d)) {
            statics.add(to_static(d));
        }
    }
    for (const auto& d : directives) {
        if (dynamic(d) && d.is_static()) {
            statics.add(to_static(d));
        }
    }
    return statics;
}

struct State {
    Statics statics;
    bool ansi = false;
};

std::atomic<bool> ready{false};
std::mutex init_lock;
std::mutex write_lock;
State state;

bool check(Level level, std::string_view target, auto&& has_field) {
    if (!ready.load(std::memory_order_acquire)) {
        return false;
    }
    Filter l = static_cast<Filter>(level);
    if (l > CAP || state.statics.max_level < l) {
        return false;
    }
    for (const StaticDirective& d : state.statics.directives) {
        if (d.target && !target.starts_with(*d.target)) {
            continue;
        }
        if (!std::all_of(d.field_names.begin(), d.field_names.end(), has_field)) {
            continue;
        }
        return d.level >= l;
    }
    return false;
}

std::string timestamp() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    std::uint64_t ticks = (std::uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    // From 1601 in 100 ns to 1970 in microseconds.
    std::uint64_t micros = (ticks - 116444736000000000ull) / 10;
    std::uint64_t secs = micros / 1000000;
    std::int64_t days = static_cast<std::int64_t>(secs / 86400);
    std::uint64_t rem = secs % 86400;
    // Days to a civil date (Howard Hinnant's algorithm).
    std::int64_t z = days + 719468;
    std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    std::int64_t doe = z - era * 146097;
    std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t y = yoe + era * 400;
    std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    std::int64_t mp = (5 * doy + 2) / 153;
    std::int64_t d = doy - (153 * mp + 2) / 5 + 1;
    std::int64_t m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) {
        ++y;
    }
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}Z", y, m, d, rem / 3600, rem / 60 % 60, rem % 60,
                       micros % 1000000);
}

// The fmt layer's escaping of a message: control sequences a terminal acts on.
void push_escaped(std::string& out, std::string_view s) {
    std::size_t pos = 0;
    while (pos < s.size()) {
        std::size_t start = pos;
        char32_t c = rust::next_char(s, pos);
        switch (c) {
        case 0x1B: out += "\\x1b"; break;
        case 0x07: out += "\\x07"; break;
        case 0x08: out += "\\x08"; break;
        case 0x0C: out += "\\x0c"; break;
        case 0x7F: out += "\\x7f"; break;
        default:
            if (c >= 0x80 && c <= 0x9F) {
                out += std::format("\\u{{{:x}}}", static_cast<std::uint32_t>(c));
            } else {
                out += s.substr(start, pos - start);
            }
        }
    }
}

} // namespace

void init() {
    std::lock_guard lock(init_lock);
    if (ready.load(std::memory_order_acquire)) {
        return;
    }
    std::optional<std::string> var = rust::env_var("LARP_LOG");
    if (!var) {
        var = rust::env_var("RUST_LOG");
    }
    std::optional<Statics> statics;
    if (var) {
        statics = parse_filter(*var);
    }
    if (!statics) {
        statics = parse_filter(DEFAULT);
    }
    state.statics = std::move(*statics);
    auto no_color = rust::env_var_os(L"NO_COLOR");
    state.ansi = !no_color || no_color->empty();
    ready.store(true, std::memory_order_release);
}

bool enabled(Level level, std::string_view target, std::span<const std::string_view> field_names) {
    return check(level, target, [&](const std::string& name) {
        return std::find(field_names.begin(), field_names.end(), name) != field_names.end();
    });
}

namespace detail {

bool enabled_with(Level level, std::string_view target, bool has_message, std::initializer_list<Field> fields) {
    return check(level, target, [&](const std::string& name) {
        if (has_message && name == "message") {
            return true;
        }
        return std::any_of(fields.begin(), fields.end(), [&](const Field& f) { return f.name == name; });
    });
}

} // namespace detail

void emit(Level level, std::string_view target, const std::optional<std::string>& message,
          std::span<const Field> fields) {
    auto has = [&](const std::string& name) {
        if (message && name == "message") {
            return true;
        }
        return std::any_of(fields.begin(), fields.end(), [&](const Field& f) { return f.name == name; });
    };
    if (!check(level, target, has)) {
        return;
    }
    constexpr std::string_view names[] = {"", "ERROR", " WARN", " INFO", "DEBUG", "TRACE"};
    constexpr std::string_view colors[] = {"", "\x1b[31m", "\x1b[33m", "\x1b[32m", "\x1b[34m", "\x1b[35m"};
    const bool ansi = state.ansi;
    std::size_t l = static_cast<std::size_t>(level);

    std::string line;
    if (ansi) {
        line += "\x1b[2m" + timestamp() + "\x1b[0m ";
        line += std::string(colors[l]) + std::string(names[l]) + "\x1b[0m ";
        line += "\x1b[2m" + std::string(target) + "\x1b[0m\x1b[2m:\x1b[0m ";
    } else {
        line += timestamp() + " " + std::string(names[l]) + " " + std::string(target) + ": ";
    }
    bool first = true;
    if (message) {
        push_escaped(line, *message);
        first = false;
    }
    for (const Field& f : fields) {
        if (!first) {
            line += ' ';
        }
        first = false;
        if (ansi) {
            line += "\x1b[3m" + std::string(f.name) + "\x1b[0m\x1b[2m=\x1b[0m";
        } else {
            line += std::string(f.name) + "=";
        }
        line += f.value;
    }
    line += '\n';
    std::lock_guard lock(write_lock);
    rust::eprint(line);
}

} // namespace larp::core::logging
