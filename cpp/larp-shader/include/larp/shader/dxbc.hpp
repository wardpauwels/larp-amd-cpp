// The DXBC container: a header, then a table of FourCC-tagged parts.
//
//   0x00  "DXBC"
//   0x04  digest[16]
//   0x14  version major u16, minor u16
//   0x18  total size u32
//   0x1C  part count u32
//   0x20  part offsets u32[count]
//   part: fourcc[4], size u32, data[size]
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "larp/shader/error.hpp"

namespace larp::shader {

using Bytes = std::span<const std::uint8_t>;

struct FourCC {
    std::array<std::uint8_t, 4> bytes{};

    static constexpr FourCC of(const char (&s)[5]) {
        return {{static_cast<std::uint8_t>(s[0]), static_cast<std::uint8_t>(s[1]), static_cast<std::uint8_t>(s[2]),
                 static_cast<std::uint8_t>(s[3])}};
    }

    static const FourCC DXIL, STAT, RTS0, PSV0, ISG1, OSG1, PSG1, SFI0, HASH, ILDB, ILDN;

    // `{}` and `{:?}`: the four bytes, '.' for any that is not graphic ASCII.
    std::string to_string() const;

    friend constexpr bool operator==(const FourCC&, const FourCC&) = default;
};

inline constexpr FourCC FourCC::DXIL = FourCC::of("DXIL");
inline constexpr FourCC FourCC::STAT = FourCC::of("STAT");
inline constexpr FourCC FourCC::RTS0 = FourCC::of("RTS0");
inline constexpr FourCC FourCC::PSV0 = FourCC::of("PSV0");
inline constexpr FourCC FourCC::ISG1 = FourCC::of("ISG1");
inline constexpr FourCC FourCC::OSG1 = FourCC::of("OSG1");
// Per-primitive outputs of a mesh shader.
inline constexpr FourCC FourCC::PSG1 = FourCC::of("PSG1");
inline constexpr FourCC FourCC::SFI0 = FourCC::of("SFI0");
inline constexpr FourCC FourCC::HASH = FourCC::of("HASH");
inline constexpr FourCC FourCC::ILDB = FourCC::of("ILDB");
inline constexpr FourCC FourCC::ILDN = FourCC::of("ILDN");

struct Part {
    FourCC fourcc;
    // Offset of the part header within the container.
    std::size_t offset = 0;
    Bytes data;
};

struct Container {
    std::array<std::uint8_t, 16> digest{};
    std::pair<std::uint16_t, std::uint16_t> version{};
    // The header's total size, checked against the data: the container is
    // exactly this many bytes, whatever follows it.
    std::size_t size = 0;
    std::vector<Part> parts;
    // The container's bytes (`size` of them): what the hash a program is
    // known by is taken of.
    Bytes raw;

    static Result<Container> parse(Bytes data);
    // The first part with this tag.
    const Part* part(FourCC fourcc) const;
};

// Little-endian reads; `Malformed("truncated")` past the end.
Result<std::uint16_t> u16_at(Bytes data, std::size_t at);
Result<std::uint32_t> u32_at(Bytes data, std::size_t at);
Result<std::uint64_t> u64_at(Bytes data, std::size_t at);

} // namespace larp::shader
