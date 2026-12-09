#include <larp/gpu/title_resource.hpp>

#include <larp/gpu/barriers.hpp>
#include <larp/gpu/device.hpp>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

namespace larp::gpu::resource {
namespace {

using object::Iid;
using object::Object;
using object::method;

static_assert(sizeof(D3D12_HEAP_PROPERTIES) == 20);
static_assert(sizeof(D3D12_HEAP_DESC) == 48);

constexpr UINT64 kib_64 = UINT64{64} << 10;
constexpr UINT64 mib_2 = UINT64{2} << 20;
constexpr UINT64 graphics_allocator = UINT64{128} << 16;

struct Allocator {
    AllocRoutine alloc;
    FreeRoutine free;
};

std::mutex allocator_mutex;
std::optional<Allocator> allocator;

struct MemoryDeleter {
    FreeRoutine free = nullptr;
    UINT64 attributes = 0;

    void operator()(void* data) const {
        if (free) free(data, attributes);
        else _aligned_free(data);
    }
};
using Memory = std::unique_ptr<void, MemoryDeleter>;

std::expected<Memory, HRESULT> make_memory(UINT64 size, UINT64 align, std::optional<D3D12_HEAP_TYPE> heap) {
    constexpr auto max = static_cast<UINT64>((std::numeric_limits<std::ptrdiff_t>::max)());
    if (size == 0 || !std::has_single_bit(align) || align > max || size > max - (align - 1)) {
        return std::unexpected(E_INVALIDARG);
    }
    std::optional<Allocator> title;
    if (heap) {
        std::scoped_lock lock(allocator_mutex);
        title = allocator;
    }

    Memory memory;
    if (title) {
        const UINT64 pages = size >= mib_2 ? 2 : 1;
        const UINT64 kind = *heap == D3D12_HEAP_TYPE_DEFAULT ? 1 : 3;
        const auto log = static_cast<UINT64>(std::countr_zero(align));
        const auto attrs = graphics_allocator | (pages << 14) | (log << 24) | (kind << 29);
        memory = Memory(title->alloc(size, attrs), {title->free, attrs});
    } else {
        memory.reset(_aligned_malloc(size, align));
    }
    if (!memory) return std::unexpected(E_OUTOFMEMORY);
    std::memset(memory.get(), 0, size);
    return memory;
}

struct Heap {
    Object object;
    D3D12_HEAP_DESC desc;
    Memory memory;
};

struct Resource {
    Object object;
    ResourceDesc desc;
    D3D12_HEAP_PROPERTIES heap;
    UINT heap_flags;
    Memory memory;
    object::Retained placement;
    UINT64 address;
    UINT layout;
    std::optional<D3D12_CLEAR_VALUE> clear;
    std::vector<UINT> casts;
};

static_assert(offsetof(Heap, object) == 0);
static_assert(offsetof(Resource, object) == 0);

const std::array heap_iids{
    Iid{__uuidof(ID3D12Heap)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};
const std::array resource_iids{
    Iid{__uuidof(ID3D12Resource)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

HRESULT WINAPI parent(const Object*, const Iid* iid, const Object** out) {
    return object::answer(device::is_device(iid) ? device::title_device() : nullptr, out);
}

template<class T>
UINT WINAPI release(const Object* self) {
    const auto previous = object::drop_reference(self);
    if (previous == 1) {
        object::clear_private_data(self);
        delete reinterpret_cast<const T*>(self);
    }
    return previous == 0 ? 0 : previous - 1;
}

HRESULT WINAPI heap_query(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, heap_iids) ? self : nullptr, out);
}

HRESULT WINAPI resource_query(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, resource_iids) ? self : nullptr, out);
}

void WINAPI heap_desc(const Object* self, D3D12_HEAP_DESC* out) {
    if (out) *out = reinterpret_cast<const Heap*>(self)->desc;
}

HRESULT WINAPI map(const Object* self, UINT, const D3D12_RANGE*, void** out) {
    if (out) *out = reinterpret_cast<void*>(reinterpret_cast<const Resource*>(self)->address);
    return S_OK;
}

void WINAPI unmap(const Object*, UINT, const D3D12_RANGE*) {}

void WINAPI resource_desc(const Object* self, ResourceDesc* out) {
    if (out) *out = reinterpret_cast<const Resource*>(self)->desc;
}

UINT64 WINAPI gpu_address(const Object* self) { return reinterpret_cast<const Resource*>(self)->address; }

HRESULT WINAPI heap_properties(const Object* self, D3D12_HEAP_PROPERTIES* properties, UINT* flags) {
    const auto& resource = *reinterpret_cast<const Resource*>(self);
    if (properties) *properties = resource.heap;
    if (flags) *flags = resource.heap_flags;
    return S_OK;
}

template<class T>
std::array<object::Method, 32> base_table(object::Method query) {
    std::array<object::Method, 32> table{};
    object::initialize_table(table);
    table[0] = query;
    table[2] = method(release<T>);
    table[7] = method(parent);
    return table;
}

const auto heap_functions = [] {
    auto table = base_table<Heap>(method(heap_query));
    table[8] = method(heap_desc);
    return table;
}();

const auto resource_functions = [] {
    auto table = base_table<Resource>(method(resource_query));
    table[8] = method(map);
    table[9] = method(unmap);
    table[10] = method(resource_desc);
    table[11] = method(gpu_address);
    table[14] = method(heap_properties);
    return table;
}();

HRESULT make_resource(const ResourceDesc& desc, D3D12_HEAP_PROPERTIES heap, UINT heap_flags,
                      Memory memory, object::Retained placement, UINT64 address, UINT layout,
                      const D3D12_CLEAR_VALUE* clear, std::span<const UINT> casts, const Iid* iid, const Object** out) {
    if (!object::is(iid, resource_iids)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    try {
        auto* made = new Resource{{resource_functions.data()}, desc, heap, heap_flags, std::move(memory),
                                  std::move(placement), address, layout,
                                  clear ? std::optional(*clear) : std::nullopt, {casts.begin(), casts.end()}};
        return object::answer(&made->object, out);
    } catch (const std::bad_alloc&) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
}

HRESULT committed(const D3D12_HEAP_PROPERTIES* heap, UINT flags, const ResourceDesc* desc, UINT layout,
                  const D3D12_CLEAR_VALUE* clear, std::span<const UINT> casts, const Iid* iid, const Object** out) {
    if (!heap || !desc) return E_INVALIDARG;
    const auto info = footprint(*desc);
    if (!info) return E_INVALIDARG;
    auto memory = make_memory(info->SizeInBytes, info->Alignment, heap->Type);
    if (!memory) return memory.error();

    const auto address = reinterpret_cast<UINT64>(memory->get());
    return make_resource(*desc, *heap, flags, std::move(*memory), {}, address, layout, clear, casts, iid, out);
}

} // namespace

void use_allocator(AllocRoutine alloc, FreeRoutine free) {
    if (!alloc || !free) return;
    std::scoped_lock lock(allocator_mutex);
    if (!allocator) allocator = Allocator{alloc, free};
}

HRESULT WINAPI create_heap(const Object*, const D3D12_HEAP_DESC* desc, const Iid* iid, const Object** out) {
    if (!desc || (desc->Alignment != 0 && !std::has_single_bit(desc->Alignment))) return E_INVALIDARG;
    auto memory = make_memory(desc->SizeInBytes, (std::max)(desc->Alignment, kib_64), std::nullopt);
    if (!memory) return memory.error();
    if (!object::is(iid, heap_iids)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    auto* made = new (std::nothrow) Heap{{heap_functions.data()}, *desc, std::move(*memory)};
    if (!made) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    return object::answer(&made->object, out);
}

HRESULT WINAPI create_committed(const Object*, const D3D12_HEAP_PROPERTIES* heap, UINT heap_flags,
                                 const ResourceDesc* desc, UINT state, const D3D12_CLEAR_VALUE* clear,
                                 const Iid* iid, const Object** out) {
    return committed(heap, heap_flags, desc, static_cast<UINT>(legacy_texture_layout(state)), clear, {}, iid, out);
}

HRESULT WINAPI create_committed3(const Object*, const D3D12_HEAP_PROPERTIES* heap, UINT heap_flags,
                                  const ResourceDesc* desc, UINT layout, const D3D12_CLEAR_VALUE* clear,
                                  const Object*, UINT cast_count, const UINT* casts, const Iid* iid, const Object** out) {
    return committed(heap, heap_flags, desc, layout, clear,
                     casts ? std::span(casts, cast_count) : std::span<const UINT>{}, iid, out);
}

HRESULT WINAPI create_placed(const Object*, const Object* heap, UINT64 offset, const ResourceDesc* desc,
                              UINT state, const D3D12_CLEAR_VALUE* clear, const Iid* iid, const Object** out) {
    if (!desc || !heap || heap->table != heap_functions.data()) return E_INVALIDARG;
    const auto& owner = *reinterpret_cast<const Heap*>(heap);
    const auto info = footprint(*desc);
    if (!info || offset % info->Alignment != 0 || offset > owner.desc.SizeInBytes ||
        info->SizeInBytes > owner.desc.SizeInBytes - offset) return E_INVALIDARG;

    const auto address = reinterpret_cast<UINT64>(owner.memory.get()) + offset;
    return make_resource(*desc, owner.desc.Properties, owner.desc.Flags, {}, object::Retained(heap),
                         address, static_cast<UINT>(legacy_texture_layout(state)), clear, {}, iid, out);
}

HRESULT WINAPI create_at_address(const Object*, UINT64 address, const ResourceDesc* desc, UINT layout,
                                  const D3D12_CLEAR_VALUE* clear, const Iid* iid, const Object** out) {
    if (!desc || address == 0) return E_INVALIDARG;
    constexpr D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                        D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    return make_resource(*desc, heap, 0, {}, {}, address, layout, clear, {}, iid, out);
}

std::optional<BufferBytes> buffer_bytes(const Object* resource) {
    if (!resource || resource->table != resource_functions.data()) return std::nullopt;
    const auto& buffer = *reinterpret_cast<const Resource*>(resource);
    if (buffer.desc.dimension != D3D12_RESOURCE_DIMENSION_BUFFER) return std::nullopt;
    return BufferBytes{buffer.address, buffer.desc.width};
}

} // namespace larp::gpu::resource
