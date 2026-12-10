#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <expected>
#include <memory>
#include <string_view>

namespace larp::gpu {

namespace sparse { class Registry; }

struct HostQueue {
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    std::shared_ptr<sparse::Registry> sparse;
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

[[nodiscard]] std::expected<const Host*, HRESULT> title_host();
void on_failure(void (*report)(std::string_view));
void report_device_failure(HRESULT status);
struct SubmissionProgress {
    UINT64 started;
    UINT64 finished;
};
[[nodiscard]] SubmissionProgress host_submission_progress();

HRESULT submit_host_list(const HostQueue& queue, ID3D12CommandList& list);

[[nodiscard]] std::expected<Microsoft::WRL::ComPtr<ID3D12PipelineState>, HRESULT>
create_compute_pipeline(ID3D12Device& device, D3D12_COMPUTE_PIPELINE_STATE_DESC desc);
[[nodiscard]] std::expected<Microsoft::WRL::ComPtr<ID3D12PipelineState>, HRESULT>
create_graphics_pipeline(ID3D12Device& device, D3D12_GRAPHICS_PIPELINE_STATE_DESC desc);

} // namespace larp::gpu
