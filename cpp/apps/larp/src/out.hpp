// stdout the way Rust's `println!` writes it (line buffered; a console gets
// UTF-16), and the other small things every module of the app shares:
// reading files, Rust's `Path` pieces, the error report of `fn main() ->
// Result<()>`.
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/error.hpp"
#include "larp/core/path.hpp"
#include "larp/core/rust.hpp"

namespace larp::app {

using core::Error;
using std::filesystem::path;

// Writes to stdout; what ends in a newline is written at once, the rest when
// more follows or `flush` is called (Rust's `LineWriter`).
void print(std::string_view text);
void flush();

template <class... A>
void println(std::format_string<A...> fmt, A&&... args) {
    std::string s = std::format(fmt, std::forward<A>(args)...);
    s += '\n';
    print(s);
}
inline void println() { print("\n"); }

template <class... A>
void eprintln(std::format_string<A...> fmt, A&&... args);

void eprint_line(std::string_view text);

template <class... A>
void eprintln(std::format_string<A...> fmt, A&&... args) {
    eprint_line(std::format(fmt, std::forward<A>(args)...));
}

// `{:<n}` and `{:>n}` for text: n counts characters, as Rust does.
std::string pad_right(std::string_view s, std::size_t width);
std::string pad_left(std::string_view s, std::size_t width);

// `fs::read`: the bytes, or a Windows error code.
std::expected<std::vector<std::uint8_t>, std::uint32_t> read_file(const path& p);
// `fs::metadata(p).len()`.
std::optional<std::uint64_t> file_len(const path& p);

// `Path::file_name`, `extension`, `file_stem` of a path (nothing if none).
std::optional<std::wstring> file_name(const path& p);
std::optional<std::wstring> extension(const path& p);
std::optional<std::wstring> file_stem(const path& p);
// `Path::parent`.
std::optional<path> parent(const path& p);
// `Path::join` (Rust's push rules).
path join(const path& base, std::wstring_view name);
inline path join(const path& base, std::string_view name) { return join(base, core::rust::to_utf16(name)); }
// The order `PathBuf` sorts in for paths of one folder: by name, as WTF-8.
bool wtf8_less(std::wstring_view a, std::wstring_view b);
// `Path::display`.
std::string display(const path& p);
// `std::env::current_exe`.
std::expected<path, std::uint32_t> current_exe();
// `ASCII lowercase`.
std::string ascii_lower(std::string_view s);

// What `fn main() -> Result<()>` prints for an error: "Error: " and the
// error's `{:?}`.
void report_error(const Error& e);

// An I/O error with a context, as `.with_context(..)` on one.
inline Error io_error(std::string context, std::uint32_t code) {
    return Error(core::path::io_error(code)).context(std::move(context));
}

} // namespace larp::app
