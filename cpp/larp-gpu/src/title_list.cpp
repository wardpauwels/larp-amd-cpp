#include <larp/tracy/tracy.hpp>

#include <larp/gpu/title_list.hpp>
#include <larp/gpu/query.hpp>

#include <larp/gpu/allocators.hpp>
#include <larp/gpu/barriers.hpp>
#include <larp/gpu/device.hpp>
#include <larp/gpu/fence.hpp>
#include <larp/gpu/frame.hpp>
#include <larp/gpu/list.hpp>
#include <larp/gpu/resource.hpp>
#include <larp/gpu/title_resource.hpp>

#include <d3d12.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <utility>

namespace larp::gpu {
namespace {

using object::Iid;
using object::Object;
using object::method;

bool copy_mapped(void* dest, const void* source, SIZE_T size) {
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), source, dest, size, &copied) && copied == size;
}

bool mapped(UINT64 address, UINT64 size, bool write) {
    constexpr auto max = (std::numeric_limits<UINT64>::max)();
    if (address == 0 || size > max - address) return false;
    const auto end = address + size;
    while (address < end) {
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(reinterpret_cast<const void*>(address), &memory, sizeof(memory)) ||
            memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD)) return false;
        switch (memory.Protect & 0xffu) {
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            break;
        case PAGE_READONLY:
        case PAGE_EXECUTE_READ:
            if (write) return false;
            break;
        default:
            return false;
        }
        const auto base = reinterpret_cast<UINT64>(memory.BaseAddress);
        if (memory.RegionSize > max - base || base + memory.RegionSize <= address) return false;
        address = base + memory.RegionSize;
    }
    return true;
}

const std::array supported{
    Iid{__uuidof(ID3D12CommandList)}, Iid{__uuidof(ID3D12GraphicsCommandList)},
    Iid{__uuidof(ID3D12GraphicsCommandList1)}, Iid{__uuidof(ID3D12GraphicsCommandList2)},
    Iid{__uuidof(ID3D12GraphicsCommandList3)}, Iid{__uuidof(ID3D12GraphicsCommandList4)},
    Iid{{0x55050859, 0x4024, 0x474c, {0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74}}},
    Iid{{0xc3827890, 0x4024, 0x474c, {0x98, 0xcf, 0x64, 0x5b, 0x51, 0xdc, 0x48, 0x74}}},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

struct TitleList {
    Object object;
    UINT kind;
    UINT64 put[5]{};
    UINT reserved[64]{};
    UINT graphics_root_headers[128]{};
    UINT compute_root_headers[128]{};
    UINT pipeline_shadow[8]{};
    UINT newer[256]{};

    std::mutex mutex;
    std::shared_ptr<UploadBlocks> uploads;
    std::vector<ListStep> steps;
    std::array<object::Retained, 2> heaps;
    HRESULT record_status = S_OK;
    bool closed = false;

    TitleList(const object::Method* functions, UINT type) : object{functions}, kind(type) {}
};

static_assert(offsetof(TitleList, kind) == 0x10);
static_assert(offsetof(TitleList, put) == 0x18);
static_assert(offsetof(TitleList, mutex) > 0x564);

struct OpenNativeList {
    AllocatorLease allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> list;
};

std::expected<OpenNativeList, HRESULT> open_native_list(ID3D12Device& device) {
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    auto allocator = take_host_allocator(device, type, frame::current());
    if (!allocator) return std::unexpected(allocator.error());
    auto list = create_closed_list(device, type);
    if (!list) return std::unexpected(list.error());
    const auto hr = (*list)->Reset(allocator->get(), nullptr);
    if (FAILED(hr)) return std::unexpected(hr);
    return OpenNativeList{std::move(*allocator), std::move(*list)};
}

HRESULT finish_native_list(const Host& host, const OpenNativeList& command) {
    const auto closed = command.list->Close();
    if (FAILED(closed)) return closed;
    command.allocator.closed();
    const auto submitted = submit_host_list(host.direct, *command.list.Get());
    if (FAILED(submitted)) command.allocator.invalidate();
    return submitted;
}

TitleList& list(const Object* self) {
    return *reinterpret_cast<TitleList*>(const_cast<Object*>(self));
}

HRESULT WINAPI query(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, supported) ? self : nullptr, out);
}

HRESULT WINAPI parent(const Object*, const Iid* iid, const Object** out) {
    return object::answer(device::is_device(iid) ? device::title_device() : nullptr, out);
}

UINT WINAPI release(const Object* self) {
    const auto previous = object::drop_reference(self);
    if (previous == 1) {
        object::clear_private_data(self);
        delete &list(self);
    }
    return previous == 0 ? 0 : previous - 1;
}

UINT WINAPI type(const Object* self) { return list(self).kind; }

HRESULT WINAPI close(const Object* self) {
    const auto zone = LARP_TRACY_ZONE("list: close");
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    recording.closed = true;
    return recording.record_status;
}

HRESULT WINAPI reset(const Object* self, const Object* allocator, const Object*) {
    const auto zone = LARP_TRACY_ZONE("list: reset");
    if (!allocator) return E_INVALIDARG;
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    recording.steps.clear();
    recording.uploads.reset();
    recording.heaps = {};
    recording.record_status = S_OK;
    recording.closed = false;
    return S_OK;
}

HRESULT WINAPI reset_x(const Object* self, const Object* allocator, const Object* pipeline, UINT) {
    return reset(self, allocator, pipeline);
}

