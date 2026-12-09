#include "larp/core/i18n.hpp"

#include <algorithm>
#include <atomic>
#include <limits>

#include "larp/core/rust.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::core::i18n {

namespace {

struct Message {
    std::string_view key;
    std::string_view text;
};

struct Catalog {
    std::string_view tag;
    std::string_view name;
    std::span<const std::string_view> aliases;
    std::span<const Message> messages;

    std::optional<std::string_view> message(std::string_view key) const {
        auto it = std::lower_bound(messages.begin(), messages.end(), key,
                                   [](const Message& m, std::string_view k) { return m.key < k; });
        if (it != messages.end() && it->key == key) {
            return it->text;
        }
        return std::nullopt;
    }
};

#include "locales.inc"

constexpr std::size_t UNSET = std::numeric_limits<std::size_t>::max();
std::atomic<std::size_t> selected{UNSET};

std::optional<std::size_t> find_index(std::string_view tag) {
    tag = rust::trim(tag);
    tag = tag.substr(0, std::min(tag.find_first_of(".@"), tag.size()));
    std::string owned(tag);
    std::replace(owned.begin(), owned.end(), '_', '-');
    std::string_view candidate = owned;
    for (;;) {
        for (std::size_t i = 0; i < std::size(CATALOGS); ++i) {
            const Catalog& c = CATALOGS[i];
            if (rust::eq_ignore_ascii_case(c.tag, candidate) ||
                std::any_of(c.aliases.begin(), c.aliases.end(),
                            [&](std::string_view a) { return rust::eq_ignore_ascii_case(a, candidate); })) {
                return i;
            }
        }
        std::size_t dash = candidate.rfind('-');
        if (dash == std::string_view::npos) {
            return std::nullopt;
        }
        candidate = candidate.substr(0, dash);
    }
}

std::vector<std::string> system_languages() {
    constexpr DWORD MUI_LANGUAGE_NAME_FLAG = 8;
    ULONG count = 0;
    ULONG size = 0;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME_FLAG, &count, nullptr, &size)) {
        return {};
    }
    std::wstring names(size, L'\0');
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME_FLAG, &count, names.data(), &size)) {
        return {};
    }
    std::vector<std::string> out;
    std::wstring_view rest = names;
    for (;;) {
        std::size_t nul = rest.find(L'\0');
        std::wstring_view tag = rest.substr(0, nul);
        if (tag.empty()) {
            break;
        }
        out.push_back(rust::from_utf16_lossy(tag));
        if (nul == std::wstring_view::npos) {
            break;
        }
        rest = rest.substr(nul + 1);
    }
    return out;
}

bool is_auto(std::string_view tag) {
    return rust::eq_ignore_ascii_case(tag, "auto") || rust::eq_ignore_ascii_case(tag, "system");
}

std::size_t from_system() {
    for (const auto& t : system_languages()) {
        if (auto i = find_index(t)) {
            return *i;
        }
    }
    return ENGLISH;
}

std::optional<std::string_view> non_empty(std::optional<std::string_view> s) {
    if (!s) {
        return std::nullopt;
    }
    std::string_view t = rust::trim(*s);
    if (t.empty()) {
        return std::nullopt;
    }
    return t;
}

const Catalog& current_catalog() {
    std::size_t i = selected.load(std::memory_order_acquire);
    return i < std::size(CATALOGS) ? CATALOGS[i] : CATALOGS[ENGLISH];
}

std::string format_template(std::string_view message, std::span<const std::string> args) {
    std::string out;
    out.reserve(message.size());
    for (;;) {
        std::size_t open = message.find('{');
        if (open == std::string_view::npos) {
            break;
        }
        out += message.substr(0, open);
        std::string_view rest = message.substr(open + 1);
        std::size_t close = rest.find('}');
        if (close != std::string_view::npos) {
            auto index = rust::parse_usize(rest.substr(0, close));
            if (index && *index < args.size()) {
                out += args[static_cast<std::size_t>(*index)];
                message = rest.substr(close + 1);
                continue;
            }
        }
        out += '{';
        message = rest;
    }
    out += message;
    return out;
}

} // namespace

std::vector<std::pair<std::string_view, std::string_view>> languages() {
    std::vector<std::pair<std::string_view, std::string_view>> out;
    for (const Catalog& c : CATALOGS) {
        out.emplace_back(c.tag, c.name);
    }
    return out;
}

std::optional<std::string_view> language_tag(std::string_view tag) {
    if (auto i = find_index(tag)) {
        return CATALOGS[*i].tag;
    }
    return std::nullopt;
}

std::optional<std::string_view> language_name(std::string_view tag) {
    if (auto i = find_index(tag)) {
        return CATALOGS[*i].name;
    }
    return std::nullopt;
}

void initialize(std::optional<std::string_view> explicit_tag) {
    auto specified = non_empty(explicit_tag);
    std::optional<std::string> env;
    if (!specified) {
        env = rust::env_var(LANGUAGE);
    }
    std::optional<std::string_view> chosen = specified;
    if (!chosen && env) {
        chosen = non_empty(std::string_view(*env));
    }
    std::size_t idx = ENGLISH;
    if (chosen) {
        if (!is_auto(*chosen)) {
            idx = find_index(*chosen).value_or(ENGLISH);
        } else {
            idx = from_system();
        }
    }
    selected.store(idx, std::memory_order_release);
}

void set_language(std::optional<std::string_view> tag) {
    auto t = non_empty(tag);
    std::size_t idx = ENGLISH;
    if (t) {
        idx = is_auto(*t) ? from_system() : find_index(*t).value_or(ENGLISH);
    }
    selected.store(idx, std::memory_order_release);
}

std::string_view language() {
    return current_catalog().tag;
}

std::optional<std::string_view> lookup(std::string_view key) {
    if (auto m = current_catalog().message(key)) {
        return m;
    }
    return CATALOGS[ENGLISH].message(key);
}

std::string_view text(std::string_view key) {
    return lookup(key).value_or(key);
}

std::string format(std::string_view key, std::span<const std::string> args) {
    return format_template(text(key), args);
}

std::string format(std::string_view key, std::initializer_list<std::string> args) {
    return format(key, std::span<const std::string>(args.begin(), args.size()));
}

std::size_t char_width(char32_t cp) {
    bool wide = (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0x303E) || (cp >= 0x3040 && cp <= 0xA4CF) ||
                (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE10 && cp <= 0xFE6F) ||
                (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x2FFFD);
    return wide ? 2 : 1;
}

std::size_t display_width(std::string_view text) {
    std::size_t width = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        width += char_width(rust::next_char(text, pos));
    }
    return width;
}

} // namespace larp::core::i18n
