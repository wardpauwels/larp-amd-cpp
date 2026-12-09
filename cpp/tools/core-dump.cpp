// Prints what the C++ larp-core makes of a set of inputs, for a byte-for-byte
// comparison with the Rust crate's examples/core-dump.rs. Same modes:
//   core-dump log | i18n KEYS_FILE | pad | policy PATH... | config SUB...
#include <cstdio>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <io.h>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/config.hpp"
#include "larp/core/i18n.hpp"
#include "larp/core/logging.hpp"
#include "larp/core/pad.hpp"
#include "larp/core/path.hpp"
#include "larp/core/policy.hpp"
#include "larp/core/rust.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

using namespace std::string_view_literals;
namespace core = larp::core;
namespace rust = larp::core::rust;

namespace {

std::string debug_opt(std::optional<std::string_view> s) {
    return s ? "Some(" + rust::debug_str(*s) + ")" : "None";
}

template <class T>
std::string debug_opt_num(std::optional<T> v) {
    return v ? "Some(" + std::to_string(*v) + ")" : "None";
}

void events(std::string_view t) {
    using namespace core::logging;
    trace(t, "probe: trace from {}", t);
    debug(t, "probe: debug from {}", t);
    info(t, "probe: info from {}", t);
    warn(t, "probe: warn from {}", t);
    error(t, "probe: error from {}", t);
    info(t, {field("hash", 42), field("size", 1.5), field("name", "a \"b\""), display("shown", "plain")},
         "probe: fields");
    warn(t, {field("count", 3u)}, "");
    error(t, {field("only", std::uint8_t{7})});
    info(t,
         {field("flag", true), field("neg", std::int64_t{-7}), field("big", 1e16), field("tiny", 1.5e-7),
          field("whole", 2.0), field("nan", std::numeric_limits<double>::quiet_NaN()),
          field("inf", -std::numeric_limits<double>::infinity()), field("zero", -0.0), field("f", 0.1f)},
         "probe: values {} {} {} {} {} {}", rust::display_f64(0.1), rust::display_f64(1e21), rust::display_f64(1e-7),
         rust::display_f64(100.0), rust::display_f64(-0.0), rust::display_f32(2.5f));
    warn(t,
         {field("text", "tab\t nl\n nul\0 quote' bs\\ esc\x1b nbsp  accent é cjk 设置 emoji 😀 private "sv)},
         "probe: esc\x1b[31m bell\x07 bs\x08 ff\x0c del\x7f c1\u0085 tab\t cjk 设置");
}

void log_mode() {
    core::logging::init();
    for (auto t : {"larp", "larp_loader", "larp_loader::pe", "larp_gpu::frame", "larpx", "title", "other::deep::module"}) {
        events(t);
    }
}

void set_env(std::string_view key, std::optional<std::string_view> value) {
    std::wstring k = rust::to_utf16(key);
    if (value) {
        SetEnvironmentVariableW(k.c_str(), rust::to_utf16(*value).c_str());
    } else {
        SetEnvironmentVariableW(k.c_str(), nullptr);
    }
}

void i18n_mode(const std::string& keys_file, std::string& out) {
    namespace i18n = core::i18n;
    std::vector<std::string> keys;
    {
        std::ifstream in(rust::to_utf16(keys_file), std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (!line.empty()) {
                keys.push_back(line);
            }
        }
    }
    for (auto [tag, name] : i18n::languages()) {
        out += std::format("language {} {}\n", tag, name);
    }
    const char* tags[] = {
        "en", "en-GB", "en_US.UTF-8", "de-AT", "fr-CA", "pl-PL", "tr-TR", "ZH_cn.UTF-8@Hans", "zh-Hant-TW",
        "zh-HK", "  zh-CN  ", "", "xx-YY", "zh", "ZH-hans-sg", "de_DE@euro", "-", "de-", "-de", "fr.", "@",
        "　de ", "PL", "tr-", "zh-Hant", "zh-TW-x", "en--GB", "e", "auto", "system",
    };
    for (std::string_view tag : tags) {
        out += std::format("tag {} -> {} {}\n", rust::debug_str(tag), debug_opt(i18n::language_tag(tag)),
                           debug_opt(i18n::language_name(tag)));
    }
    using O = std::optional<std::string_view>;
    const O explicit_tags[] = {std::nullopt, "", "  ", "de", "auto", "SYSTEM", "xx", "zh_TW"};
    const O envs[] = {std::nullopt, "", "fr", "auto", "yy", " pl "};
    for (const O& e : envs) {
        set_env(i18n::LANGUAGE, e);
        for (const O& x : explicit_tags) {
            i18n::initialize(x);
            out += std::format("initialize {} env {} -> {}\n", debug_opt(x), debug_opt(e), i18n::language());
        }
    }
    for (const O& t : {O{}, O{""}, O{" "}, O{"de"}, O{"auto"}, O{"system"}, O{"xx"}, O{"zh-HK"}}) {
        i18n::set_language(t);
        out += std::format("set {} -> {}\n", debug_opt(t), i18n::language());
    }
    const std::vector<std::string> args = {"A", "2", "three"};
    for (auto [tag, name] : i18n::languages()) {
        i18n::set_language(tag);
        for (const auto& key : keys) {
            std::string_view text = i18n::text(key);
            out += std::format("{} {} {} w{} f{} l{}\n", tag, key, rust::debug_str(text), i18n::display_width(text),
                               rust::debug_str(i18n::format(key, args)), i18n::lookup(key) ? "true" : "false");
        }
    }
    i18n::set_language(std::nullopt);
    const char* templates[] = {
        "{1} of {0} ({0} again)",
        "missing {2}, named {name}, trailing {",
        "{+1}",
        "{01}",
        "{-1}",
        "{ 1}",
        "{18446744073709551615}",
        "{18446744073709551616}",
        "{}",
        "}{0}{",
        "{{0}}",
        "{0",
        "a{b{1}c}d",
        "{2}{2}{1}{0}",
        "",
        "日本{0}語",
    };
    for (std::string_view t : templates) {
        out += std::format("template {} -> {} {}\n", rust::debug_str(t), rust::debug_str(i18n::format(t, args)),
                           rust::debug_str(i18n::text(t)));
    }
    std::string widths;
    for (std::uint32_t cp : {0u,      0x41u,   0x7fu,   0xe9u,    0x10ffu,  0x1100u,  0x115fu,  0x1160u,  0x2e7fu,
                             0x2e80u, 0x303eu, 0x303fu, 0x3040u,  0xa4cfu,  0xa4d0u,  0xabffu,  0xac00u,  0xd7a3u,
                             0xd7a4u, 0xf8ffu, 0xf900u, 0xfaffu,  0xfb00u,  0xfe0fu,  0xfe10u,  0xfe6fu,  0xfe70u,
                             0xfeffu, 0xff00u, 0xff60u, 0xff61u,  0xffdfu,  0xffe0u,  0xffe6u,  0xffe7u,  0x1f600u,
                             0x1ffffu, 0x20000u, 0x2fffdu, 0x2fffeu, 0x30000u, 0x10ffffu}) {
        widths += std::format(" {:x}:{}", cp, i18n::char_width(cp));
    }
    out += "widths" + widths + "\n";
    for (std::string_view s : {"Settings"sv, "Français / Türkçe / Łódź"sv, "设置 Settings"sv, "繁體中文"sv, "ｈｅｌｌｏ"sv,
                               ""sv, "😀"sv}) {
        out += std::format("width {} {}\n", rust::debug_str(s), i18n::display_width(s));
    }
}

void pad_mode(std::string& out) {
    namespace pad = core::pad;
    for (pad::PadControl c : pad::ALL) {
        std::uint8_t key = pad::fallback_key(c);
        out += std::format("control {} {:#04x} {}\n", pad::name(c), key, debug_opt_num(pad::letter_position(key)));
    }
    for (auto [scan, letter] : pad::LETTER_POSITIONS) {
        out += std::format("place {:#04x} {}\n", scan, static_cast<char>(letter));
    }
    std::string line = "positions";
    for (unsigned vk = 0; vk <= 255; ++vk) {
        if (auto scan = pad::letter_position(static_cast<std::uint8_t>(vk))) {
            line += std::format(" {}:{}", vk, *scan);
        }
    }
    out += line + "\n";
    auto azerty = [](std::uint32_t scan) -> std::uint32_t {
        switch (scan) {
        case 0x10: return 'A';
        case 0x11: return 'Z';
        case 0x1E: return 'Q';
        case 0x2C: return 'W';
        case 0x32: return 0xBC;
        case 0x12: return 'E';
        case 0x1F: return 'S';
        case 0x20: return 'D';
        default: return 0;
        }
    };
    auto shifted = [](std::uint32_t scan) { return scan + 0x30; };
    auto wide = [](std::uint32_t scan) { return 0x100 + scan; };
    auto none = [](std::uint32_t) { return 0u; };
    for (unsigned v = 0; v <= 255; ++v) {
        auto vk = static_cast<std::uint8_t>(v);
        unsigned a = pad::letter_in_layout(vk, azerty);
        unsigned s = pad::letter_in_layout(vk, shifted);
        unsigned w = pad::letter_in_layout(vk, wide);
        unsigned z = pad::letter_in_layout(vk, none);
        if (a != v || s != v || w != v || z != v) {
            out += std::format("layout {} {} {} {} {}\n", v, a, s, w, z);
        }
    }
    out += std::format("keys {} {} {} {} {} {} {} {}\n", pad::KEY_BACK, pad::KEY_TAB, pad::KEY_RETURN, pad::KEY_ESCAPE,
                       pad::KEY_LEFT, pad::KEY_UP, pad::KEY_RIGHT, pad::KEY_DOWN);
}

void policy_mode(const std::vector<std::string>& paths, std::string& out) {
    out += std::format("marker {}\n", core::policy::ROOT_MARKER);
    for (const auto& p : paths) {
        auto r = core::ensure_outside_repo(std::filesystem::path(rust::to_utf16(p)));
        out += p + " -> " + (r ? std::string("ok") : r.error().message()) + "\n";
    }
}

void config_mode(const std::vector<std::string>& subs, std::string& out) {
    namespace path = core::path;
    auto config = core::Config::load();
    if (!config) {
        out += "load -> " + config.error().full() + "\n";
        return;
    }
    out += "load -> game " + (config->game_dir ? path::display(*config->game_dir) : std::string("-")) + " cache " +
           path::display(config->cache_dir) + " data " + path::display(config->data_dir) + "\n";
    for (const auto& sub : subs) {
        auto c = config->cache_subdir(sub);
        out += "cache " + sub + " -> " + (c ? path::display(*c) : c.error().full()) + "\n";
        auto d = config->data_subdir(sub);
        out += "data " + sub + " -> " + (d ? path::display(*d) : d.error().full()) + "\n";
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.push_back(rust::from_utf16_lossy(argv[i]));
    }
    std::string out;
    std::string mode = args.empty() ? "" : args[0];
    std::vector<std::string> rest(args.size() > 1 ? args.begin() + 1 : args.end(), args.end());
    if (mode == "log") {
        log_mode();
    } else if (mode == "i18n") {
        i18n_mode(rest.empty() ? "" : rest[0], out);
    } else if (mode == "pad") {
        pad_mode(out);
    } else if (mode == "policy") {
        policy_mode(rest, out);
    } else if (mode == "config") {
        config_mode(rest, out);
    } else {
        std::fprintf(stderr, "usage: core-dump log | i18n KEYS_FILE | pad | policy PATH... | config SUB...\n");
        return 2;
    }
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
