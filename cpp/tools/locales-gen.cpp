// Builds larp-core's message catalogs from locales/*.json, as the Rust
// crate's build.rs does: the same parser, the same checks, the same order.
// Writes them as C++ (`locales.inc`, included by i18n.cpp).
//   locales-gen LOCALES_DIR OUT_FILE
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Locale {
    std::string tag;
    std::string name;
    std::vector<std::string> aliases;
    std::map<std::string, std::string> messages;
};

struct Failure {
    std::string message;
};

std::string quoted_char(unsigned char c) {
    // As Rust's `{:?}` of a char, for the ASCII it meets here.
    switch (c) {
    case '\'': return "'\\''";
    case '\\': return "'\\\\'";
    case '\n': return "'\\n'";
    case '\r': return "'\\r'";
    case '\t': return "'\\t'";
    default: break;
    }
    if (c < 0x20 || c == 0x7F) {
        char buf[16];
        std::snprintf(buf, sizeof buf, "'\\u{%x}'", c);
        return buf;
    }
    return std::string("'") + static_cast<char>(c) + "'";
}

void push_utf8(std::string& out, char32_t c) {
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

// The length of the valid UTF-8 character at `s[pos]`, or 0.
std::size_t utf8_len(const std::string& s, std::size_t pos) {
    auto b = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    unsigned b0 = b(pos);
    std::size_t len = b0 < 0x80 ? 1 : b0 >= 0xC2 && b0 <= 0xDF ? 2 : b0 >= 0xE0 && b0 <= 0xEF ? 3 : b0 >= 0xF0 && b0 <= 0xF4 ? 4 : 0;
    if (len == 0 || pos + len > s.size()) {
        return 0;
    }
    for (std::size_t i = 1; i < len; ++i) {
        if ((b(pos + i) & 0xC0) != 0x80) {
            return 0;
        }
    }
    if (len == 3) {
        unsigned b1 = b(pos + 1);
        if ((b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 >= 0xA0)) {
            return 0;
        }
    } else if (len == 4) {
        unsigned b1 = b(pos + 1);
        if ((b0 == 0xF0 && b1 < 0x90) || (b0 == 0xF4 && b1 >= 0x90)) {
            return 0;
        }
    }
    return len;
}

struct Parser {
    std::string src;
    std::size_t pos = 0;

    explicit Parser(std::string text) : src(std::move(text)) {
        if (src.starts_with("\xEF\xBB\xBF")) {
            src.erase(0, 3);
        }
    }

    [[noreturn]] static void fail(std::string m) { throw Failure{std::move(m)}; }

    void skip_ws() {
        while (pos < src.size() && (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\r' || src[pos] == '\n')) {
            ++pos;
        }
    }

    std::optional<char> peek() {
        skip_ws();
        if (pos < src.size()) {
            return src[pos];
        }
        return std::nullopt;
    }

    void expect(char expected) {
        skip_ws();
        if (pos >= src.size()) {
            fail("expected " + quoted_char(static_cast<unsigned char>(expected)) + " at EOF");
        }
        if (src[pos] != expected) {
            fail("expected " + quoted_char(static_cast<unsigned char>(expected)) + " at byte " + std::to_string(pos) +
                 ", got " + quoted_char(static_cast<unsigned char>(src[pos])));
        }
        ++pos;
    }

    unsigned parse_hex4() {
        unsigned v = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos >= src.size()) {
                fail("unexpected EOF in \\u escape");
            }
            char b = src[pos++];
            unsigned d;
            if (b >= '0' && b <= '9') {
                d = static_cast<unsigned>(b - '0');
            } else if (b >= 'a' && b <= 'f') {
                d = static_cast<unsigned>(b - 'a' + 10);
            } else if (b >= 'A' && b <= 'F') {
                d = static_cast<unsigned>(b - 'A' + 10);
            } else {
                fail("invalid hex digit " + quoted_char(static_cast<unsigned char>(b)) + " in \\u escape");
            }
            v = (v << 4) | d;
        }
        return v;
    }

    std::string parse_string() {
        expect('"');
        std::string out;
        while (pos < src.size()) {
            unsigned char b = static_cast<unsigned char>(src[pos]);
            if (b == '"') {
                ++pos;
                return out;
            }
            if (b == '\\') {
                ++pos;
                if (pos >= src.size()) {
                    fail("unexpected EOF after \\");
                }
                char esc = src[pos++];
                switch (esc) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    unsigned code = parse_hex4();
                    if (code >= 0xD800 && code <= 0xDBFF) {
                        if (src.compare(pos, 2, "\\u") != 0 || pos + 2 > src.size()) {
                            fail("unpaired high surrogate in \\u escape");
                        }
                        pos += 2;
                        unsigned low = parse_hex4();
                        if (low < 0xDC00 || low > 0xDFFF) {
                            fail("invalid low surrogate in \\u escape");
                        }
                        push_utf8(out, 0x10000 + (((code - 0xD800) << 10) | (low - 0xDC00)));
                    } else {
                        if (code >= 0xDC00 && code <= 0xDFFF) {
                            fail("invalid Unicode scalar value");
                        }
                        push_utf8(out, code);
                    }
                    break;
                }
                default: {
                    std::string m = "unsupported escape \\";
                    m += esc;
                    fail(m);
                }
                }
                continue;
            }
            if (b < 0x20) {
                char buf[64];
                std::snprintf(buf, sizeof buf, "unescaped control byte 0x%02X in string", b);
                fail(buf);
            }
            std::size_t len = utf8_len(src, pos);
            if (len == 0) {
                fail("invalid UTF-8: invalid utf-8 sequence");
            }
            out.append(src, pos, len);
            pos += len;
        }
        fail("unterminated string");
    }

    static std::string debug_opt(std::optional<char> c) {
        if (!c) {
            return "None";
        }
        // Rust's `{:?}` of Option<u8>: the byte's number.
        return "Some(" + std::to_string(static_cast<unsigned char>(*c)) + ")";
    }

    std::vector<std::string> parse_string_array() {
        expect('[');
        std::vector<std::string> items;
        if (peek() == ']') {
            ++pos;
            return items;
        }
        for (;;) {
            items.push_back(parse_string());
            auto c = peek();
            if (c == ',') {
                ++pos;
            } else if (c == ']') {
                ++pos;
                return items;
            } else {
                fail("expected ',' or ']' in array, got " + debug_opt(c));
            }
        }
    }

    std::map<std::string, std::string> parse_messages() {
        expect('{');
        std::map<std::string, std::string> map;
        if (peek() == '}') {
            ++pos;
            return map;
        }
        for (;;) {
            std::string key = parse_string();
            expect(':');
            std::string val = parse_string();
            if (!map.emplace(key, std::move(val)).second) {
                fail("duplicate message key \"" + key + "\"");
            }
            auto c = peek();
            if (c == ',') {
                ++pos;
            } else if (c == '}') {
                ++pos;
                return map;
            } else {
                fail("expected ',' or '}' in messages, got " + debug_opt(c));
            }
        }
    }

    Locale parse_locale() {
        expect('{');
        std::optional<std::string> tag, name;
        std::vector<std::string> aliases;
        std::optional<std::map<std::string, std::string>> messages;
        if (peek() != '}') {
            for (;;) {
                std::string field = parse_string();
                expect(':');
                if (field == "tag") {
                    tag = parse_string();
                } else if (field == "name") {
                    name = parse_string();
                } else if (field == "aliases") {
                    aliases = parse_string_array();
                } else if (field == "messages") {
                    messages = parse_messages();
                } else {
                    fail("unknown top-level field \"" + field + "\"");
                }
                auto c = peek();
                if (c == ',') {
                    ++pos;
                } else if (c == '}') {
                    ++pos;
                    break;
                } else {
                    fail("expected ',' or '}' at top level, got " + debug_opt(c));
                }
            }
        } else {
            ++pos;
        }
        if (peek()) {
            fail("trailing content at byte " + std::to_string(pos));
        }
        if (!tag) {
            fail("missing \"tag\"");
        }
        if (!name) {
            fail("missing \"name\"");
        }
        if (!messages) {
            fail("missing \"messages\"");
        }
        return Locale{*tag, *name, std::move(aliases), std::move(*messages)};
    }
};

