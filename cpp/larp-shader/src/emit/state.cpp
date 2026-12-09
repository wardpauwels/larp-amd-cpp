// What the translation is made for and with (see state.hpp).
#include "emit/state.hpp"
#include "emit/slots.hpp"
#include "emit/bitcode.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <optional>
#include <cctype>
#include <charconv>
#include <string>

#include "emit/by_hash.hpp"
#include "larp/core/rust.hpp"

namespace larp::shader::emit {

namespace {

std::atomic<std::uint32_t> HOST_MAX_WAVE{0};
std::atomic<bool> HOST_IS_AMD{false};
std::atomic<bool> HOST_RDNA2{false};

thread_local std::array<bool, static_cast<std::size_t>(Mode::Count)> MODES{};

// `std::env::var(name).ok().as_deref().map(str::trim)` as "0", "1" or other.
std::optional<std::string> trimmed_env(std::string_view name) {
    auto v = core::rust::env_var(name);
    if (!v) return std::nullopt;
    return std::string(core::rust::trim(*v));
}

bool switch_or(std::string_view name, bool otherwise) {
    auto v = trimmed_env(name);
    if (v == "1") return true;
    if (v == "0") return false;
    return otherwise;
}

} // namespace

void set_host_max_wave(std::uint32_t lanes) { HOST_MAX_WAVE.store(lanes, std::memory_order_relaxed); }

std::uint32_t host_max_wave() { return HOST_MAX_WAVE.load(std::memory_order_relaxed); }

bool host_uses_wave32() {
    // (lane pairs: lowered for waves of 64, which the pairing then makes of the host's)
    if (mode_on(Mode::LanePairs)) return false;
    return mode_on(Mode::ForcedWave32) || host_max_wave() == 32;
}

bool host_runs_wave64() { return host_max_wave() == 64; }

void set_host_amd(bool on) { HOST_IS_AMD.store(on, std::memory_order_relaxed); }

bool host_is_amd() { return HOST_IS_AMD.load(std::memory_order_relaxed); }

void set_host_rdna2(bool on) { HOST_RDNA2.store(on, std::memory_order_relaxed); }

bool bvh_fences_enabled() { return switch_or("LARP_BVH_FENCES", host_is_amd()); }

bool heap_first_lane() { return switch_or("LARP_HEAP_FIRST_LANE", host_is_amd()); }

bool defer_pixel_discards() { return trimmed_env("LARP_DEFER_DISCARDS") == "1"; }

std::vector<std::uint64_t> heap_nonuniform_programs() {
    static const std::vector<std::uint64_t> RDNA2 = {0x3e28ebd6128bd351};
    std::vector<std::uint64_t> host;
    if (host_is_amd() && HOST_RDNA2.load(std::memory_order_relaxed)) host = RDNA2;
    // (`unwrap_or_default`: unset or not Unicode reads as empty)
    std::string value = core::rust::env_var("LARP_HEAP_NONUNIFORM").value_or("");
    return parse_heap_nonuniform(value, std::move(host), RDNA2);
}

std::vector<std::uint64_t> parse_heap_nonuniform(std::string_view raw, std::vector<std::uint64_t> host,
                                                 const std::vector<std::uint64_t>& forced) {
    std::string value(core::rust::trim(raw));
    for (char& c : value) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (value.empty() || value == "default") return host;
    if (value == "off" || value == "0" || value == "none" || value == "false" || value == "no") return {};
    if (value == "on" || value == "1" || value == "true" || value == "yes") return forced;
    std::vector<std::uint64_t> programs;
    bool understood = false;
    std::string_view list = value;
    while (true) {
        std::size_t comma = list.find(',');
        std::string_view token = core::rust::trim(list.substr(0, comma));
        if (token == "default") {
            programs.insert(programs.end(), host.begin(), host.end());
            understood = true;
        } else {
            std::string_view digits = token.starts_with("0x") ? token.substr(2) : token;
            std::uint64_t h = 0;
            // (`from_str_radix` takes a leading '+'; 16 digits with one cannot be a u64 digit string)
            if (digits.size() == 16) {
                std::string_view d = digits.front() == '+' ? digits.substr(1) : digits;
                auto [end, ec] = std::from_chars(d.data(), d.data() + d.size(), h, 16);
                if (ec == std::errc{} && end == d.data() + d.size() && !d.empty()) {
                    programs.push_back(h);
                    understood = true;
                }
            }
        }
        if (comma == std::string_view::npos) break;
        list = list.substr(comma + 1);
    }
    return understood ? programs : host;
}

bool heap_nonuniform_here() {
    std::uint64_t hash = by_hash::current_hash();
    if (hash == 0) return false;
    auto list = heap_nonuniform_programs();
    return std::find(list.begin(), list.end(), hash) != list.end();
}


namespace {
std::atomic<std::uint32_t> VIEW_LIMIT{0};
std::atomic<std::uint32_t> TITLE_LIMIT{0};

std::optional<std::uint64_t> parse_hex(std::string_view s) {
    if (s.empty()) return std::nullopt;
    std::uint64_t v = 0;
    for (char c : s) {
        int d = 0;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            d = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            d = c - 'A' + 10;
        } else {
            return std::nullopt;
        }
        if (v >> 60 != 0) return std::nullopt;
        v = v << 4 | static_cast<std::uint64_t>(d);
    }
    return v;
}
}  // namespace

