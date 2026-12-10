#include <larp/gpu/signature.hpp>

#include <larp/gpu/device.hpp>

#include <d3d12.h>

#include <new>
#include <vector>

namespace larp::gpu::signature {
namespace {

using object::Iid;
using object::Object;
using object::method;

static_assert(sizeof(Desc) == sizeof(D3D12_COMMAND_SIGNATURE_DESC));
static_assert(offsetof(Desc, arguments) == offsetof(D3D12_COMMAND_SIGNATURE_DESC, pArgumentDescs));
static_assert(sizeof(Argument) == sizeof(D3D12_INDIRECT_ARGUMENT_DESC));

const std::array supported{
    Iid{__uuidof(ID3D12CommandSignature)}, Iid{__uuidof(ID3D12Pageable)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

struct Signature {
    Object object;
    std::uint32_t stride;
    std::vector<Argument> arguments;
};

static_assert(offsetof(Signature, object) == 0);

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
        delete reinterpret_cast<Signature*>(const_cast<Object*>(self));
    }
    return previous == 0 ? 0 : previous - 1;
}

const auto functions = [] {
    std::array<object::Method, 24> table{};
    object::initialize_table(table);
    table[0] = method(query);
    table[2] = method(release);
    table[7] = method(parent);
    return table;
}();

} // namespace

HRESULT WINAPI create(const Object*, const Desc* desc, const Object*, const Iid* iid, const Object** out) {
    if (!desc || (!desc->arguments && desc->count != 0)) return E_INVALIDARG;
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    try {
        std::vector<Argument> arguments;
        if (desc->count != 0) arguments.assign(desc->arguments, desc->arguments + desc->count);
        auto* signature = new Signature{{functions.data()}, desc->stride, std::move(arguments)};
        return object::answer(&signature->object, out);
    } catch (const std::bad_alloc&) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
}

std::optional<Layout> layout(const Object* self) {
    if (!self || self->table != functions.data()) return std::nullopt;
    const auto* signature = reinterpret_cast<const Signature*>(self);
    return Layout{signature->stride, signature->arguments};
}

} // namespace larp::gpu::signature
