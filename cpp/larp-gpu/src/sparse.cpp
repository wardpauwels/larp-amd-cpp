#include <larp/gpu/sparse.hpp>

#include "sparse_internal.hpp"

#include <D3D12MemAlloc.h>
#include <larp/tracy/tracy.hpp>

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <vector>

namespace larp::gpu::sparse {
namespace {

using Clock = std::chrono::steady_clock;
using Microsoft::WRL::ComPtr;
constexpr auto idle_delay = std::chrono::seconds(2);
constexpr auto maximum_u32 = (std::numeric_limits<UINT>::max)();
constexpr auto maximum_u64 = (std::numeric_limits<UINT64>::max)();

struct Chunk {
    ComPtr<D3D12MA::Allocation> memory;
    UINT users = 0;
    bool mapped = false;
    Clock::time_point idle_since{};
};

struct Entry {
    ComPtr<ID3D12Resource> resource;
    UINT tiles_per_chunk;
    bool ended = false;
    std::map<UINT, Chunk> chunks;
};

bool whole_buffers_requested() {
    SetLastError(ERROR_SUCCESS);
    return GetEnvironmentVariableW(L"LARP_RT_WHOLE", nullptr, 0) != 0 || GetLastError() == ERROR_SUCCESS;
}

D3D12_TILED_RESOURCES_TIER read_tier(ID3D12Device& device) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    if (whole_buffers_requested() ||
        FAILED(device.CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))) {
        return D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
    }
    return options.TiledResourcesTier;
}

struct Mapping {
    Entry* buffer;
    UINT chunk;
    ID3D12Heap* heap;
    UINT heap_tile;
};

std::pair<UINT, UINT> tile_range(const Mapping& mapping) {
    const auto tiles = mapping.buffer->tiles_per_chunk;
    return {mapping.chunk * tiles, tiles};
}

void update(ID3D12CommandQueue& queue, const Mapping& mapping) {
    const auto [first, count] = tile_range(mapping);
    const D3D12_TILED_RESOURCE_COORDINATE coordinate{first, 0, 0, 0};
    D3D12_TILE_REGION_SIZE region{};
    region.NumTiles = count;
    const auto flag = mapping.heap ? D3D12_TILE_RANGE_FLAG_NONE : D3D12_TILE_RANGE_FLAG_NULL;
    queue.UpdateTileMappings(mapping.buffer->resource.Get(), 1, &coordinate, &region, mapping.heap, 1, &flag,
                             &mapping.heap_tile, &count, D3D12_TILE_MAPPING_FLAG_NONE);
}

} // namespace

class Registry {
public:
    explicit Registry(const Host& host)
        : device(host.device), adapter(host.adapter), direct(host.direct.queue), fence(host.tiles_fence),
          tier(read_tier(*device.Get())) {}

