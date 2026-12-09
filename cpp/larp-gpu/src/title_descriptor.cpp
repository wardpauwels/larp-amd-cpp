#include <larp/gpu/title_descriptor.hpp>
#include "native_descriptor.hpp"

#include <larp/gpu/descriptor.hpp>
#include <larp/gpu/device.hpp>
#include <larp/gpu/resource.hpp>
#include <larp/gpu/slotfree.hpp>
#include <larp/gpu/title_resource.hpp>

#include <d3d12.h>

#include <algorithm>
#include <cstdlib>
#include <charconv>
#include <deque>
#include <emmintrin.h>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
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
constexpr UINT placed_address_bits = 40;
constexpr UINT64 placed_address_mask = (UINT64{1} << placed_address_bits) - 1;
constexpr UINT placed_kind = 2u << 30;
constexpr UINT max_shapes = 1u << (62 - placed_address_bits);
constexpr UINT constant_kind = 1u << 30;
constexpr UINT no_entry = (std::numeric_limits<UINT>::max)();

struct Entry {
    ShaderView view{};
    UINT generation = 1;
    UINT next_free = no_entry;
    bool live = false;
};

std::size_t ownerless_limit() {
    static const std::size_t limit = [] {
        char value[32]{};
        const auto size = GetEnvironmentVariableA("LARP_OWNERLESS_VIEWS", value, ARRAYSIZE(value));
        constexpr std::size_t fallback = 1u << 20;
        if (size == 0 || size >= ARRAYSIZE(value)) return fallback;
        const std::string_view text(value, size);
        const auto first = text.find_first_not_of(" \t\r\n");
        if (first == std::string_view::npos) return fallback;
        const auto last = text.find_last_not_of(" \t\r\n");
        std::size_t parsed = 0;
        const auto end = text.data() + last + 1;
        const auto result = std::from_chars(text.data() + first, end, parsed);
        return result.ec == std::errc{} && result.ptr == end ? parsed : fallback;
    }();
    return limit;
}

struct ViewTable {
    std::vector<Entry> entries;
    std::map<ShaderView, UINT> by_view;
    std::multimap<UINT64, UINT> by_resource;
    std::deque<std::pair<UINT, UINT>> ownerless;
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

    void retire(UINT index) {
        auto& entry = entries[index];
        for (const auto owner : owners(entry.view)) remove_owner(owner, index);
        by_view.erase(entry.view);
        entry.live = false;
        entry.generation = (std::max)(1u, (entry.generation + 1u) & table_generation_mask);
        entry.next_free = free;
        free = index;
    }

