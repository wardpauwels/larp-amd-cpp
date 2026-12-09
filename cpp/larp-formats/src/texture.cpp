// C++ port of crates/larp-formats/src/texture.rs (see texture.hpp).
#include "larp/formats/texture.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace larp::formats::texture {

std::optional<uint32_t> Swizzle::block_log2() const {
    switch (value) {
        case 0:
            return 0;
        case 1:
        case 2:
            return 8;
        case 5:
        case 6:
        case 21:
        case 22:
        case 23:
            return 12;
        case 9:
        case 10:
        case 17:
        case 18:
        case 24:
        case 25:
        case 26:
        case 27:
            return 16;
        default:
            return std::nullopt;
    }
}

bool Swizzle::standard() const {
    switch (value) {
        case 1:
        case 5:
        case 9:
        case 17:
        case 21:
        case 25:
            return true;
        default:
            return false;
    }
}

bool Swizzle::display() const {
    switch (value) {
        case 2:
        case 6:
        case 10:
        case 18:
        case 22:
        case 26:
            return true;
        default:
            return false;
    }
}

bool Swizzle::z_order() const { return value == 24; }

bool Swizzle::xor_() const { return value >= 16; }

namespace {

uint32_t div_ceil(uint32_t a, uint32_t b) { return a / b + (a % b != 0 ? 1 : 0); }

template <class T>
T next_multiple_of(T a, T b) {
    const T r = a % b;
    return r == 0 ? a : T(a + (b - r));
}

// Elements along one side of mip `mip`, as data and copies see it: texels
// halve rounding down (to at least 1), then round up to whole elements.
uint32_t dim(uint32_t texels, uint32_t mip, uint32_t block) {
    return div_ceil(std::max(texels >> mip, 1u), block);
}

// Elements along one side of mip `mip` for placement (padding, tail,
// offsets): addrlib halves mip 0's elements rounding up, which can be one more
// than dim() for odd sizes.
uint32_t padded_dim(uint32_t texels, uint32_t mip, uint32_t block) {
    return div_ceil(div_ceil(std::max(texels, 1u), block), 1u << mip);
}

bool is_power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// Micro tile (256 bytes) patterns by log2 of the element size: for each
// address bit, the element coordinate bit it takes (`x0`, `y1`, `z0`...), `--`
// for the bits inside an element. Thin `S`, thin `D`, thick `S` (also the `D`
// 3D modes). From addrlib's `GFX10_SW_256_S_RBPLUS`, `GFX10_SW_256_D_RBPLUS`
// and `GFX10_SW_4K_S3_RBPLUS` patterns; the larger blocks add bits Y, X (thin)
// or Y, X, Z (thick) in turn.
constexpr const char* MICRO[3][5] = {
    {
        "x0x1x2x3y0y1y2y3",
        "--x0x1x2y0y1y2x3",
        "----x0x1y0y1y2x2",
        "------x0y0y1x1x2",
        "--------y0y1x0x1",
    },
    {
        "x0x1x2y1y0y2x3y3",
        "--x0x1x2y0y1y2x3",
        "----x0x1y0y1x2y2",
        "------x0y0x1x2y1",
        "--------x0y0x1y1",
    },
    {
        "x0x1z0y0z1y1x2z2",
        "--x0z0y0z1y1x1z2",
        "----x0y0z0y1x1z1",
        "------x0z0y0x1z1",
        "--------z0y0x0z1",
    },
};

// For each axis, the address bit each coordinate bit lands on.
std::array<std::vector<uint32_t>, 3> pattern_bits(size_t kind, uint32_t element_log2, uint32_t block_log2) {
    std::array<std::vector<uint32_t>, 3> axes;
    const char* micro = MICRO[kind][element_log2];
    for (uint32_t bit = 0; bit < 8; ++bit) {
        const char a = micro[2 * bit], i = micro[2 * bit + 1];
        size_t axis;
        if (a == 'x') {
            axis = 0;
        } else if (a == 'y') {
            axis = 1;
        } else if (a == 'z') {
            axis = 2;
        } else {
            continue;
        }
        const size_t index = size_t(i - '0');
        auto& to = axes[axis];
        if (to.size() <= index) {
            to.resize(index + 1, 0);
        }
        to[index] = bit;
    }
    static constexpr size_t THICK_ORDER[] = {1, 0, 2};
    static constexpr size_t THIN_ORDER[] = {1, 0};
    const size_t* order = kind == 2 ? THICK_ORDER : THIN_ORDER;
    const size_t n = kind == 2 ? 3 : 2;
    size_t k = 0;
    for (uint32_t bit = 8; bit < block_log2; ++bit, ++k) {
        axes[order[k % n]].push_back(bit);
    }
    return axes;
}

// Byte offsets inside a block for coordinates 0..2^bits of one axis.
std::vector<uint32_t> spread(const std::vector<uint32_t>& bits) {
    std::vector<uint32_t> out;
    const uint32_t count = 1u << bits.size();
    out.reserve(count);
    for (uint32_t c = 0; c < count; ++c) {
        uint32_t v = 0;
        for (size_t i = 0; i < bits.size(); ++i) {
            v += ((c >> i) & 1) << bits[i];
        }
        out.push_back(v);
    }
    return out;
}

constexpr uint32_t MAX_MIPS = 16;

// The largest width, height and depth (or array size) accepted, in texels.
// GFX10's image descriptors hold at most 16384 texels per side, so no texture
// the GPU can use is refused. The bound also keeps every size computed below
// within u64 (and its u32 steps), which unchecked values from a title would
// otherwise overflow.
constexpr uint32_t MAX_EXTENT = 1u << 14;

// 256-byte micro tile dimensions by log2 element size, 2D and 3D.
constexpr uint32_t BLOCK_256_2D[5][2] = {{16, 16}, {16, 8}, {8, 8}, {8, 4}, {4, 4}};
constexpr uint32_t BLOCK_256_3D[5][3] = {{8, 4, 8}, {4, 4, 8}, {4, 4, 4}, {4, 2, 4}, {2, 2, 4}};
constexpr uint32_t BLOCK_1K_3D[5][3] = {{16, 8, 8}, {8, 8, 8}, {8, 8, 4}, {8, 4, 4}, {4, 4, 4}};

// `a * b + c` in size_t, or nothing on overflow.
std::optional<size_t> mul_add(size_t a, size_t b, size_t c) {
    if (b != 0 && a > std::numeric_limits<size_t>::max() / b) {
        return std::nullopt;
    }
    const size_t p = a * b;
    if (p > std::numeric_limits<size_t>::max() - c) {
        return std::nullopt;
    }
    return p + c;
}

// A copy of `len` bytes; out of range is a bug in the checks before it, which
// the Rust build stops on (a slice index panic).
void copy_bytes(std::span<uint8_t> dst, size_t to, std::span<const uint8_t> src, size_t from, size_t len) {
    if (to > dst.size() || len > dst.size() - to || from > src.size() || len > src.size() - from) {
        std::abort();
    }
    if (len) {
        std::memmove(dst.data() + to, src.data() + from, len);
    }
}

}  // namespace

