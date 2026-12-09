// What the Rust standard library does that the port must match byte for
// byte: how values are written (`{}` and `{:?}`), UTF-8 and UTF-16, the
// environment, and how an OS error reads. Not in the Rust crate; every
// crate of the port uses it to print what the Rust code printed.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace larp::core::rust {

// --- text ---

// The next character of `s` from `pos`, which moves past it; a byte that
// does not start a valid UTF-8 sequence reads as U+FFFD (one byte).
char32_t next_char(std::string_view s, std::size_t& pos);
void push_char(std::string& out, char32_t c);
// `char::is_whitespace`: the Unicode White_Space property.
bool is_whitespace(char32_t c);
// `str::trim`, `trim_start`, `trim_end`.
std::string_view trim(std::string_view s);
std::string_view trim_start(std::string_view s);
std::string_view trim_end(std::string_view s);
// `str::eq_ignore_ascii_case`.
bool eq_ignore_ascii_case(std::string_view a, std::string_view b);
// `<usize as FromStr>`: an optional `+`, then decimal digits that fit.
std::optional<std::uint64_t> parse_usize(std::string_view s);

// `String::from_utf8_lossy`: each maximal prefix of an invalid sequence
// becomes one U+FFFD.
std::string from_utf8_lossy(std::string_view s);
// `String::from_utf16_lossy`: an unpaired surrogate becomes U+FFFD.
std::string from_utf16_lossy(std::wstring_view s);
// UTF-16 that is valid Unicode, as UTF-8; nothing if a surrogate is unpaired
// (`OsString::into_string` failing).
std::optional<std::string> from_utf16(std::wstring_view s);
std::wstring to_utf16(std::string_view s);

// --- formatting ---

// `{:?}` of a `str`: quoted, with `\0 \t \r \n \\ \"` and every character
// that is not printable or extends a grapheme written as `\u{hex}`.
std::string debug_str(std::string_view s);
// `{}` of an `f64`: the shortest digits that read back, never an exponent.
std::string display_f64(double v);
// `{:?}` of an `f64`: like `{}` with at least one decimal (`1.0`), and in
// exponent form (`1e16`, `1.5e-7`) below 1e-4 or from 1e16 up.
std::string debug_f64(double v);
// `{}` of an `f32`.
std::string display_f32(float v);
std::string debug_f32(float v);

// --- the environment ---

// `std::env::var_os`: nothing if the variable is not set.
std::optional<std::wstring> env_var_os(std::wstring_view name);
// `std::env::var`: nothing if not set or not valid Unicode.
std::optional<std::string> env_var(std::string_view name);

// `<f64 as FromStr>`: an optional sign, then `inf`, `infinity` or `nan` in
// any case, or decimal digits with an optional point and exponent; nothing
// else, no spaces. Too large is infinity and too small is zero.
std::optional<double> parse_f64(std::string_view s);

// --- stderr ---

// Writes `line` to stderr as `eprint!` does: UTF-16 to a console, the bytes
// to anything else; errors are dropped.
void eprint(std::string_view line);

// --- OS errors ---

// `io::Error::from_raw_os_error(code)` as `{}` writes it:
// "<system message> (os error <code>)".
std::string os_error(std::uint32_t code);

} // namespace larp::core::rust
