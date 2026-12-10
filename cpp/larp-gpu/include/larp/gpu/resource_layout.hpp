#pragma once

#include <larp/gpu/object.hpp>

#include <d3d12.h>
#include <optional>

namespace larp::gpu::resource {

struct ResourceDesc {
    UINT dimension;
    UINT64 alignment;
    UINT64 width;
    UINT height;
    UINT16 depth_or_array_size;
    UINT16 mip_levels;
    UINT format;
    UINT sample_count;
    UINT sample_quality;
    UINT layout;
    UINT flags;
};

struct ResourceDesc1 {
    ResourceDesc desc;
    UINT mip_region[3];
};

static_assert(sizeof(ResourceDesc) == 56 && sizeof(ResourceDesc1) == 72);

[[nodiscard]] std::optional<D3D12_RESOURCE_ALLOCATION_INFO> footprint(const ResourceDesc& desc);

D3D12_RESOURCE_ALLOCATION_INFO* WINAPI allocation_info(
    D3D12_RESOURCE_ALLOCATION_INFO* out, const object::Object* device, UINT visible, UINT count,
    const ResourceDesc* descs);
D3D12_RESOURCE_ALLOCATION_INFO* WINAPI allocation_info2(
    D3D12_RESOURCE_ALLOCATION_INFO* out, const object::Object* device, UINT visible, UINT count,
    const ResourceDesc1* descs, D3D12_RESOURCE_ALLOCATION_INFO1* each);
D3D12_HEAP_PROPERTIES* WINAPI custom_heap_properties(
    D3D12_HEAP_PROPERTIES* out, const object::Object* device, UINT nodes, UINT kind);
void WINAPI copyable_footprints(const object::Object* device, const ResourceDesc* desc, UINT first, UINT count,
                                UINT64 base, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* rows,
                                UINT64* row_sizes, UINT64* total);

} // namespace larp::gpu::resource
