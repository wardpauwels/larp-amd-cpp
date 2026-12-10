#pragma once

#include <larp/gpu/object.hpp>
#include <d3d12.h>
#include <optional>

namespace larp::gpu::query {

constexpr UINT64 default_samples = 1u << 20;
HRESULT WINAPI create(const object::Object* device, const D3D12_QUERY_HEAP_DESC* desc,
                      const object::Iid* iid, const object::Object** out);
std::optional<UINT> occlusion_count(const object::Object* heap);

} // namespace larp::gpu::query