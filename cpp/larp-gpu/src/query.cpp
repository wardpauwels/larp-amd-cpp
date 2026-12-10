#include <larp/gpu/query.hpp>

#include <larp/gpu/device.hpp>

#include <d3d12.h>

#include <new>

namespace larp::gpu::query {
namespace {

using object::Iid;
using object::Object;
using object::method;


const std::array supported{
    Iid{__uuidof(ID3D12QueryHeap)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

struct Heap {
    Object object;
    D3D12_QUERY_HEAP_DESC desc;
};

static_assert(offsetof(Heap, object) == 0);

HRESULT WINAPI query_interface(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, supported) ? self : nullptr, out);
}

HRESULT WINAPI parent(const Object*, const Iid* iid, const Object** out) {
    return object::answer(device::is_device(iid) ? device::title_device() : nullptr, out);
}

UINT WINAPI release(const Object* self) {
    const auto previous = object::drop_reference(self);
    if (previous == 1) {
        object::clear_private_data(self);
        delete reinterpret_cast<Heap*>(const_cast<Object*>(self));
    }
    return previous == 0 ? 0 : previous - 1;
}

const auto functions = [] {
    std::array<object::Method, 24> table{};
    object::initialize_table(table);
    table[0] = method(query_interface);
    table[2] = method(release);
    table[7] = method(parent);
    return table;
}();

} // namespace

HRESULT WINAPI create(const Object*, const D3D12_QUERY_HEAP_DESC* desc, const Iid* iid, const Object** out) {
    if (!desc) return E_INVALIDARG;
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    auto* heap = new (std::nothrow) Heap{{functions.data()}, *desc};
    if (!heap) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    return object::answer(&heap->object, out);
}

std::optional<UINT> occlusion_count(const Object* self) {
    if (!self || self->table != functions.data()) return std::nullopt;
    const auto& desc = reinterpret_cast<const Heap*>(self)->desc;
    if (desc.Type != D3D12_QUERY_HEAP_TYPE_OCCLUSION) return std::nullopt;
    return desc.Count;
}

} // namespace larp::gpu::query