void record(const Object* self, ListStep step) {
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    if (recording.closed || FAILED(recording.record_status)) return;
    try {
        recording.steps.push_back(std::move(step));
    } catch (const std::bad_alloc&) {
        recording.record_status = E_OUTOFMEMORY;
    }
}

void WINAPI begin_query(const Object* self, const Object* heap, UINT kind, UINT index) {
    if (kind == D3D12_QUERY_TYPE_OCCLUSION && query::occlusion_count(heap)) {
        record(self, TitleQueryControl{object::Retained(heap), index, true});
    }
}

void WINAPI end_query(const Object* self, const Object* heap, UINT kind, UINT index) {
    if (kind == D3D12_QUERY_TYPE_OCCLUSION && query::occlusion_count(heap)) {
        record(self, TitleQueryControl{object::Retained(heap), index, false});
    }
}

void WINAPI resolve_queries(const Object* self, const Object* heap, UINT kind, UINT first, UINT count,
                            const Object* buffer, UINT64 offset) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: resolve queries");
    const auto bytes = resource::buffer_bytes(buffer);
    if (!bytes || offset > bytes->size) return;

    const auto capacity = kind == D3D12_QUERY_TYPE_OCCLUSION ? query::occlusion_count(heap) : std::nullopt;
    if (capacity) count = first < *capacity ? (std::min)(count, *capacity - first) : 0;

    UINT result_size = 8;
    UINT flags = 0;
    UINT64 value = 0;
    switch (kind) {
    case D3D12_QUERY_TYPE_OCCLUSION:

        value = query::default_samples;
        break;
    case D3D12_QUERY_TYPE_BINARY_OCCLUSION: value = 1; break;
    case D3D12_QUERY_TYPE_TIMESTAMP: flags = 1; break;
    case D3D12_QUERY_TYPE_PIPELINE_STATISTICS: result_size = 88; break;
    default: result_size = 16; break;
    }

    const UINT64 output_size = UINT64{count} * result_size;
    constexpr auto max_address = (std::numeric_limits<UINT64>::max)();
    if (output_size > bytes->size - offset || offset > max_address - bytes->address ||
        output_size > max_address - bytes->address - offset) return;

    if (capacity && count != 0) {
        record(self, TitleQueryResolve{object::Retained(heap), object::Retained(buffer), bytes->address + offset,
                                      first, count});
        return;
    }

    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    if (recording.closed || FAILED(recording.record_status)) return;
    try {
        for (UINT64 i = 0; i < output_size; i += 8) {
            const bool first_word = i % result_size == 0;
            recording.steps.emplace_back(MemoryWrite{bytes->address + offset + i,
                first_word ? value : 0, 8, first_word ? flags : 0, object::Retained(buffer)});
        }
    } catch (const std::bad_alloc&) {
        recording.record_status = E_OUTOFMEMORY;
    }
}

void WINAPI copy_memory(const Object* self, UINT64 dest, UINT64 source, UINT64 size, UINT) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: copy memory");
    if (dest && source && size) record(self, MemoryCopy{dest, source, size});
}

void WINAPI copy_buffer_region(const Object* self, const Object* dest, UINT64 dest_offset,
                               const Object* source, UINT64 source_offset, UINT64 size) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: copy buffer region");
    const auto to = resource::buffer_bytes(dest);
    const auto from = resource::buffer_bytes(source);
    if (!to || !from || dest_offset > to->size || source_offset > from->size ||
        size > to->size - dest_offset || size > from->size - source_offset) return;
    constexpr auto max = (std::numeric_limits<UINT64>::max)();
    if (dest_offset > max - to->address || source_offset > max - from->address) return;
    record(self, MemoryCopy{to->address + dest_offset, from->address + source_offset, size,
                            object::Retained(dest), object::Retained(source)});
}

void WINAPI copy_resource(const Object* self, const Object* dest, const Object* source) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: copy resource");
    const auto to = resource::buffer_bytes(dest);
    const auto from = resource::buffer_bytes(source);
    if (to && from) {
        copy_buffer_region(self, dest, 0, source, 0, (std::min)(to->size, from->size));
    } else if (dest && source && dest != source && !to && !from) {
        record(self, TextureCopy{dest, source, object::Retained(dest), object::Retained(source), std::nullopt});
    }
}

void WINAPI copy_resource_x(const Object* self, const Object* dest, const Object* source, UINT) {
    copy_resource(self, dest, source);
}

void WINAPI copy_texture_region(const Object* self, const D3D12_TEXTURE_COPY_LOCATION* to, UINT x, UINT y, UINT z,
                                const D3D12_TEXTURE_COPY_LOCATION* from, const D3D12_BOX* box) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: copy texture region");
    if (!to || !from || !to->pResource || !from->pResource) return;
    const bool upload = from->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    const bool download = to->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    if (upload || download) {
        if (upload && download) return;
        const auto* footprint = upload ? from : to;
        const auto* subresource = upload ? to : from;
        if (subresource->Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) return;
        const auto* buffer = reinterpret_cast<const Object*>(footprint->pResource);
        const auto* texture = reinterpret_cast<const Object*>(subresource->pResource);
        record(self, FootprintTransfer{buffer, texture, object::Retained(buffer), object::Retained(texture),
            footprint->PlacedFootprint, subresource->SubresourceIndex, {x, y, z}, box ? std::optional(*box) : std::nullopt, upload});
        return;
    }
    if (to->Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX || from->Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
        (to->pResource == from->pResource && to->SubresourceIndex == from->SubresourceIndex)) return;
    const auto* dest = reinterpret_cast<const Object*>(to->pResource);
    const auto* source = reinterpret_cast<const Object*>(from->pResource);
    const TextureRegion region{to->SubresourceIndex, from->SubresourceIndex, {x, y, z},
                               box ? std::optional(*box) : std::nullopt};
    record(self, TextureCopy{dest, source, object::Retained(dest), object::Retained(source), region});
}

