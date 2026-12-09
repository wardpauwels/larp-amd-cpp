// app-dump: prints what apps/larp does by itself (not what the crates under it
// do), in the same format as apps/larp/examples/app-dump.rs, so the C++ port can
// be diffed against the Rust program.
//
//   app-dump inspect FILE...|@LIST    `larp inspect` (with --imports --exports) of each file
//   app-dump lib FILE...|@LIST        `larp lib-exports`, with and without --list
//   app-dump names OWN EXTRA...       the executable names nv-profile goes by (OWN `-`: none)
//   app-dump limit TEXT...            the LARP_VIEW_LIMIT reading of each text
//   app-dump ui-pool W H ...          the UI pool size for each resolution
//   app-dump zip-logs                 `larp zip-logs`: run it from a copy of this program in <root>\bin
//   app-dump mods                     the MFG Unlocker and mod loaders, as `larp run --execute` calls them
//   app-dump ultrawide-stock FILE     writes the stock bytes of every site (offset, hex), one per line
//   app-dump ultrawide W H S STOCK    applies the patches to an image made of STOCK (S: series_s 0/1), prints the sites
//   app-dump selftest                 the unit tests of the Rust modules (C++ only; cargo test has the Rust ones)
//   app-dump smbios SEED COUNT        advisor's SMBIOS reading of COUNT generated tables
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "app.hpp"
#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "ultrawide.hpp"
#include "ziplogs.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace app = larp::app;
namespace rust = larp::core::rust;

namespace {

std::vector<std::wstring> expand(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files;
    for (const auto& a : args) {
        if (!a.empty() && a[0] == L'@') {
            std::ifstream list(std::filesystem::path(a.substr(1)));
            for (std::string line; std::getline(list, line);) {
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (!line.empty()) {
                    files.push_back(rust::to_utf16(line));
                }
            }
        } else {
            files.push_back(a);
        }
    }
    return files;
}

void report(const app::Result& r) {
    if (!r) {
        app::println("error: {}", r.error().full());
    }
}

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 0x2545F4914F6CDD1Dull;
    }
};

std::string opt_pair(std::optional<std::pair<std::uint16_t, std::uint16_t>> v) {
    return v ? std::format("Some(({}, {}))", v->first, v->second) : "None";
}

// A Type 17 table as advisor's tests build it.
std::vector<std::uint8_t> type17(std::uint16_t mem_size, std::uint16_t rated, std::uint16_t configured,
                                 std::string_view strings) {
    std::vector<std::uint8_t> t(0x28, 0);
    t[0] = 17;
    t[1] = static_cast<std::uint8_t>(t.size());
    t[0x0C] = static_cast<std::uint8_t>(mem_size);
    t[0x0D] = static_cast<std::uint8_t>(mem_size >> 8);
    t[0x15] = static_cast<std::uint8_t>(rated);
    t[0x16] = static_cast<std::uint8_t>(rated >> 8);
    t[0x20] = static_cast<std::uint8_t>(configured);
    t[0x21] = static_cast<std::uint8_t>(configured >> 8);
    if (strings.empty()) {
        t.push_back(0);
        t.push_back(0);
    } else {
        t.insert(t.end(), strings.begin(), strings.end());
        t.push_back(0);
    }
    return t;
}

int failures = 0;

void check(bool ok, const char* what) {
    app::println("{} {}", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        ++failures;
    }
}

