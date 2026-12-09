#include <larp/gpu/barriers.hpp>
#include <larp/gpu/cardmem.hpp>
#include <larp/gpu/descriptor.hpp>
#include <larp/gpu/fence.hpp>
#include <larp/gpu/host.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/regions.hpp>
#include <larp/gpu/resource.hpp>
#include <larp/gpu/texheap.hpp>

#include <array>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>

namespace {

bool check_title_fence() {
    larp::gpu::TitleFence fence(2, 1);
    const HANDLE reached = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!reached) return false;

    bool correct = fence.completed_value() == 2 && fence.flags() == 1 &&
                   fence.set_event_on_completion(3, reached) == S_OK &&
                   WaitForSingleObject(reached, 0) == WAIT_TIMEOUT;
    fence.set(3);
    correct = correct && WaitForSingleObject(reached, 0) == WAIT_OBJECT_0;
    ResetEvent(reached);
    fence.set(1);
    fence.set(3);
    correct = correct && WaitForSingleObject(reached, 0) == WAIT_TIMEOUT &&
              fence.set_event_on_completion(2, reached) == S_OK &&
              WaitForSingleObject(reached, 0) == WAIT_OBJECT_0 &&
              fence.set_event_on_completion(4, nullptr) == E_NOTIMPL;
    CloseHandle(reached);
    const auto settle = [](void* context) { static_cast<larp::gpu::TitleFence*>(context)->set(4); };
    return correct && fence.set_event_on_completion(4, nullptr, settle, &fence) == S_OK &&
           fence.completed_value() == 4;
}

bool check_queue(const larp::gpu::HostQueue& queue, D3D12_COMMAND_LIST_TYPE type) {
    return queue.queue && queue.queue->GetDesc().Type == type &&
           queue.fence && queue.fence->GetCompletedValue() == 0;
}

