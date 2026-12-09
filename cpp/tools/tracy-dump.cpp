// Exercises the C++ larp-tracy for a byte-for-byte comparison with the Rust
// crate's examples/tracy-dump.rs. Same modes:
//   tracy-dump parse FILE | run
// Built twice: tracy-dump.exe without LARP_TRACY, tracy-dump-on.exe with it.
#include <bit>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <io.h>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "larp/core/rust.hpp"
#include "larp/tracy/tracy.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace rust = larp::core::rust;
namespace tracy = larp::tracy;
using tracy::CardRow;
using tracy::Zone;

namespace {

// This thread's description, as the system has it.
std::string description() {
    PWSTR text = nullptr;
    if (FAILED(GetThreadDescription(GetCurrentThread(), &text)) || text == nullptr) {
        return "-";
    }
    std::string name = rust::from_utf16_lossy(text);
    LocalFree(text);
    return name;
}

// Sets this thread's description.
void describe(std::string_view name) {
    std::wstring wide = rust::to_utf16(name);
    SetThreadDescription(GetCurrentThread(), wide.c_str());
}

std::string repeat(std::string_view s, std::size_t n) {
    std::string out;
    for (std::size_t i = 0; i < n; ++i) {
        out += s;
    }
    return out;
}

const char* yes(bool b) { return b ? "true" : "false"; }

void parse_mode(const char* file, std::string& out) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    // str::lines: split at \n, a \r before it dropped, no final empty line.
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        if (nl != std::string::npos && !line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::optional<double> v = rust::parse_f64(line);
        if (v) {
            out += std::format("{} -> {} {}\n", rust::debug_str(line), rust::debug_f64(*v),
                               std::bit_cast<std::uint64_t>(*v));
        } else {
            out += std::format("{} -> err\n", rust::debug_str(line));
        }
    }
}

void texts(const Zone& zone) {
    std::string a254 = repeat("a", 254);
    zone.text("probe text {} {}", 42, "abc");
    zone.text("probe {{x}} {} {:>6}|{:<4}|{:^5}|{:08x}|{:+}|{:#x}|{:é>4}", "lit", 7, "ab", "c", 255, 5, 255, 1);
    zone.text("probe {}", repeat("a", 300));
    zone.text("{}", a254 + "é");
    std::string e = "é", b = "b", eb = "éb", cjk = "设b";
    zone.text("{}{}", a254, eb);
    zone.text("{}{}{}", a254, e, b);
    zone.text("{}{}", repeat("a", 253), cjk);
    zone.text("{}xyz{}", repeat("a", 250), b);
    zone.text("{}é{}", a254, b);
    zone.text("");
    zone.text("probe 设置 😀 {}", "");
}