void selftest() {
    using Pair = std::optional<std::pair<std::uint16_t, std::uint16_t>>;
    auto parse = [](const std::vector<std::uint8_t>& v) {
        return app::advisor::parse_smbios_ram_below_rated(v.data(), v.size());
    };
    // advisor.rs tests
    {
        std::vector<std::uint8_t> table = {0, 8, 0, 0, 0, 0, 0, 0};
        for (char c : std::string_view("BIOS\0\0", 6)) {
            table.push_back(static_cast<std::uint8_t>(c));
        }
        auto add = [&](const std::vector<std::uint8_t>& t) { table.insert(table.end(), t.begin(), t.end()); };
        add(type17(16384, 3200, 3200, std::string_view("DIMM_A1\0", 8)));
        check(parse(table) == Pair(), "advisor: no warning at rated speed");
        add(type17(16384, 3600, 2666, std::string_view("DIMM_A2\0", 8)));
        add(type17(16384, 3200, 2133, std::string_view("DIMM_B2\0", 8)));
        check(parse(table) == Pair(std::make_pair<std::uint16_t, std::uint16_t>(2133, 3200)),
              "advisor: slowest populated DIMM");
    }
    {
        std::vector<std::uint8_t> table;
        for (auto t : {type17(0, 3200, 2133, {}), type17(0xFFFF, 3200, 2133, {})}) {
            table.insert(table.end(), t.begin(), t.end());
        }
        check(parse(table) == Pair(), "advisor: empty and unknown slots");
    }
    for (std::uint16_t configured : {static_cast<std::uint16_t>(0xFFFF - 100), std::uint16_t{0xFFFF}}) {
        check(parse(type17(16384, 3200, configured, {})) == Pair(), "advisor: no overflow");
    }
    check(parse({}) == Pair(), "advisor: empty table");
    check(parse({17, 2, 0, 0}) == Pair(), "advisor: short length");
    check(parse({17, 0x28, 0, 0, 0, 0}) == Pair(), "advisor: truncated");
    {
        auto unterminated = type17(16384, 3200, 2133, {});
        unterminated.pop_back();
        check(parse(unterminated) == Pair(std::make_pair<std::uint16_t, std::uint16_t>(2133, 3200)),
              "advisor: unterminated string section");
    }
    // main.rs tests
    using V = std::optional<std::uint32_t>;
    check(app::view_limit_from_env(" 1024 ") == V(1024), "view limit: spaces");
    check(app::view_limit_from_env("1024 ") == V(1024), "view limit: trailing space");
    check(app::view_limit_from_env("\t1024\n") == V(1024), "view limit: tab and newline");
    bool none = true;
    for (auto v : {std::optional<std::string_view>(), std::optional<std::string_view>(""),
                   std::optional<std::string_view>("   "), std::optional<std::string_view>("abc"),
                   std::optional<std::string_view>("4294967296")}) {
        none = none && !app::view_limit_from_env(v);
    }
    check(none, "view limit: missing or invalid");
    // ziplogs.rs tests
    using Bytes = std::vector<std::uint8_t>;
    auto text = [](const Bytes& b) { return app::decode_text(b); };
    {
        std::wstring w = L"\u00e9 ok";
        Bytes be = {0xFE, 0xFF};
        for (wchar_t c : w) {
            be.push_back(static_cast<std::uint8_t>(c >> 8));
            be.push_back(static_cast<std::uint8_t>(c));
        }
        check(text(be) == "\xC3\xA9 ok", "ziplogs: UTF-16 BE");
    }
    check(text({0xFF, 0xFE, 'o', 0, 'k', 0, '!'}) == "ok\xEF\xBF\xBD", "ziplogs: odd byte");
    check(text({0xFF, 0xFE, 0x00, 0xD8, 'a', 0}) == "\xEF\xBF\xBD"
                                                    "a",
          "ziplogs: lone surrogate");
    check(text({0xEF, 0xBB, 0xBF, 'k', 'e', 'y', ' ', '=', ' ', '1'}) == "key = 1", "ziplogs: UTF-8 with mark");
    check(text({'p', 'l', 'a', 'i', 'n', ' ', 0xC3, 0xA9}) == "plain \xC3\xA9", "ziplogs: plain UTF-8");
    check(text({'c', 'a', 'f', 0xE9, ' ', 'c', 'r', 'a', 's', 'h', ' ', 'a', 't', ' ', '+', '0', 'x', '1', '9', 'f',
                '4', 'f', '5', '8'}) == "caf\xEF\xBF\xBD crash at +0x19f4f58",
          "ziplogs: code page byte");
    {
        // a play.log as UTF-16 LE is included and redacted
        auto user = rust::env_var("USERNAME");
        if (user && user->size() >= 2) {
            std::string content = "INFO mods: C:\\Users\\" + *user + "\\Larp\\bin\\larp.exe\r\nERROR device removed\r\n";
            Bytes bytes = {0xFF, 0xFE};
            for (wchar_t c : rust::to_utf16(content)) {
                bytes.push_back(static_cast<std::uint8_t>(c));
                bytes.push_back(static_cast<std::uint8_t>(c >> 8));
            }
            auto dir = std::filesystem::temp_directory_path() / std::format("larp-ziplogs-{}", GetCurrentProcessId());
            std::filesystem::create_directories(dir);
            auto p = dir / "play.log";
            {
                std::ofstream f(p, std::ios::binary);
                f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            }
            std::vector<std::pair<std::string, Bytes>> entries;
            app::add_text_file(entries, "logs/play.log", p);
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
            bool ok = entries.size() == 1 &&
                      std::string(entries[0].second.begin(), entries[0].second.end()) ==
                          "INFO mods: C:\\Users\\<user>\\Larp\\bin\\larp.exe\r\nERROR device removed\r\n";
            check(ok, "ziplogs: UTF-16 play.log included and redacted");
        } else {
            check(false, "ziplogs: needs USERNAME");
        }
    }
    app::println("{}", failures == 0 ? "ALL PASS" : "FAILED");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    std::vector<std::wstring> args(argv + 1, argv + argc);
    if (args.empty()) {
        return 2;
    }
    std::wstring mode = args[0];
    args.erase(args.begin());
    if (mode == L"inspect") {
        for (const auto& f : expand(args)) {
            app::println("== {}", rust::from_utf16_lossy(f));
            report(app::inspect_run(std::filesystem::path(f), true, true));
        }
    } else if (mode == L"lib") {
        for (const auto& f : expand(args)) {
            app::println("== {}", rust::from_utf16_lossy(f));
            report(app::lib_exports(std::filesystem::path(f), false));
            report(app::lib_exports(std::filesystem::path(f), true));
        }
    } else if (mode == L"names") {
        std::optional<std::string> own;
        std::vector<std::string> extra;
        for (std::size_t i = 0; i < args.size(); ++i) {
            std::string a = rust::from_utf16_lossy(args[i]);
            if (i == 0) {
                if (a != "-") {
                    own = a;
                }
            } else {
                extra.push_back(a);
            }
        }
        for (const auto& n : app::nvprofile::exe_names(own ? std::optional<std::string_view>(*own) : std::nullopt, extra)) {
            app::println("{}", rust::debug_str(n));
        }
    } else if (mode == L"limit") {
        for (const auto& a : args) {
            std::string s = rust::from_utf16_lossy(a);
            auto v = app::view_limit_from_env(s);
            app::println("{} -> {}", rust::debug_str(s), v ? std::format("Some({})", *v) : std::string("None"));
        }
    } else if (mode == L"ui-pool") {
        for (std::size_t i = 0; i + 1 < args.size(); i += 2) {
            auto w = app::view_limit_from_env(rust::from_utf16_lossy(args[i]));
            auto h = app::view_limit_from_env(rust::from_utf16_lossy(args[i + 1]));
            if (!w || !h) {
                return 2;
            }
            app::println("{}x{}: {}", *w, *h, app::ui_pool_bytes_for(*w, *h));
        }
    } else if (mode == L"zip-logs") {
        report(app::ziplogs_run());
    } else if (mode == L"mods") {
        larp::core::logging::init();
        app::mods::load_mfg();
        app::mods::load_mods();
        app::println("mfg_loaded {}", app::mods::mfg_loaded());
    } else if (mode == L"ultrawide-stock" && args.size() == 1) {
        std::string out;
        for (const auto& site : app::ultrawide::stock_sites()) {
            out += std::format("{:x} ", site.at);
            for (auto b : site.bytes) {
                out += std::format("{:02x}", b);
            }
            out += "\n";
        }
        std::ofstream f(std::filesystem::path(args[0]), std::ios::binary);
        f << out;
    } else if (mode == L"ultrawide" && args.size() == 4) {
        larp::core::logging::init();
        auto w = static_cast<std::uint32_t>(std::stoul(args[0]));
        auto h = static_cast<std::uint32_t>(std::stoul(args[1]));
        bool series_s = args[2] == L"1";
        constexpr std::size_t IMAGE = 0x09400000;
        auto* base = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, IMAGE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        std::vector<std::pair<std::size_t, std::size_t>> sites;
        std::ifstream list{std::filesystem::path(args[3])};
        for (std::string line; std::getline(list, line);) {
            std::size_t sp = line.find(' ');
            if (sp == std::string::npos) {
                continue;
            }
            std::size_t at = std::stoull(line.substr(0, sp), nullptr, 16);
            std::string hex = line.substr(sp + 1);
            for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
                base[at + i / 2] = static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16));
            }
            sites.emplace_back(at, hex.size() / 2);
        }
        app::println("is_non_16_9 {}", app::ultrawide::is_non_16_9(w, h));
        app::ultrawide::apply(reinterpret_cast<std::size_t>(base), series_s, w, h);
        for (auto [at, len] : sites) {
            std::string hex;
            for (std::size_t i = 0; i < len; ++i) {
                hex += std::format("{:02x}", base[at + i]);
            }
            app::println("{:x} {}", at, hex);
        }
    } else if (mode == L"selftest") {
        selftest();
        app::flush();
        return failures == 0 ? 0 : 1;
    } else if (mode == L"smbios" && args.size() >= 2) {
        Rng rng{(std::strtoull(rust::from_utf16_lossy(args[0]).c_str(), nullptr, 10) | 1)};
        std::uint64_t count = std::strtoull(rust::from_utf16_lossy(args[1]).c_str(), nullptr, 10);
        for (std::uint64_t n = 0; n < count; ++n) {
            std::vector<std::uint8_t> table;
            std::uint64_t parts = rng.next() % 8;
            for (std::uint64_t k = 0; k < parts; ++k) {
                std::uint64_t r = rng.next();
                if (r % 3 == 0) {
                    // a table of random bytes
                    std::uint64_t len = rng.next() % 40;
                    for (std::uint64_t j = 0; j < len; ++j) {
                        table.push_back(static_cast<std::uint8_t>(rng.next()));
                    }
                } else {
                    static const std::uint16_t sizes[] = {0, 0xFFFF, 4096, 16384};
                    static const std::uint16_t speeds[] = {0, 1600, 2133, 2400, 2666, 3200, 3600, 4800, 6000, 19999, 20000, 0xFF00, 0xFFFF};
                    std::uint16_t size = sizes[rng.next() % 4];
                    std::uint16_t rated = speeds[rng.next() % 13];
                    std::uint16_t configured = speeds[rng.next() % 13];
                    bool named = (rng.next() & 1) != 0;
                    auto t = type17(size, rated, configured, named ? std::string_view("DIMM\0", 5) : std::string_view());
                    if (rng.next() % 7 == 0 && !t.empty()) {
                        t.pop_back();
                    }
                    table.insert(table.end(), t.begin(), t.end());
                }
            }
            app::println("{} {} -> {}", n, table.size(),
                         opt_pair(app::advisor::parse_smbios_ram_below_rated(table.data(), table.size())));
        }
    } else {
        return 2;
    }
    app::flush();
    return 0;
}
