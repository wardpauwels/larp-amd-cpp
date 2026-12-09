#include "larp/core/rust.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <system_error>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "escape_tables.hpp"

namespace larp::core::rust {

char32_t next_char(std::string_view s, std::size_t& pos) {
    auto byte = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    unsigned b0 = byte(pos);
    if (b0 < 0x80) {
        pos += 1;
        return b0;
    }
    std::size_t len = 0;
    char32_t c = 0;
    char32_t min = 0;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        len = 2, c = b0 & 0x1F, min = 0x80;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
        len = 3, c = b0 & 0x0F, min = 0x800;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        len = 4, c = b0 & 0x07, min = 0x10000;
    } else {
        pos += 1;
        return 0xFFFD;
    }
    if (pos + len > s.size()) {
        pos += 1;
        return 0xFFFD;
    }
    for (std::size_t i = 1; i < len; ++i) {
        unsigned b = byte(pos + i);
        if ((b & 0xC0) != 0x80) {
            pos += 1;
            return 0xFFFD;
        }
        c = (c << 6) | (b & 0x3F);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
        pos += 1;
        return 0xFFFD;
    }
    pos += len;
    return c;
}

std::string from_utf8_lossy(std::string_view s) {
    // `core::str::Utf8Chunks`.
    auto byte = [&](std::size_t i) -> unsigned { return i < s.size() ? static_cast<unsigned char>(s[i]) : 0u; };
    auto cont = [&](std::size_t i) { return i < s.size() && (byte(i) & 0xC0) == 0x80; };
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        std::size_t start = i;
        unsigned first = byte(i++);
        bool ok = false;
        if (first < 0x80) {
            ok = true;
        } else if (first >= 0xC2 && first <= 0xDF) {
            if (cont(i)) {
                ++i, ok = true;
            }
        } else if (first >= 0xE0 && first <= 0xF4) {
            unsigned n = byte(i);
            bool second = i < s.size() &&
                          (first == 0xE0   ? (n >= 0xA0 && n <= 0xBF)
                           : first == 0xED ? (n >= 0x80 && n <= 0x9F)
                           : first <= 0xEF ? (n >= 0x80 && n <= 0xBF)
                           : first == 0xF0 ? (n >= 0x90 && n <= 0xBF)
                           : first == 0xF4 ? (n >= 0x80 && n <= 0x8F)
                                           : (n >= 0x80 && n <= 0xBF));
            if (second) {
                ++i;
                std::size_t more = first <= 0xEF ? 1 : 2;
                ok = true;
                for (std::size_t k = 0; k < more; ++k) {
                    if (!cont(i)) {
                        ok = false;
                        break;
                    }
                    ++i;
                }
            }
        }
        if (ok) {
            out.append(s.substr(start, i - start));
        } else {
            out += "\xEF\xBF\xBD";
        }
    }
    return out;
}

void push_char(std::string& out, char32_t c) {
    if (c < 0x80) {
        out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (c >> 6)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (c >> 12)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (c >> 18)));
        out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
}

bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000;
}

std::string_view trim_start(std::string_view s) {
    std::size_t pos = 0;
    while (pos < s.size()) {
        std::size_t next = pos;
        if (!is_whitespace(next_char(s, next))) {
            break;
        }
        pos = next;
    }
    return s.substr(pos);
}

std::string_view trim_end(std::string_view s) {
    // Walk forward and remember where the last non-space character ends.
    std::size_t end = 0;
    std::size_t pos = 0;
    while (pos < s.size()) {
        char32_t c = next_char(s, pos);
        if (!is_whitespace(c)) {
            end = pos;
        }
    }
    return s.substr(0, end);
}

std::string_view trim(std::string_view s) {
    return trim_end(trim_start(s));
}

bool eq_ignore_ascii_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

std::optional<std::uint64_t> parse_usize(std::string_view s) {
    if (!s.empty() && s[0] == '+') {
        s.remove_prefix(1);
    }
    if (s.empty()) {
        return std::nullopt;
    }
    std::uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        unsigned d = static_cast<unsigned>(c - '0');
        if (v > (UINT64_MAX - d) / 10) {
            return std::nullopt;
        }
        v = v * 10 + d;
    }
    return v;
}

namespace {

// UTF-16 to UTF-8; `lossy` writes U+FFFD for an unpaired surrogate, else
// one makes the whole conversion fail.
std::optional<std::string> utf16_to_utf8(std::wstring_view s, bool lossy) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        char32_t u = static_cast<char16_t>(s[i]);
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < s.size()) {
            char32_t low = static_cast<char16_t>(s[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                push_char(out, 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00));
                ++i;
                continue;
            }
        }
        if (u >= 0xD800 && u <= 0xDFFF) {
            if (!lossy) {
                return std::nullopt;
            }
            u = 0xFFFD;
        }
        push_char(out, u);
    }
    return out;
}