void WINAPI copy_texture_region_x(const Object* self, const D3D12_TEXTURE_COPY_LOCATION* to, UINT x, UINT y, UINT z,
                                  const D3D12_TEXTURE_COPY_LOCATION* from, const D3D12_BOX* box, UINT) {
    copy_texture_region(self, to, x, y, z, from, box);
}

constexpr D3D12_GLOBAL_BARRIER full_barrier{
    D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_ACCESS_COMMON,
};

void take_global(TitleBarriers& batch, D3D12_GLOBAL_BARRIER barrier) {
    constexpr UINT sync_image = 0x1 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x80 | 0x200 | 0x400 | 0x800 | 0x1000;
    constexpr UINT access_image = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x80 | 0x200 |
                                  0x400 | 0x800 | 0x1000 | 0x2000 | 0x10000;
    const auto known_access = [](UINT access) {
        return access == D3D12_BARRIER_ACCESS_NO_ACCESS || (access & ~access_image) == 0;
    };
    if (((barrier.SyncBefore | barrier.SyncAfter) & ~sync_image) ||
        !known_access(barrier.AccessBefore) || !known_access(barrier.AccessAfter)) {
        batch.globals.push_back(full_barrier);
        return;
    }
    if (!barrier.SyncBefore || !barrier.SyncAfter) return;
    if (barrier.SyncAfter & D3D12_BARRIER_SYNC_EXECUTE_INDIRECT) barrier.SyncAfter |= D3D12_BARRIER_SYNC_COMPUTE_SHADING;
    if (barrier.AccessAfter & D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT) barrier.AccessAfter |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;

    constexpr std::array<UINT, 5> image_layouts{
        0x80 | 0x400 | 0x800 | 0x10, 0x80 | 0x800 | 0x40 | 0x2000 | 0x10000,
        0x8, 0x20 | 0x40, 0x1000,
    };
    UINT texture_access = 0;
    for (const auto layout : image_layouts) texture_access |= layout;
    texture_access &= barrier.AccessBefore | barrier.AccessAfter;
    const bool any_access = barrier.AccessBefore == D3D12_BARRIER_ACCESS_COMMON ||
                            barrier.AccessAfter == D3D12_BARRIER_ACCESS_COMMON;
    const bool no_access = barrier.AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS ||
                           barrier.AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS;
    const bool compatible = any_access ? barrier.AccessAfter == D3D12_BARRIER_ACCESS_COMMON :
        std::any_of(image_layouts.begin(), image_layouts.end(), [&](UINT value) { return (texture_access & ~value) == 0; });
    if (no_access || !compatible) barrier.AccessBefore = barrier.AccessAfter = D3D12_BARRIER_ACCESS_COMMON;
    batch.globals.push_back(barrier);
}

void take_texture(TitleBarriers& batch, D3D12_TEXTURE_BARRIER barrier, const Object* resource) {
    if (!resource) return;
    barrier.pResource = nullptr;
    batch.textures.push_back({barrier, resource, object::Retained(resource)});
}

void barrier_record_failed(const Object* self) {
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    recording.record_status = E_OUTOFMEMORY;
}

void WINAPI barrier_groups(const Object* self, UINT count, const D3D12_BARRIER_GROUP* groups) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: barrier groups");
    if (count == 0) return;
    try {
        TitleBarriers batch;
        if (!groups || count > 256) batch.globals.push_back(full_barrier);
        else {
            for (UINT index = 0; index < count; ++index) {
                const auto& group = groups[index];
                if (group.NumBarriers == 0 || group.NumBarriers > 1024) {
                    batch.globals.push_back(full_barrier);
                } else if (group.Type == D3D12_BARRIER_TYPE_BUFFER && group.pBufferBarriers) {
                    for (UINT item = 0; item < group.NumBarriers; ++item) {
                        const auto& b = group.pBufferBarriers[item];
                        take_global(batch, {b.SyncBefore, b.SyncAfter, b.AccessBefore, b.AccessAfter});
                    }
                } else if (group.Type == D3D12_BARRIER_TYPE_TEXTURE && group.pTextureBarriers) {
                    for (UINT item = 0; item < group.NumBarriers; ++item) {
                        const auto& b = group.pTextureBarriers[item];
                        take_texture(batch, b, reinterpret_cast<const Object*>(b.pResource));
                    }
                } else {
                    batch.globals.push_back(full_barrier);
                }
            }
        }
        if (!batch.globals.empty() || !batch.textures.empty()) record(self, std::move(batch));
    } catch (const std::bad_alloc&) {
        barrier_record_failed(self);
    }
}