Result<Layout> Layout::create(const Desc& d) {
    auto block_log2 = d.swizzle.block_log2();
    if (!block_log2) {
        return std::unexpected(Error::Invalid);
    }
    auto in_extent = [](uint32_t v) { return v >= 1 && v <= MAX_EXTENT; };
    bool three_d_mode = false;
    switch (d.swizzle.value) {
        case 0:
        case 5:
        case 9:
        case 17:
        case 21:
        case 24:
        case 25:
        case 26:
        case 27:
            three_d_mode = true;
            break;
        default:
            break;
    }
    const bool valid = in_extent(d.width) && in_extent(d.height) && in_extent(d.depth) && d.mips >= 1 &&
                       d.mips <= MAX_MIPS && is_power_of_two(d.element_bytes) && d.element_bytes <= 16 &&
                       (d.block == 1 || d.block == 4) && is_power_of_two(d.samples) && d.samples <= 8 &&
                       (d.samples == 1 || (d.dimension == Dimension::Tex2d && d.mips == 1)) &&
                       (d.dimension != Dimension::Tex1d || d.height == 1) &&
                       (d.dimension != Dimension::Tex3d || three_d_mode);
    if (!valid) {
        return std::unexpected(Error::Invalid);
    }
    if (*block_log2 == 0) {
        return linear(d);
    }
    return tiled(d, *block_log2);
}

