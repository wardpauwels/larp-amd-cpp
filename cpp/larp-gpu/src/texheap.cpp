#include <larp/gpu/texheap.hpp>

#include <atomic>

struct Heaps;

extern "C" HRESULT larp_d3d12ma_create(ID3D12Device*, IDXGIAdapter*, UINT64, Heaps**);
extern "C" HRESULT larp_d3d12ma_texture(
    Heaps*, ID3D12Device*, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, BOOL,
    ID3D12Resource**, UINT64*, UINT32*, UINT64*);
extern "C" void larp_d3d12ma_bytes(Heaps*, UINT64*, UINT64*);

namespace larp::gpu {
namespace {

struct Allocator {
    ID3D12Device* device;
    Heaps* heaps;
};

std::atomic<const Allocator*> active{nullptr};

std::expected<const Allocator*, HRESULT> allocator(const Host& host) {
    if (!host.device || !host.adapter) return std::unexpected(E_INVALIDARG);

    // D3D12MA and the pools must outlive the private allocation reference
    // held by every placed resource. The Rust backend also keeps them for
    // the life of the process.
    static const auto made = [&]() -> std::expected<Allocator, HRESULT> {
        Heaps* heaps = nullptr;
        const HRESULT hr = larp_d3d12ma_create(
            host.device.Get(), host.adapter.Get(), texture_heap_block_size, &heaps);
        if (FAILED(hr)) return std::unexpected(hr);
        return Allocator{host.device.Get(), heaps};
    }();
    if (!made) return std::unexpected(made.error());
    if (made->device != host.device.Get()) return std::unexpected(E_INVALIDARG);

    active.store(&*made, std::memory_order_release);
    return &*made;
}

TextureHeapUsage usage(Heaps* heaps) {
    TextureHeapUsage result{};
    larp_d3d12ma_bytes(heaps, &result.heap_bytes, &result.allocation_bytes);
    return result;
}

} // namespace

std::expected<PlacedTexture, HRESULT> place_streamed_texture(
    const Host& host, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
    std::optional<CardMemoryFigures> figures, UINT64 heap_bytes_at_sample) {
    const auto selected = allocator(host);
    if (!selected) return std::unexpected(selected.error());

    auto* heaps = (*selected)->heaps;
    const bool grow = !figures || figures->may_grow(
        heap_bytes_at_sample, usage(heaps).heap_bytes, texture_heap_block_size);
    PlacedTexture result{};
    UINT32 how = 0;
    const HRESULT hr = larp_d3d12ma_texture(
        heaps, host.device.Get(), &desc, state, grow ? TRUE : FALSE,
        result.resource.GetAddressOf(), &result.bytes, &how, &result.small_alignment_saved);
    if (FAILED(hr)) return std::unexpected(hr);
    if (!result.resource) return std::unexpected(E_FAIL);

    result.grew_past_target = (how & 3u) == 1;
    result.dedicated_heap = (how & 3u) == 2;
    result.small_alignment = (how & 4u) != 0;
    return result;
}

std::optional<TextureHeapUsage> texture_heap_usage(const Host& host) {
    const auto* allocator_state = active.load(std::memory_order_acquire);
    if (!allocator_state || allocator_state->device != host.device.Get()) return std::nullopt;
    return usage(allocator_state->heaps);
}

} // namespace larp::gpu
