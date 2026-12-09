#include <larp/gpu/descriptor.hpp>
#include <larp/gpu/host.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/resource.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>

namespace {

bool check_queue(const larp::gpu::HostQueue& queue, D3D12_COMMAND_LIST_TYPE type) {
    return queue.queue && queue.queue->GetDesc().Type == type &&
           queue.fence && queue.fence->GetCompletedValue() == 0;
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

    ID3D12CommandList* const lists[]{list->Get()};
    host.copy.queue->ExecuteCommandLists(1, lists);
    if (FAILED(host.copy.queue->Signal(host.copy.fence.Get(), 1))) return false;
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    UINT64 completed = host.copy.fence->GetCompletedValue();
    while (completed == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
        completed = host.copy.fence->GetCompletedValue();
    }
    if (completed == 0 || completed == (std::numeric_limits<UINT64>::max)()) return false;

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
    if (!check_descriptor_slots(*host)) {
        std::fputs("FAIL: dynamic descriptor slots\n", stderr);
        return 1;
    }
    if (!check_debug_messages(host->device.Get())) {
        std::fputs("FAIL: D3D12 debug validation\n", stderr);
        return 1;
    }
    std::puts("PASS: D3D12 host creation, buffer copy, and dynamic descriptor slots");
}
