// The host bindings a translated shader reads beyond the title's own (the
// constants of the Rust `emit::shader`, which say what each one is).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

namespace larp::shader::emit {

// Where the shader reads its user data: `b0` in this space.
inline constexpr std::uint32_t USER_DATA_SPACE = 0;
// Where immediate samplers are bound: `s<n>` in this space.
inline constexpr std::uint32_t SAMPLER_SPACE = 0;
// Where root CBVs and SRVs are bound: `b<i>` and `t<i>` in this space.
inline constexpr std::uint32_t ROOT_CBV_SPACE = 1;
// The root SRV of the bytes per element of each heap buffer view.
inline constexpr std::uint8_t SLOT_STRIDES = 255;
inline constexpr std::uint32_t SLOT_STRIDES_COUNT = 1u << 21;
inline constexpr std::uint32_t VIEW_STRIDE_BITS = (1u << 30) - 1;
inline constexpr std::uint32_t VIEW_INTEGER = 1u << 31;
inline constexpr std::uint32_t VIEW_SIGNED = 1u << 30;
// The root SRV of the raw views' leading bytes.
inline constexpr std::uint8_t SLOT_SHIFTS = 253;
inline constexpr std::uint32_t SHIFT_STRUCTURE = 0x80;
// The root SRV of the tables' lists of host view slots.
inline constexpr std::uint8_t SLOT_TABLES = 252;
inline constexpr std::uint32_t CONSTANTS_IN_HEAP = 1u << 31;
inline constexpr std::uint32_t BYTES_IN_HEAP = CONSTANTS_IN_HEAP;
inline constexpr std::uint64_t CONSTANTS_REACH = 0x7fff'0000;
inline constexpr std::uint32_t LOOP_REPORT_ENTRIES = 1u << 16;
inline constexpr std::uint32_t LOOP_REPORT_MARK = 0x4c4f'4f50;
// Title memory by address.
inline constexpr std::uint8_t SLOT_MEMORY = 254;
inline constexpr std::uint8_t SLOT_FAULTS = 253;
inline constexpr std::uint32_t MEMORY_PAGES = 1u << 21;
inline constexpr std::uint32_t MEMORY_FAULTS = 4096;
// `RootType::Other` codes of user-data dwords the host computes or sets.
inline constexpr std::uint32_t USER_MEMORY_BASE = 0x100;
inline constexpr std::uint32_t USER_VIEW_ADDRESS = 0x101;
inline constexpr std::uint32_t USER_VIEW_BIAS = 0x103;
inline constexpr std::uint32_t USER_GROUP_BASE = 0x104;
inline constexpr std::uint32_t USER_QUAD_MASK = 0x109;

// The null slot every host view heap keeps at its end (0: no limit).
void set_view_heap_limit(std::uint32_t null_slot);
std::uint32_t view_heap_limit();
// The end of the title's slots in the host's view heap (0: none).
void set_view_title_limit(std::uint32_t null_slot);
std::uint32_t view_title_limit();
// The view-heap slot of the raw view of the title memory read in place.
inline std::uint32_t heap_view_slot() { return view_title_limit() + 1; }
// The view-heap slot of the loop report's buffer.
inline std::uint32_t loop_report_slot() { return heap_view_slot() + 1; }

// What the loop at console offset `offset` of program `hash` stores when a lane
// of it is stopped by the iteration limit: the entry and its dwords.
inline std::pair<std::uint32_t, std::array<std::uint32_t, 4>> loop_report_entry(std::uint64_t hash,
                                                                                std::uint32_t offset) {
    auto hi = static_cast<std::uint32_t>(hash >> 32), lo = static_cast<std::uint32_t>(hash);
    std::uint32_t entry = (lo ^ (offset * 0x9e37'79b1u)) & (LOOP_REPORT_ENTRIES - 1);
    return {entry, {hi, lo, offset, hi ^ lo ^ offset ^ LOOP_REPORT_MARK}};
}

// The program and loop offset of a loop report entry, if it is whole.
inline std::optional<std::pair<std::uint64_t, std::uint32_t>> loop_report_read(const std::array<std::uint32_t, 4>& d) {
    if (d[3] != (d[0] ^ d[1] ^ d[2] ^ LOOP_REPORT_MARK)) return std::nullopt;
    return std::pair{std::uint64_t{d[0]} << 32 | d[1], d[2]};
}

// `ShaderFlags` bits (metadata) and their `SFI0` feature bits.
namespace flags {
inline constexpr std::uint64_t RAW_BUFFERS = 1ull << 4;
inline constexpr std::uint64_t DOUBLES = 1ull << 2;
inline constexpr std::uint64_t EARLY_DEPTH = 1ull << 3;
inline constexpr std::uint64_t STENCIL_REF = 1ull << 11;
inline constexpr std::uint64_t TYPED_UAV_LOADS = 1ull << 13;
inline constexpr std::uint64_t WAVE_OPS = 1ull << 19;
inline constexpr std::uint64_t BARYCENTRICS = 1ull << 22;
inline constexpr std::uint64_t INT64 = 1ull << 20;
inline constexpr std::uint64_t ATOMIC_TYPED64 = 1ull << 27;
inline constexpr std::uint64_t ATOMIC_HEAP64 = 1ull << 32;
inline constexpr std::uint64_t RAYTRACING_TIER_1_1 = 1ull << 25;
inline constexpr std::uint64_t ROVS = 1ull << 18;
inline constexpr std::uint64_t RESOURCE_HEAP = 1ull << 30;
inline constexpr std::uint64_t SAMPLER_HEAP = 1ull << 31;
}  // namespace flags

}  // namespace larp::shader::emit