// `HwlComputeSurfaceInfoLinear`: rows aligned to 256 bytes, mips packed
// smallest first, a 3D texture's depth slices each hold the chain.
Layout Layout::linear(const Desc& d) {
    const uint64_t bpe = d.element_bytes;
    const uint32_t align = 256 / d.element_bytes;
    const bool three_d = d.dimension == Dimension::Tex3d;
    std::vector<Mip> mips;
    uint64_t offset = 0;
    for (uint32_t i = d.mips; i-- > 0;) {
        const uint32_t h = padded_dim(d.height, i, d.block);
        const uint32_t pitch = next_multiple_of(padded_dim(d.width, i, d.block), align);
        Mip m;
        m.width = dim(d.width, i, d.block);
        m.height = dim(d.height, i, d.block);
        m.depth = three_d ? dim(d.depth, i, 1) : 1;
        m.pitch = pitch;
        m.rows = h;
        m.depth_pitch = three_d ? d.depth : 1;
        m.offset = offset;
        mips.push_back(m);
        offset += uint64_t(pitch) * uint64_t(h) * bpe;
    }
    std::reverse(mips.begin(), mips.end());
    Layout l;
    l.desc = d;
    l.block = {align, 1, 1};
    l.thick = false;
    l.slices = d.depth;
    l.slice_size = offset;
    l.size = offset * uint64_t(d.depth);
    l.alignment = 256;
    l.first_tail_mip = d.mips;
    l.mips = std::move(mips);
    return l;
}

