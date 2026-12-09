// In-process display language. Protocol text and saved option values are
// kept in English.
#pragma once

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larp::core::i18n {

// The environment variable naming the language.
inline constexpr std::string_view LANGUAGE = "LARP_LANGUAGE";

// (tag, name) of each language, in catalog order.
std::vector<std::pair<std::string_view, std::string_view>> languages();
// The catalog a tag names (`de-AT`, `zh_TW.UTF-8`, an alias), if any.
std::optional<std::string_view> language_tag(std::string_view tag);
std::optional<std::string_view> language_name(std::string_view tag);

// Picks the language: `explicit_tag`, else `LARP_LANGUAGE`; `auto` or
// `system` asks the system; English if nothing matches.
void initialize(std::optional<std::string_view> explicit_tag);
// Picks the language from a tag (as `initialize` reads one); nothing means
// English.
void set_language(std::optional<std::string_view> tag);
// The tag of the language in use.
std::string_view language();

// The text for `key` in the language in use, else in English.
std::optional<std::string_view> lookup(std::string_view key);
// The text for `key`, or the key itself.
std::string_view text(std::string_view key);
// The text for `key` with `{0}`, `{1}`... replaced by the arguments, written
// as the caller wants them shown.
std::string format(std::string_view key, std::span<const std::string> args);
std::string format(std::string_view key, std::initializer_list<std::string> args);

// Columns a character takes in a terminal: 2 for wide East Asian ones.
std::size_t char_width(char32_t c);
std::size_t display_width(std::string_view text);

} // namespace larp::core::i18n
