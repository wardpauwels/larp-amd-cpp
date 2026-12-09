#pragma once

#include <larp/gpu/host.hpp>
#include <larp/gpu/title_descriptor.hpp>

namespace larp::gpu::descriptors {

Microsoft::WRL::ComPtr<ID3D12Resource> mirror_view(
    const Host& host, D3D12_CPU_DESCRIPTOR_HANDLE dst, const ShaderView* view, const object::Object* resource);
UINT shader_buffer_stride(const ShaderView* view);
void mirror_sampler(ID3D12Device& device, D3D12_CPU_DESCRIPTOR_HANDLE dst, const ShaderView* view);

} // namespace larp::gpu::descriptors