void run_mode(std::string& out) {
    tracy::wait_for_profiler();
    out += std::format("on {} connected {} fine {}\n", yes(tracy::ON), yes(tracy::connected()), yes(tracy::fine()));
    tracy::thread_name("probe main");
    out += std::format("main description {}\n", rust::debug_str(description()));

    {
        Zone zone = LARP_TRACY_ZONE("probe static");
        out += std::format("static on {}\n", yes(zone.on()));
        zone.value(0);
        zone.value(std::numeric_limits<std::uint64_t>::max());
        {
            Zone inner = LARP_TRACY_ZONE_TEXT("probe text", "probe made {} {}", 1, "x");
            out += std::format("text on {}\n", yes(inner.on()));
            texts(inner);
        }
        Zone off = Zone::off();
        out += std::format("off on {}\n", yes(off.on()));
        off.text("probe never");
        off.value(1);
    }
    for (std::string_view pick : {"a", "b", "a"}) {
        const tracy::Location* location =
            pick == "a" ? LARP_TRACY_LOCATION("probe pick a") : LARP_TRACY_LOCATION("probe pick other");
        Zone zone = Zone::at(location);
        out += std::format("pick {} on {}\n", pick, yes(zone.on()));
    }
    {
        Zone fine = LARP_TRACY_ZONE_FINE("probe fine");
        Zone fine_text = LARP_TRACY_ZONE_FINE_TEXT("probe fine text", "probe fine {}", 2);
        Zone fine_at = Zone::fine_at(LARP_TRACY_LOCATION("probe fine at"));
        out += std::format("fine on {} {} {}\n", yes(fine.on()), yes(fine_text.on()), yes(fine_at.on()));
    }
    for (const std::string& name : {std::string("probe named é"), "probe " + repeat("n", 300), std::string()}) {
        Zone zone = Zone::named(name);
        zone.text("probe in named");
        out += std::format("named {} on {}\n", name.size(), yes(zone.on()));
    }
    tracy::frame_mark();
    LARP_TRACY_FRAME_MARK_NAMED("probe frames");
    LARP_TRACY_FRAME_MARK_NAMED("probe frames");
    LARP_TRACY_FRAME_MARK_NAMED("probe other frames");
    tracy::frame_mark();
    LARP_TRACY_PLOT("probe plot int", std::int32_t{5});
    LARP_TRACY_PLOT("probe plot float", 1.5f);
    LARP_TRACY_PLOT("probe plot big", std::numeric_limits<std::uint64_t>::max());
    LARP_TRACY_PLOT("probe plot neg", std::numeric_limits<std::int64_t>::min());
    LARP_TRACY_PLOT("probe plot int", std::int8_t{-7});
    LARP_TRACY_PLOT("probe plot nan", std::numeric_limits<double>::quiet_NaN());
    LARP_TRACY_MESSAGE("probe message {}", 1);
    LARP_TRACY_MESSAGE("probe long {}", repeat("m", 1000));
    LARP_TRACY_MESSAGE("probe 设置");

    std::string a, b, c;
    std::thread([&] {
        tracy::title_thread_name("probe title A");
        tracy::title_thread_name("probe again A");
        Zone zone = LARP_TRACY_ZONE("probe on A");
        a = description();
    }).join();
    std::thread([&] {
        describe("probe given B");
        tracy::title_thread_name("probe title B");
        b = description();
    }).join();
    std::thread([&] {
        tracy::thread_name("probe named C");
        tracy::thread_name("probe renamed C");
        Zone zone = LARP_TRACY_ZONE("probe on C");
        c = description();
    }).join();
    out += std::format("threads {} {} {}\n", rust::debug_str(a), rust::debug_str(b), rust::debug_str(c));

    std::vector<std::optional<CardRow>> rows;
    for (std::int64_t i = 0; i < 257; ++i) {
        rows.push_back(CardRow::make(std::format("probe card {}", i), 1000 * i, 1.0f + static_cast<float>(i) * 0.25f));
    }
    std::size_t made = 0;
    for (const auto& r : rows) {
        made += r.has_value();
    }
    out += std::format("rows {} last {}\n", made, yes(rows[256].has_value()));
    if (rows[0]) {
        CardRow& row = *rows[0];
        row.sync(5000);
        row.begin("probe gpu a", 100);
        row.begin("probe gpu b", 110);
        row.end(120);
        row.end(130);
        row.sync(-1);
    }
    if (rows[1]) {
        CardRow& row = *rows[1];
        row.begin("probe 设置", std::numeric_limits<std::int64_t>::max());
        row.end(std::numeric_limits<std::int64_t>::min());
    }
    out += "done\n";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    // Rust's runtime describes the main thread as "main" before main runs.
    describe("main");
    std::string out;
    std::wstring mode = argc > 1 ? argv[1] : L"";
    if (mode == L"parse" && argc == 3) {
        parse_mode(rust::from_utf16_lossy(argv[2]).c_str(), out);
    } else if (mode == L"run") {
        run_mode(out);
    } else {
        rust::eprint("usage: tracy-dump parse FILE | run\n");
        return 2;
    }
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