bool check_barrier_layouts() {
    constexpr std::array<UINT, 3> shape{4, 3, 1};
    constexpr UINT all_subresources = (std::numeric_limits<UINT>::max)();
    constexpr std::array<larp::gpu::SubresourceLayout, 4> entries{{
        {{all_subresources, 0, 0, 0, 0, 0}, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE},
        {{2, 0, 0, 0, 0, 0}, D3D12_BARRIER_LAYOUT_RENDER_TARGET},
        {{1, 2, 1, 2, 0, 1}, D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS},
        {{0, 0, 0, 0, 0, 0}, D3D12_BARRIER_LAYOUT_COPY_SOURCE},
    }};
    const auto layout = [&](UINT index) {
        return larp::gpu::resolve_subresource_layout(shape, D3D12_BARRIER_LAYOUT_COMMON, entries, index);
    };
    if (layout(2) != D3D12_BARRIER_LAYOUT_RENDER_TARGET ||
        layout(9) != D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS ||
        layout(0) != D3D12_BARRIER_LAYOUT_COPY_SOURCE || layout(12) ||
        larp::gpu::resolve_subresource_layout({all_subresources, 2, 1}, D3D12_BARRIER_LAYOUT_COMMON, entries, 0)) {
        return false;
    }
    const auto reading = larp::gpu::translate_texture_barrier_side(
        D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_SYNC_PIXEL_SHADING, false);
    return reading.layout == D3D12_BARRIER_LAYOUT_GENERIC_READ &&
           reading.access == (D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           reading.sync == (D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_COPY) &&
           larp::gpu::texture_layout_holds(reading.layout, D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           !larp::gpu::texture_layout_holds(*layout(2), D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           !larp::gpu::texture_layout_holds(*layout(9), D3D12_BARRIER_ACCESS_COPY_SOURCE) &&
           larp::gpu::texture_layout_holds(*layout(0), D3D12_BARRIER_ACCESS_COPY_SOURCE);
}

bool check_texture_placement(const larp::gpu::Host& host) {
    if (larp::gpu::texture_heap_usage(host)) return false;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 4;
    desc.Height = 4;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    {
        const auto texture = larp::gpu::place_streamed_texture(
            host, desc, D3D12_RESOURCE_STATE_COMMON, std::nullopt, 0);
        const auto used = larp::gpu::texture_heap_usage(host);
        if (!texture || !used || texture->bytes == 0 || used->allocation_bytes != texture->bytes ||
            used->heap_bytes < used->allocation_bytes || texture->resource->GetDesc().Width != 4) return false;
    }
    const auto released = larp::gpu::texture_heap_usage(host);
    return released && released->allocation_bytes == 0;
}

bool check_card_memory() {
    constexpr UINT64 mib = UINT64{1} << 20;
    const auto figures = larp::gpu::card_memory_figures({4096 * mib, 1000 * mib, 0, 0}, 3072 * mib);
    if (figures.system != 4096 * mib || figures.target() != 2816 * mib ||
        figures.reserve() != 256 * mib || !figures.may_grow(64 * mib, 128 * mib, 1752 * mib) ||
        figures.may_grow(64 * mib, 128 * mib, 1752 * mib + 1)) return false;

    larp::gpu::CardMemoryPlacement placement;
    const larp::gpu::CardMemoryFigures last_bytes{30, 30, 16};
    std::barrier start(8);
    std::atomic<unsigned> winners{0};
    {
        std::vector<std::jthread> workers;
        workers.reserve(8);
        for (int i = 0; i < 8; ++i) {
            workers.emplace_back([&] {
                start.arrive_and_wait();
                if (placement.reserve(last_bytes, 8)) winners.fetch_add(1, std::memory_order_relaxed);
            });
        }
    }
    if (winners.load(std::memory_order_relaxed) != 1u || placement.reserve(last_bytes, 1) ||
        placement.reserve(larp::gpu::CardMemoryFigures{30, 30, 25}, 0) ||
        placement.reserve(last_bytes, (std::numeric_limits<UINT64>::max)())) return false;
    placement.reset();
    return placement.reserve(last_bytes, 8) && placement.reserve(std::nullopt, 1);
}

bool check_region_ranges() {
    larp::gpu::RegionRanges regions;
    if (regions.contains(8, 0) || regions.meets(8, 8)) return false;
    for (std::size_t base = 16; base <= 144; base += 16) {
        if (!regions.add(base, 8)) return false;
    }
    if (regions.add(17, 1) || regions.add(145, 1) ||
        !regions.contains(16, 8) || !regions.contains(144, 8) ||
        regions.contains(24, 0) || regions.contains(148, 8) ||
        regions.meets(24, 8) || !regions.meets(23, 0) || !regions.meets(143, 2)) {
        return false;
    }
    const auto parts = regions.parts(133, 149);
    constexpr auto max = (std::numeric_limits<std::size_t>::max)();
    return parts == std::vector<larp::gpu::RegionRanges::Range>{{133, 136}, {144, 149}} &&
           regions.add(max - 3, 10) && regions.contains(max - 1, 4);
}

bool check_descriptor_slots(const larp::gpu::Host& host) {
    larp::gpu::DynamicDescriptorSlots slots(10, 4);
    auto resource = larp::gpu::create_upload_buffer(host, 1);
    if (!resource || slots.take(0) || slots.take(1) != 10u || slots.take(3) != 11u ||
        !slots.keep(10, *resource) || slots.take(1)) return false;

    const auto retired = slots.release(10, 1);
    if (retired.size() != 1 || retired.front().Get() != resource->Get() ||
        slots.keep(10, *resource) ||
        !slots.release(13, (std::numeric_limits<UINT>::max)()).empty()) return false;

    // The free slots at 13 and 10 cannot form a run across the heap boundary.
    if (slots.take(2)) return false;
    if (!slots.release(11, 1).empty() || slots.take(2) != 10u) return false;
    return slots.take(1) == 13u && !slots.take(1);
}

bool submit_and_wait(const larp::gpu::HostQueue& queue, ID3D12CommandList& list) {
    ID3D12CommandList* const lists[]{&list};
    queue.queue->ExecuteCommandLists(1, lists);
    if (FAILED(queue.queue->Signal(queue.fence.Get(), 1))) return false;
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    UINT64 completed = queue.fence->GetCompletedValue();
    while (completed == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
        completed = queue.fence->GetCompletedValue();
    }
    return completed == 1;
}

bool check_texture_barriers(const larp::gpu::Host& host) {
    auto& device = *host.device.Get();
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 4;
    desc.Height = 4;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const auto texture = larp::gpu::place_streamed_texture(
        host, desc, D3D12_RESOURCE_STATE_RENDER_TARGET, std::nullopt, 0);
    if (!texture) return false;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 size = 0;
    device.GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &size);
    const auto readback = larp::gpu::create_readback_buffer(host, size);
    if (!readback) return false;

    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors;
    const D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device.CreateDescriptorHeap(&heap, IID_PPV_ARGS(descriptors.GetAddressOf())))) return false;
    const auto rtv = descriptors->GetCPUDescriptorHandleForHeapStart();
    auto& resource = *texture->resource.Get();
    device.CreateRenderTargetView(&resource, nullptr, rtv);

    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    if (FAILED(device.CreateCommandAllocator(type, IID_PPV_ARGS(allocator.GetAddressOf())))) return false;
    const auto list = larp::gpu::create_closed_list(device, type);
    if (!list || FAILED((*list)->Reset(allocator.Get(), nullptr))) return false;
    constexpr float color[]{1.0f, 0.0f, 1.0f, 1.0f};
    (*list)->ClearRenderTargetView(rtv, color, 0, nullptr);

    const auto bracket = larp::gpu::bracket_texture(resource, {}, D3D12_BARRIER_LAYOUT_RENDER_TARGET,
                                                   D3D12_BARRIER_ACCESS_COPY_SOURCE);
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = 1;
    group.pTextureBarriers = &bracket[0];
    (*list)->Barrier(1, &group);
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = &resource;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = readback->Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;
    (*list)->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    group.pTextureBarriers = &bracket[1];
    (*list)->Barrier(1, &group);
    if (FAILED((*list)->Close()) || !submit_and_wait(host.direct, *list->Get())) return false;

    void* data = nullptr;
    const D3D12_RANGE bytes{0, size};
    if (FAILED((*readback)->Map(0, &bytes, &data))) return false;
    constexpr std::array<UINT32, 4> expected{0xffff00ff, 0xffff00ff, 0xffff00ff, 0xffff00ff};
    const auto* pixels = static_cast<const std::byte*>(data) + footprint.Offset;
    bool match = true;
    for (UINT row = 0; row < desc.Height; ++row) {
        if (std::memcmp(pixels + row * footprint.Footprint.RowPitch, expected.data(), sizeof(expected)) != 0) {
            match = false;
            break;
        }
    }
    constexpr D3D12_RANGE empty{0, 0};
    (*readback)->Unmap(0, &empty);
    return match;
}