UINT WINAPI legacy_barriers(const Object* self, UINT count, const D3D12_RESOURCE_BARRIER* barriers) {
    if (!barriers) return 0;
    try {
        TitleBarriers batch;
        for (UINT index = 0; index < count; ++index) {
            const auto& entry = barriers[index];
            if (entry.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                if (entry.Flags & D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) continue;
                const auto& b = entry.Transition;
                const auto* resource = reinterpret_cast<const Object*>(b.pResource);
                if (resource::buffer_bytes(resource)) batch.globals.push_back(full_barrier);
                else {
                    take_texture(batch, {D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_SYNC_ALL,
                        D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_ACCESS_COMMON,
                        legacy_texture_layout(b.StateBefore), legacy_texture_layout(b.StateAfter), nullptr,
                        {b.Subresource, 0, 0, 0, 0, 0}, D3D12_TEXTURE_BARRIER_FLAG_NONE}, resource);
                }
            } else if (entry.Type == D3D12_RESOURCE_BARRIER_TYPE_UAV ||
                       entry.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
                batch.globals.push_back(full_barrier);
            }
        }
        if (!batch.globals.empty() || !batch.textures.empty()) record(self, std::move(batch));
    } catch (const std::bad_alloc&) {
        barrier_record_failed(self);
    }
    return 0;
}

void record_clear(const Object* self, UINT64 handle, UINT count, const D3D12_RECT* rects, bool depth_view,
                  const float* color, UINT flags, float depth, UINT8 stencil) {
    const auto view = descriptors::target_view(handle, depth_view);
    if (!view || !view->resource) return;
    try {
        TitleClear clear{*view, object::Retained(view->resource), {}};
        if (rects) clear.rects.assign(rects, rects + count);
        if (color) std::copy_n(color, clear.color.size(), clear.color.begin());
        clear.flags = flags;
        clear.depth = depth;
        clear.stencil = stencil;
        clear.depth_view = depth_view;
        record(self, std::move(clear));
    } catch (const std::bad_alloc&) {
        barrier_record_failed(self);
    }
}

void WINAPI clear_rtv(const Object* self, UINT64 handle, const float* color, UINT count, const D3D12_RECT* rects) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: clear");
    if (color) record_clear(self, handle, count, rects, false, color, 0, 0, 0);
}

void WINAPI clear_dsv(const Object* self, UINT64 handle, UINT flags, float depth, UINT8 stencil,
                      UINT count, const D3D12_RECT* rects) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: clear");
    if (flags & 3u) record_clear(self, handle, count, rects, true, nullptr, flags & 3u, depth, stencil);
}

void WINAPI set_descriptor_heaps(const Object* self, UINT count, const Object* const* supplied) {
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    if (recording.closed) return;
    std::array<object::Retained, 2> heaps;
    for (UINT index = 0; supplied && index < count; ++index) {
        const auto kind = descriptors::shader_heap_kind(supplied[index]);
        if (kind) heaps[*kind] = object::Retained(supplied[index]);
    }
    recording.heaps = std::move(heaps);
}

void WINAPI write32(const Object* self, UINT64 address, UINT value, UINT, UINT) {
    record(self, MemoryWrite{address, value, 4, 0});
}

void WINAPI write64(const Object* self, UINT64 address, UINT64 value, UINT, UINT flags) {
    record(self, MemoryWrite{address, value, 8, flags});
}

template<bool Wide>
void WINAPI wait_value(const Object* self, UINT64 address, UINT comparison, UINT64 reference) {
    record(self, MemoryWait{address, reference, comparison, Wide});
}

