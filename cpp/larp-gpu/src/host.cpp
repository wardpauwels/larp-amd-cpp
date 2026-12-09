#include <larp/gpu/host.hpp>

namespace larp::gpu {
namespace {

using Microsoft::WRL::ComPtr;

HRESULT check_enhanced_barriers(ID3D12Device* device) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
    HRESULT hr = device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options));
    if (FAILED(hr)) return hr;
    if (!options.EnhancedBarriersSupported) return DXGI_ERROR_UNSUPPORTED;

    ComPtr<ID3D12Device10> device10;
    hr = device->QueryInterface(IID_PPV_ARGS(device10.GetAddressOf()));
    if (FAILED(hr)) return hr;

    ComPtr<ID3D12CommandAllocator> allocator;
    hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.GetAddressOf()));
    if (FAILED(hr)) return hr;

    ComPtr<ID3D12GraphicsCommandList> list;
    hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                   IID_PPV_ARGS(list.GetAddressOf()));
    if (FAILED(hr)) return hr;
    hr = list->Close();
    if (FAILED(hr)) return hr;

    ComPtr<ID3D12GraphicsCommandList7> list7;
    return list.As(&list7);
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

} // namespace larp::gpu
