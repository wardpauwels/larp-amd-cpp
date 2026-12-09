// Texture layouts of the console GPU (RDNA2, GFX10.3): a texture's size and
// alignment, where each mip and array slice starts, the address of each
// element, and copies between tiled memory and linear rows.
//
// C++ port of crates/larp-formats/src/texture.rs.
//
// Units: an element is a texel, or a 4x4 block of a block-compressed format.
// Mips of one array slice (or one depth slab of a thick 3D texture) are stored
// together, smallest first: the mip tail (the small mips sharing one block) at
// offset 0, mip 0 last.
//
// The algorithm follows AMD's address library (addrlib), as shipped in Mesa
// under `src/amd/addrlib`: block dimensions, mip placement and mip tails from
// `gfx10addrlib.cpp` and `addrlib2.cpp` (`ComputeSurfaceInfoMacroTiled`,
// `ComputeThinBlockDimension`, `GetMipTailDim`, `GetMaxNumMipsInTail`,
// `HwlComputeSurfaceInfoLinear`, `ComputeSurfaceAddrFromCoordMacroTiled`), and
// the 256-byte micro tile patterns from `gfx10SwizzlePattern.h` (the RB+
// tables, as on RDNA2). addrlib carries this notice:
//
// Copyright (C) 2007-2026 Advanced Micro Devices, Inc. All rights reserved.
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
// sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions: the above copyright
// notice and this permission notice shall be included in all copies or
// substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS",
// WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace larp::formats::texture {

// A swizzle mode, by its hardware number (addrlib's `ADDR_SW_*` order).
struct Swizzle {
    uint32_t value = 0;

    static const Swizzle LINEAR, SW_256B_S, SW_256B_D, SW_4KB_S, SW_4KB_D, SW_64KB_S, SW_64KB_D, SW_64KB_S_T,
        SW_64KB_D_T, SW_4KB_S_X, SW_4KB_D_X, SW_4KB_R_X, SW_64KB_Z_X, SW_64KB_S_X, SW_64KB_D_X, SW_64KB_R_X;

    // log2 of the block size in bytes (0 for linear); nothing for modes GFX10
    // does not have.
    std::optional<uint32_t> block_log2() const;
    bool standard() const;
    bool display() const;
    bool z_order() const;
    // Pipe and bank XOR modes (`_T`, `_X`): their addresses depend on the
    // GPU's pipe configuration.
    bool xor_() const;

    bool operator==(const Swizzle&) const = default;
};

inline constexpr Swizzle Swizzle::LINEAR{0}, Swizzle::SW_256B_S{1}, Swizzle::SW_256B_D{2}, Swizzle::SW_4KB_S{5},
    Swizzle::SW_4KB_D{6}, Swizzle::SW_64KB_S{9}, Swizzle::SW_64KB_D{10}, Swizzle::SW_64KB_S_T{17},
    Swizzle::SW_64KB_D_T{18}, Swizzle::SW_4KB_S_X{21}, Swizzle::SW_4KB_D_X{22}, Swizzle::SW_4KB_R_X{23},
    Swizzle::SW_64KB_Z_X{24}, Swizzle::SW_64KB_S_X{25}, Swizzle::SW_64KB_D_X{26}, Swizzle::SW_64KB_R_X{27};

enum class Dimension { Tex1d, Tex2d, Tex3d };

enum class Error {
    // The description makes no texture (zero size, bad element size, a mode
    // this dimension cannot use, too many mips).
    Invalid,
    // A valid layout whose addressing is not implemented here.
    Unsupported,
    // A buffer is smaller than the layout or the rows need.
    TooSmall,
};

template <class T>
using Result = std::expected<T, Error>;

// One plane of a texture.
struct Desc {
    Dimension dimension = Dimension::Tex2d;
    // In texels.
    uint32_t width = 0;
    uint32_t height = 0;
    // Depth of a 3D texture, else the array size.
    uint32_t depth = 0;
    uint32_t mips = 0;
    // 1, 2, 4, 8 or 16.
    uint32_t element_bytes = 0;
    // Texels per element side: 1, or 4 for block compression.
    uint32_t block = 0;
    uint32_t samples = 0;
    Swizzle swizzle;

    bool operator==(const Desc&) const = default;
};

struct Tail {
    uint32_t offset = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    bool operator==(const Tail&) const = default;
};

// Where one mip lives inside a slice.
struct Mip {
    // Size in elements (depth 1 unless the texture is 3D).
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    // Padded size in elements: whole blocks, or the tail's share of one.
    uint32_t pitch = 0;
    uint32_t rows = 0;
    uint32_t depth_pitch = 0;
    // Byte offset of its first block in the slice (0 in the tail).
    uint64_t offset = 0;
    // In the mip tail: byte offset inside the tail block and the element
    // position the mip starts at.
    std::optional<Tail> tail;
    bool operator==(const Mip&) const = default;
};