Layout Layout::tiled(const Desc& d, uint32_t block_log2) {
    const uint32_t element_log2 = uint32_t(std::countr_zero(d.element_bytes));
    const uint64_t bpe = d.element_bytes;
    const uint64_t block_bytes = uint64_t(1) << block_log2;
    const bool thick = d.dimension == Dimension::Tex3d && (d.swizzle.standard() || d.swizzle.display());
    std::array<uint32_t, 3> block;
    if (thick) {
        // ComputeThickBlockDimension
        const uint32_t amp = (block_log2 - 10) / 3;
        const uint32_t rest = (block_log2 - 10) % 3;
        const auto& b = BLOCK_1K_3D[element_log2];
        block = {b[0] << amp, b[1] << (amp + rest / 2), b[2] << (amp + (rest != 0 ? 1u : 0u))};
    } else {
        // ComputeThinBlockDimension
        const uint32_t samples_log2 = uint32_t(std::countr_zero(d.samples));
        const uint32_t elements_log2 = block_log2 - element_log2 - samples_log2;
        const bool wide = (samples_log2 & 1) == 0 || (block_log2 & 1) != 0;
        const uint32_t w = (elements_log2 + (wide ? 1u : 0u)) / 2;
        block = {1u << w, 1u << (elements_log2 - w), 1};
    }
    uint32_t slices = next_multiple_of(d.depth, block[2]);
    const bool three_d = d.dimension == Dimension::Tex3d;
    // Mip depths placed by a thick layout (thin ones store depth as slices).
    auto mip_depth = [&](uint32_t i) { return thick ? padded_dim(d.depth, i, 1) : 1u; };
    auto depth_of = [&](uint32_t i) { return three_d ? dim(d.depth, i, 1) : 1u; };
    auto width = [&](uint32_t i) { return dim(d.width, i, d.block); };
    auto height = [&](uint32_t i) { return dim(d.height, i, d.block); };
    auto padded = [&](uint32_t i) {
        return std::pair{padded_dim(d.width, i, d.block), padded_dim(d.height, i, d.block)};
    };
    std::vector<Mip> mips;
    mips.reserve(d.mips);
    uint32_t first_tail_mip = d.mips;
    uint64_t slice_size = 0;
    if (d.mips == 1) {
        Mip m;
        m.width = width(0);
        m.height = height(0);
        m.depth = depth_of(0);
        m.pitch = next_multiple_of(width(0), block[0]);
        m.rows = next_multiple_of(height(0), block[1]);
        m.depth_pitch = three_d ? slices : 1;
        m.offset = 0;
        mips.push_back(m);
        slice_size = uint64_t(m.pitch) * uint64_t(m.rows) * bpe * uint64_t(d.samples);
    } else {
        // GetMipTailDim: the largest mip the tail takes.
        auto tail_max = block;
        if (thick) {
            switch (block_log2 % 3) {
                case 0:
                    tail_max[1] >>= 1;
                    break;
                case 1:
                    tail_max[0] >>= 1;
                    break;
                default:
                    tail_max[2] >>= 1;
                    break;
            }
        } else {
            tail_max[0] >>= 1;
        }
        // GetMaxNumMipsInTail; 256-byte blocks have no tail
        // (`ComputeSurfaceInfoMicroTiled`).
        const uint32_t effective = thick ? block_log2 - (block_log2 - 8) / 3 : block_log2;
        uint32_t max_in_tail;
        if (effective == 8) {
            max_in_tail = 0;
        } else if (effective >= 9 && effective <= 11) {
            max_in_tail = 1 + (1u << (effective - 9));
        } else {
            max_in_tail = effective - 4;
        }
        // dsMipmapHtileFix: 8- and 16-bit depth enter the tail as 32-bit.
        auto fixed = tail_max;
        if (d.swizzle.z_order() && element_log2 <= 1) {
            const auto& b = BLOCK_256_2D[element_log2];
            fixed[0] /= b[0] / BLOCK_256_2D[2][0];
            fixed[1] /= b[1] / BLOCK_256_2D[2][1];
        }
        std::vector<uint64_t> sizes;
        for (uint32_t i = 0; i < d.mips; ++i) {
            const auto [w, h] = padded(i);
            if (w <= fixed[0] && h <= fixed[1] && d.mips - i <= max_in_tail) {
                first_tail_mip = i;
                slice_size += block_bytes / uint64_t(block[2]);
                break;
            }
            const uint32_t pitch = next_multiple_of(w, block[0]);
            const uint32_t rows = next_multiple_of(h, block[1]);
            const uint32_t depth = next_multiple_of(mip_depth(i), block[2]);
            const uint64_t one = uint64_t(pitch) * uint64_t(rows) * bpe;
            slice_size += one;
            sizes.push_back(one * uint64_t(block[2]));
            Mip m;
            m.width = width(i);
            m.height = height(i);
            m.depth = depth_of(i);
            m.pitch = pitch;
            m.rows = rows;
            m.depth_pitch = three_d ? depth : 1;
            m.offset = 0;
            mips.push_back(m);
        }
        // Standard mips from the smallest up, after the tail block.
        uint64_t offset = first_tail_mip < d.mips ? block_bytes : 0;
        for (size_t i = first_tail_mip; i-- > 0;) {
            mips[i].offset = offset;
            offset += sizes[i];
        }
        uint32_t micro[2];
        if (thick) {
            micro[0] = BLOCK_256_3D[element_log2][0];
            micro[1] = BLOCK_256_3D[element_log2][1];
        } else {
            micro[0] = BLOCK_256_2D[element_log2][0];
            micro[1] = BLOCK_256_2D[element_log2][1];
        }
        uint32_t pitch = tail_max[0], rows = tail_max[1];
        for (uint32_t i = first_tail_mip; i < d.mips; ++i) {
            const uint32_t m = max_in_tail - 1 - (i - first_tail_mip);
            const uint32_t offset_in = m > 6 ? 16u << m : m << 8;
            // Address bits 8.. of the offset, odd ones x, even ones y.
            auto bits = [&](uint32_t from) {
                uint32_t v = 0;
                for (uint32_t b = 0; b < 6; ++b) {
                    v += ((offset_in >> (from + 2 * b)) & 1) << b;
                }
                return v;
            };
            uint32_t x = bits(9), y = bits(8);
            if ((block_log2 & 1) != 0) {
                std::swap(x, y);
                if ((element_log2 & 1) != 0) {
                    y = (y << 1) | (x & 1);
                    x >>= 1;
                }
            }
            Mip mip;
            mip.width = width(i);
            mip.height = height(i);
            mip.depth = depth_of(i);
            mip.pitch = pitch;
            mip.rows = rows;
            mip.depth_pitch = thick ? next_multiple_of(mip_depth(i), BLOCK_256_3D[element_log2][2]) : 1;
            mip.offset = 0;
            mip.tail = Tail{offset_in, x * micro[0], y * micro[1]};
            mips.push_back(mip);
            pitch = std::max(pitch >> 1, micro[0]);
            rows = std::max(rows >> 1, micro[1]);
        }
    }
    // Thick layouts store each depth slab's chain together.
    const uint64_t slab = thick ? uint64_t(block[2]) : 1;
    slice_size *= slab;
    slices /= block[2];
    const bool addressable = !d.swizzle.xor_() && d.samples == 1;
    Layout l;
    if (addressable) {
        const size_t kind = thick ? 2 : (d.swizzle.display() ? 1 : 0);
        auto bits = pattern_bits(kind, element_log2, block_log2);
        for (size_t a = 0; a < 3; ++a) {
            l.pattern[a] = spread(bits[a]);
        }
    }
    l.desc = d;
    l.block = block;
    l.thick = thick;
    l.slices = slices;
    l.slice_size = slice_size;
    l.size = slice_size * uint64_t(slices);
    l.alignment = block_bytes;
    l.first_tail_mip = first_tail_mip;
    l.mips = std::move(mips);
    return l;
}