bool copy_buffer(const larp::gpu::Host& host) {
    constexpr std::array<UINT32, 4> expected{1, 0x12345678, 0, 0xffffffff};
    constexpr SIZE_T size = sizeof(expected);
    auto upload = larp::gpu::create_upload_buffer(host, size);
    auto readback = larp::gpu::create_readback_buffer(host, size);
    if (!upload || !readback) return false;

    void* data = nullptr;
    constexpr D3D12_RANGE empty{0, 0};
    constexpr D3D12_RANGE buffer_range{0, size};
    if (FAILED((*upload)->Map(0, &empty, &data))) return false;
    std::memcpy(data, expected.data(), size);
    (*upload)->Unmap(0, &buffer_range);

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_COPY;
    if (FAILED(host.device->CreateCommandAllocator(type, IID_PPV_ARGS(allocator.GetAddressOf())))) return false;
    const auto list = larp::gpu::create_closed_list(*host.device.Get(), type);
    if (!list || FAILED((*list)->Reset(allocator.Get(), nullptr))) return false;
    (*list)->CopyBufferRegion(readback->Get(), 0, upload->Get(), 0, size);
    if (FAILED((*list)->Close())) return false;

    if (!submit_and_wait(host.copy, *list->Get())) return false;

    if (FAILED((*readback)->Map(0, &buffer_range, &data))) return false;
    const bool match = std::memcmp(data, expected.data(), size) == 0;
    (*readback)->Unmap(0, &empty);
    return match;
}

