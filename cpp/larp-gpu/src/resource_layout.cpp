#include <larp/gpu/resource_layout.hpp>

#include <larp/formats/texture.hpp>

#include <algorithm>
#include <bit>
#include <limits>

namespace larp::gpu::resource {
namespace {

namespace texture = larp::formats::texture;
constexpr UINT64 kib_64 = UINT64{64} << 10;
constexpr UINT64 mib_4 = UINT64{4} << 20;
constexpr UINT64 invalid_size = (std::numeric_limits<UINT64>::max)();
constexpr UINT uint_max = (std::numeric_limits<UINT>::max)();

bool in(UINT value, UINT first, UINT last) { return value >= first && value <= last; }

struct Element {
    UINT64 bytes;
    UINT64 texels;
};

std::optional<Element> element(UINT format) {
    if (in(format, 1, 4)) return Element{16, 1};
    if (in(format, 5, 8)) return Element{12, 1};
    if (in(format, 9, 22)) return Element{8, 1};
    if (in(format, 23, 47) || format == 67 || in(format, 87, 93) ||
        format == 116 || format == 117 || format == 189 || format == 191) return Element{4, 1};
    if (in(format, 118, 120)) return Element{3, 1};
    if (in(format, 48, 59) || format == 68 || format == 69 ||
        format == 85 || format == 86 || format == 115) return Element{2, 1};
    if (in(format, 60, 65) || format == 190) return Element{1, 1};
    if (in(format, 70, 72) || in(format, 79, 81)) return Element{8, 4};
    if (in(format, 73, 78) || in(format, 82, 84) || in(format, 94, 99)) return Element{16, 4};
    return std::nullopt;
}

UINT64 ceil_div(UINT64 value, UINT64 divisor) {
    return value / divisor + static_cast<UINT64>(value % divisor != 0);
}

std::optional<UINT64> align_to(UINT64 value, UINT64 alignment) {
    const UINT64 remainder = value % alignment;
    const UINT64 padding = remainder == 0 ? 0 : alignment - remainder;
    if (padding > invalid_size - value) return std::nullopt;
    return value + padding;
}

bool multiply(UINT64& value, UINT64 factor) {
    if (factor != 0 && value > invalid_size / factor) return false;
    value *= factor;
    return true;
}

UINT mip_count(const ResourceDesc& desc) {
    if (desc.mip_levels != 0) return desc.mip_levels;
    const UINT64 depth = desc.dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? desc.depth_or_array_size : 1;
    return static_cast<UINT>(std::bit_width((std::max)({desc.width, UINT64{desc.height}, depth, UINT64{1}})));
}

UINT64 mip_size(UINT64 size, UINT mip) {
    return mip >= 64 ? 1 : (std::max)(UINT64{1}, size >> mip);
}

std::optional<texture::Texture> texture_layout(const ResourceDesc& desc) {
    if (desc.width > uint_max) return std::nullopt;
    texture::Dimension dimension;
    switch (desc.dimension) {
    case D3D12_RESOURCE_DIMENSION_TEXTURE1D: dimension = texture::Dimension::Tex1d; break;
    case D3D12_RESOURCE_DIMENSION_TEXTURE2D: dimension = texture::Dimension::Tex2d; break;
    case D3D12_RESOURCE_DIMENSION_TEXTURE3D: dimension = texture::Dimension::Tex3d; break;
    default: return std::nullopt;
    }

    auto swizzle = texture::Swizzle::LINEAR;
    if (desc.layout == 0 && dimension != texture::Dimension::Tex1d) {
        if (desc.flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) swizzle = texture::Swizzle::SW_64KB_Z_X;
        else if (desc.flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) swizzle = texture::Swizzle::SW_64KB_R_X;
        else swizzle = texture::Swizzle::SW_4KB_S;
    } else if ((desc.layout & ~0xffu) == 0x100u) {
        swizzle = texture::Swizzle{desc.layout & 0xff};
    } else if (desc.layout != 0 && desc.layout != 1) {
        return std::nullopt;
    }

    auto made = texture::Texture::create({dimension, static_cast<UINT>(desc.width), desc.height,
        desc.depth_or_array_size, desc.mip_levels, desc.format, (std::max)(desc.sample_count, 1u), swizzle});
    if (!made) return std::nullopt;
    return std::move(*made);
}

std::optional<UINT64> packed_size(const ResourceDesc& desc) {
    if (desc.dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return desc.width;
    const auto format = element(desc.format);
    if (!format) return std::nullopt;

    const bool volume = desc.dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    UINT64 chain = 0;
    for (UINT mip = 0; mip < (std::min)(mip_count(desc), 64u); ++mip) {
        auto bytes = ceil_div(mip_size(desc.width, mip), format->texels);
        if (!multiply(bytes, ceil_div(mip_size(desc.height, mip), format->texels)) ||
            !multiply(bytes, mip_size(volume ? desc.depth_or_array_size : 1, mip)) ||
            !multiply(bytes, format->bytes) || bytes > invalid_size - chain) return std::nullopt;
        chain += bytes;
    }
    if (!multiply(chain, volume ? 1 : desc.depth_or_array_size) ||
        !multiply(chain, (std::max)(desc.sample_count, 1u))) return std::nullopt;
    return chain;
}

struct UploadFootprint {
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout;
    UINT rows;
    UINT64 row_size;
};

std::optional<UploadFootprint> upload_footprint(const ResourceDesc& desc, UINT subresource) {
    if (desc.dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        const auto pitch = align_to(desc.width, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        if (subresource != 0 || !pitch || *pitch > uint_max) return std::nullopt;
        return UploadFootprint{{0, {DXGI_FORMAT_UNKNOWN, static_cast<UINT>(desc.width), 1, 1, static_cast<UINT>(*pitch)}},
                               1, desc.width};
    }

    const bool volume = desc.dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    const UINT mips = mip_count(desc);
    const UINT mip = subresource % mips;
    if (subresource / mips >= (volume ? 1u : (std::max)(static_cast<UINT>(desc.depth_or_array_size), 1u))) {
        return std::nullopt;
    }
    const auto format = element(desc.format);
    if (!format) return std::nullopt;
    const auto width = align_to(mip_size(desc.width, mip), format->texels);
    const auto height = align_to(mip_size(desc.height, mip), format->texels);
    if (!width || !height || *width > uint_max || *height > uint_max) return std::nullopt;

    const UINT64 row_size = *width / format->texels * format->bytes;
    const auto pitch = align_to(row_size, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    if (!pitch || *pitch > uint_max) return std::nullopt;
    const auto depth = volume ? static_cast<UINT>(mip_size(desc.depth_or_array_size, mip)) : 1u;
    return UploadFootprint{
        {0, {static_cast<DXGI_FORMAT>(desc.format), static_cast<UINT>(*width),
             static_cast<UINT>(*height), depth, static_cast<UINT>(*pitch)}},
        static_cast<UINT>(*height / format->texels), row_size};
}

std::optional<UINT64> place_upload(UploadFootprint& item, UINT64 end) {
    const auto offset = align_to(end, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    if (!offset) return std::nullopt;
    UINT64 tail = UINT64{item.rows} * item.layout.Footprint.Depth;
    if (tail != 0) --tail;
    if (!multiply(tail, item.layout.Footprint.RowPitch) || item.row_size > invalid_size - tail ||
        tail + item.row_size > invalid_size - *offset) return std::nullopt;
    item.layout.Offset = *offset;
    return *offset + tail + item.row_size;
}

template<class GetDesc>
D3D12_RESOURCE_ALLOCATION_INFO place(UINT count, GetDesc get_desc, D3D12_RESOURCE_ALLOCATION_INFO1* each) {
    D3D12_RESOURCE_ALLOCATION_INFO total{0, kib_64};
    for (UINT index = 0; index < count; ++index) {
        const auto item = footprint(get_desc(index));
        const auto offset = item ? align_to(total.SizeInBytes, item->Alignment) : std::nullopt;
        if (!item || !offset || item->SizeInBytes > invalid_size - *offset) {
            if (each) each[index] = {invalid_size, 0, invalid_size};
            return {invalid_size, 0};
        }
        if (each) each[index] = {*offset, item->Alignment, item->SizeInBytes};
        total.SizeInBytes = *offset + item->SizeInBytes;
        total.Alignment = (std::max)(total.Alignment, item->Alignment);
    }
    return total;
}

} // namespace

std::optional<D3D12_RESOURCE_ALLOCATION_INFO> footprint(const ResourceDesc& desc) {
    if (desc.dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (const auto texture = texture_layout(desc)) {
            const auto alignment = (std::max)(desc.alignment, texture->alignment);
            if (!std::has_single_bit(alignment)) return std::nullopt;
            const auto size = align_to(texture->size, alignment);
            if (!size) return std::nullopt;
            return D3D12_RESOURCE_ALLOCATION_INFO{*size, alignment};
        }
    }

    const auto bytes = packed_size(desc);
    if (!bytes || *bytes == 0) return std::nullopt;
    const auto alignment = (std::max)(desc.alignment, desc.sample_count > 1 ? mib_4 : kib_64);
    if (!std::has_single_bit(alignment)) return std::nullopt;
    const auto size = align_to(*bytes, kib_64);
    if (!size) return std::nullopt;
    return D3D12_RESOURCE_ALLOCATION_INFO{*size, alignment};
}

D3D12_RESOURCE_ALLOCATION_INFO* WINAPI allocation_info(
    D3D12_RESOURCE_ALLOCATION_INFO* out, const object::Object*, UINT, UINT count, const ResourceDesc* descs) {
    if (out) *out = place(descs ? count : 0, [&](UINT index) -> const ResourceDesc& { return descs[index]; }, nullptr);
    return out;
}

D3D12_RESOURCE_ALLOCATION_INFO* WINAPI allocation_info2(
    D3D12_RESOURCE_ALLOCATION_INFO* out, const object::Object*, UINT, UINT count,
    const ResourceDesc1* descs, D3D12_RESOURCE_ALLOCATION_INFO1* each) {
    if (out) *out = place(descs ? count : 0, [&](UINT index) -> const ResourceDesc& { return descs[index].desc; }, each);
    return out;
}

D3D12_HEAP_PROPERTIES* WINAPI custom_heap_properties(
    D3D12_HEAP_PROPERTIES* out, const object::Object*, UINT nodes, UINT kind) {
    const auto mask = (std::max)(1u, nodes);
    auto pages = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    if (kind == D3D12_HEAP_TYPE_DEFAULT) pages = D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    if (kind == D3D12_HEAP_TYPE_UPLOAD || kind == D3D12_HEAP_TYPE_READBACK) pages = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
    if (out) {
        *out = {D3D12_HEAP_TYPE_CUSTOM, pages,
                pages == D3D12_CPU_PAGE_PROPERTY_UNKNOWN ? D3D12_MEMORY_POOL_UNKNOWN : D3D12_MEMORY_POOL_L0, mask, mask};
    }
    return out;
}

void WINAPI copyable_footprints(const object::Object*, const ResourceDesc* desc, UINT first, UINT count,
                                UINT64 base, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* rows,
                                UINT64* row_sizes, UINT64* total) {
    constexpr UploadFootprint invalid{{invalid_size, {}}, uint_max, invalid_size};
    bool known = desc != nullptr;
    auto end = base;
    for (UINT index = 0; index < count; ++index) {
        auto item = desc && index <= uint_max - first ? upload_footprint(*desc, first + index) : std::nullopt;
        const auto next = item ? place_upload(*item, end) : std::nullopt;
        if (!next) known = false;
        else end = *next;
        const auto& value = next ? *item : invalid;
        if (layouts) layouts[index] = value.layout;
        if (rows) rows[index] = value.rows;
        if (row_sizes) row_sizes[index] = value.row_size;
    }
    if (total) *total = known ? end - base : invalid_size;
}

} // namespace larp::gpu::resource
