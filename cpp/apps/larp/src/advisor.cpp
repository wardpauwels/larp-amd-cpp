// Startup hardware & driver health advisor for `larp`.
//
// Checks (read-only, sub-millisecond, no admin required):
// 1. Whether an NVIDIA GPU still has the default 512 MiB shader heap
//    (`0x001ABC0F`), which can cause `0x887A0005` Device Lost crashes.
// 2. Whether desktop RAM is running below its SMBIOS rated speed (XMP/EXPO off).
//
// Set `LARP_NO_ADVISOR=1` to silence.
#include <algorithm>

#include "app.hpp"
#include "larp/core/i18n.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace larp::app::advisor {

namespace rust = core::rust;

std::optional<std::pair<std::uint16_t, std::uint16_t>> parse_smbios_ram_below_rated(const std::uint8_t* data,
                                                                                    std::size_t size) {
    std::size_t i = 0;
    std::optional<std::pair<std::uint16_t, std::uint16_t>> worst;
    auto u16 = [&](std::size_t at) { return static_cast<std::uint16_t>(data[at] | (data[at + 1] << 8)); };
    while (i + 4 <= size) {
        std::uint8_t kind = data[i];
        std::size_t len = data[i + 1];
        if (len < 4 || i + len > size) {
            break;
        }
        // SMBIOS Type 17: Memory Device
        // Offset 0x0C: Size (u16; 0 = empty slot, 0xFFFF = unknown)
        // Offset 0x15: Speed (rated MT/s, u16)
        // Offset 0x20: Configured Memory Speed (MT/s, u16, SMBIOS 2.7+)
        if (kind == 17 && len >= 0x22) {
            std::uint16_t mem_size = u16(i + 0x0C);
            std::uint16_t rated = u16(i + 0x15);
            std::uint16_t configured = u16(i + 0x20);
            std::uint32_t bumped = std::min<std::uint32_t>(std::uint32_t{configured} + 200, 0xFFFF);
            if (mem_size != 0 && mem_size != 0xFFFF && rated >= 2400 && rated < 20000 && configured >= 1600 &&
                bumped < rated) {
                if (worst && worst->first <= configured) {
                    // keep
                } else {
                    worst = std::make_pair(configured, rated);
                }
            }
        }
        // Advance past formatted area + double-NUL string section.
        std::size_t j = i + len;
        bool terminated = false;
        while (j + 1 < size) {
            if (data[j] == 0 && data[j + 1] == 0) {
                j += 2;
                terminated = true;
                break;
            }
            ++j;
        }
        if (!terminated) {
            break;
        }
        i = j;
    }
    return worst;
}

namespace {

// Reads SMBIOS Type 17 (Memory Device) tables via
// `GetSystemFirmwareTable('RSMB', 0)`.
std::optional<std::pair<std::uint16_t, std::uint16_t>> check_ram_below_rated() {
    constexpr DWORD RSMB = 0x52534D42; // u32::from_be_bytes(*b"RSMB")
    DWORD size = GetSystemFirmwareTable(RSMB, 0, nullptr, 0);
    if (!(size >= 16 && size <= 4u * 1024 * 1024)) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> buf(size);
    DWORD got = GetSystemFirmwareTable(RSMB, 0, buf.data(), size);
    if (got < 16 || got > size) {
        return std::nullopt;
    }
    // RawSMBIOSData header is 8 bytes; table data starts at offset 8.
    return parse_smbios_ram_below_rated(buf.data() + 8, got - 8);
}

} // namespace

void check() {
    if (auto v = rust::env_var("LARP_NO_ADVISOR"); v && rust::trim(*v) == "1") {
        return;
    }

    // 1. NVIDIA shader heap check
    std::string own = "larp.exe";
    if (auto exe = current_exe()) {
        if (auto name = file_name(*exe)) {
            own = rust::from_utf16_lossy(*name);
        }
    }
    if (auto heap_mb = nvprofile::query_heap_mb(own)) {
        if (!*heap_mb || **heap_mb < 1024) {
            eprintln("{}", core::i18n::text("advisor.nv_heap_warn"));
            eprintln("{}", core::i18n::text("advisor.nv_heap_fix"));
        }
    }

    // 2. SMBIOS Type 17 RAM speed vs rated speed check (XMP/EXPO off detection)
    if (auto r = check_ram_below_rated()) {
        eprintln("{}", core::i18n::format("advisor.ram_below_rated",
                                          {std::to_string(r->first), std::to_string(r->second)}));
    }
}

} // namespace larp::app::advisor
