#include "out.hpp"

#include <algorithm>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::app {

namespace {

std::string g_pending;

void write_stdout(std::string_view s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == nullptr || h == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD mode;
    if (GetConsoleMode(h, &mode)) {
        std::wstring wide = core::rust::to_utf16(s);
        const wchar_t* p = wide.data();
        std::size_t left = wide.size();
        while (left > 0) {
            DWORD done = 0;
            if (!WriteConsoleW(h, p, static_cast<DWORD>(std::min<std::size_t>(left, 8192)), &done, nullptr) || !done) {
                return;
            }
            p += done;
            left -= done;
        }
        return;
    }
    const char* p = s.data();
    std::size_t left = s.size();
    while (left > 0) {
        DWORD done = 0;
        if (!WriteFile(h, p, static_cast<DWORD>(std::min<std::size_t>(left, 1u << 30)), &done, nullptr) || !done) {
            return;
        }
        p += done;
        left -= done;
    }
}

} // namespace

void print(std::string_view text) {
    g_pending.append(text);
    std::size_t nl = g_pending.rfind('\n');
    if (nl == std::string::npos) {
        return;
    }
    write_stdout(std::string_view(g_pending).substr(0, nl + 1));
    g_pending.erase(0, nl + 1);
}

void flush() {
    if (!g_pending.empty()) {
        write_stdout(g_pending);
        g_pending.clear();
    }
}

void eprint_line(std::string_view text) {
    std::string s(text);
    s += '\n';
    core::rust::eprint(s);
}

namespace {

std::size_t char_count(std::string_view s) {
    std::size_t n = 0;
    std::size_t pos = 0;
    while (pos < s.size()) {
        core::rust::next_char(s, pos);
        ++n;
    }
    return n;
}

} // namespace

std::string pad_right(std::string_view s, std::size_t width) {
    std::string out(s);
    std::size_t n = char_count(s);
    if (n < width) {
        out.append(width - n, ' ');
    }
    return out;
}

std::string pad_left(std::string_view s, std::size_t width) {
    std::size_t n = char_count(s);
    std::string out;
    if (n < width) {
        out.append(width - n, ' ');
    }
    out += s;
    return out;
}

std::expected<std::vector<std::uint8_t>, std::uint32_t> read_file(const path& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return std::unexpected(GetLastError());
    }
    std::vector<std::uint8_t> data;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0) {
        data.reserve(static_cast<std::size_t>(size.QuadPart));
    }
    std::uint8_t buf[1 << 16];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf, sizeof buf, &got, nullptr)) {
            DWORD e = GetLastError();
            if (e == ERROR_HANDLE_EOF) {
                break;
            }
            CloseHandle(h);
            return std::unexpected(e);
        }
        if (got == 0) {
            break;
        }
        data.insert(data.end(), buf, buf + got);
    }
    CloseHandle(h);
    return data;
}

std::optional<std::uint64_t> file_len(const path& p) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) != 0;
    CloseHandle(h);
    if (!ok) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(size.QuadPart);
}

std::optional<std::wstring> file_name(const path& p) {
    auto n = core::path::file_name(p.native());
    if (!n) {
        return std::nullopt;
    }
    return std::wstring(*n);
}

namespace {

// `rsplit_file_at_dot`: (stem, extension).
std::pair<std::optional<std::wstring>, std::optional<std::wstring>> split_dot(std::wstring_view file) {
    if (file == L"..") {
        return {std::wstring(file), std::nullopt};
    }
    std::size_t dot = file.rfind(L'.');
    if (dot == std::wstring_view::npos) {
        // before = None, after = the whole name
        return {std::nullopt, std::wstring(file)};
    }
    std::wstring_view before = file.substr(0, dot);
    std::wstring_view after = file.substr(dot + 1);
    if (before.empty()) {
        return {std::wstring(file), std::nullopt};
    }
    return {std::wstring(before), std::wstring(after)};
}

} // namespace

std::optional<std::wstring> extension(const path& p) {
    auto n = core::path::file_name(p.native());
    if (!n) {
        return std::nullopt;
    }
    auto [before, after] = split_dot(*n);
    if (before) {
        return after;
    }
    return std::nullopt;
}

std::optional<std::wstring> file_stem(const path& p) {
    auto n = core::path::file_name(p.native());
    if (!n) {
        return std::nullopt;
    }
    auto [before, after] = split_dot(*n);
    return before ? before : after;
}

std::optional<path> parent(const path& p) {
    auto n = core::path::parent(p.native());
    if (!n) {
        return std::nullopt;
    }
    return path(std::wstring(*n));
}

path join(const path& base, std::wstring_view name) { return core::path::join(base, name); }

namespace {

// The code points of UTF-16, a lone surrogate as itself: WTF-8's order.
std::uint32_t next_wtf8(std::wstring_view s, std::size_t& i) {
    std::uint32_t c = s[i++];
    if (c >= 0xD800 && c < 0xDC00 && i < s.size() && s[i] >= 0xDC00 && s[i] < 0xE000) {
        c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<std::uint32_t>(s[i++]) - 0xDC00);
    }
    return c;
}

} // namespace

bool wtf8_less(std::wstring_view a, std::wstring_view b) {
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        std::uint32_t x = next_wtf8(a, i);
        std::uint32_t y = next_wtf8(b, j);
        if (x != y) {
            return x < y;
        }
    }
    return i >= a.size() && j < b.size();
}

std::string display(const path& p) { return core::path::display(p); }

std::expected<path, std::uint32_t> current_exe() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        SetLastError(0);
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) {
            return std::unexpected(GetLastError());
        }
        if (n < buf.size()) {
            buf.resize(n);
            return path(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c + 32);
        }
    }
    return out;
}

void report_error(const Error& e) {
    flush();
    std::string s = "Error: " + e.chain.front();
    if (e.chain.size() > 1) {
        s += "\n\nCaused by:";
        bool multiple = e.chain.size() > 2;
        for (std::size_t i = 1; i < e.chain.size(); ++i) {
            s += '\n';
            s += multiple ? std::format("{:>5}: ", i - 1) : std::string("    ");
            for (char c : e.chain[i]) {
                s += c;
                if (c == '\n') {
                    s += multiple ? "       " : "    ";
                }
            }
        }
    }
    eprint_line(s);
}

} // namespace larp::app
