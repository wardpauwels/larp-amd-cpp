#pragma once

#include <larp/gpu/object.hpp>

#include <d3d12.h>
#include <expected>
#include <mutex>
#include <optional>

namespace larp::gpu { class DynamicDescriptorSlots; }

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

enum class ViewKind { constant, shader, unordered, sampler, console_sampler, placed_shader, placed_unordered };

struct ShaderView {
    ViewKind kind;
    UINT64 resource;
    UINT64 counter;
    UINT words_used;
    std::array<UINT, 27> words{};
    std::array<UINT, 14> placement{};

    auto operator<=>(const ShaderView&) const = default;
};

void WINAPI create_cbv(const object::Object* device, const UINT* desc, UINT64 handle);
void WINAPI create_srv(const object::Object* device, const object::Object* resource, const UINT* desc, UINT64 handle);
void WINAPI create_uav(const object::Object* device, const object::Object* resource, const object::Object* counter,
                       const UINT* desc, UINT64 handle);
void WINAPI create_placed_srv(const object::Object* device, const UINT* resource, const UINT* desc, UINT64 handle);
void WINAPI create_placed_uav(const object::Object* device, const UINT* resource, const UINT* desc, UINT64 handle);
void WINAPI create_sampler(const object::Object* device, const UINT* desc, UINT64 handle);
void WINAPI create_sampler_x(const object::Object* device, const UINT* desc, UINT64 handle);
std::optional<ShaderView> shader_view(UINT64 handle);
void forget_resource(const object::Object* resource);
void clear_shader_record(UINT64 handle);

struct ShaderHeapLimits {
    UINT views;
    UINT title_end;
    UINT samplers;
};

[[nodiscard]] ShaderHeapLimits shader_heap_limits();

// Hold the binding until GPU execution finishes. The host heap and the
// resources named by its slots remain alive, and the descriptors are stable
// for the duration of this binding.
struct ShaderHeapBinding {
    object::Retained lifetime;
    std::unique_lock<std::mutex> lock;
    ID3D12DescriptorHeap* heap;
    UINT stride;
    UINT mirrored;
    UINT staged_base;
    D3D12_GPU_VIRTUAL_ADDRESS slot_strides;
    D3D12_GPU_VIRTUAL_ADDRESS slot_shifts;
    DynamicDescriptorSlots* dynamic_slots;
    UINT64 title_start;
    UINT title_stride;

    [[nodiscard]] std::optional<D3D12_GPU_DESCRIPTOR_HANDLE> title_gpu(UINT64 handle) const;

    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE gpu(UINT index) const;
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE cpu(UINT index) const;
};

[[nodiscard]] std::optional<UINT> shader_heap_kind(const object::Object* title_heap);
[[nodiscard]] std::expected<ShaderHeapBinding, HRESULT> bind_shader_heap(const object::Object* title_heap);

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
