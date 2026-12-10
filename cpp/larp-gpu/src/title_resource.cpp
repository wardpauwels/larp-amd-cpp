#include <larp/gpu/title_resource.hpp>

#include <larp/gpu/barriers.hpp>
#include <larp/gpu/device.hpp>
#include <larp/gpu/title_descriptor.hpp>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <limits>
#include <map>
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
    std::once_flag make_host;
    HostTitleTexture host_texture;
    HRESULT host_status = E_FAIL;
};

std::mutex textures_mutex;
std::multimap<UINT64, const Resource*> textures;

void remove_texture(const Resource& resource) {
    if (resource.desc.dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return;
    std::scoped_lock lock(textures_mutex);
    const auto [first, last] = textures.equal_range(resource.address);
    const auto found = std::find_if(first, last, [&](const auto& entry) { return entry.second == &resource; });
    if (found != last) textures.erase(found);
}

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
        if constexpr (std::is_same_v<T, Resource>) {
            remove_texture(*reinterpret_cast<const Resource*>(self));
            descriptors::forget_resource(self);
        }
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

UINT pc_format(UINT format) {
    return format >= 118 && format <= 120 ? format - 73 : format;
}

UINT target_format(ID3D12Device& device, UINT format) {
    constexpr std::array<std::pair<UINT, UINT>, 3> alternatives{{{86, 28}, {115, 28}, {67, 10}}};
    for (const auto& [title, stand_in] : alternatives) {
        if (format != title) continue;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{static_cast<DXGI_FORMAT>(format)};
        constexpr auto both = D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
        if (FAILED(device.CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
            (support.Support1 & both) != both) return stand_in;
        break;
    }
    return format;
}

D3D12_RESOURCE_DESC1 host_desc(ID3D12Device& device, const ResourceDesc& desc) {
    auto flags = static_cast<D3D12_RESOURCE_FLAGS>(desc.flags & 0x0fu);
    if (flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) flags &= ~D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    auto format = pc_format(desc.format);
    if (flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
        format = target_format(device, format);
    }
    if ((flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0) {
        switch (format) {
        case 20: format = 19; break;
        case 40: format = 39; break;
        case 45: format = 44; break;
        case 55: format = 53; break;
        default: break;
        }
    }
    if (flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) {
        switch (format) {
        case 29: format = 27; break;
        case 91: format = 90; break;
        case 93: format = 92; break;
        default: break;
        }
    }
    return {static_cast<D3D12_RESOURCE_DIMENSION>(desc.dimension), 0, desc.width, desc.height,
            desc.depth_or_array_size, desc.mip_levels, static_cast<DXGI_FORMAT>(format),
            {desc.sample_count, desc.sample_quality}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags, {}};
}

HRESULT make_host_texture(Resource& resource) {
    const auto host = title_host();
    if (!host) return host.error();
    auto& device = *(*host)->device.Get();
    Microsoft::WRL::ComPtr<ID3D12Device10> device10;
    const auto hr = device.QueryInterface(IID_PPV_ARGS(device10.GetAddressOf()));
    if (FAILED(hr)) return hr;

    const auto desc = host_desc(device, resource.desc);
    auto clear = resource.clear;
    if (clear) {
        auto format = pc_format(clear->Format);
        if (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
            format = target_format(device, format);
        }
        clear->Format = static_cast<DXGI_FORMAT>(format);
    }
    const auto layout = initial_texture_layout(resource.layout, (resource.desc.flags & 6u) == 6u);
    constexpr D3D12_HEAP_PROPERTIES heap{
        D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1
    };
    const auto create = [&](std::span<const DXGI_FORMAT> casts) {
        return device10->CreateCommittedResource3(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, layout, clear ? &*clear : nullptr, nullptr,
            static_cast<UINT>(casts.size()), casts.empty() ? nullptr : casts.data(),
            IID_PPV_ARGS(resource.host_texture.texture.ReleaseAndGetAddressOf()));
    };
    HRESULT created = E_FAIL;
    if (!resource.casts.empty()) {
        try {
            std::vector<DXGI_FORMAT> casts;
            casts.reserve(resource.casts.size());
            for (const auto format : resource.casts) casts.push_back(static_cast<DXGI_FORMAT>(pc_format(format)));
            created = create(casts);
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
    }
    if (FAILED(created)) created = create({});
    if (SUCCEEDED(created)) {
        auto& copy = resource.host_texture;
        copy.layout = layout;
        copy.depth_unordered = (resource.desc.flags & 6u) == 6u;
        copy.view_format = static_cast<DXGI_FORMAT>(target_format(device, pc_format(resource.desc.format)));
        const auto actual = copy.texture->GetDesc();
        D3D12_FEATURE_DATA_FORMAT_INFO format{actual.Format};
        const auto planes = SUCCEEDED(device.CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &format, sizeof(format)))
            ? (std::max)(1u, static_cast<UINT>(format.PlaneCount)) : 1u;
        copy.shape = {actual.MipLevels, actual.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
            ? 1u : static_cast<UINT>(actual.DepthOrArraySize), planes};
    }
    return created;
}

HRESULT make_resource(const ResourceDesc& desc, D3D12_HEAP_PROPERTIES heap, UINT heap_flags,
                      Memory memory, object::Retained placement, UINT64 address, UINT layout,
                      const D3D12_CLEAR_VALUE* clear, std::span<const UINT> casts, const Iid* iid, const Object** out) {
    if (!object::is(iid, resource_iids)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    try {
        auto made = std::unique_ptr<Resource>(new Resource{{resource_functions.data()}, desc, heap, heap_flags,
            std::move(memory), std::move(placement), address, layout,
            clear ? std::optional(*clear) : std::nullopt, {casts.begin(), casts.end()}});
        if (desc.dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
            std::scoped_lock lock(textures_mutex);
            textures.emplace(address, made.get());
        }
        return object::answer(&made.release()->object, out);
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

object::Retained find_title_texture(UINT64 address, const ResourceDesc& desc) {
    std::scoped_lock lock(textures_mutex);
    const auto [first, last] = textures.equal_range(address);
    auto entry = last;
    while (entry != first) {
        const auto* candidate = (--entry)->second;
        const auto& shape = candidate->desc;
        if (shape.dimension != desc.dimension || shape.width != desc.width || shape.height != desc.height ||
            shape.depth_or_array_size != desc.depth_or_array_size || shape.mip_levels != desc.mip_levels ||
            shape.format != desc.format || shape.sample_count != desc.sample_count || shape.layout != desc.layout) continue;
        auto found = object::Retained::try_acquire(&candidate->object);
        if (found.get()) return found;
    }
    return {};
}

UINT format_family(UINT format) {
    constexpr std::array<std::pair<UINT, UINT>, 22> families{{
        {1, 4}, {5, 8}, {9, 14}, {15, 18}, {19, 22}, {23, 25},
        {27, 32}, {33, 38}, {39, 43}, {44, 47}, {48, 52}, {53, 59},
        {60, 65}, {70, 72}, {73, 75}, {76, 78}, {79, 81}, {82, 84},
        {90, 91}, {92, 93}, {94, 96}, {97, 99},
    }};
    if (format == 87) return 90;
    if (format == 88) return 92;
    for (const auto& [first, last] : families) {
        if (format >= first && format <= last) return first;
    }
    return format;
}

std::vector<SubresourceLayout> HostTitleTexture::layouts() const {
    constexpr D3D12_BARRIER_SUBRESOURCE_RANGE whole{D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0};
    if (subresources.empty()) return {{whole, layout}};
    std::vector<SubresourceLayout> result;
    result.reserve(subresources.size());
    for (UINT index = 0; index < subresources.size(); ++index) {
        result.push_back({{index, 0, 0, 0, 0, 0}, subresources[index]});
    }
    return result;
}

void HostTitleTexture::stated(D3D12_BARRIER_SUBRESOURCE_RANGE range, D3D12_BARRIER_LAYOUT after) {
    if (range.NumMipLevels == 0 && range.IndexOrFirstMipLevel == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        layout = after;
        subresources.clear();
        return;
    }
    if (subresources.empty()) {
        if (layout == after) return;
        subresources.assign(static_cast<std::size_t>(shape[0]) * shape[1] * shape[2], layout);
    }
    for (UINT index = 0; index < subresources.size(); ++index) {
        if (subresource_in_range(shape, range, index)) subresources[index] = after;
    }
    if (std::all_of(subresources.begin(), subresources.end(), [&](auto current) { return current == after; })) {
        layout = after;
        subresources.clear();
    }
}

std::expected<HostTitleTexture*, HRESULT> host_texture(const Object* object) {
    if (!object || object->table != resource_functions.data()) return std::unexpected(E_INVALIDARG);
    auto& resource = *reinterpret_cast<Resource*>(const_cast<Object*>(object));
    if (resource.desc.dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return std::unexpected(E_INVALIDARG);

    std::call_once(resource.make_host, [&] { resource.host_status = make_host_texture(resource); });
    if (FAILED(resource.host_status)) return std::unexpected(resource.host_status);
    return &resource.host_texture;
}

} // namespace larp::gpu::resource