bool is_space(unsigned char c) {
    return c == ' ' || (c >= 0x09 && c <= 0x0D);
}

bool blank(const std::string& s) {
    // Only ASCII spaces are checked; a tag or name of other spaces alone is
    // not a case the catalogs meet.
    return std::all_of(s.begin(), s.end(), [](char c) { return is_space(static_cast<unsigned char>(c)); });
}

bool eq_ignore_ascii_case(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        auto l = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
        if (l(a[i]) != l(b[i])) {
            return false;
        }
    }
    return true;
}

bool valid_key(const std::string& key) {
    if (key.find('.') == std::string::npos) {
        return false;
    }
    std::size_t start = 0;
    for (;;) {
        std::size_t dot = key.find('.', start);
        std::string part = key.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty()) {
            return false;
        }
        for (char c : part) {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
                return false;
            }
        }
        if (dot == std::string::npos) {
            return true;
        }
        start = dot + 1;
    }
}

// A C++ string literal of `s`, every byte outside printable ASCII escaped.
std::string literal(const std::string& s) {
    std::string out = "std::string_view{\"";
    bool after_octal = false;
    for (char ch : s) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (after_octal && c >= '0' && c <= '9') {
            // A digit right after an octal escape: start a new literal.
            out += "\" \"";
        }
        after_octal = false;
        if (c == '"' || c == '\\') {
            out += '\\';
            out += ch;
        } else if (c >= 0x20 && c < 0x7F && c != '?') {
            out += ch;
        } else {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\%03o", c);
            out += buf;
            after_octal = true;
        }
    }
    return out + "\", " + std::to_string(s.size()) + "}";
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: locales-gen LOCALES_DIR OUT_FILE\n");
        return 2;
    }
    fs::path dir = argv[1];
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(dir)) {
        std::string name = entry.path().filename().string();
        std::size_t dot = name.rfind('.');
        if (dot != std::string::npos && dot != 0 && name.substr(dot + 1) == "json") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        return a.filename().u8string() < b.filename().u8string();
    });
    std::vector<Locale> locales;
    for (const auto& p : files) {
        try {
            locales.push_back(Parser(read_file(p)).parse_locale());
        } catch (const Failure& f) {
            std::fprintf(stderr, "%s: %s\n", p.string().c_str(), f.message.c_str());
            return 1;
        }
    }
    auto en = std::find_if(locales.begin(), locales.end(), [](const Locale& l) { return l.tag == "en"; });
    if (en == locales.end()) {
        std::fprintf(stderr, "missing English catalog\n");
        return 1;
    }
    std::size_t english = static_cast<std::size_t>(en - locales.begin());

    std::string out = "// Generated by cpp/tools/locales-gen.cpp from locales/*.json. Do not edit.\n";
    out += "inline constexpr std::size_t ENGLISH = " + std::to_string(english) + ";\n\n";
    for (std::size_t i = 0; i < locales.size(); ++i) {
        const Locale& l = locales[i];
        std::string file = files[i].string();
        if (blank(l.tag) || blank(l.name)) {
            std::fprintf(stderr, "%s: missing language tag or name\n", file.c_str());
            return 1;
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (eq_ignore_ascii_case(locales[j].tag, l.tag)) {
                std::fprintf(stderr, "%s: duplicate language tag \"%s\"\n", file.c_str(), l.tag.c_str());
                return 1;
            }
        }
        if (!l.aliases.empty()) {
            out += "inline constexpr std::string_view ALIASES_" + std::to_string(i) + "[] = {\n";
            for (const auto& a : l.aliases) {
                out += "    " + literal(a) + ",\n";
            }
            out += "};\n";
        }
        if (!l.messages.empty()) {
            out += "inline constexpr Message MESSAGES_" + std::to_string(i) + "[] = {\n";
        }
        for (const auto& [key, text] : l.messages) {
            if (!valid_key(key)) {
                std::fprintf(stderr, "%s: invalid message key \"%s\"\n", file.c_str(), key.c_str());
                return 1;
            }
            if (!locales[english].messages.contains(key)) {
                std::fprintf(stderr, "%s: message key \"%s\" has no English text\n", file.c_str(), key.c_str());
                return 1;
            }
            out += "    {" + literal(key) + ", " + literal(text) + "},\n";
        }
        if (!l.messages.empty()) {
            out += "};\n\n";
        }
    }
    out += "inline constexpr Catalog CATALOGS[] = {\n";
    for (std::size_t i = 0; i < locales.size(); ++i) {
        std::string n = std::to_string(i);
        out += "    {" + literal(locales[i].tag) + ", " + literal(locales[i].name) + ", " +
               (locales[i].aliases.empty() ? std::string("{}") : "ALIASES_" + n) + ", " +
               (locales[i].messages.empty() ? std::string("{}") : "MESSAGES_" + n) + "},\n";
    }
    out += "};\n";

    std::ofstream f(argv[2], std::ios::binary);
    f << out;
    return f ? 0 : 1;
}
