#pragma once

#include <larp/gpu/cardmem.hpp>

namespace larp::gpu {

struct TextureHeapUsage {
    UINT64 heap_bytes;
    UINT64 allocation_bytes;
};

struct PlacedTexture {
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    UINT64 bytes;
    UINT64 small_alignment_saved;
    bool grew_past_target;
    bool dedicated_heap;
    bool small_alignment;
};

inline constexpr UINT64 texture_heap_block_size = UINT64{64} << 20;

// The allocator belongs to the first host device and lives for the process.
// The resource holds its allocation until the last COM reference is released.
[[nodiscard]] std::expected<PlacedTexture, HRESULT> place_streamed_texture(
    const Host& host, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
    std::optional<CardMemoryFigures> figures, UINT64 heap_bytes_at_sample);

[[nodiscard]] std::optional<TextureHeapUsage> texture_heap_usage(const Host& host);

} // namespace larp::gpu