    std::array<UINT, 2> add(const ShaderView& view) {
        if (const auto found = by_view.find(view); found != by_view.end()) {
            return {found->second, entries[found->second].generation};
        }
        const bool append = free == no_entry;
        if (append && entries.size() >= no_entry) throw std::bad_alloc();
        const UINT index = append ? static_cast<UINT>(entries.size()) : free;
        const auto cap = ownerless_limit();
        const bool capped = cap != 0 && (view.kind == ViewKind::constant ||
            view.kind == ViewKind::placed_shader || view.kind == ViewKind::placed_unordered);
        if (append) entries.emplace_back();
        try {
            by_view.emplace(view, index);
            for (const auto owner : owners(view)) {
                if (owner) by_resource.emplace(owner, index);
            }
            if (capped) ownerless.emplace_back(index, entries[index].generation);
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
        while (capped && ownerless.size() > cap) {
            const auto [old, generation] = ownerless.front();
            ownerless.pop_front();
            if (entries[old].live && entries[old].generation == generation) retire(old);
        }
        return {index, entry.generation};
    }

    void forget(UINT64 resource) {
        while (true) {
            const auto next = by_resource.find(resource);
            if (next == by_resource.end()) return;
            retire(next->second);
        }
    }
};

ViewTable views;
std::map<ShaderView, UINT> shape_index;
std::vector<ShaderView> shapes;

std::optional<std::array<UINT, 2>> placed_words(const ShaderView& view) {
    if (view.resource > placed_address_mask) return std::nullopt;
    auto shape = view;
    shape.resource = 0;
    const auto found = shape_index.find(shape);
    UINT index;
    if (found != shape_index.end()) {
        index = found->second;
    } else {
        if (shapes.size() == max_shapes) return std::nullopt;
        index = static_cast<UINT>(shapes.size());
        shapes.push_back(shape);
        try {
            shape_index.emplace(std::move(shape), index);
        } catch (const std::bad_alloc&) {
            shapes.pop_back();
            throw;
        }
    }
    const auto payload = (UINT64{index} << placed_address_bits) | view.resource;
    return std::array<UINT, 2>{static_cast<UINT>(payload), placed_kind | static_cast<UINT>(payload >> 32)};
}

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
        if (!words && (view.kind == ViewKind::placed_shader || view.kind == ViewKind::placed_unordered)) {
            words = placed_words(view);
        }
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

struct NativeSlot {
    UINT64 key = 0;
    bool refresh_bytes = false;
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
};

struct SlotTable {
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    UINT* words = nullptr;
};

struct HostMirror {
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    std::vector<NativeSlot> slots;
    SlotTable strides;
    SlotTable shifts;
    std::unique_ptr<DynamicDescriptorSlots> dynamic_slots;
    UINT stride;
    UINT staged_base = 0;
};

struct Heap {
    Object object;
    HeapDesc desc;
    UINT64 start;
    Memory memory;
    std::mutex mirror_mutex;
    std::unique_ptr<HostMirror> mirror;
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

std::optional<ShaderView> read_shader_locked(UINT64 handle, UINT64* key) {
    if (!handle) return std::nullopt;
    alignas(16) std::array<UINT, 4> record{};
    if ((handle & 15u) == 0) {
        // The title can move its descriptor records inline without our
        // mutex. Fetch their header in one naturally aligned SIMD load.
        const auto words = _mm_load_si128(reinterpret_cast<const __m128i*>(handle));
        _mm_store_si128(reinterpret_cast<__m128i*>(record.data()), words);
    } else {
        std::memcpy(record.data(), reinterpret_cast<const void*>(handle), 3 * sizeof(UINT));
    }
    if (record[0] != view_tag) return std::nullopt;
    const UINT index = record[1];
    const UINT generation = record[2];
    if (key) *key = (UINT64{generation} << 32) | index;
    if ((generation >> 30) == 1) {
        const UINT64 payload = (UINT64{generation & table_generation_mask} << 32) | index;
        const UINT code = static_cast<UINT>(payload >> constant_address_bits);
        const UINT64 address = payload & ((UINT64{1} << constant_address_bits) - 1);
        ShaderView view{ViewKind::constant, address, 0, 1};
        view.words[0] = code >= (1u << 14) ? (code & 0x3fffu) << 8 : code;
        return view;
    }
    if ((generation >> 30) == 2) {
        const auto payload = (UINT64{generation & table_generation_mask} << 32) | index;
        const auto shape = payload >> placed_address_bits;
        if (shape >= shapes.size()) return std::nullopt;
        auto view = shapes[shape];
        view.resource = payload & placed_address_mask;
        return view;
    }
    if (index >= views.entries.size()) return std::nullopt;
    const auto& entry = views.entries[index];
    if (!entry.live || entry.generation != generation) return std::nullopt;
    return entry.view;
}

constexpr UINT portable_views = 1000000;
constexpr UINT uncapped_views = 1u << 21;
constexpr UINT single_slots = 1u << 17;
constexpr UINT staged_slots = 1u << 18;
constexpr UINT slot_table_count = 1u << 21;
constexpr UINT list_slots = single_slots + staged_slots;
constexpr UINT sampler_count = 2048;

D3D12_CPU_DESCRIPTOR_HANDLE cpu_at(ID3D12DescriptorHeap& heap, UINT stride, UINT index) {
    auto handle = heap.GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(stride) * index;
    return handle;
}

std::expected<SlotTable, HRESULT> make_slot_table(const Host& host) {
    constexpr SIZE_T size = SIZE_T{slot_table_count} * sizeof(UINT);
    auto buffer = create_upload_buffer(host, size);
    if (!buffer) return std::unexpected(buffer.error());
    void* data = nullptr;
    constexpr D3D12_RANGE empty{0, 0};
    const auto hr = (*buffer)->Map(0, &empty, &data);
    if (FAILED(hr)) return std::unexpected(hr);
    std::memset(data, 0, size);
    return SlotTable{std::move(*buffer), static_cast<UINT*>(data)};
}

std::expected<std::unique_ptr<HostMirror>, HRESULT> create_mirror(const Host& host, const HeapDesc& title) {
    using Microsoft::WRL::ComPtr;
    auto& device = *host.device.Get();
    const auto limits = shader_heap_limits();
    const auto kind = static_cast<D3D12_DESCRIPTOR_HEAP_TYPE>(title.kind);
    const bool samplers = kind == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    const UINT capacity = samplers ? (std::max)(limits.samplers, title.count) : limits.views;
    const UINT mirrored = samplers ? title.count : (std::min)(limits.title_end, title.count);
    const D3D12_DESCRIPTOR_HEAP_DESC desc{kind, capacity, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};

    auto result = std::make_unique<HostMirror>();
    auto hr = device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(result->heap.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);
    result->stride = device.GetDescriptorHandleIncrementSize(kind);
    result->slots.resize(mirrored);
    if (!samplers) {
        auto strides = make_slot_table(host);
        if (!strides) return std::unexpected(strides.error());
        auto shifts = make_slot_table(host);
        if (!shifts) return std::unexpected(shifts.error());
        result->strides = std::move(*strides);
        result->shifts = std::move(*shifts);
        const UINT first = limits.title_end + 1;
        // The first single slot is the whole title-memory heap view.
        result->dynamic_slots = std::make_unique<DynamicDescriptorSlots>(first + 1, single_slots - 1);
        result->staged_base = first + single_slots;
    }

    const UINT block_size = (std::min)(capacity, 65536u);
    const D3D12_DESCRIPTOR_HEAP_DESC block_desc{kind, block_size, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ComPtr<ID3D12DescriptorHeap> block;
    hr = device.CreateDescriptorHeap(&block_desc, IID_PPV_ARGS(block.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);
    const auto start = block->GetCPUDescriptorHandleForHeapStart();
    if (samplers) mirror_sampler(device, start, nullptr);
    else mirror_view(host, start, nullptr, nullptr);
    for (UINT done = 1; done < block_size;) {
        const auto count = (std::min)(done, block_size - done);
        device.CopyDescriptorsSimple(count, cpu_at(*block.Get(), result->stride, done), start, kind);
        done += count;
    }
    for (UINT done = 0; done < capacity;) {
        const auto count = (std::min)(block_size, capacity - done);
        device.CopyDescriptorsSimple(count, cpu_at(*result->heap.Get(), result->stride, done), start, kind);
        done += count;
    }
    return result;
}

void refresh_mirror(const Host& host, const Heap& heap, HostMirror& mirror) {
    struct Pending {
        UINT index;
        UINT64 key;
        std::optional<ShaderView> view;
        object::Retained source;
        bool refresh_bytes;
    };
    constexpr UINT batch_size = 128;
    const bool sampler_heap = heap.desc.kind == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    const UINT step = increment(nullptr, heap.desc.kind);
    const UINT count = static_cast<UINT>(mirror.slots.size());
    std::vector<Pending> pending;
    pending.reserve(batch_size);
    for (UINT first = 0; first < count; first += batch_size) {
        pending.clear();
        {
            std::scoped_lock lock(descriptor_mutex);
            const UINT end = (std::min)(count, first + batch_size);
            for (UINT index = first; index < end; ++index) {
                UINT64 key = 0;
                auto view = read_shader_locked(heap.start + UINT64{index} * step, &key);
                if (!view) key = 0;
                const auto& slot = mirror.slots[index];
                if (key == slot.key && !slot.refresh_bytes) continue;
                object::Retained source;
                bool refresh_bytes = view && (view->kind == ViewKind::constant ||
                    view->kind == ViewKind::placed_shader || view->kind == ViewKind::placed_unordered);
                if (view && (view->kind == ViewKind::shader || view->kind == ViewKind::unordered) && view->resource) {
                    source = object::Retained::try_acquire(reinterpret_cast<const Object*>(view->resource));
                    if (!source.get()) key = 0;
                    else refresh_bytes = resource::buffer_bytes(source.get()).has_value();
                }
                pending.push_back({index, key, view, std::move(source), refresh_bytes});
            }
        }
        for (auto& item : pending) {
            auto& slot = mirror.slots[item.index];
            const auto title_handle = heap.start + UINT64{item.index} * step;
            if (!sampler_heap && item.key == 0 && slotfree::held(title_handle)) continue;
            const auto dst = cpu_at(*mirror.heap.Get(), mirror.stride, item.index);
            const auto* view = item.view ? &*item.view : nullptr;
            if (sampler_heap) mirror_sampler(*host.device.Get(), dst, view);
            else {
                if (view && (view->kind == ViewKind::placed_shader || view->kind == ViewKind::placed_unordered) &&
                    view->placement[0] != D3D12_RESOURCE_DIMENSION_BUFFER) {
                    const auto shape = std::bit_cast<resource::ResourceDesc>(view->placement);
                    item.source = resource::find_title_texture(view->resource, shape);
                }
                slot.resource = mirror_view(host, dst, view, item.source.get());
                mirror.strides.words[item.index] = shader_buffer_stride(view);
                // The current CPU-buffer mirror starts at the view itself.
                mirror.shifts.words[item.index] = 0;
            }
            slot.key = item.key;
            slot.refresh_bytes = item.refresh_bytes;
        }
    }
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

void write_placed(const UINT* resource, const UINT* desc, UINT64 handle, bool unordered) {
    if (!resource || !desc || !handle) return;
    std::array<UINT, 16> words{};
    std::memcpy(words.data(), desc, sizeof(words));
    constexpr std::array<UINT, 12> srv_words{10, 9, 7, 9, 8, 10, 4, 6, 7, 7, 9, 6};
    constexpr std::array<UINT, 9> uav_words{10, 9, 3, 5, 4, 6, 10, 10, 5};
    const UINT dimension = words[1];
    const UINT used = unordered ? (dimension < uav_words.size() ? uav_words[dimension] : 10u)
                                : (dimension < srv_words.size() ? srv_words[dimension] : 10u);
    const UINT64 address = UINT64{words[10]} | (UINT64{words[11]} << 32);
    ShaderView view{unordered ? ViewKind::placed_unordered : ViewKind::placed_shader, address, 0, 10};
    std::copy_n(words.begin(), used, view.words.begin());
    if (!unordered) view.words[3] = 0;
    std::memcpy(view.placement.data(), resource, sizeof(view.placement));
    view.placement[1] = view.placement[13] = 0;
    write_shader(handle, view);
}

void WINAPI create_placed_srv(const Object*, const UINT* resource, const UINT* desc, UINT64 handle) {
    write_placed(resource, desc, handle, false);
}

void WINAPI create_placed_uav(const Object*, const UINT* resource, const UINT* desc, UINT64 handle) {
    write_placed(resource, desc, handle, true);
}

void WINAPI create_sampler(const Object*, const UINT* desc, UINT64 handle) {
    if (desc) write_shader(handle, described(ViewKind::sampler, nullptr, nullptr, desc, 13));
}

void WINAPI create_sampler_x(const Object*, const UINT* desc, UINT64 handle) {
    if (desc) write_shader(handle, described(ViewKind::console_sampler, nullptr, nullptr, desc, 27));
}

std::optional<ShaderView> shader_view(UINT64 handle) {
    std::scoped_lock lock(descriptor_mutex);
    return read_shader_locked(handle, nullptr);
}


void clear_shader_record(UINT64 handle) {
    std::scoped_lock lock(descriptor_mutex);
    constexpr UINT empty = 0;
    std::memcpy(reinterpret_cast<void*>(handle), &empty, sizeof(empty));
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

ShaderHeapLimits shader_heap_limits() {
    static const UINT capacity = [] {
        wchar_t value[32]{};
        const auto length = GetEnvironmentVariableW(L"LARP_VIEW_HEAP", value, ARRAYSIZE(value));
        if (length == 0 || length >= ARRAYSIZE(value)) return portable_views;
        const std::wstring_view text(value, length);
        const auto first = text.find_first_not_of(L" \t\r\n");
        if (first == std::wstring_view::npos) return portable_views;
        const auto option = text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
        if (option.size() != 8 || CompareStringOrdinal(option.data(), 8, L"uncapped", 8, TRUE) != CSTR_EQUAL) {
            return portable_views;
        }

        const auto host = title_host();
        if (!host) return portable_views;
        constexpr D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, uncapped_views,
                                                 D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> probe;
        return SUCCEEDED((*host)->device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(probe.GetAddressOf())))
            ? uncapped_views : portable_views;
    }();
    return {capacity, capacity - list_slots - 2, sampler_count};
}

D3D12_GPU_DESCRIPTOR_HANDLE ShaderHeapBinding::gpu(UINT index) const {
    auto handle = heap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += UINT64{stride} * index;
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE ShaderHeapBinding::cpu(UINT index) const {
    return cpu_at(*heap, stride, index);
}

std::optional<D3D12_GPU_DESCRIPTOR_HANDLE> ShaderHeapBinding::title_gpu(UINT64 handle) const {
    if (handle < title_start || title_stride == 0) return std::nullopt;
    const auto offset = handle - title_start;
    if (offset % title_stride != 0 || offset / title_stride >= mirrored) return std::nullopt;
    return gpu(static_cast<UINT>(offset / title_stride));
}

std::optional<UINT> shader_heap_kind(const Object* title_heap) {
    if (!title_heap || title_heap->table != functions.data()) return std::nullopt;
    const auto& desc = reinterpret_cast<const Heap*>(title_heap)->desc;
    if (!(desc.flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) ||
        (desc.kind != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV && desc.kind != D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER)) {
        return std::nullopt;
    }
    return desc.kind;
}

std::expected<ShaderHeapBinding, HRESULT> bind_shader_heap(const Object* title_heap) {
    const auto kind = shader_heap_kind(title_heap);
    if (!kind) return std::unexpected(E_INVALIDARG);
    auto& heap = *reinterpret_cast<Heap*>(const_cast<Object*>(title_heap));
    auto lifetime = object::Retained(title_heap);
    std::unique_lock lock(heap.mirror_mutex);
    const auto host = title_host();
    if (!host) return std::unexpected(host.error());
    try {
        if (!heap.mirror) {
            auto made = create_mirror(**host, heap.desc);
            if (!made) return std::unexpected(made.error());
            heap.mirror = std::move(*made);
        }
        auto& mirror = *heap.mirror;
        refresh_mirror(**host, heap, mirror);
        return ShaderHeapBinding{std::move(lifetime), std::move(lock), mirror.heap.Get(), mirror.stride,
                                 static_cast<UINT>(mirror.slots.size()), mirror.staged_base,
                                 mirror.strides.buffer ? mirror.strides.buffer->GetGPUVirtualAddress() : 0,
                                 mirror.shifts.buffer ? mirror.shifts.buffer->GetGPUVirtualAddress() : 0,
                                 mirror.dynamic_slots.get(), heap.start, increment(nullptr, *kind)};
    } catch (const std::bad_alloc&) {
        return std::unexpected(E_OUTOFMEMORY);
    }
}

} // namespace larp::gpu::descriptors