bool escaped_above_ascii(char32_t c) {
    const auto* end = std::end(detail::ESCAPED);
    const auto* it = std::upper_bound(std::begin(detail::ESCAPED), end, c,
                                      [](char32_t v, const detail::EscapeRange& r) { return v < r.first; });
    return it != std::begin(detail::ESCAPED) && c <= (it - 1)->last;
}

// The shortest digits that read back, and where the decimal point goes:
// the value is 0.DIGITS times 10^point.
struct Shortest {
    std::string digits;
    int point;
};

template <class F>
Shortest shortest(F v) {
    char buf[64];
    auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
    std::string_view s(buf, static_cast<std::size_t>(r.ptr - buf));
    std::size_t e = s.find('e');
    Shortest out;
    for (char c : s.substr(0, e)) {
        if (c != '.') {
            out.digits.push_back(c);
        }
    }
    int exp = 0;
    std::string_view es = s.substr(e + 1);
    if (!es.empty() && es[0] == '+') {
        es.remove_prefix(1);
    }
    std::from_chars(es.data(), es.data() + es.size(), exp);
    out.point = exp + 1;
    return out;
}

// `{}` / `{:?}` of a float (`min_decimals` 0 or 1), never in exponent form.
template <class F>
std::string decimal(F v, int min_decimals) {
    if (std::isnan(v)) {
        return "NaN";
    }
    std::string out = std::signbit(v) ? "-" : "";
    if (std::isinf(v)) {
        return out + "inf";
    }
    Shortest s = shortest(std::fabs(v));
    int n = static_cast<int>(s.digits.size());
    std::string frac;
    if (s.digits == "0") {
        out += "0";
    } else if (s.point <= 0) {
        out += "0";
        frac = std::string(static_cast<std::size_t>(-s.point), '0') + s.digits;
    } else if (s.point >= n) {
        out += s.digits + std::string(static_cast<std::size_t>(s.point - n), '0');
    } else {
        out += s.digits.substr(0, static_cast<std::size_t>(s.point));
        frac = s.digits.substr(static_cast<std::size_t>(s.point));
    }
    if (frac.empty() && min_decimals > 0) {
        frac = "0";
    }
    if (!frac.empty()) {
        out += "." + frac;
    }
    return out;
}

template <class F>
std::string debug_float(F v) {
    F a = std::fabs(v);
    if (std::isfinite(v) && ((a != 0 && a < F(1e-4)) || a >= F(1e16))) {
        Shortest s = shortest(a);
        std::string out = std::signbit(v) ? "-" : "";
        out += s.digits.substr(0, 1);
        if (s.digits.size() > 1) {
            out += "." + s.digits.substr(1);
        }
        return out + "e" + std::to_string(s.point - 1);
    }
    return decimal(v, 1);
}

} // namespace

std::string from_utf16_lossy(std::wstring_view s) {
    return *utf16_to_utf8(s, true);
}

std::optional<std::string> from_utf16(std::wstring_view s) {
    return utf16_to_utf8(s, false);
}

