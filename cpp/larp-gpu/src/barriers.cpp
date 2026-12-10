#include <larp/gpu/barriers.hpp>

#include <limits>

namespace larp::gpu {
namespace {

constexpr UINT displayed_layout = 31;

D3D12_BARRIER_SYNC with_copy(D3D12_BARRIER_SYNC sync) {
    return (sync & D3D12_BARRIER_SYNC_ALL) || sync == D3D12_BARRIER_SYNC_NONE
        ? sync : sync | D3D12_BARRIER_SYNC_COPY;
}

bool valid_subresource(std::array<UINT, 3> shape, UINT subresource) {
    const auto [mips, slices, planes] = shape;
    constexpr UINT max = (std::numeric_limits<UINT>::max)();
    if (mips == 0 || slices == 0 || mips > max / slices) return false;
    const UINT plane_size = mips * slices;
    return planes <= max / plane_size && subresource < plane_size * planes;
}

bool within(UINT value, UINT first, UINT count) {
    constexpr UINT max = (std::numeric_limits<UINT>::max)();
    return value >= first && value < (count > max - first ? max : first + count);
}

} // namespace

TextureBarrierSide translate_texture_barrier_side(
    UINT title_layout, D3D12_BARRIER_ACCESS access, D3D12_BARRIER_SYNC sync, bool depth_unordered) {
    if (title_layout == displayed_layout) {
        return {D3D12_BARRIER_LAYOUT_COMMON, D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_SYNC_ALL};
    }

    auto layout = static_cast<D3D12_BARRIER_LAYOUT>(title_layout);
    if (layout == D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS && depth_unordered) {
        if (access == D3D12_BARRIER_ACCESS_NO_ACCESS) return {D3D12_BARRIER_LAYOUT_COMMON, access, sync};
        return {D3D12_BARRIER_LAYOUT_COMMON, D3D12_BARRIER_ACCESS_COMMON, with_copy(sync)};
    }
    if (layout == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE) layout = D3D12_BARRIER_LAYOUT_GENERIC_READ;
    if ((layout == D3D12_BARRIER_LAYOUT_GENERIC_READ || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ) &&
        access != D3D12_BARRIER_ACCESS_NO_ACCESS && (access & D3D12_BARRIER_ACCESS_SHADER_RESOURCE)) {
        return {layout, access | D3D12_BARRIER_ACCESS_COPY_SOURCE, with_copy(sync)};
    }
    return {layout, access, sync};
}

D3D12_BARRIER_LAYOUT initial_texture_layout(UINT title_layout, bool depth_unordered) {
    const auto side = translate_texture_barrier_side(
        title_layout, D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_SYNC_ALL, depth_unordered);
    return side.layout == D3D12_BARRIER_LAYOUT_UNDEFINED ? D3D12_BARRIER_LAYOUT_COMMON : side.layout;
}

D3D12_BARRIER_LAYOUT legacy_texture_layout(UINT title_state) {
    constexpr UINT texture_mask = 0x01ff'ffff &
        ~(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER |
          D3D12_RESOURCE_STATE_STREAM_OUT | D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    const UINT state = title_state & texture_mask;
    switch (state) {
    case D3D12_RESOURCE_STATE_COMMON: return D3D12_BARRIER_LAYOUT_COMMON;
    case D3D12_RESOURCE_STATE_RENDER_TARGET: return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
    case D3D12_RESOURCE_STATE_UNORDERED_ACCESS: return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
    case D3D12_RESOURCE_STATE_DEPTH_WRITE: return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
    case D3D12_RESOURCE_STATE_DEPTH_READ: return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ;
    case D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE:
    case D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE:
    case D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE: return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
    case D3D12_RESOURCE_STATE_COPY_DEST: return D3D12_BARRIER_LAYOUT_COPY_DEST;
    case D3D12_RESOURCE_STATE_COPY_SOURCE: return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
    case D3D12_RESOURCE_STATE_RESOLVE_DEST: return D3D12_BARRIER_LAYOUT_RESOLVE_DEST;
    case D3D12_RESOURCE_STATE_RESOLVE_SOURCE: return D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE;
    case D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE: return D3D12_BARRIER_LAYOUT_SHADING_RATE_SOURCE;
    default:
        return (state & D3D12_RESOURCE_STATE_DEPTH_READ)
            ? D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ : D3D12_BARRIER_LAYOUT_GENERIC_READ;
    }
}

bool texture_layout_holds(D3D12_BARRIER_LAYOUT layout, D3D12_BARRIER_ACCESS access) {
    switch (access) {
    case D3D12_BARRIER_ACCESS_SHADER_RESOURCE:
        return layout == D3D12_BARRIER_LAYOUT_COMMON || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON ||
               layout == D3D12_BARRIER_LAYOUT_GENERIC_READ || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ ||
               layout == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE;
    case D3D12_BARRIER_ACCESS_COPY_SOURCE:
        return layout == D3D12_BARRIER_LAYOUT_COMMON || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON ||
               layout == D3D12_BARRIER_LAYOUT_GENERIC_READ || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ ||
               layout == D3D12_BARRIER_LAYOUT_COPY_SOURCE || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE;
    case D3D12_BARRIER_ACCESS_COPY_DEST:
        return layout == D3D12_BARRIER_LAYOUT_COMMON || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON ||
               layout == D3D12_BARRIER_LAYOUT_COPY_DEST || layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST;
    default:
        return false;
    }
}

bool subresource_in_range(std::array<UINT, 3> shape, D3D12_BARRIER_SUBRESOURCE_RANGE range, UINT subresource) {
    if (!valid_subresource(shape, subresource)) return false;
    if (range.NumMipLevels == 0) {
        return range.IndexOrFirstMipLevel == (std::numeric_limits<UINT>::max)() ||
               range.IndexOrFirstMipLevel == subresource;
    }

    const UINT mip = subresource % shape[0];
    const UINT slice = (subresource / shape[0]) % shape[1];
    const UINT plane = subresource / (shape[0] * shape[1]);
    return within(mip, range.IndexOrFirstMipLevel, range.NumMipLevels) &&
           within(slice, range.FirstArraySlice, range.NumArraySlices) &&
           within(plane, range.FirstPlane, range.NumPlanes);
}

std::optional<D3D12_BARRIER_LAYOUT> resolve_subresource_layout(
    std::array<UINT, 3> shape, D3D12_BARRIER_LAYOUT initial,
    std::span<const SubresourceLayout> entries, UINT subresource) {
    if (!valid_subresource(shape, subresource)) return std::nullopt;
    auto layout = initial;
    for (const auto& entry : entries) {
        if (subresource_in_range(shape, entry.range, subresource)) layout = entry.layout;
    }
    return layout;
}

std::array<D3D12_TEXTURE_BARRIER, 2> bracket_texture(
    ID3D12Resource& resource, D3D12_BARRIER_SUBRESOURCE_RANGE range,
    D3D12_BARRIER_LAYOUT layout, D3D12_BARRIER_ACCESS access) {
    auto target = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
    auto use_sync = D3D12_BARRIER_SYNC_COPY;
    if (access == D3D12_BARRIER_ACCESS_COPY_DEST) target = D3D12_BARRIER_LAYOUT_COPY_DEST;
    if (access == D3D12_BARRIER_ACCESS_SHADER_RESOURCE) {
        target = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
        use_sync = D3D12_BARRIER_SYNC_ALL_SHADING;
    }
    const bool undefined = layout == D3D12_BARRIER_LAYOUT_UNDEFINED;
    const auto held = undefined ? D3D12_BARRIER_ACCESS_NO_ACCESS : D3D12_BARRIER_ACCESS_COMMON;
    const auto sync = undefined ? D3D12_BARRIER_SYNC_NONE : D3D12_BARRIER_SYNC_ALL;
    return {{
        {sync, use_sync, held, access, layout, target, &resource, range, D3D12_TEXTURE_BARRIER_FLAG_NONE},
        {use_sync, sync, access, held, target, layout, &resource, range, D3D12_TEXTURE_BARRIER_FLAG_NONE},
    }};
}

} // namespace larp::gpu
