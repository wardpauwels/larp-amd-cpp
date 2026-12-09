#include <larp/gpu/title_descriptor.hpp>

#include <larp/gpu/device.hpp>

#include <d3d12.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>

namespace larp::gpu::descriptors {
namespace {

using object::Iid;
using object::Object;
using object::method;

constexpr UINT rtv_tag = 0x5654'5276;
constexpr UINT dsv_tag = 0x5653'4476;
std::mutex descriptor_mutex;

struct Placement {
    UINT64 address;
    UINT64 bytes;
};

struct MemoryDeleter {
    void operator()(void* memory) const { _aligned_free(memory); }
};
using Memory = std::unique_ptr<void, MemoryDeleter>;

struct Heap {
    Object object;
    HeapDesc desc;
    UINT64 start;
    Memory memory;
};

static_assert(sizeof(HeapDesc) == 16);
static_assert(offsetof(Heap, start) == 0x20);

const std::array supported{
    Iid{__uuidof(ID3D12DescriptorHeap)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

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
        delete reinterpret_cast<const Heap*>(self);
    }
    return previous == 0 ? 0 : previous - 1;
}

void WINAPI describe(const Object* self, HeapDesc* out) {
    if (out) *out = reinterpret_cast<const Heap*>(self)->desc;
}

UINT64 WINAPI start(const Object* self) { return reinterpret_cast<const Heap*>(self)->start; }

const auto functions = [] {
    std::array<object::Method, 24> table{};
    object::initialize_table(table);
    table[0] = method(query);
    table[2] = method(release);
    table[7] = method(parent);
    table[8] = method(describe);
    table[9] = method(start);
    table[10] = method(start);
    return table;
}();

void write_target(const Object* resource, const UINT* desc, UINT64 handle, UINT tag) {
    if (!handle) return;
    TargetView view{tag, desc ? 1u : 0u, resource, {}};
    if (desc) std::memcpy(view.desc.data(), desc, sizeof(view.desc));
    std::scoped_lock lock(descriptor_mutex);
    std::memcpy(reinterpret_cast<void*>(handle), &view, sizeof(view));
}

} // namespace

UINT WINAPI increment(const Object*, UINT kind) {
    constexpr std::array<UINT, 4> increments{32, 16, 128, 128};
    return kind < increments.size() ? increments[kind] : 0;
}

HRESULT WINAPI create_heap(const Object*, const HeapDesc* desc, const Iid* iid, const Object** out) {
    if (!desc) return E_INVALIDARG;
    const auto stride = increment(nullptr, desc->kind);
    if (!stride) return E_INVALIDARG;
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    const UINT64 size = UINT64{stride} * (std::max)(1u, desc->count);
    Placement placement{};
    SIZE_T read = 0;
    const auto address = reinterpret_cast<UINT_PTR>(desc) + sizeof(HeapDesc);
    const bool placed = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
        &placement, sizeof(placement), &read) && read == sizeof(placement) &&
        placement.address != 0 && placement.bytes == size;

    Memory memory;
    UINT64 start_address = placement.address;
    if (!placed) {
        memory.reset(_aligned_malloc(size, 64));
        if (!memory) return E_OUTOFMEMORY;
        std::memset(memory.get(), 0, size);
        start_address = reinterpret_cast<UINT64>(memory.get());
    }
    auto* created = new (std::nothrow) Heap{{functions.data()}, *desc, start_address, std::move(memory)};
    if (!created) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    return object::answer(&created->object, out);
}

void WINAPI copy_simple(const Object*, UINT count, UINT64 dest, UINT64 source, UINT kind) {
    const auto stride = increment(nullptr, kind);
    if (!dest || !source || !stride || !count) return;
    std::scoped_lock lock(descriptor_mutex);
    std::memmove(reinterpret_cast<void*>(dest), reinterpret_cast<const void*>(source), UINT64{count} * stride);
}

void WINAPI copy(const Object*, UINT dest_ranges, const UINT64* dest_starts, const UINT* dest_sizes,
                 UINT source_ranges, const UINT64* source_starts, const UINT* source_sizes, UINT kind) {
    const auto stride = increment(nullptr, kind);
    if (!stride || !dest_starts || !source_starts) return;
    UINT dest_index = 0;
    UINT room = 0;
    UINT64 to = 0;
    for (UINT index = 0; index < source_ranges; ++index) {
        UINT64 from = source_starts[index];
        UINT left = source_sizes ? source_sizes[index] : 1;
        while (left) {
            while (room == 0) {
                if (dest_index == dest_ranges) return;
                to = dest_starts[dest_index];
                room = dest_sizes ? dest_sizes[dest_index] : 1;
                ++dest_index;
            }
            const auto count = (std::min)(left, room);
            copy_simple(nullptr, count, to, from, kind);
            const auto bytes = UINT64{count} * stride;
            from += bytes;
            to += bytes;
            room -= count;
            left -= count;
        }
    }
}

std::optional<TargetView> target_view(UINT64 handle, bool depth) {
    if (!handle) return std::nullopt;
    std::scoped_lock lock(descriptor_mutex);
    TargetView view{};
    std::memcpy(&view, reinterpret_cast<const void*>(handle), sizeof(view));
    if (view.tag != (depth ? dsv_tag : rtv_tag)) return std::nullopt;
    return view;
}

void WINAPI create_rtv(const Object*, const Object* resource, const UINT* desc, UINT64 handle) {
    write_target(resource, desc, handle, rtv_tag);
}

void WINAPI create_dsv(const Object*, const Object* resource, const UINT* desc, UINT64 handle) {
    write_target(resource, desc, handle, dsv_tag);
}

} // namespace larp::gpu::descriptors