bool Layout::addressable() const { return desc.swizzle == Swizzle::LINEAR || !pattern[0].empty(); }

// The slice and the depth inside it for `z` (an array slice or a 3D depth slice).
std::pair<uint32_t, uint32_t> Layout::split(uint32_t z) const {
    if (thick) {
        return {z / block[2], z % block[2]};
    }
    return {z, 0};
}

Result<uint64_t> Layout::offset(uint32_t mip, uint32_t x, uint32_t y, uint32_t z) const {
    if (mip >= mips.size()) {
        return std::unexpected(Error::Invalid);
    }
    const Mip& m = mips[mip];
    const uint32_t depth = desc.dimension == Dimension::Tex3d ? m.depth : slices;
    const bool inside = x < m.width && y < m.height && z < depth;
    if (!inside || !addressable()) {
        return std::unexpected(inside ? Error::Unsupported : Error::Invalid);
    }
    const auto [slice, inner] = split(z);
    const uint64_t base = uint64_t(slice) * slice_size + m.offset;
    if (desc.swizzle == Swizzle::LINEAR) {
        const uint64_t r = uint64_t(y) * uint64_t(m.pitch) + uint64_t(x);
        return base + r * uint64_t(desc.element_bytes);
    }
    return base + row(m, y, inner) + column(m, x);
}

// The part of an address that depends on the row (and depth in a thick block).
uint64_t Layout::row(const Mip& m, uint32_t y, uint32_t z) const {
    const uint32_t bw = block[0], bh = block[1];
    const int log2 = std::countr_zero(alignment);
    // In the tail the pattern of the shifted position gives the mip's offset
    // inside the tail block.
    y += m.tail ? m.tail->y : 0;
    const uint64_t blocks = uint64_t(y / bh) * uint64_t(m.pitch / bw);
    return (blocks << log2) + uint64_t(pattern[1].at(y % bh) | pattern[2].at(z));
}

// The part of an address that depends on the column.
uint64_t Layout::column(const Mip& m, uint32_t x) const {
    const uint32_t bw = block[0];
    x += m.tail ? m.tail->x : 0;
    return (uint64_t(x / bw) << std::countr_zero(alignment)) + uint64_t(pattern[0].at(x % bw));
}

