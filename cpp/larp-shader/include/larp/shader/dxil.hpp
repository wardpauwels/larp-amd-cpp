// The DXIL program inside a container's `DXIL` (or `STAT`) part.
//
//   0x00  program version u32   (kind << 16 | major << 4 | minor)
//   0x04  size in dwords u32
//   0x08  "DXIL"                <- bitcode offset is relative to here
//   0x0C  dxil version u32
//   0x10  bitcode offset u32    (16 in standard PC DXIL)
//   0x14  bitcode size u32
#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "larp/shader/dxbc.hpp"

namespace larp::shader {

// `ShaderKind`: the raw kind; `Unknown(n)` for 16 and up.
struct ShaderKind {
    enum : std::uint16_t {
        Pixel, Vertex, Geometry, Hull, Domain, Compute, Library, RayGeneration, Intersection, AnyHit, ClosestHit,
        Miss, Callable, Mesh, Amplification, Node,
    };
    std::uint16_t raw = 0;

    bool known() const { return raw <= Node; }
    // `{:?}`: "Pixel" ... "Node", "Unknown(16)".
    std::string debug() const;

    friend bool operator==(ShaderKind, ShaderKind) = default;
};

// Xbox additions recognised around the bitcode.
struct XboxExtras {
    // The prefix starts with an `XDAT` table.
    bool xdat = false;
    // The trailer contains an `xbop` blob (compiler options).
    bool xbop = false;

    // `{:?}`.
    std::string debug() const;
    friend bool operator==(XboxExtras, XboxExtras) = default;
};

struct DxilProgram {
    ShaderKind kind;
    std::pair<std::uint8_t, std::uint8_t> shader_model{};
    std::uint32_t dxil_version = 0;
    // LLVM bitcode (starts with `BC C0 DE`).
    Bytes bitcode;
    // Bytes between the bitcode header and the bitcode. Empty on PC.
    Bytes prefix;
    // Bytes after the bitcode, up to the program size. Empty on PC.
    Bytes trailer;

    static Result<DxilProgram> parse(Bytes part);
    // True for a program laid out exactly like PC DXIL.
    bool is_standard_layout() const { return prefix.empty() && trailer.empty(); }
    XboxExtras xbox_extras() const;
};

} // namespace larp::shader
