#pragma once

#include <larp/gpu/host.hpp>
#include <larp/gpu/object.hpp>

namespace larp::gpu {

// A closed list can be reset onto any compatible command allocator.
[[nodiscard]] std::expected<Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>, HRESULT>
create_closed_list(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type);

HRESULT WINAPI create_title_allocator(const object::Object* device, UINT kind, const object::Iid* iid,
                                      const object::Object** out);

} // namespace larp::gpu