uint32_t Layout::subresource_depth(uint32_t mip) const { return mip < mips.size() ? mips[mip].depth : 0; }

uint64_t Layout::bytes_from(uint32_t first) const {
    const bool whole = first == 0 || slices != 1 || thick || desc.dimension == Dimension::Tex3d ||
                       desc.samples != 1 || first >= desc.mips;
    if (whole) {
        return size;
    }
    uint64_t most = 0;
    bool any = false;
    for (size_t i = first; i < mips.size(); ++i) {
        const Mip& m = mips[i];
        const uint64_t end =
            m.tail ? alignment : m.offset + uint64_t(m.pitch) * uint64_t(m.rows) * uint64_t(desc.element_bytes);
        most = any ? std::max(most, end) : end;
        any = true;
    }
    return std::min(any ? most : size, size);
}

Result<void> Layout::detile(std::span<const uint8_t> tiled, uint32_t mip, uint32_t slice, std::span<uint8_t> linear,
                            size_t row_pitch, size_t depth_pitch) const {
    return walk<true>(tiled, linear, mip, slice, row_pitch, depth_pitch);
}

Result<void> Layout::tile(std::span<uint8_t> tiled, uint32_t mip, uint32_t slice, std::span<const uint8_t> linear,
                          size_t row_pitch, size_t depth_pitch) const {
    return walk<false>(linear, tiled, mip, slice, row_pitch, depth_pitch);
}

// Copies contiguous runs in one direction between the two layouts.
template <bool DETILE>
Result<void> Layout::walk(std::span<const uint8_t> src, std::span<uint8_t> dst, uint32_t mip, uint32_t slice,
                          size_t row_pitch, size_t depth_pitch) const {
    if (mip >= mips.size()) {
        return std::unexpected(Error::Invalid);
    }
    const Mip& m = mips[mip];
    const uint32_t depth = m.depth;
    uint32_t first;
    if (desc.dimension == Dimension::Tex3d) {
        if (slice != 0) {
            return std::unexpected(Error::Invalid);
        }
        first = 0;
    } else {
        first = slice;
    }
    if (first >= slices) {
        return std::unexpected(Error::Invalid);
    }
    if (!addressable()) {
        return std::unexpected(Error::Unsupported);
    }
    const size_t n = desc.element_bytes;
    const size_t bytes = size_t(m.width) * n;
    auto slice_len = mul_add(size_t(m.height) - 1, row_pitch, bytes);
    if (!slice_len) {
        return std::unexpected(Error::TooSmall);
    }
    if (row_pitch < bytes || (depth > 1 && depth_pitch < *slice_len)) {
        return std::unexpected(Error::TooSmall);
    }
    auto need = mul_add(size_t(depth) - 1, depth_pitch, *slice_len);
    if (!need) {
        return std::unexpected(Error::TooSmall);
    }
    const size_t tiled_len = DETILE ? src.size() : dst.size();
    const size_t linear_len = DETILE ? dst.size() : src.size();
    if (tiled_len < size_t(bytes_from(mip)) || linear_len < *need) {
        return std::unexpected(Error::TooSmall);
    }
    const bool is_linear = desc.swizzle == Swizzle::LINEAR;
    // The row and depth contribute one common base to every column, so the
    // same contiguous runs repeat on every row, including mip tails.
    struct Run {
        size_t tiled, linear, len;
    };
    std::vector<Run> runs;
    if (!is_linear) {
        size_t first_linear = 0;
        size_t first_tiled = size_t(column(m, 0));
        for (uint32_t x = 1; x < m.width; ++x) {
            const size_t offset = size_t(column(m, x));
            const size_t at = size_t(x) * n;
            if (offset != first_tiled + (at - first_linear)) {
                runs.push_back({first_tiled, first_linear, at - first_linear});
                first_tiled = offset;
                first_linear = at;
            }
        }
        runs.push_back({first_tiled, first_linear, bytes - first_linear});
    }
    // (The Rust copies runs of 8, 16 or 32 bytes as fixed-size chunks when it
    // can; byte for byte that is the same copy.)
    auto copy = [&](size_t tiled_at, size_t linear_at, size_t len) {
        if constexpr (DETILE) {
            copy_bytes(dst, linear_at, src, tiled_at, len);
        } else {
            copy_bytes(dst, tiled_at, src, linear_at, len);
        }
    };
    for (uint32_t z = 0; z < depth; ++z) {
        const auto [s, inner] = split(first + z);
        const uint64_t base = uint64_t(s) * slice_size + m.offset;
        for (uint32_t y = 0; y < m.height; ++y) {
            const size_t linear_row = size_t(z) * depth_pitch + size_t(y) * row_pitch;
            if (is_linear) {
                const uint64_t tiled_row = base + uint64_t(y) * uint64_t(m.pitch) * uint64_t(n);
                copy(size_t(tiled_row), linear_row, bytes);
            } else {
                const size_t tiled_row = size_t(base + row(m, y, inner));
                for (const Run& r : runs) {
                    copy(tiled_row + r.tiled, linear_row + r.linear, r.len);
                }
            }
        }
    }
    return {};
}