std::wstring to_utf16(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    std::size_t pos = 0;
    while (pos < s.size()) {
        char32_t c = next_char(s, pos);
        if (c >= 0x10000) {
            c -= 0x10000;
            out.push_back(static_cast<wchar_t>(0xD800 + (c >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + (c & 0x3FF)));
        } else {
            out.push_back(static_cast<wchar_t>(c));
        }
    }
    return out;
}

std::string debug_str(std::string_view s) {
    std::string out = "\"";
    std::size_t pos = 0;
    while (pos < s.size()) {
        char32_t c = next_char(s, pos);
        switch (c) {
        case 0: out += "\\0"; continue;
        case '\t': out += "\\t"; continue;
        case '\r': out += "\\r"; continue;
        case '\n': out += "\\n"; continue;
        case '\\': out += "\\\\"; continue;
        case '"': out += "\\\""; continue;
        default: break;
        }
        bool escaped = c < 0x80 ? (c < 0x20 || c == 0x7F) : escaped_above_ascii(c);
        if (escaped) {
            char buf[16];
            auto r = std::to_chars(buf, buf + sizeof buf, static_cast<std::uint32_t>(c), 16);
            out += "\\u{";
            out.append(buf, r.ptr);
            out += "}";
        } else {
            push_char(out, c);
        }
    }
    out += "\"";
    return out;
}

std::string display_f64(double v) {
    return decimal(v, 0);
}

std::string debug_f64(double v) {
    return debug_float(v);
}

std::string display_f32(float v) {
    return decimal(v, 0);
}

std::string debug_f32(float v) {
    return debug_float(v);
}

std::optional<std::wstring> env_var_os(std::wstring_view name) {
    std::wstring key(name);
    std::wstring buf(512, L'\0');
    for (;;) {
        SetLastError(0);
        DWORD n = GetEnvironmentVariableW(key.c_str(), buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) {
            if (GetLastError() != 0) {
                return std::nullopt;
            }
            return std::wstring();
        }
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        buf.resize(n);
    }
}

std::optional<std::string> env_var(std::string_view name) {
    auto v = env_var_os(to_utf16(name));
    if (!v) {
        return std::nullopt;
    }
    return from_utf16(*v);
}

std::string os_error(std::uint32_t code) {
    // As std::sys::os::error_string: NT status codes from ntdll's messages.
    DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    HMODULE module = nullptr;
    DWORD number = code;
    if (code & 0x10000000) {
        number = code ^ 0x10000000;
        module = GetModuleHandleW(L"NTDLL.DLL");
        if (module) {
            flags |= FORMAT_MESSAGE_FROM_HMODULE;
        }
    }
    wchar_t buf[2048];
    DWORD n = FormatMessageW(flags, module, number, 0, buf, 2048, nullptr);
    std::string detail;
    if (n == 0) {
        detail = "OS Error " + std::to_string(static_cast<std::int32_t>(code)) +
                 " (FormatMessageW() returned error " + std::to_string(GetLastError()) + ")";
    } else if (auto text = from_utf16(std::wstring_view(buf, n))) {
        detail = std::string(trim_end(*text));
    } else {
        detail = "OS Error " + std::to_string(static_cast<std::int32_t>(code)) +
                 " (FormatMessageW() returned invalid UTF-16)";
    }
    return detail + " (os error " + std::to_string(static_cast<std::int32_t>(code)) + ")";
}

// --- stderr ---

void eprint(std::string_view line) {
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if (h == nullptr || h == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD mode;
    if (GetConsoleMode(h, &mode)) {
        std::wstring wide = rust::to_utf16(line);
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
    const char* p = line.data();
    std::size_t left = line.size();
    while (left > 0) {
        DWORD done = 0;
        if (!WriteFile(h, p, static_cast<DWORD>(std::min<std::size_t>(left, 1u << 30)), &done, nullptr) || !done) {
            return;
        }
        p += done;
        left -= done;
    }
}


// --- parsing ---

std::optional<double> parse_f64(std::string_view s) {
    std::string_view t = s;
    bool negative = false;
    if (!t.empty() && (t[0] == '+' || t[0] == '-')) {
        negative = t[0] == '-';
        t.remove_prefix(1);
    }
    if (eq_ignore_ascii_case(t, "inf") || eq_ignore_ascii_case(t, "infinity")) {
        return negative ? -HUGE_VAL : HUGE_VAL;
    }
    if (eq_ignore_ascii_case(t, "nan")) {
        // The sign stays: Rust reads "-nan" as a NaN with the sign bit set.
        return std::copysign(std::nan(""), negative ? -1.0 : 1.0);
    }
    // Digits, an optional point with optional digits, an optional exponent:
    // at least one digit before the exponent, and one in it if it is there.
    std::size_t i = 0;
    std::size_t digits = 0;
    while (i < t.size() && t[i] >= '0' && t[i] <= '9') {
        ++i;
        ++digits;
    }
    if (i < t.size() && t[i] == '.') {
        ++i;
        while (i < t.size() && t[i] >= '0' && t[i] <= '9') {
            ++i;
            ++digits;
        }
    }
    if (digits == 0) {
        return std::nullopt;
    }
    if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
        ++i;
        if (i < t.size() && (t[i] == '+' || t[i] == '-')) {
            ++i;
        }
        std::size_t exp_digits = 0;
        while (i < t.size() && t[i] >= '0' && t[i] <= '9') {
            ++i;
            ++exp_digits;
        }
        if (exp_digits == 0) {
            return std::nullopt;
        }
    }
    if (i != t.size()) {
        return std::nullopt;
    }
    // Correctly rounded; too large gives HUGE_VAL and too small 0 or a
    // subnormal, as Rust's parser does.
    std::string text(t);
    double v = std::strtod(text.c_str(), nullptr);
    return negative ? -v : v;
}

} // namespace larp::core::rust
