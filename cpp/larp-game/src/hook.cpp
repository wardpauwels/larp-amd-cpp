// C++ port of crates/larp-game/src/prompts/hook.rs.
#include "larp/game/hook.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include "larp/core/logging.hpp"
#include "larp/game/font.hpp"

namespace larp::game::prompts::hook {

namespace gfx = formats::gfx;
namespace log = core::logging;

namespace detail {
namespace {

constexpr const char* TARGET = "larp_game::prompts::hook";

// The most distinct icon movies redrawn in one run; the title has one.
constexpr size_t MOST_DRAWN = 8;
// The most places in the store remembered at once; the oldest go first.
constexpr size_t MOST_STORED = 64;
// A UI runtime string is a pointer to a block, with flags in these bits (seen
// in the strings the title passes, Series 1.0.2.1).
constexpr size_t STRING_FLAG_MASK = 3;
// Where the text starts in a string's block, after a size and a count (seen
// there too).
constexpr size_t STRING_TEXT_OFFSET_BYTES = 12;

// The title's own functions, set once before the pointer is replaced.
struct Title {
    BuildAddress build_address;
    AssignString assign_string;
};

std::mutex TITLE_LOCK;
Title TITLE_VALUE{};
std::atomic<bool> TITLE_SET{false};

// What the icon movie is redrawn as, set once with the hook; key caps until
// then.
std::atomic<int> STYLE{-1};

// Whether a movie has been answered with a copy yet, so that the first answer
// is logged.
std::atomic<bool> SERVED{false};

// Warnings logged once each, however often their cause comes back.
enum class Warning : uint8_t { Unreadable, NothingDrawn, TooManyMovies };

std::atomic<uint8_t> WARNED{0};

void warn_once(Warning warning) {
    static constexpr std::string_view NAMES[] = {"Unreadable", "NothingDrawn", "TooManyMovies"};
    const uint8_t bit = uint8_t(1u << uint8_t(warning));
    if ((WARNED.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
        log::warn(TARGET, {log::debug_field("warning", std::string(NAMES[size_t(warning)]))},
                  "prompts: the icon movie keeps its gamepad pictures");
    }
}

// A movie the store handed over and our redrawn copy of it. The copy is never
// freed: the title may read it for as long as it runs.
struct Drawn {
    std::vector<uint8_t> original;
    const std::vector<uint8_t>* redrawn;
};

// Where the store keeps a movie we have a redrawn copy of.
struct Stored {
    std::string tag;
    size_t address;
    size_t len;
    const std::vector<uint8_t>* redrawn;
};

// The redrawn movies, one per distinct original; icon movies that could not be
// redrawn; and where the store keeps each original.
struct Kept {
    std::vector<Drawn> drawn;
    std::vector<std::vector<uint8_t>> refused;
    std::vector<Stored> stored;
};

// Held only to look up or change an entry: never across a call into the title,
// a redraw or a log line.
std::mutex KEPT_LOCK;
Kept KEPT;

Style current_style() {
    const int style = STYLE.load();
    return style < 0 ? Style::KeyCaps : Style(style);
}

// Whether `text` is valid UTF-8 (as Rust's `str::from_utf8` reads it).
bool valid_utf8(std::string_view text) {
    size_t i = 0;
    const auto at = [&](size_t k) { return uint8_t(text[k]); };
    while (i < text.size()) {
        const uint8_t b = at(i);
        if (b < 0x80) {
            ++i;
        } else if (b >= 0xC2 && b <= 0xDF) {
            if (i + 1 >= text.size() || (at(i + 1) & 0xC0) != 0x80) {
                return false;
            }
            i += 2;
        } else if (b >= 0xE0 && b <= 0xEF) {
            if (i + 2 >= text.size() || (at(i + 1) & 0xC0) != 0x80 || (at(i + 2) & 0xC0) != 0x80) {
                return false;
            }
            if (b == 0xE0 && at(i + 1) < 0xA0) {
                return false;
            }
            if (b == 0xED && at(i + 1) > 0x9F) {
                return false;
            }
            i += 3;
        } else if (b >= 0xF0 && b <= 0xF4) {
            if (i + 3 >= text.size() || (at(i + 1) & 0xC0) != 0x80 || (at(i + 2) & 0xC0) != 0x80 ||
                (at(i + 3) & 0xC0) != 0x80) {
                return false;
            }
            if (b == 0xF0 && at(i + 1) < 0x90) {
                return false;
            }
            if (b == 0xF4 && at(i + 1) > 0x8F) {
                return false;
            }
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

// `usize::from_str_radix(text, radix)`: an optional `+`, then digits that fit.
std::optional<size_t> parse_radix(std::string_view text, unsigned radix) {
    size_t i = 0;
    if (!text.empty() && text[0] == '+') {
        i = 1;
    }
    if (i >= text.size()) {
        return std::nullopt;
    }
    uint64_t value = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        unsigned digit;
        if (c >= '0' && c <= '9') {
            digit = unsigned(c - '0');
        } else if (c >= 'a' && c <= 'z') {
            digit = unsigned(c - 'a') + 10;
        } else if (c >= 'A' && c <= 'Z') {
            digit = unsigned(c - 'A') + 10;
        } else {
            return std::nullopt;
        }
        if (digit >= radix) {
            return std::nullopt;
        }
        if (value > (UINT64_MAX - digit) / radix) {
            return std::nullopt;
        }
        value = value * radix + digit;
    }
    return size_t(value);
}

// A copy of the movie at `memory`; nullopt when its header does not name an
// uncompressed movie of that length.
//
// `memory` names bytes the title holds readable for this call.
std::optional<std::vector<uint8_t>> copy_of(const InMemory& memory) {
    const auto* from = reinterpret_cast<const uint8_t*>(memory.address);
    std::array<uint8_t, gfx::HEADER_BYTES> header;
    std::memcpy(header.data(), from, header.size());
    if (!gfx::names_movie(header, memory.len)) {
        return std::nullopt;
    }
    std::vector<uint8_t> copy(memory.len);
    // They are copied, since the store reuses its buffer.
    std::memcpy(copy.data(), from, memory.len);
    return copy;
}

// The redrawn copy of `original`, drawn once for each distinct original.
// nullopt (null) when it is not the icon movie or cannot be drawn; an icon
// movie that cannot be drawn is remembered, and not tried again.
const std::vector<uint8_t>* redrawn(std::vector<uint8_t> original) {
    const auto drawn_before = [&]() -> const std::vector<uint8_t>* {
        for (const Drawn& drawn : KEPT.drawn) {
            if (drawn.original == original) {
                return drawn.redrawn;
            }
        }
        return nullptr;
    };
    {
        const std::lock_guard lock(KEPT_LOCK);
        if (const auto* found = drawn_before()) {
            return found;
        }
        if (std::find(KEPT.refused.begin(), KEPT.refused.end(), original) != KEPT.refused.end()) {
            return nullptr;
        }
        if (KEPT.drawn.size() >= MOST_DRAWN) {
            // Released before the log line.
        } else {
            goto redraw;
        }
    }
    warn_once(Warning::TooManyMovies);
    return nullptr;
redraw : {
    std::optional<font::Fonts> fonts;
    const GlyphFn glyph = [&](char32_t character) {
        if (!fonts) {
            fonts = font::Fonts::open();
        }
        return fonts->glyph(character);
    };
    const Style style = current_style();
    auto result = prompts::redraw(style, original, glyph);
    Warning warning = Warning::Unreadable;
    if (result) {
        auto drawn = std::make_unique<const std::vector<uint8_t>>(std::move(*result));
        const auto* leaked = drawn.get();
        {
            const std::lock_guard lock(KEPT_LOCK);
            if (const auto* found = drawn_before()) {
                return found;
            }
            KEPT.drawn.push_back(Drawn{std::move(original), leaked});
            drawn.release();
        }
        switch (style) {
            case Style::KeyCaps:
                log::info(TARGET, {log::field("bytes", leaked->size())}, "prompts: key caps drawn into the icon movie");
                break;
            case Style::PlayStation:
                log::info(TARGET, {log::field("bytes", leaked->size())},
                          "prompts: PlayStation symbols drawn into the icon movie");
                break;
        }
        return leaked;
    }
    switch (result.error()) {
        case Refusal::NotIconMovie:
            return nullptr;
        case Refusal::Unreadable:
            warning = Warning::Unreadable;
            break;
        case Refusal::NothingDrawn:
            warning = Warning::NothingDrawn;
            break;
    }
    {
        const std::lock_guard lock(KEPT_LOCK);
        if (KEPT.refused.size() < MOST_DRAWN &&
            std::find(KEPT.refused.begin(), KEPT.refused.end(), original) == KEPT.refused.end()) {
            KEPT.refused.push_back(std::move(original));
        }
    }
    warn_once(warning);
    return nullptr;
}
}

// Keeps a redrawn copy of the movie at `memory` when it is the icon movie, and
// forgets what the store kept under its tag before.
//
// `memory` names bytes the title holds readable for this call.
void keep(const InMemory& memory) {
    const std::vector<uint8_t>* made = nullptr;
    if (auto copy = copy_of(memory)) {
        made = redrawn(std::move(*copy));
    }
    const std::lock_guard lock(KEPT_LOCK);
    std::erase_if(KEPT.stored, [&](const Stored& stored) { return stored.tag == memory.tag; });
    if (made == nullptr) {
        return;
    }
    if (KEPT.stored.size() >= MOST_STORED) {
        KEPT.stored.erase(KEPT.stored.begin());
    }
    KEPT.stored.push_back(Stored{std::string(memory.tag), memory.address, memory.len, made});
}

// The redrawn copy of the movie the store keeps at `memory`.
const std::vector<uint8_t>* served(const InMemory& memory) {
    const std::lock_guard lock(KEPT_LOCK);
    for (const Stored& stored : KEPT.stored) {
        if (stored.tag == memory.tag && stored.address == memory.address && stored.len == memory.len) {
            return stored.redrawn;
        }
    }
    return nullptr;
}

// Answers a movie that loads the icon movie by name with our copy.
void serve(const Title& title, UiString* out, UiString name, const InMemory& memory) {
    const std::vector<uint8_t>* movie = served(memory);
    if (movie == nullptr) {
        return;
    }
    const auto text = read_text(name);
    if (!text) {
        return;
    }
    const auto address = address_text(*movie, *text);
    if (!address) {
        return;
    }
    // The title's own string assignment on the answer string, the way the
    // title's function has just assigned it; the text is copied.
    title.assign_string(out, address->c_str());
    if (!SERVED.exchange(true, std::memory_order_relaxed)) {
        switch (current_style()) {
            case Style::KeyCaps:
                log::info(TARGET, "prompts: the title loads the icon movie with key caps");
                break;
            case Style::PlayStation:
                log::info(TARGET, "prompts: the title loads the icon movie with PlayStation symbols");
                break;
        }
    }
}

}  // namespace

std::optional<Request> request_of(uint32_t kind) {
    switch (kind) {
        case 0:
            return Request::HandedOver;
        case 3:
            return Request::LoadedByAMovie;
        default:
            return std::nullopt;
    }
}

std::optional<InMemory> parse_in_memory(std::string_view text) {
    constexpr std::string_view PREFIX = "memory:$";
    if (!text.starts_with(PREFIX)) {
        return std::nullopt;
    }
    text.remove_prefix(PREFIX.size());
    const size_t colon = text.find(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view fields = text.substr(0, colon);
    const std::string_view tag = text.substr(colon + 1);
    const size_t first_comma = fields.find(',');
    const std::string_view first = fields.substr(0, first_comma);
    if (first_comma == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view rest = fields.substr(first_comma + 1);
    const std::string_view second = rest.substr(0, rest.find(','));
    const auto address = parse_radix(first, 16);
    if (!address) {
        return std::nullopt;
    }
    const auto len = parse_radix(second, 10);
    if (!len) {
        return std::nullopt;
    }
    if (*address != 0 && *len >= gfx::HEADER_BYTES && *len <= LARGEST_MOVIE_BYTES) {
        return InMemory{*address, *len, tag};
    }
    return std::nullopt;
}

std::optional<std::string> address_text(std::span<const uint8_t> movie, std::string_view name) {
    if (name.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }
    char head[64];
    std::snprintf(head, sizeof head, "memory:$%016llX,%zu,0:darner:", (unsigned long long)(size_t)movie.data(),
                  movie.size());
    return std::string(head) + std::string(name);
}

std::optional<std::string> read_text(UiString string) {
    const size_t block = string.value & ~STRING_FLAG_MASK;
    if (block == 0) {
        return std::nullopt;
    }
    if (block > SIZE_MAX - STRING_TEXT_OFFSET_BYTES) {
        return std::nullopt;
    }
    const auto* from = reinterpret_cast<const uint8_t*>(block + STRING_TEXT_OFFSET_BYTES);
    std::string text;
    for (size_t at = 0; at < TEXT_BUFFER_BYTES; ++at) {
        const uint8_t byte = from[at];
        if (byte == 0) {
            if (valid_utf8(text) && at > 0) {
                return text;
            }
            return std::nullopt;
        }
        text.push_back(char(byte));
    }
    return std::nullopt;
}

bool set_title(BuildAddress build_address, AssignString assign_string) {
    const std::lock_guard lock(TITLE_LOCK);
    if (TITLE_SET.load()) {
        return false;
    }
    TITLE_VALUE = Title{build_address, assign_string};
    TITLE_SET.store(true);
    return true;
}

Counts counts() {
    const std::lock_guard lock(KEPT_LOCK);
    return Counts{KEPT.drawn.size(), KEPT.refused.size(), KEPT.stored.size()};
}

bool set_style(Style style) {
    int expected = -1;
    return STYLE.compare_exchange_strong(expected, int(style));
}

// The title's movie address function, with the icon movie's address replaced
// by our copy's.
//
// The UI runtime calls it from any thread that loads a movie. It takes the
// `KEPT_LOCK` lock to look up or change an entry, and redraws a movie the store
// hands over outside it.
void movie_address(void* self, UiString* out, const Location* location) {
    if (!TITLE_SET.load()) {
        return;
    }
    const Title& title = TITLE_VALUE;
    title.build_address(self, out, location);
    if (out == nullptr || location == nullptr) {
        return;
    }
    // The caller's record and its answer string, which the caller owns for this
    // call.
    Location record;
    std::memcpy(&record, location, sizeof record);
    UiString answer;
    std::memcpy(&answer, out, sizeof answer);
    const auto request = request_of(record.kind);
    if (!request) {
        return;
    }
    const auto text = read_text(answer);
    if (!text) {
        return;
    }
    const auto memory = parse_in_memory(*text);
    if (!memory) {
        return;
    }
    switch (*request) {
        case Request::HandedOver:
            keep(*memory);
            break;
        case Request::LoadedByAMovie:
            serve(title, out, record.name, *memory);
            break;
    }
}

}  // namespace detail

}  // namespace larp::game::prompts::hook
