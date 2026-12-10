#pragma once

#include <larp/gpu/object.hpp>
#include <larp/gpu/title_descriptor.hpp>
#include <d3d12.h>

#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace larp::gpu {

struct MemoryCopy {
    UINT64 dest;
    UINT64 source;
    UINT64 size;
    object::Retained dest_owner{};
    object::Retained source_owner{};
    void run() const;
};

struct MemoryWrite {
    UINT64 address;
    UINT64 value;
    UINT bytes;
    UINT flags;
    object::Retained owner{};
    void run() const;
};

struct MemoryWait {
    UINT64 address;
    UINT64 reference;
    UINT comparison;
    bool wide;
    [[nodiscard]] bool met() const;
};

struct TextureRegion {
    UINT dest_subresource;
    UINT source_subresource;
    std::array<UINT, 3> dest_origin;
    std::optional<D3D12_BOX> source_box;
};

struct TextureCopy {
    const object::Object* dest;
    const object::Object* source;
    object::Retained dest_owner;
    object::Retained source_owner;
    std::optional<TextureRegion> region;
    HRESULT run() const;
};

struct TitleTextureBarrier {
    D3D12_TEXTURE_BARRIER barrier;
    const object::Object* resource;
    object::Retained lifetime;
};

struct TitleBarriers {
    std::vector<D3D12_GLOBAL_BARRIER> globals;
    std::vector<TitleTextureBarrier> textures;
    HRESULT run() const;
};

struct TitleClear {
    descriptors::TargetView view;
    object::Retained lifetime;
    std::vector<D3D12_RECT> rects;
    std::array<float, 4> color{};
    UINT flags = 0;
    float depth = 0;
    UINT8 stencil = 0;
    bool depth_view = false;

    HRESULT run() const;
};

struct FootprintTransfer {
    const object::Object* buffer;
    const object::Object* texture;
    object::Retained buffer_owner;
    object::Retained texture_owner;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    UINT subresource;
    std::array<UINT, 3> dest_origin;
    std::optional<D3D12_BOX> source_box;
    bool upload;

    HRESULT run() const;
};

using ListStep = std::variant<MemoryCopy, MemoryWrite, MemoryWait, TextureCopy, TitleBarriers, TitleClear, FootprintTransfer>;
using UploadBlocks = std::vector<std::unique_ptr<unsigned char[]>>;

struct TitleRecording {
    std::vector<ListStep> steps;
    std::shared_ptr<const UploadBlocks> uploads;
    // The title's current CBV/SRV/UAV and sampler heaps, by D3D12 heap kind.
    std::array<object::Retained, 2> heaps;
};

struct TitleListDesc {
    UINT kind;
    UINT flags;
    UINT nodes;
    UINT barrier_batch;
};

HRESULT WINAPI create_title_list(const object::Object* device, UINT nodes, UINT kind,
                                 const object::Object* allocator, const object::Object* pipeline,
                                 const object::Iid* iid, const object::Object** out);
HRESULT WINAPI create_title_list_x(const object::Object* device, const TitleListDesc* desc,
                                   const object::Object* allocator, const object::Object* pipeline,
                                   const object::Iid* iid, const object::Object** out);
TitleRecording take_title_list(const object::Object* list);

} // namespace larp::gpu
