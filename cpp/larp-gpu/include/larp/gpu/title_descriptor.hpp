#pragma once

#include <larp/gpu/object.hpp>

#include <optional>

namespace larp::gpu::descriptors {

struct HeapDesc {
    UINT kind;
    UINT count;
    UINT flags;
    UINT nodes;
};

UINT WINAPI increment(const object::Object* device, UINT kind);
HRESULT WINAPI create_heap(const object::Object* device, const HeapDesc* desc,
                            const object::Iid* iid, const object::Object** out);
void WINAPI copy_simple(const object::Object* device, UINT count, UINT64 dest, UINT64 source, UINT kind);
void WINAPI copy(const object::Object* device, UINT dest_ranges, const UINT64* dest_starts, const UINT* dest_sizes,
                 UINT source_ranges, const UINT64* source_starts, const UINT* source_sizes, UINT kind);

enum class ViewKind { constant, shader, unordered, sampler, console_sampler };

struct ShaderView {
    ViewKind kind;
    UINT64 resource;
    UINT64 counter;
    UINT words_used;
    std::array<UINT, 27> words{};

    auto operator<=>(const ShaderView&) const = default;
};

void WINAPI create_cbv(const object::Object* device, const UINT* desc, UINT64 handle);
void WINAPI create_srv(const object::Object* device, const object::Object* resource, const UINT* desc, UINT64 handle);
void WINAPI create_uav(const object::Object* device, const object::Object* resource, const object::Object* counter,
                       const UINT* desc, UINT64 handle);
void WINAPI create_sampler(const object::Object* device, const UINT* desc, UINT64 handle);
void WINAPI create_sampler_x(const object::Object* device, const UINT* desc, UINT64 handle);
std::optional<ShaderView> shader_view(UINT64 handle);
void forget_resource(const object::Object* resource);

struct TargetView {
    UINT tag;
    UINT described;
    const object::Object* resource;
    std::array<UINT, 6> desc;
};

std::optional<TargetView> target_view(UINT64 handle, bool depth);

void WINAPI create_rtv(const object::Object* device, const object::Object* resource, const UINT* desc, UINT64 handle);
void WINAPI create_dsv(const object::Object* device, const object::Object* resource, const UINT* desc, UINT64 handle);

} // namespace larp::gpu::descriptors
