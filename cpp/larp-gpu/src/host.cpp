#include <larp/gpu/host.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/slotfree.hpp>

#include <atomic>
#include <cstdio>
#include <limits>
#include <mutex>

namespace larp::gpu {
namespace {

using Microsoft::WRL::ComPtr;
std::atomic<void (*)(std::string_view)> failure_report{nullptr};
std::atomic<UINT64> started_submissions{0};
std::atomic<UINT64> finished_submissions{0};

HRESULT check_enhanced_barriers(ID3D12Device* device) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
    HRESULT hr = device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options));
    if (FAILED(hr)) return hr;
    if (!options.EnhancedBarriersSupported) return DXGI_ERROR_UNSUPPORTED;

    ComPtr<ID3D12Device10> device10;
    hr = device->QueryInterface(IID_PPV_ARGS(device10.GetAddressOf()));
    if (FAILED(hr)) return hr;

    const auto list = create_closed_list(*device, D3D12_COMMAND_LIST_TYPE_DIRECT);
    return list ? S_OK : list.error();
}

HRESULT create_device(IDXGIAdapter1* adapter, ComPtr<ID3D12Device>& device) {
    const HRESULT hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0,
                                          IID_PPV_ARGS(device.ReleaseAndGetAddressOf()));
    return FAILED(hr) ? hr : check_enhanced_barriers(device.Get());
}

HRESULT select_device(ComPtr<ID3D12Device>& device) {
    HRESULT last_adapter_error = S_OK;
    ComPtr<IDXGIFactory6> factory;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(factory.GetAddressOf())))) {
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> adapter;
            const HRESULT enumerated = factory->EnumAdapterByGpuPreference(
                index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(adapter.GetAddressOf()));
            if (FAILED(enumerated)) break;

            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            const HRESULT hr = create_device(adapter.Get(), device);
            if (SUCCEEDED(hr)) return hr;
            last_adapter_error = hr;
        }
    }

    const HRESULT hr = create_device(nullptr, device);
    return FAILED(hr) && FAILED(last_adapter_error) ? last_adapter_error : hr;
}

HRESULT create_queue(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, HostQueue& queue) {
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = type;
    return device->CreateCommandQueue(&desc, IID_PPV_ARGS(queue.queue.GetAddressOf()));
}

HRESULT create_fence(ID3D12Device* device, ComPtr<ID3D12Fence>& fence) {
    return device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf()));
}

} // namespace

std::expected<Host, HRESULT> create_host() {
    Host host;
    HRESULT hr = select_device(host.device);
    if (FAILED(hr)) return std::unexpected(hr);

    auto* device = host.device.Get();
    hr = create_queue(device, D3D12_COMMAND_LIST_TYPE_DIRECT, host.direct);
    if (FAILED(hr)) return std::unexpected(hr);
    // The Rust compute path uses a direct queue for graphics-capable lists.
    hr = create_queue(device, D3D12_COMMAND_LIST_TYPE_DIRECT, host.compute);
    if (FAILED(hr)) return std::unexpected(hr);
    hr = create_fence(device, host.direct.fence);
    if (FAILED(hr)) return std::unexpected(hr);
    hr = create_fence(device, host.compute.fence);
    if (FAILED(hr)) return std::unexpected(hr);
    hr = create_queue(device, D3D12_COMMAND_LIST_TYPE_COPY, host.copy);
    if (FAILED(hr)) return std::unexpected(hr);
    hr = create_fence(device, host.copy.fence);
    if (FAILED(hr)) return std::unexpected(hr);
    hr = create_fence(device, host.tiles_fence);
    if (FAILED(hr)) return std::unexpected(hr);

    host.rtv_descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    ComPtr<IDXGIFactory4> factory;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(factory.GetAddressOf())))) {
        factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(host.adapter.GetAddressOf()));
    }
    return host;
}

