#include <larp/gpu/title_list.hpp>

#include <larp/gpu/barriers.hpp>
#include <larp/gpu/device.hpp>
#include <larp/gpu/fence.hpp>
#include <larp/gpu/list.hpp>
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
    HRESULT record_status = S_OK;
    bool closed = false;

    TitleList(const object::Method* functions, UINT type) : object{functions}, kind(type) {}
};

static_assert(offsetof(TitleList, kind) == 0x10);
static_assert(offsetof(TitleList, put) == 0x18);
static_assert(offsetof(TitleList, mutex) > 0x564);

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
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    recording.closed = true;
    return recording.record_status;
}

HRESULT WINAPI reset(const Object* self, const Object* allocator, const Object*) {
    if (!allocator) return E_INVALIDARG;
    auto& recording = list(self);
    std::scoped_lock lock(recording.mutex);
    recording.steps.clear();
    recording.uploads.reset();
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

void WINAPI copy_memory(const Object* self, UINT64 dest, UINT64 source, UINT64 size, UINT) {
    if (dest && source && size) record(self, MemoryCopy{dest, source, size});
}

void WINAPI copy_buffer_region(const Object* self, const Object* dest, UINT64 dest_offset,
                               const Object* source, UINT64 source_offset, UINT64 size) {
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
    const auto to = resource::buffer_bytes(dest);
    const auto from = resource::buffer_bytes(source);
    if (to && from) {
        copy_buffer_region(self, dest, 0, source, 0, (std::min)(to->size, from->size));
    } else if (dest && source && dest != source && !to && !from) {
        record(self, TextureCopy{dest, source, object::Retained(dest), object::Retained(source)});
    }
}

void WINAPI copy_resource_x(const Object* self, const Object* dest, const Object* source, UINT) {
    copy_resource(self, dest, source);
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
    set(17, method(copy_resource));
    set(60, method(copy_memory));
    set(84, method(copy_resource_x));
    set(69, method(write32));
    set(70, method(write64));
    set(71, method(wait_value<false>));
    set(72, method(wait_value<true>));
    set(137, method(reset_x));
    if (newer) table[148] = method(allocate_upload);
    return table;
};

const auto old_functions = make_functions(false);
const auto new_functions = make_functions(true);

} // namespace

void MemoryCopy::run() const {
    if (size != 0 && mapped(source, size, false) && mapped(dest, size, true)) {
        std::memmove(reinterpret_cast<void*>(dest), reinterpret_cast<const void*>(source), static_cast<std::size_t>(size));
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
    if (mapped(address, bytes, true)) std::memcpy(reinterpret_cast<void*>(address), &output, bytes);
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
    if (resource::format_family(a.Format) != resource::format_family(b.Format) ||
        a.Dimension != b.Dimension || a.Width != b.Width || a.Height != b.Height ||
        a.DepthOrArraySize != b.DepthOrArraySize || a.MipLevels != b.MipLevels ||
        a.SampleDesc.Count != b.SampleDesc.Count || a.SampleDesc.Quality != b.SampleDesc.Quality) {
        return E_INVALIDARG;
    }

    auto& device = *(*host)->device.Get();
    using Microsoft::WRL::ComPtr;
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandAllocator> allocator;
    auto hr = device.CreateCommandAllocator(type, IID_PPV_ARGS(allocator.GetAddressOf()));
    if (FAILED(hr)) return hr;
    const auto made = create_closed_list(device, type);
    if (!made) return made.error();
    auto& list = *made->Get();
    hr = list.Reset(allocator.Get(), nullptr);
    if (FAILED(hr)) return hr;

    constexpr D3D12_BARRIER_SUBRESOURCE_RANGE whole{(std::numeric_limits<UINT>::max)(), 0, 0, 0, 0, 0};
    std::array<D3D12_TEXTURE_BARRIER, 2> before{}, after{};
    UINT count = 0;
    const auto bracket = [&](resource::HostTitleTexture& texture, D3D12_BARRIER_ACCESS access) {
        if (texture_layout_holds(texture.layout, access)) return;
        const auto barriers = bracket_texture(*texture.texture.Get(), whole, texture.layout, access);
        before[count] = barriers[0];
        after[count] = barriers[1];
        ++count;
    };
    bracket(**from, D3D12_BARRIER_ACCESS_COPY_SOURCE);
    bracket(**to, D3D12_BARRIER_ACCESS_COPY_DEST);
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = count;
    group.pTextureBarriers = before.data();
    if (count) list.Barrier(1, &group);
    list.CopyResource(&dst, &src);
    group.pTextureBarriers = after.data();
    if (count) list.Barrier(1, &group);
    hr = list.Close();
    if (FAILED(hr)) return hr;
    return submit_host_list((*host)->direct, list);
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
    return {std::exchange(recording.steps, {}), recording.uploads};
}

} // namespace larp::gpu