class Layout {
public:
    Desc desc;
    // Block dimensions in elements (linear: the pitch alignment, 1, 1).
    std::array<uint32_t, 3> block{};
    // 3D blocks span `block[2]` depth slices (GFX10 3D `S` and `D` modes).
    bool thick = false;
    // Array slices, depth slabs of `block[2]` slices (thick), or depth slices
    // (thin and linear 3D).
    uint32_t slices = 0;
    // Bytes of one slice: its whole mip chain.
    uint64_t slice_size = 0;
    uint64_t size = 0;
    uint64_t alignment = 0;
    // The first mip in the tail; `mips.size()` without one.
    uint32_t first_tail_mip = 0;
    std::vector<Mip> mips;

    // `Layout::new` in Rust.
    static Result<Layout> create(const Desc& desc);

    // Whether offset() and the copies work for this layout: linear and the
    // modes without pipe or bank XOR, single-sampled.
    //
    // shortcut: no addressing for the XOR modes (`_X`, `_T`) and MSAA; they
    // need the GPU's pipe and bank configuration (Series X and S differ).
    // Titles use them for render targets and depth, which the host renders;
    // add them when a title copies into or out of one.
    bool addressable() const;

    // Byte offset of element (`x`, `y`) of mip `mip` in array slice or depth
    // slice `z`. Coordinates must lie inside the mip.
    Result<uint64_t> offset(uint32_t mip, uint32_t x, uint32_t y, uint32_t z) const;

    // Depth slices a subresource of mip `mip` covers: the mip's depth for 3D
    // textures, else 1 (one array slice).
    uint32_t subresource_depth(uint32_t mip) const;

    // The bytes from the texture's start that mip `first` and the smaller ones
    // take: the smaller a mip, the nearer the start it lies, so a title that
    // streams textures has memory for the smaller mips only and another
    // texture right behind them. All of the layout where slices follow each
    // other (each holds its whole chain).
    uint64_t bytes_from(uint32_t first) const;

    // Copies one subresource out of tiled memory (the whole texture, `size`
    // bytes, or the bytes_from() of the mip) into linear rows: mip `mip` of
    // array slice `slice` (3D: every depth slice of the mip, `slice` 0). Rows
    // are `row_pitch` bytes apart, depth slices `depth_pitch`.
    Result<void> detile(std::span<const uint8_t> tiled, uint32_t mip, uint32_t slice, std::span<uint8_t> linear,
                        size_t row_pitch, size_t depth_pitch) const;

    // The reverse of detile(): linear rows into tiled memory.
    Result<void> tile(std::span<uint8_t> tiled, uint32_t mip, uint32_t slice, std::span<const uint8_t> linear,
                      size_t row_pitch, size_t depth_pitch) const;

    bool operator==(const Layout&) const = default;

private:
    // Byte offsets inside a block of each element coordinate value, per axis;
    // empty for linear and unsupported modes.
    std::array<std::vector<uint32_t>, 3> pattern;

    static Layout linear(const Desc& d);
    static Layout tiled(const Desc& d, uint32_t block_log2);
    std::pair<uint32_t, uint32_t> split(uint32_t z) const;
    uint64_t row(const Mip& m, uint32_t y, uint32_t z) const;
    uint64_t column(const Mip& m, uint32_t x) const;
    template <bool DETILE>
    Result<void> walk(std::span<const uint8_t> src, std::span<uint8_t> dst, uint32_t mip, uint32_t slice,
                      size_t row_pitch, size_t depth_pitch) const;
};

// What a DXGI format stores per element: bytes, texels per element side (4 for
// block compression), and whether its stencil is a second plane (the GPU keeps
// depth and stencil apart).
struct Format {
    uint32_t bytes = 0;
    uint32_t block = 0;
    bool stencil = false;
    bool operator==(const Format&) const = default;
};

// By DXGI format number. Nothing for 96-bit, 1-bit, packed 4:2:2 and video
// formats.
//
// shortcut: those formats have no layout here; add them when a title uses one.
std::optional<Format> format(uint32_t dxgi);

// A texture as the console allocates it: a D3D12-style description with a
// swizzle mode.
struct TextureDesc {
    Dimension dimension = Dimension::Tex2d;
    // In texels.
    uint32_t width = 0;
    uint32_t height = 0;
    // Depth of a 3D texture, else the array size.
    uint32_t depth_or_array = 0;
    // 0: the full chain.
    uint32_t mips = 0;
    // DXGI format number.
    uint32_t format = 0;
    uint32_t samples = 0;
    Swizzle swizzle;
    bool operator==(const TextureDesc&) const = default;
};

struct Plane {
    // From the start of the texture.
    uint64_t offset = 0;
    bool stencil = false;
    Layout layout;
    bool operator==(const Plane&) const = default;
};

// Every data plane of a texture (depth, then stencil), placed one after the
// other.
//
// shortcut: no compression metadata planes (HTILE, CMASK, FMASK, DCC); the
// console adds them to render targets and depth buffers unless the description
// denies them, so those are smaller here than on the console. The host GPU
// renders them, so nothing reads that memory; add the planes if a title sizes a
// pool from console sizes and runs out.
struct Texture {
    std::vector<Plane> planes;
    uint64_t size = 0;
    uint64_t alignment = 0;

    // `Texture::new` in Rust.
    static Result<Texture> create(const TextureDesc& desc);
    bool operator==(const Texture&) const = default;
};

}  // namespace larp::formats::texture