std::expected<const Host*, HRESULT> title_host() {
    static const auto runtime = [] {
        const auto enabled = [](const wchar_t* name) {
            SetLastError(ERROR_SUCCESS);
            return GetEnvironmentVariableW(name, nullptr, 0) != 0 || GetLastError() == ERROR_SUCCESS;
        };
        if (enabled(L"LARP_D3D12_DEBUG")) {
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf())))) {
                debug->EnableDebugLayer();
                if (enabled(L"LARP_D3D12_GBV")) {
                    ComPtr<ID3D12Debug1> validation;
                    if (SUCCEEDED(debug.As(&validation))) validation->SetEnableGPUBasedValidation(TRUE);
                }
            }
        }
        return create_host();
    }();
    if (!runtime) return std::unexpected(runtime.error());
    return &*runtime;
}

void on_failure(void (*report)(std::string_view)) {
    if (!report) return;
    auto empty = static_cast<void (*)(std::string_view)>(nullptr);
    failure_report.compare_exchange_strong(empty, report, std::memory_order_relaxed);
}

void report_device_failure(HRESULT status) {
    if (status != DXGI_ERROR_DEVICE_REMOVED && status != DXGI_ERROR_DEVICE_RESET &&
        status != DXGI_ERROR_DEVICE_HUNG && status != DXGI_ERROR_DRIVER_INTERNAL_ERROR) return;

    char message[96]{};
    const int size = std::snprintf(message, sizeof(message), "host GPU device failure (0x%08lx)",
                                  static_cast<unsigned long>(status));
    const auto report = failure_report.load(std::memory_order_relaxed);
    if (report && size > 0) report(message);
    std::fprintf(stderr, "%s\n", message);
}

SubmissionProgress host_submission_progress() {
    const auto finished = finished_submissions.load(std::memory_order_acquire);
    return {started_submissions.load(std::memory_order_acquire), finished};
}

HRESULT submit_host_list(const HostQueue& queue, ID3D12CommandList& list) {
    // All callers using a runtime queue share its fence timeline.
    static std::mutex submission_mutex;
    std::unique_lock lock(submission_mutex);
    auto completed = queue.fence->GetCompletedValue();
    if (completed >= (std::numeric_limits<UINT64>::max)() - 1) return DXGI_ERROR_DEVICE_REMOVED;
    const auto target = completed + 1;
    ID3D12CommandList* const lists[]{&list};
    const auto submission = started_submissions.fetch_add(1, std::memory_order_release) + 1;
    queue.queue->ExecuteCommandLists(1, lists);
    const auto signal = queue.queue->Signal(queue.fence.Get(), target);
    if (FAILED(signal)) return signal;
    const auto wait = queue.fence->SetEventOnCompletion(target, nullptr);
    if (FAILED(wait)) return wait;
    completed = queue.fence->GetCompletedValue();
    if (completed == (std::numeric_limits<UINT64>::max)()) return DXGI_ERROR_DEVICE_REMOVED;
    finished_submissions.store(submission, std::memory_order_release);
    lock.unlock();
    slotfree::send();
    return S_OK;
}

namespace {

template<class Desc, class Create>
std::expected<ComPtr<ID3D12PipelineState>, HRESULT> create_pipeline(Desc desc, Create create) {
    ComPtr<ID3D12PipelineState> pipeline;
    HRESULT hr = create(&desc, IID_PPV_ARGS(pipeline.GetAddressOf()));
    if (FAILED(hr) && desc.CachedPSO.CachedBlobSizeInBytes != 0) {
        desc.CachedPSO = {};
        hr = create(&desc, IID_PPV_ARGS(pipeline.ReleaseAndGetAddressOf()));
    }
    if (FAILED(hr)) return std::unexpected(hr);
    return pipeline;
}

} // namespace

std::expected<ComPtr<ID3D12PipelineState>, HRESULT>
create_compute_pipeline(ID3D12Device& device, D3D12_COMPUTE_PIPELINE_STATE_DESC desc) {
    return create_pipeline(desc, [&](const auto* input, REFIID iid, void** out) {
        return device.CreateComputePipelineState(input, iid, out);
    });
}

std::expected<ComPtr<ID3D12PipelineState>, HRESULT>
create_graphics_pipeline(ID3D12Device& device, D3D12_GRAPHICS_PIPELINE_STATE_DESC desc) {
    return create_pipeline(desc, [&](const auto* input, REFIID iid, void** out) {
        return device.CreateGraphicsPipelineState(input, iid, out);
    });
}

} // namespace larp::gpu