unsigned char* WINAPI allocate_upload(const Object* self, UINT size, UINT alignment) {
    const auto zone = LARP_TRACY_ZONE_FINE("list: allocate upload");
    if (!self) return nullptr;
    const auto align = (std::max)(16u, alignment);
    if (!std::has_single_bit(align)) return nullptr;
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    if (recording.closed) return nullptr;
    try {
        const auto length = static_cast<std::size_t>(size) + align;
        auto block = std::make_unique<unsigned char[]>(length);
        const auto address = reinterpret_cast<UINT_PTR>(block.get());
        auto* result = block.get() + ((align - address % align) % align);
        if (!recording.uploads) recording.uploads = std::make_shared<UploadBlocks>();
        recording.uploads->push_back(std::move(block));
        return result;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

const auto make_functions = [](bool newer) {
    std::array<object::Method, 160> table{};
    object::initialize_table(table);
    const auto set = [&](std::size_t slot, object::Method body) {
        table[newer && slot >= 59 ? slot + 2 : slot] = body;
    };
    set(0, method(query));
    set(2, method(release));
    set(7, method(parent));
    set(8, method(type));
    set(9, method(close));
    set(10, method(reset));
    set(15, method(copy_buffer_region));
    set(16, method(copy_texture_region));
    set(17, method(copy_resource));
    set(26, method(legacy_barriers));
    set(28, method(begin_query));
    set(29, method(end_query));
    set(30, method(resolve_queries));
    set(32, method(set_descriptor_heaps));
    set(51, method(clear_dsv));
    set(52, method(clear_rtv));
    set(60, method(copy_memory));
    set(83, method(copy_texture_region_x));
    set(84, method(copy_resource_x));
    set(69, method(write32));
    set(70, method(write64));
    set(71, method(wait_value<false>));
    set(72, method(wait_value<true>));
    set(137, method(reset_x));
    if (newer) {
        table[146] = method(barrier_groups);
        table[148] = method(allocate_upload);
    }
    return table;
};

const auto old_functions = make_functions(false);
const auto new_functions = make_functions(true);

} // namespace

void MemoryCopy::run() const {
    if (!size || dest == source || !mapped(source, size, false) || !mapped(dest, size, true)) return;
    auto* to = reinterpret_cast<void*>(dest);
    const auto* from = reinterpret_cast<const void*>(source);
    const UINT64 distance = dest > source ? dest - source : source - dest;
    if (distance >= size) {
        copy_mapped(to, from, size);
        return;
    }

    std::unique_ptr<unsigned char[]> snapshot(new (std::nothrow) unsigned char[size]);
    if (snapshot && copy_mapped(snapshot.get(), from, size)) {
        copy_mapped(to, snapshot.get(), size);
    }
}

void MemoryWrite::run() const {
    auto output = value;
    if (flags == 1) {
        using Clock = std::chrono::steady_clock;
        using Tick = std::chrono::duration<UINT64, std::ratio<1, 100000000>>;
        static const auto started = Clock::now();
        output = std::chrono::duration_cast<Tick>(Clock::now() - started).count();
    } else if (flags == 2) {
        LARGE_INTEGER ticks{};
        QueryPerformanceCounter(&ticks);
        output = static_cast<UINT64>(ticks.QuadPart);
    }
    if (write_fence_address(address, output, bytes)) return;
    if (mapped(address, bytes, true)) copy_mapped(reinterpret_cast<void*>(address), &output, bytes);
}

void TitleQueryControl::run(query::Tracker& tracker) const {
    if (begin) tracker.begin(heap.get(), index);
    else tracker.end(heap.get(), index);
}

void TitleQueryResolve::run() const {
    for (UINT index = 0; index < count; ++index) {
        const auto value = query::occlusion_value(heap.get(), first + index);
        MemoryWrite{address + UINT64{index} * 8, value, 8, 0}.run();
    }
}

void record_host_work(const Object* self, HostWorkKind kind, HostWorkRecorder encode) {
    if (self && (self->table == old_functions.data() || self->table == new_functions.data())) {
        record(self, HostWork{kind, std::move(encode)});
    }
}

HRESULT HostWork::run(query::Tracker& tracker) const {
    const auto drawing = kind == HostWorkKind::draw;
    if (!encode) {
        if (drawing) tracker.drawn(false, {});
        return S_FALSE;
    }

    const auto host = title_host();
    if (!host) return host.error();
    const auto command = open_native_list(*(*host)->device.Get());
    if (!command) {
        if (drawing) tracker.drawn(false, {});
        return command.error();
    }
    auto& list = *command->list.Get();
    const auto counting = drawing && tracker.capture(**host, list);
    encode(list);
    if (counting) tracker.resolve(list);
    const auto submitted = finish_native_list(**host, *command);
    if (drawing) {
        if (FAILED(submitted)) tracker.drawn(false, {});
        else tracker.drawn(true, counting ? tracker.samples() : std::nullopt);
    }
    return submitted;
}

HRESULT TextureCopy::run() const {
    const auto host = title_host();
    if (!host) return host.error();
    const auto to = resource::host_texture(dest);
    const auto from = resource::host_texture(source);
    if (!to) return to.error();
    if (!from) return from.error();
    auto& dst = *(*to)->texture.Get();
    auto& src = *(*from)->texture.Get();
    const auto a = dst.GetDesc();
    const auto b = src.GetDesc();
    if (resource::format_family(a.Format) != resource::format_family(b.Format) || a.Dimension != b.Dimension ||
        a.SampleDesc.Count != b.SampleDesc.Count || a.SampleDesc.Quality != b.SampleDesc.Quality) {
        return E_INVALIDARG;
    }
    const auto dimensions = [](const D3D12_RESOURCE_DESC& desc, const std::array<UINT, 3>& shape, UINT index)
        -> std::optional<std::array<UINT64, 3>> {
        if (index >= UINT64{shape[0]} * shape[1] * shape[2]) return std::nullopt;
        const auto mip = index % shape[0];
        return std::array<UINT64, 3>{
            (std::max)(UINT64{1}, desc.Width >> mip), (std::max)(UINT64{1}, UINT64{desc.Height} >> mip),
            desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
                ? (std::max)(UINT64{1}, UINT64{desc.DepthOrArraySize} >> mip) : 1,
        };
    };
    if (region) {
        const auto dst_size = dimensions(a, (*to)->shape, region->dest_subresource);
        const auto src_size = dimensions(b, (*from)->shape, region->source_subresource);
        if (!dst_size || !src_size) return E_INVALIDARG;
        auto copied = *src_size;
        if (region->source_box) {
            const auto& box = *region->source_box;
            const std::array lower{box.left, box.top, box.front};
            const std::array upper{box.right, box.bottom, box.back};
            for (std::size_t axis = 0; axis < copied.size(); ++axis) {
                if (upper[axis] <= lower[axis] || upper[axis] > (*src_size)[axis]) return E_INVALIDARG;
                copied[axis] = upper[axis] - lower[axis];
            }
        }
        for (std::size_t axis = 0; axis < copied.size(); ++axis) {
            if (UINT64{region->dest_origin[axis]} + copied[axis] > (*dst_size)[axis]) return E_INVALIDARG;
        }
    } else if (a.Width != b.Width || a.Height != b.Height || a.DepthOrArraySize != b.DepthOrArraySize ||
               a.MipLevels != b.MipLevels) {
        return E_INVALIDARG;
    }

    const auto command = open_native_list(*(*host)->device.Get());
    if (!command) return command.error();
    auto& list = *command->list.Get();


    std::vector<D3D12_TEXTURE_BARRIER> before, after;
    const auto bracket = [&](resource::HostTitleTexture& texture, D3D12_BARRIER_ACCESS access,
                             std::optional<UINT> index) {
        const auto append = [&](const SubresourceLayout& entry) {
            if (texture_layout_holds(entry.layout, access)) return;
            const auto barriers = bracket_texture(*texture.texture.Get(), entry.range, entry.layout, access);
            before.push_back(barriers[0]);
            after.push_back(barriers[1]);
        };
        if (index) {
            const auto current = texture.subresources.empty() ? texture.layout : texture.subresources[*index];
            append({{*index, 0, 0, 0, 0, 0}, current});
        } else {
            for (const auto& entry : texture.layouts()) append(entry);
        }
    };
    bracket(**from, D3D12_BARRIER_ACCESS_COPY_SOURCE, region ? std::optional(region->source_subresource) : std::nullopt);
    bracket(**to, D3D12_BARRIER_ACCESS_COPY_DEST, region ? std::optional(region->dest_subresource) : std::nullopt);
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = static_cast<UINT>(before.size());
    group.pTextureBarriers = before.data();
    if (!before.empty()) list.Barrier(1, &group);
    if (region) {
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = &dst;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        destination.SubresourceIndex = region->dest_subresource;
        D3D12_TEXTURE_COPY_LOCATION source_location{};
        source_location.pResource = &src;
        source_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        source_location.SubresourceIndex = region->source_subresource;
        const auto [x, y, z] = region->dest_origin;
        const auto* box = region->source_box ? &*region->source_box : nullptr;
        list.CopyTextureRegion(&destination, x, y, z, &source_location, box);
    } else {
        list.CopyResource(&dst, &src);
    }
    group.pTextureBarriers = after.data();
    if (!before.empty()) list.Barrier(1, &group);
    return finish_native_list(**host, *command);
}

HRESULT TitleBarriers::run() const {
    const auto host = title_host();
    if (!host) return host.error();
    const auto command = open_native_list(*(*host)->device.Get());
    if (!command) return command.error();
    auto& list = *command->list.Get();

    std::vector<D3D12_TEXTURE_BARRIER> native;
    std::vector<resource::HostTitleTexture*> copies;
    native.reserve(textures.size());
    copies.reserve(textures.size());
    for (const auto& entry : textures) {
        const auto copy = resource::host_texture(entry.resource);
        if (!copy) continue;
        auto& texture = **copy;
        auto barrier = entry.barrier;
        const auto translated_before = translate_texture_barrier_side(
            static_cast<UINT>(barrier.LayoutBefore), barrier.AccessBefore, barrier.SyncBefore, texture.depth_unordered);
        const auto translated_after = translate_texture_barrier_side(
            static_cast<UINT>(barrier.LayoutAfter), barrier.AccessAfter, barrier.SyncAfter, texture.depth_unordered);
        barrier.pResource = texture.texture.Get();
        barrier.LayoutBefore = translated_before.layout;
        barrier.LayoutAfter = translated_after.layout;
        barrier.AccessBefore = translated_before.access;
        barrier.AccessAfter = translated_after.access;
        barrier.SyncBefore = translated_before.sync;
        barrier.SyncAfter = translated_after.sync;
        const auto range = barrier.Subresources;
        if (range.NumMipLevels != 0 || range.IndexOrFirstMipLevel != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            // Reserve before executing the GPU work. After submission the
            // tracked layout change can be applied without an allocation.
            texture.subresources.reserve(
                static_cast<std::size_t>(texture.shape[0]) * texture.shape[1] * texture.shape[2]);
        }
        native.push_back(barrier);
        copies.push_back(&texture);
    }
    std::array<D3D12_BARRIER_GROUP, 2> groups{};
    UINT count = 0;
    if (!globals.empty()) {
        auto& group = groups[count++];
        group.Type = D3D12_BARRIER_TYPE_GLOBAL;
        group.NumBarriers = static_cast<UINT>(globals.size());
        group.pGlobalBarriers = globals.data();
    }
    if (!native.empty()) {
        auto& group = groups[count++];
        group.Type = D3D12_BARRIER_TYPE_TEXTURE;
        group.NumBarriers = static_cast<UINT>(native.size());
        group.pTextureBarriers = native.data();
    }
    if (count == 0) return S_OK;
    list.Barrier(count, groups.data());
    const auto hr = finish_native_list(**host, *command);
    if (SUCCEEDED(hr)) {
        for (std::size_t index = 0; index < native.size(); ++index) {
            copies[index]->stated(native[index].Subresources, native[index].LayoutAfter);
        }
    }
    return hr;
}

HRESULT TitleClear::run() const {
    const auto host = title_host();
    if (!host) return host.error();
    const auto texture = resource::host_texture(view.resource);
    if (!texture) return texture.error();
    auto& device = *(*host)->device.Get();
    auto* target = (*texture)->texture.Get();
    using Microsoft::WRL::ComPtr;

    const auto heap_type = depth_view ? D3D12_DESCRIPTOR_HEAP_TYPE_DSV : D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    const D3D12_DESCRIPTOR_HEAP_DESC desc{heap_type, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    auto hr = device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap.GetAddressOf()));
    if (FAILED(hr)) return hr;
    const auto handle = heap->GetCPUDescriptorHandleForHeapStart();

    const auto command = open_native_list(device);
    if (!command) return command.error();
    auto& list = *command->list.Get();

    const auto host_format = [&](DXGI_FORMAT format) {
        const auto pc = format >= 118 && format <= 120 ? static_cast<DXGI_FORMAT>(format - 73) : format;
        const auto actual = target->GetDesc().Format;
        return resource::format_family(pc) == resource::format_family(actual) ? pc : (*texture)->view_format;
    };
    const auto count = static_cast<UINT>(rects.size());
    const auto* bounds = count == 0 ? nullptr : rects.data();
    if (depth_view) {
        D3D12_DEPTH_STENCIL_VIEW_DESC depth_desc{};
        if (view.described) {
            static_assert(sizeof(depth_desc) == sizeof(view.desc));
            std::memcpy(&depth_desc, view.desc.data(), sizeof(depth_desc));
            depth_desc.Format = host_format(depth_desc.Format);
        } else {
            depth_desc.Format = (*texture)->view_format;
            depth_desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        }
        device.CreateDepthStencilView(target, &depth_desc, handle);
        list.ClearDepthStencilView(handle, static_cast<D3D12_CLEAR_FLAGS>(flags), depth, stencil, count, bounds);
    } else {
        D3D12_RENDER_TARGET_VIEW_DESC color_desc{};
        if (view.described) {
            static_assert(sizeof(color_desc) == sizeof(view.desc));
            std::memcpy(&color_desc, view.desc.data(), sizeof(color_desc));
            color_desc.Format = host_format(color_desc.Format);
        }
        device.CreateRenderTargetView(target, view.described ? &color_desc : nullptr, handle);
        list.ClearRenderTargetView(handle, color.data(), count, bounds);
    }

    return finish_native_list(**host, *command);
}