std::optional<Format> format(uint32_t dxgi) {
    auto in = [&](uint32_t lo, uint32_t hi) { return dxgi >= lo && dxgi <= hi; };
    Format f;
    if (in(1, 4)) {
        f = {16, 1, false};
    } else if (in(9, 18)) {
        f = {8, 1, false};
    } else if (in(19, 22) || in(44, 47)) {
        f = {4, 1, true};
    } else if (in(23, 43) || dxgi == 67 || in(87, 93) || dxgi == 116 || dxgi == 117) {
        f = {4, 1, false};
    } else if (in(48, 59) || dxgi == 85 || dxgi == 86 || dxgi == 115) {
        f = {2, 1, false};
    } else if (in(118, 120)) {
        f = {2, 1, true};
    } else if (in(60, 65)) {
        f = {1, 1, false};
    } else if (in(70, 72) || in(79, 81)) {
        f = {8, 4, false};
    } else if (in(73, 78) || in(82, 84) || in(94, 99)) {
        f = {16, 4, false};
    } else {
        return std::nullopt;
    }
    return f;
}

Result<Texture> Texture::create(const TextureDesc& desc) {
    auto f = format(desc.format);
    if (!f) {
        return std::unexpected(Error::Invalid);
    }
    const uint32_t depth3d = desc.dimension == Dimension::Tex3d ? desc.depth_or_array : 1;
    uint32_t mips = desc.mips;
    if (mips == 0) {
        mips = 32 - uint32_t(std::countl_zero(std::max({desc.width, desc.height, depth3d, 1u})));
    }
    auto plane = [&](uint32_t bytes) {
        Desc d;
        d.dimension = desc.dimension;
        d.width = desc.width;
        d.height = desc.height;
        d.depth = desc.depth_or_array;
        d.mips = mips;
        d.element_bytes = bytes;
        d.block = f->block;
        d.samples = std::max(desc.samples, 1u);
        d.swizzle = desc.swizzle;
        return d;
    };
    auto first = Layout::create(plane(f->bytes));
    if (!first) {
        return std::unexpected(first.error());
    }
    Texture t;
    t.planes.push_back(Plane{0, false, std::move(*first)});
    if (f->stencil) {
        auto layout = Layout::create(plane(1));
        if (!layout) {
            return std::unexpected(layout.error());
        }
        const uint64_t offset = next_multiple_of(t.planes[0].layout.size, layout->alignment);
        t.planes.push_back(Plane{offset, true, std::move(*layout)});
    }
    const Plane& last = t.planes.back();
    t.size = last.offset + last.layout.size;
    t.alignment = 1;
    bool any = false;
    for (const auto& p : t.planes) {
        t.alignment = any ? std::max(t.alignment, p.layout.alignment) : p.layout.alignment;
        any = true;
    }
    return t;
}

}  // namespace larp::formats::texture
