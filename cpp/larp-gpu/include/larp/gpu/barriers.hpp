#pragma once

#include <d3d12.h>

#include <array>
#include <optional>
#include <span>

namespace larp::gpu {

struct TextureBarrierSide {
    D3D12_BARRIER_LAYOUT layout;
    D3D12_BARRIER_ACCESS access;
    D3D12_BARRIER_SYNC sync;
};

struct SubresourceLayout {
    D3D12_BARRIER_SUBRESOURCE_RANGE range;
    D3D12_BARRIER_LAYOUT layout;
};

[[nodiscard]] TextureBarrierSide translate_texture_barrier_side(
    UINT title_layout, D3D12_BARRIER_ACCESS access, D3D12_BARRIER_SYNC sync, bool depth_unordered);
[[nodiscard]] D3D12_BARRIER_LAYOUT initial_texture_layout(UINT title_layout, bool depth_unordered);
[[nodiscard]] D3D12_BARRIER_LAYOUT legacy_texture_layout(UINT title_state);
[[nodiscard]] bool texture_layout_holds(D3D12_BARRIER_LAYOUT layout, D3D12_BARRIER_ACCESS access);

// Shape is ordered as mip levels, array slices, then planes.
[[nodiscard]] bool subresource_in_range(
    std::array<UINT, 3> shape, D3D12_BARRIER_SUBRESOURCE_RANGE range, UINT subresource);
[[nodiscard]] std::optional<D3D12_BARRIER_LAYOUT> resolve_subresource_layout(
    std::array<UINT, 3> shape, D3D12_BARRIER_LAYOUT initial,
    std::span<const SubresourceLayout> entries, UINT subresource);

// The resource must remain alive through execution of the recorded barriers.
[[nodiscard]] std::array<D3D12_TEXTURE_BARRIER, 2> bracket_texture(
    ID3D12Resource& resource, D3D12_BARRIER_SUBRESOURCE_RANGE range,
    D3D12_BARRIER_LAYOUT layout, D3D12_BARRIER_ACCESS access);

} // namespace larp::gpu