HRESULT FootprintTransfer::run() const {
    const auto host = title_host();
    if (!host) return host.error();
    const auto title_data = resource::buffer_bytes(buffer);
    const auto gpu_texture = resource::host_texture(texture);
    if (!title_data || !gpu_texture) return E_INVALIDARG;
    auto& backing = **gpu_texture;
    const auto& footprint = placed.Footprint;
    const UINT total = backing.shape[0] * backing.shape[1] * backing.shape[2];
    if (subresource >= total || !footprint.Width || !footprint.Height || !footprint.Depth) return E_INVALIDARG;
    auto& image = *backing.texture.Get();
    const auto image_desc = image.GetDesc();
    if (image_desc.SampleDesc.Count != 1 ||
        resource::format_family(image_desc.Format) != resource::format_family(footprint.Format)) return E_INVALIDARG;

    resource::ResourceDesc row_desc{};
    row_desc.dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    row_desc.width = footprint.Width;
    row_desc.height = footprint.Height;
    row_desc.depth_or_array_size = 1;
    row_desc.mip_levels = 1;
    row_desc.format = footprint.Format;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT host_footprint{};
    UINT image_rows = 0;
    UINT64 row_size = 0;
    UINT64 computed = 0;
    resource::copyable_footprints(nullptr, &row_desc, 0, 1, 0, &host_footprint, &image_rows, &row_size, &computed);
    if (computed == (std::numeric_limits<UINT64>::max)() || !image_rows || row_size > footprint.RowPitch) {
        return E_INVALIDARG;
    }
    host_footprint.Footprint = footprint;
    const UINT64 host_pitch = (row_size + 255) & ~UINT64{255};
    host_footprint.Footprint.RowPitch = static_cast<UINT>(host_pitch);
    const UINT64 rows = UINT64{image_rows} * footprint.Depth;
    constexpr UINT64 maximum = (std::numeric_limits<UINT64>::max)();
    if (rows > maximum / host_pitch || rows > maximum / footprint.RowPitch) return E_INVALIDARG;
    const auto host_size = rows * host_pitch;
    const auto title_size = (rows - 1) * footprint.RowPitch + row_size;
    if (placed.Offset > title_data->size || title_size > title_data->size - placed.Offset ||
        placed.Offset > maximum - title_data->address) return E_INVALIDARG;
    const auto address = title_data->address + placed.Offset;
    if (!mapped(address, title_size, !upload)) return E_INVALIDARG;

    const UINT mip = subresource % backing.shape[0];
    const std::array<UINT64, 3> image_size{
        (std::max)(UINT64{1}, image_desc.Width >> mip),
        (std::max)(UINT64{1}, UINT64{image_desc.Height} >> mip),
        image_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
            ? (std::max)(UINT64{1}, UINT64{image_desc.DepthOrArraySize} >> mip) : 1,
    };
    const std::array<UINT64, 3> buffer_size{footprint.Width, footprint.Height, footprint.Depth};
    const auto& source_size = upload ? buffer_size : image_size;
    const auto& dest_size = upload ? image_size : buffer_size;
    auto extent = source_size;
    if (source_box) {
        const auto& box = *source_box;
        const std::array lo{box.left, box.top, box.front};
        const std::array hi{box.right, box.bottom, box.back};
        for (std::size_t axis = 0; axis < extent.size(); ++axis) {
            if (hi[axis] <= lo[axis] || hi[axis] > source_size[axis]) return E_INVALIDARG;
            extent[axis] = hi[axis] - lo[axis];
        }
    }
    for (std::size_t axis = 0; axis < extent.size(); ++axis) {
        if (UINT64{dest_origin[axis]} + extent[axis] > dest_size[axis]) return E_INVALIDARG;
        // Readbacks replace the whole destination footprint. The title
        // puts a smaller source rectangle in a correspondingly sized footprint.
        if (!upload && (dest_origin[axis] != 0 || extent[axis] != dest_size[axis])) return E_INVALIDARG;
    }

    auto staging = upload ? create_upload_buffer(**host, host_size) : create_readback_buffer(**host, host_size);
    if (!staging) return staging.error();
    auto* title_bytes = reinterpret_cast<unsigned char*>(address);
    constexpr D3D12_RANGE empty{0, 0};
    const D3D12_RANGE range{0, host_size};
    if (upload) {
        void* data = nullptr;
        const auto hr = (*staging)->Map(0, &empty, &data);
        if (FAILED(hr)) return hr;
        auto* transfer = static_cast<unsigned char*>(data);
        for (UINT64 row = 0; row < rows; ++row) {
            if (!copy_mapped(transfer + row * host_pitch, title_bytes + row * footprint.RowPitch, row_size)) {
                (*staging)->Unmap(0, &empty);
                return E_INVALIDARG;
            }
        }
        (*staging)->Unmap(0, &range);
    }

    const auto command = open_native_list(*(*host)->device.Get());
    if (!command) return command.error();
    auto& list = *command->list.Get();
    D3D12_TEXTURE_COPY_LOCATION native_buffer{};
    native_buffer.pResource = staging->Get();
    native_buffer.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    native_buffer.PlacedFootprint = host_footprint;
    D3D12_TEXTURE_COPY_LOCATION native_texture{};
    native_texture.pResource = &image;
    native_texture.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    native_texture.SubresourceIndex = subresource;
    const auto access = upload ? D3D12_BARRIER_ACCESS_COPY_DEST : D3D12_BARRIER_ACCESS_COPY_SOURCE;
    const auto state = backing.subresources.empty() ? backing.layout : backing.subresources[subresource];
    const auto bracket = bracket_texture(image, {subresource, 0, 0, 0, 0, 0}, state, access);
    const bool apply = !texture_layout_holds(state, access);
    D3D12_BARRIER_GROUP group{};
    if (apply) {
        group.Type = D3D12_BARRIER_TYPE_TEXTURE;
        group.NumBarriers = 1;
        group.pTextureBarriers = &bracket[0];
        list.Barrier(1, &group);
    }
    const auto& to = upload ? native_texture : native_buffer;
    const auto& from = upload ? native_buffer : native_texture;
    const auto [x, y, z] = dest_origin;
    list.CopyTextureRegion(&to, x, y, z, &from, source_box ? &*source_box : nullptr);
    if (apply) {
        group.pTextureBarriers = &bracket[1];
        list.Barrier(1, &group);
    }
    const auto copied = finish_native_list(**host, *command);
    if (FAILED(copied) || upload) return copied;

    void* data = nullptr;
    auto hr = (*staging)->Map(0, &range, &data);
    if (FAILED(hr)) return hr;
    const auto* transfer = static_cast<const unsigned char*>(data);
    for (UINT64 row = 0; row < rows; ++row) {
        if (!copy_mapped(title_bytes + row * footprint.RowPitch, transfer + row * host_pitch, row_size)) {
            (*staging)->Unmap(0, &empty);
            return E_INVALIDARG;
        }
    }
    (*staging)->Unmap(0, &empty);
    return S_OK;
}