    HRESULT install(ID3D12Resource* resource, UINT tiles_per_chunk) {
        try {
            const std::scoped_lock lock(mutex);
            entries.emplace(resource, Entry{ComPtr<ID3D12Resource>(resource), tiles_per_chunk, false, {}});
            return S_OK;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT take(ID3D12Resource* resource, UINT first, UINT last) {
        try {
            const std::scoped_lock lock(mutex);
            if (FAILED(failure)) return failure;
            auto& entry = entries.at(resource);
            std::map<UINT, Chunk> new_chunks;
            for (UINT index = first;; ++index) {
                const auto existing = entry.chunks.find(index);
                if (existing == entry.chunks.end()) {
                    auto allocation = allocate(entry.tiles_per_chunk);
                    if (!allocation) return allocation.error();
                    new_chunks.emplace(index, Chunk{std::move(*allocation)});
                } else if (existing->second.users == maximum_u32) {
                    return E_OUTOFMEMORY;
                }
                if (index == last) break;
            }
            pending = pending || !new_chunks.empty();
            entry.chunks.merge(new_chunks);
            for (auto item = entry.chunks.lower_bound(first); item != entry.chunks.end() && item->first <= last; ++item) {
                ++item->second.users;
            }
            return S_OK;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
    }

    void give(ID3D12Resource* resource, UINT first, UINT last) {
        const std::scoped_lock lock(mutex);
        // Keep backing memory pinned when a submitted mapping could not be confirmed.
        if (FAILED(failure)) return;
        auto& chunks = entries.at(resource).chunks;
        const auto now = Clock::now();
        for (auto item = chunks.lower_bound(first); item != chunks.end() && item->first <= last;) {
            auto& chunk = item->second;
            if (--chunk.users == 0) {
                if (!chunk.mapped) {
                    item = chunks.erase(item);
                    continue;
                }
                chunk.idle_since = now;
                next_idle = (std::min)(next_idle, now + idle_delay);
            }
            ++item;
        }
    }

    void close(ID3D12Resource* resource) {
        const std::scoped_lock lock(mutex);
        const auto entry = entries.find(resource);
        if (entry == entries.end() || FAILED(failure)) return;
        auto& buffer = entry->second;
        std::erase_if(buffer.chunks, [](const auto& item) { return !item.second.mapped; });
        if (buffer.chunks.empty()) entries.erase(entry);
        else {
            buffer.ended = true;
            pending = true;
        }
    }

    Residency count(ID3D12Resource* resource) const {
        const std::scoped_lock lock(mutex);
        const auto& chunks = entries.at(resource).chunks;
        const auto mapped = std::count_if(chunks.begin(), chunks.end(), [](const auto& item) {
            return item.second.mapped;
        });
        return {static_cast<UINT>(chunks.size()), static_cast<UINT>(mapped)};
    }

    HRESULT send() {
        const auto zone = LARP_TRACY_ZONE_FINE("sparse: send tile mappings");
        try {
            const std::scoped_lock lock(mutex);
            if (FAILED(failure)) return failure;
            const auto now = Clock::now();
            if (!pending && now < next_idle) return S_OK;
            auto next_check = (Clock::time_point::max)();
            std::vector<Mapping> maps, unmaps;
            for (auto& [resource, buffer] : entries) {
                for (auto& [index, chunk] : buffer.chunks) {
                    if (!chunk.mapped) {
                        auto& allocation = *chunk.memory.Get();
                        maps.push_back({&buffer, index, allocation.GetHeap(),
                                        static_cast<UINT>(allocation.GetOffset() / tile_size)});
                    } else if (buffer.ended || chunk.users == 0) {
                        const auto due = chunk.idle_since + idle_delay;
                        if (!buffer.ended && due > now) {
                            next_check = (std::min)(next_check, due);
                            continue;
                        }
                        unmaps.push_back({&buffer, index, nullptr, 0});
                    }
                }
            }
            pending = false;
            next_idle = next_check;
            if (maps.empty() && unmaps.empty()) return S_OK;

            const auto completed = fence->GetCompletedValue();
            if (completed >= maximum_u64 - 1) return failure = DXGI_ERROR_DEVICE_REMOVED;
            for (const auto& mapping : unmaps) update(*direct.Get(), mapping);
            for (const auto& mapping : maps) update(*direct.Get(), mapping);
            const auto target = completed + 1;
            auto hr = direct->Signal(fence.Get(), target);
            if (SUCCEEDED(hr)) hr = fence->SetEventOnCompletion(target, nullptr);
            if (FAILED(hr)) return failure = hr;
            if (fence->GetCompletedValue() == maximum_u64) return failure = DXGI_ERROR_DEVICE_REMOVED;

            for (const auto& mapping : maps) mapping.buffer->chunks.at(mapping.chunk).mapped = true;
            for (const auto& mapping : unmaps) mapping.buffer->chunks.erase(mapping.chunk);
            std::erase_if(entries, [](const auto& item) { return item.second.ended; });
            return S_OK;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
    }

    const ComPtr<ID3D12Device> device;
    const ComPtr<IDXGIAdapter> adapter;
    const ComPtr<ID3D12CommandQueue> direct;
    const ComPtr<ID3D12Fence> fence;
    const D3D12_TILED_RESOURCES_TIER tier;

private:
    std::expected<ComPtr<D3D12MA::Allocation>, HRESULT> allocate(UINT tiles) {
        if (!allocator) {
            D3D12MA::ALLOCATOR_DESC desc{};
            desc.pDevice = device.Get();
            desc.pAdapter = adapter.Get();
            const auto hr = D3D12MA::CreateAllocator(&desc, allocator.GetAddressOf());
            if (FAILED(hr)) return std::unexpected(hr);
        }

        D3D12MA::ALLOCATION_DESC desc{};
        desc.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        desc.ExtraHeapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
        const D3D12_RESOURCE_ALLOCATION_INFO info{tiles * tile_size, tile_size};
        ComPtr<D3D12MA::Allocation> allocation;
        const auto hr = allocator->AllocateMemory(&desc, &info, allocation.GetAddressOf());
        if (FAILED(hr)) return std::unexpected(hr);
        if (!allocation->GetHeap() || allocation->GetOffset() / tile_size > maximum_u32 - tiles) {
            return std::unexpected(E_FAIL);
        }
        return allocation;
    }

    mutable std::mutex mutex;
    HRESULT failure = S_OK;
    bool pending = false;
    Clock::time_point next_idle = (Clock::time_point::max)();
    ComPtr<D3D12MA::Allocator> allocator;
    std::map<ID3D12Resource*, Entry> entries;
};

std::optional<UINT64> round_up_to_chunk(UINT64 size, UINT64 chunk) {
    if (chunk == 0) return std::nullopt;
    size = (std::max)(UINT64{1}, size);
    const auto remaining = size % chunk;
    if (remaining == 0) return size;
    const auto extra = chunk - remaining;
    if (extra > maximum_u64 - size) return std::nullopt;
    return size + extra;
}

std::optional<std::pair<UINT, UINT>> span_chunks(UINT64 width, UINT64 chunk, UINT64 at, UINT64 len) {
    if (chunk == 0 || at >= width) return std::nullopt;
    const auto end = at + (std::min)((std::max)(UINT64{1}, len), width - at);
    return std::pair{static_cast<UINT>(at / chunk), static_cast<UINT>((end - 1) / chunk)};
}

std::expected<std::shared_ptr<Registry>, HRESULT> create_registry(const Host& host) {
    try {
        return std::make_shared<Registry>(host);
    } catch (const std::bad_alloc&) {
        return std::unexpected(E_OUTOFMEMORY);
    }
}

HRESULT flush(Registry& registry) { return registry.send(); }

D3D12_TILED_RESOURCES_TIER tiled_tier(const Host& host) {
    return host.direct.sparse ? host.direct.sparse->tier : D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
}

std::expected<std::shared_ptr<Buffer>, HRESULT> Buffer::create(
    const Host& host, UINT64 size, UINT64 chunk, D3D12_RESOURCE_STATES state, BufferClass kind) {
    const auto width = round_up_to_chunk(size, chunk);
    if (!width || chunk % tile_size != 0 || *width / tile_size > maximum_u32) return std::unexpected(E_INVALIDARG);

    auto registry = host.direct.sparse;
    const auto minimum = kind == BufferClass::geometry ? D3D12_TILED_RESOURCES_TIER_2 : D3D12_TILED_RESOURCES_TIER_1;
    if (!registry || registry->tier < minimum) return std::unexpected(DXGI_ERROR_UNSUPPORTED);

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = *width;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ComPtr<ID3D12Resource> resource;
    const auto hr = registry->device->CreateReservedResource(&desc, state, nullptr,
                                                              IID_PPV_ARGS(resource.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);

    try {
        auto buffer = std::shared_ptr<Buffer>(new Buffer(registry, std::move(resource), *width, chunk));
        const auto installed = registry->install(&buffer->resource(), static_cast<UINT>(chunk / tile_size));
        if (FAILED(installed)) return std::unexpected(installed);
        return buffer;
    } catch (const std::bad_alloc&) {
        return std::unexpected(E_OUTOFMEMORY);
    }
}

Buffer::Buffer(std::shared_ptr<Registry> registry, ComPtr<ID3D12Resource> resource, UINT64 width, UINT64 chunk)
    : registry_(std::move(registry)), resource_(std::move(resource)), width_(width), chunk_(chunk) {}

Buffer::~Buffer() { registry_->close(resource_.Get()); }

Residency Buffer::residency() const { return registry_->count(resource_.Get()); }

std::expected<Span, HRESULT> Buffer::span(UINT64 at, UINT64 len) {
    const auto range = span_chunks(width_, chunk_, at, len);
    if (!range) return std::unexpected(E_INVALIDARG);
    const auto [first, last] = *range;
    const auto hr = registry_->take(resource_.Get(), first, last);
    if (FAILED(hr)) return std::unexpected(hr);
    return Span(shared_from_this(), first, last);
}

Span::Span(std::shared_ptr<Buffer> buffer, UINT first, UINT last)
    : buffer_(std::move(buffer)), first_(first), last_(last) {}

Span& Span::operator=(Span&& other) noexcept {
    if (this != &other) {
        release();
        buffer_ = std::move(other.buffer_);
        first_ = other.first_;
        last_ = other.last_;
    }
    return *this;
}

void Span::release() noexcept {
    if (buffer_) buffer_->registry_->give(&buffer_->resource(), first_, last_);
}

Span::~Span() { release(); }

} // namespace larp::gpu::sparse