void set_view_heap_limit(std::uint32_t null_slot) { VIEW_LIMIT.store(null_slot, std::memory_order_relaxed); }
std::uint32_t view_heap_limit() { return VIEW_LIMIT.load(std::memory_order_relaxed); }
void set_view_title_limit(std::uint32_t null_slot) { TITLE_LIMIT.store(null_slot, std::memory_order_relaxed); }
std::uint32_t view_title_limit() { return TITLE_LIMIT.load(std::memory_order_relaxed); }

std::uint32_t parse_shader_opt(const std::string* value) {
    std::optional<std::uint32_t> parsed;
    if (value) {
        std::string_view v = core::rust::trim(*value);
        if (v.starts_with("0x")) {
            auto h = parse_hex(v.substr(2));
            if (h && *h <= UINT32_MAX) parsed = static_cast<std::uint32_t>(*h);
        } else if (auto n = core::rust::parse_usize(v); n && *n <= UINT32_MAX) {
            parsed = static_cast<std::uint32_t>(*n);
        }
    }
    return parsed ? *parsed & bitcode::opt::ALL : bitcode::opt::ALL;
}

std::uint32_t shader_opt() {
    static const std::uint32_t passes = [] {
        auto v = core::rust::env_var("LARP_SHADER_OPT");
        return parse_shader_opt(v ? &*v : nullptr);
    }();
    return passes;
}

bool mesh_counts_exact() {
    static const bool on = [] {
        auto v = core::rust::env_var("LARP_MESH_COUNTS");
        return v && core::rust::eq_ignore_ascii_case(core::rust::trim(*v), "exact");
    }();
    return on;
}

bool mesh_edge_flags() {
    static const bool on = [] {
        auto v = core::rust::env_var_os(L"LARP_MESH_EDGE_FLAGS");
        return v && *v == L"1";
    }();
    return on;
}

std::uint32_t parse_loop_limit(const std::string* value) {
    constexpr std::uint32_t LIMIT = 1u << 20;
    if (!value) return LIMIT;
    std::string_view v = *value;
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
    int base = 10;
    if (v.starts_with("0x")) v.remove_prefix(2), base = 16;
    std::uint32_t n = 0;
    auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), n, base);
    if (v.empty() || ec != std::errc{} || p != v.data() + v.size() || n == 0) return LIMIT;
    return n;
}

std::uint32_t loop_limit() {
#ifdef LARP_DIAGNOSTICS
    static const std::uint32_t limit = [] {
        auto v = core::rust::env_var("LARP_SHADER_LOOP_LIMIT");
        return parse_loop_limit(v ? &*v : nullptr);
    }();
    return limit;
#else
    return 1u << 20;
#endif
}

bool loop_report() {
#ifdef LARP_DIAGNOSTICS
    static const bool on = [] {
        auto v = core::rust::env_var_os(L"LARP_LOOP_REPORT");
        return v && *v != L"0";
    }();
    return on;
#else
    return false;
#endif
}

bool mode_on(Mode m) { return MODES[static_cast<std::size_t>(m)]; }

bool swap_mode(Mode m, bool on) {
    bool before = MODES[static_cast<std::size_t>(m)];
    MODES[static_cast<std::size_t>(m)] = on;
    return before;
}

} // namespace larp::shader::emit