bool MemoryWait::met() const {
    UINT64 current = 0;
    const SIZE_T size = wide ? 8 : 4;
    SIZE_T read = 0;
    if (const auto fence = read_fence_address(address)) {
        current = wide ? *fence : static_cast<UINT>(*fence);
    } else if (address == 0 ||
               !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &current, size, &read) ||
               read != size) {
        return true;
    }
    const UINT64 target = wide ? reference : static_cast<UINT>(reference);
    switch (comparison) {
    case 1: return false;
    case 2: return current < target;
    case 3: return current == target;
    case 4: return current <= target;
    case 5: return current > target;
    case 6: return current != target;
    case 7: return current >= target;
    default: return true;
    }
}

HRESULT WINAPI create_title_list(const Object*, UINT, UINT kind, const Object* allocator, const Object*,
                                 const Iid* iid, const Object** out) {
    if (!allocator) return E_INVALIDARG;
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    const auto& functions = device::newer() ? new_functions : old_functions;
    auto* created = new (std::nothrow) TitleList(functions.data(), kind);
    if (!created) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    return object::answer(&created->object, out);
}

HRESULT WINAPI create_title_list_x(const Object* device, const TitleListDesc* desc,
                                   const Object* allocator, const Object* pipeline, const Iid* iid, const Object** out) {
    if (!desc) return E_INVALIDARG;
    return create_title_list(device, desc->nodes, desc->kind, allocator, pipeline, iid, out);
}

TitleRecording take_title_list(const Object* self) {
    if (!self || (self->table != old_functions.data() && self->table != new_functions.data())) return {};
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    if (!recording.closed || FAILED(recording.record_status)) return {};
    return {std::exchange(recording.steps, {}), recording.uploads,
            {object::Retained(recording.heaps[0].get()), object::Retained(recording.heaps[1].get())}};
}

} // namespace larp::gpu