bool check_debug_messages(ID3D12Device* device) {
    Microsoft::WRL::ComPtr<ID3D12InfoQueue> messages;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(messages.GetAddressOf())))) {
        std::puts("D3D12 debug message queue unavailable");
        return true;
    }

    for (UINT64 index = 0; index < messages->GetNumStoredMessages(); ++index) {
        SIZE_T size = 0;
        if (FAILED(messages->GetMessage(index, nullptr, &size))) return false;
        const auto buffer = std::make_unique<std::byte[]>(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.get());
        if (FAILED(messages->GetMessage(index, message, &size))) return false;
        if (message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
            message->Severity == D3D12_MESSAGE_SEVERITY_ERROR) {
            std::fprintf(stderr, "D3D12: %s\n", message->pDescription);
            return false;
        }
    }
    return true;
}

} // namespace

int main() {
    Microsoft::WRL::ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf())))) {
        debug->EnableDebugLayer();
        Microsoft::WRL::ComPtr<ID3D12Debug1> validation;
        if (SUCCEEDED(debug.As(&validation))) validation->SetEnableGPUBasedValidation(TRUE);
    }

    const auto host = larp::gpu::create_host();
    if (!host) {
        std::fprintf(stderr, "FAIL: create_host returned 0x%08lx\n", static_cast<unsigned long>(host.error()));
        return 1;
    }
    if (!check_queue(host->direct, D3D12_COMMAND_LIST_TYPE_DIRECT) ||
        !check_queue(host->compute, D3D12_COMMAND_LIST_TYPE_DIRECT) ||
        !check_queue(host->copy, D3D12_COMMAND_LIST_TYPE_COPY) ||
        !host->tiles_fence || host->tiles_fence->GetCompletedValue() != 0 ||
        host->rtv_descriptor_size == 0) {
        std::fputs("FAIL: unexpected queue, fence, or descriptor state\n", stderr);
        return 1;
    }
    if (!copy_buffer(*host)) {
        std::fputs("FAIL: GPU buffer copy\n", stderr);
        return 1;
    }
    if (!check_barrier_layouts()) {
        std::fputs("FAIL: barrier layouts\n", stderr);
        return 1;
    }
    if (!check_texture_placement(*host)) {
        std::fputs("FAIL: GPU texture placement\n", stderr);
        return 1;
    }
    if (!check_texture_barriers(*host)) {
        std::fputs("FAIL: GPU texture barriers and readback\n", stderr);
        return 1;
    }
    if (!check_card_memory()) {
        std::fputs("FAIL: GPU memory budget\n", stderr);
        return 1;
    }
    if (!check_region_ranges()) {
        std::fputs("FAIL: graphics region ranges\n", stderr);
        return 1;
    }
    if (!check_title_fence()) {
        std::fputs("FAIL: title fence notifications\n", stderr);
        return 1;
    }
    if (!check_descriptor_slots(*host)) {
        std::fputs("FAIL: dynamic descriptor slots\n", stderr);
        return 1;
    }
    if (!check_debug_messages(host->device.Get())) {
        std::fputs("FAIL: D3D12 debug validation\n", stderr);
        return 1;
    }
    std::puts("PASS: D3D12 host creation, buffer copy, dynamic descriptor slots, barrier layouts, graphics region ranges, card memory budgeting, texture placement, rendered texture readback, and fence notifications");
}
