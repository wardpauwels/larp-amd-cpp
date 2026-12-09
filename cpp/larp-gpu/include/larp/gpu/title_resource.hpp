#pragma once

#include <larp/gpu/resource_layout.hpp>
#include <larp/gpu/host.hpp>

namespace larp::gpu::resource {

using AllocRoutine = void* (*)(std::size_t, std::uint64_t);
using FreeRoutine = void (*)(void*, std::uint64_t);
void use_allocator(AllocRoutine alloc, FreeRoutine free);

HRESULT WINAPI create_heap(const object::Object* device, const D3D12_HEAP_DESC* desc,
                            const object::Iid* iid, const object::Object** out);
HRESULT WINAPI create_committed(const object::Object* device, const D3D12_HEAP_PROPERTIES* heap, UINT heap_flags,
                                 const ResourceDesc* desc, UINT state, const D3D12_CLEAR_VALUE* clear,
                                 const object::Iid* iid, const object::Object** out);
HRESULT WINAPI create_committed3(const object::Object* device, const D3D12_HEAP_PROPERTIES* heap, UINT heap_flags,
                                  const ResourceDesc* desc, UINT layout, const D3D12_CLEAR_VALUE* clear,
                                  const object::Object* session, UINT cast_count, const UINT* casts,
                                  const object::Iid* iid, const object::Object** out);
HRESULT WINAPI create_placed(const object::Object* device, const object::Object* heap, UINT64 offset,
                              const ResourceDesc* desc, UINT state, const D3D12_CLEAR_VALUE* clear,
                              const object::Iid* iid, const object::Object** out);
HRESULT WINAPI create_at_address(const object::Object* device, UINT64 address, const ResourceDesc* desc,
                                  UINT layout, const D3D12_CLEAR_VALUE* clear,
                                  const object::Iid* iid, const object::Object** out);

struct BufferBytes {
    UINT64 address;
    UINT64 size;
};

[[nodiscard]] std::optional<BufferBytes> buffer_bytes(const object::Object* resource);

UINT format_family(UINT format);

struct HostTitleTexture {
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    D3D12_BARRIER_LAYOUT layout = D3D12_BARRIER_LAYOUT_COMMON;
};

[[nodiscard]] std::expected<HostTitleTexture*, HRESULT> host_texture(const object::Object* resource);

} // namespace larp::gpu::resource
