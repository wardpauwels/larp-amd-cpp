// The console GPU's ray-tracing node test, `image_bvh_intersect_ray` and
// `image_bvh64_intersect_ray`: the node formats and the descriptor's bits.
// The emitter lowers the instruction (emit/intersect). See the Rust crate's
// `bvh.rs` for the node formats and where they come from.
#pragma once

#include <array>
#include <cstdint>
#include <limits>

namespace larp::shader::bvh {

// The result dword for a box the ray misses, or a child that is not there.
inline constexpr std::uint32_t NONE = 0xffff'ffff;

// The node's vertices that make triangle 0-3, by the triangle's own vertex
// numbers 0-2.
inline constexpr std::array<std::array<std::uint32_t, 3>, 4> TRIANGLE_VERTICES = {{
    {0, 1, 2}, {1, 3, 2}, {2, 3, 4}, {2, 4, 0},
}};

// Descriptor dword 1: boxes are returned nearest first.
inline constexpr std::uint32_t BOX_SORT = 1u << 31;
// Descriptor dword 3: triangles return the numerators of I and J.
inline constexpr std::uint32_t RETURN_BARYCENTRICS = 1u << 24;
// Descriptor dword 3, bits 31:28: the descriptor's type, a ray-tracing structure.
inline constexpr std::uint32_t DESCRIPTOR_TYPE = 8;

// TRIANGLE_VERTICES of triangle `k` in four bits each, vertex 0 lowest
// (0x210, 0x231, 0x432, 0x042).
constexpr std::uint32_t vertex_map(std::uint32_t k) {
    const auto& v = TRIANGLE_VERTICES[k & 3];
    return v[0] | v[1] << 4 | v[2] << 8;
}

// What a triangle the ray misses returns.
inline constexpr std::array<float, 4> MISS = {std::numeric_limits<float>::infinity(), 1.0f, 0.0f, 0.0f};

} // namespace larp::shader::bvh
