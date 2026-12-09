#include <larp/gpu/title_descriptor.hpp>

#include <larp/gpu/device.hpp>

#include <d3d12.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

namespace larp::gpu::descriptors {
namespace {

using object::Iid;
using object::Object;
using object::method;

constexpr UINT rtv_tag = 0x5654'5276;
constexpr UINT dsv_tag = 0x5653'4476;
std::mutex descriptor_mutex;

constexpr UINT view_tag = 0x4549'5676;
constexpr UINT table_generation_mask = 0x3fff'ffff;
constexpr UINT constant_address_bits = 47;
constexpr UINT constant_kind = 1u << 30;
constexpr UINT no_entry = (std::numeric_limits<UINT>::max)();

struct Entry {
    ShaderView view{};
    UINT generation = 1;
    UINT next_free = no_entry;
    bool live = false;
};

struct ViewTable {
    std::vector<Entry> entries;
    std::map<ShaderView, UINT> by_view;
    std::multimap<UINT64, UINT> by_resource;
    UINT free = no_entry;

    static std::array<UINT64, 2> owners(const ShaderView& view) {
        if (view.kind != ViewKind::shader && view.kind != ViewKind::unordered) return {};
        return {view.resource, view.counter};
    }

    void remove_owner(UINT64 resource, UINT index) {
        if (!resource) return;
        const auto [first, last] = by_resource.equal_range(resource);
        const auto found = std::find_if(first, last, [&](const auto& entry) { return entry.second == index; });
        if (found != last) by_resource.erase(found);
    }

    std::array<UINT, 2> add(const ShaderView& view) {
        if (const auto found = by_view.find(view); found != by_view.end()) {
            return {found->second, entries[found->second].generation};
        }
        const bool append = free == no_entry;
        if (append && entries.size() >= no_entry) throw std::bad_alloc();
        const UINT index = append ? static_cast<UINT>(entries.size()) : free;
        if (append) entries.emplace_back();
        try {
            by_view.emplace(view, index);
            for (const auto owner : owners(view)) {
                if (owner) by_resource.emplace(owner, index);
            }
        } catch (const std::bad_alloc&) {
            by_view.erase(view);
            for (const auto owner : owners(view)) remove_owner(owner, index);
            if (append) entries.pop_back();
            throw;
        }

        auto& entry = entries[index];
        if (!append) free = entry.next_free;
        entry.view = view;
        entry.live = true;
        entry.next_free = no_entry;
        return {index, entry.generation};
    }

    void forget(UINT64 resource) {
        while (true) {
            const auto next = by_resource.find(resource);
            if (next == by_resource.end()) return;
            const UINT index = next->second;
            auto& entry = entries[index];
            for (const auto owner : owners(entry.view)) remove_owner(owner, index);
            by_view.erase(entry.view);
            entry.live = false;
            entry.generation = (std::max)(1u, (entry.generation + 1u) & table_generation_mask);
            entry.next_free = free;
            free = index;
        }
    }
};

ViewTable views;

std::optional<std::array<UINT, 2>> constant_words(UINT64 address, UINT size) {
    if (address >> constant_address_bits) return std::nullopt;
    UINT code = size;
    if (size >= (1u << 14)) {
        if ((size & 255u) || size >> 8 >= (1u << 14)) return std::nullopt;
        code = (1u << 14) | (size >> 8);
    }
    const auto payload = (UINT64{code} << constant_address_bits) | address;
    return std::array<UINT, 2>{static_cast<UINT>(payload), constant_kind | static_cast<UINT>(payload >> 32)};
}

void write_shader(UINT64 handle, const ShaderView& view) {
    if (!handle) return;
    std::scoped_lock lock(descriptor_mutex);
    try {
        auto words = view.kind == ViewKind::constant ? constant_words(view.resource, view.words[0]) : std::nullopt;
        if (!words) words = views.add(view);
        const std::array<UINT, 8> record{view_tag, (*words)[0], (*words)[1]};
        const auto count = view.kind == ViewKind::sampler || view.kind == ViewKind::console_sampler ? 3 : 8;
        std::memcpy(reinterpret_cast<void*>(handle), record.data(), count * sizeof(UINT));
    } catch (const std::bad_alloc&) {
        constexpr UINT empty = 0;
        std::memcpy(reinterpret_cast<void*>(handle), &empty, sizeof(empty));
    }
}

ShaderView described(ViewKind kind, const Object* resource, const Object* counter, const UINT* desc, UINT count) {
    ShaderView view{kind, reinterpret_cast<UINT64>(resource), reinterpret_cast<UINT64>(counter), desc ? count : 0u};
    if (desc) std::memcpy(view.words.data(), desc, static_cast<std::size_t>(count) * sizeof(UINT));
    return view;
}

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

void WINAPI create_cbv(const Object*, const UINT* desc, UINT64 handle) {
    if (!desc) return;
    const auto address = UINT64{desc[0]} | (UINT64{desc[1]} << 32);
    ShaderView view{ViewKind::constant, address, 0, 1};
    view.words[0] = desc[2];
    write_shader(handle, view);
}

void WINAPI create_srv(const Object*, const Object* resource, const UINT* desc, UINT64 handle) {
    write_shader(handle, described(ViewKind::shader, resource, nullptr, desc, 10));
}

void WINAPI create_uav(const Object*, const Object* resource, const Object* counter, const UINT* desc, UINT64 handle) {
    write_shader(handle, described(ViewKind::unordered, resource, counter, desc, 10));
}

void WINAPI create_sampler(const Object*, const UINT* desc, UINT64 handle) {
    if (desc) write_shader(handle, described(ViewKind::sampler, nullptr, nullptr, desc, 13));
}

void WINAPI create_sampler_x(const Object*, const UINT* desc, UINT64 handle) {
    if (desc) write_shader(handle, described(ViewKind::console_sampler, nullptr, nullptr, desc, 27));
}

std::optional<ShaderView> shader_view(UINT64 handle) {
    if (!handle) return std::nullopt;
    std::scoped_lock lock(descriptor_mutex);
    std::array<UINT, 3> record{};
    std::memcpy(record.data(), reinterpret_cast<const void*>(handle), sizeof(record));
    if (record[0] != view_tag) return std::nullopt;
    const UINT index = record[1];
    const UINT generation = record[2];
    if ((generation >> 30) == 1) {
        const UINT64 payload = (UINT64{generation & table_generation_mask} << 32) | index;
        const UINT code = static_cast<UINT>(payload >> constant_address_bits);
        const UINT64 address = payload & ((UINT64{1} << constant_address_bits) - 1);
        ShaderView view{ViewKind::constant, address, 0, 1};
        view.words[0] = code >= (1u << 14) ? (code & 0x3fffu) << 8 : code;
        return view;
    }
    if (index >= views.entries.size()) return std::nullopt;
    const auto& entry = views.entries[index];
    if (!entry.live || entry.generation != generation) return std::nullopt;
    return entry.view;
}

void forget_resource(const Object* resource) {
    std::scoped_lock lock(descriptor_mutex);
    views.forget(reinterpret_cast<UINT64>(resource));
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
