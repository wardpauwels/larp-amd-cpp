#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <expected>

namespace larp::gpu {

struct HostQueue {
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
};

struct Host {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
    HostQueue direct;
    HostQueue compute;
    HostQueue copy;
    Microsoft::WRL::ComPtr<ID3D12Fence> tiles_fence;
    UINT rtv_descriptor_size = 0;
};

// Creates the host objects. Enable the D3D12 debug layer before calling.
[[nodiscard]] std::expected<Host, HRESULT> create_host();

} // namespace larp::gpu
