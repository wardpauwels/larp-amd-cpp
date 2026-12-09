#include <larp/gpu/host.hpp>

#include <cstdio>
#include <memory>

namespace {

bool check_queue(const larp::gpu::HostQueue& queue, D3D12_COMMAND_LIST_TYPE type) {
    return queue.queue && queue.queue->GetDesc().Type == type &&
           queue.fence && queue.fence->GetCompletedValue() == 0;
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
    if (!check_debug_messages(host->device.Get())) {
        std::fputs("FAIL: D3D12 debug validation\n", stderr);
        return 1;
    }
    std::puts("PASS: D3D12 host creation");
}
