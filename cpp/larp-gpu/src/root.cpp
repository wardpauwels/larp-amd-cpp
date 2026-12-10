#include <larp/gpu/root.hpp>

#include <larp/gpu/device.hpp>

#include <d3d12.h>
#include <wrl/client.h>

#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <vector>

namespace larp::gpu::root {
namespace {

using object::Iid;
using object::Object;
using object::method;

static_assert(sizeof(Desc) == sizeof(D3D12_ROOT_SIGNATURE_DESC));
static_assert(sizeof(Desc) == sizeof(D3D12_ROOT_SIGNATURE_DESC1));
static_assert(sizeof(VersionedDesc) == sizeof(D3D12_VERSIONED_ROOT_SIGNATURE_DESC));
static_assert(offsetof(Desc, flags) == offsetof(D3D12_ROOT_SIGNATURE_DESC, Flags));
static_assert(offsetof(VersionedDesc, desc) == offsetof(D3D12_VERSIONED_ROOT_SIGNATURE_DESC, Desc_1_0));

constexpr std::uint32_t console_flags = 0xff00'0000;

const std::array supported{
    Iid{__uuidof(ID3D12RootSignature)}, Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Object)},
};

struct RootSignature {
    Object object;
    std::vector<std::uint8_t> blob;
};

static_assert(offsetof(RootSignature, object) == 0);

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
        delete reinterpret_cast<RootSignature*>(const_cast<Object*>(self));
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

template<class Serialize>
HRESULT serialize_blobs(void** blob, void** error, Serialize call) {
    Microsoft::WRL::ComPtr<ID3DBlob> result;
    Microsoft::WRL::ComPtr<ID3DBlob> diagnostics;
    const auto hr = call(blob ? result.GetAddressOf() : nullptr, error ? diagnostics.GetAddressOf() : nullptr);
    if (blob) *blob = result.Detach();
    if (error) *error = diagnostics.Detach();
    return hr;
}

} // namespace

std::int32_t serialize(const Desc* desc, std::uint32_t version, void** blob, void** error) {
    if (!desc) return E_INVALIDARG;
    auto input = *desc;
    input.flags &= ~console_flags;
    D3D12_ROOT_SIGNATURE_DESC host{};
    std::memcpy(&host, &input, sizeof(host));
    return serialize_blobs(blob, error, [&](ID3DBlob** result, ID3DBlob** diagnostics) {
        return D3D12SerializeRootSignature(&host, static_cast<D3D_ROOT_SIGNATURE_VERSION>(version), result, diagnostics);
    });
}

std::int32_t serialize_versioned(const VersionedDesc* desc, void** blob, void** error) {
    if (!desc) return E_INVALIDARG;
    auto input = *desc;
    input.desc.flags &= ~console_flags;
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC host{};
    std::memcpy(&host, &input, sizeof(host));
    return serialize_blobs(blob, error, [&](ID3DBlob** result, ID3DBlob** diagnostics) {
        return D3D12SerializeVersionedRootSignature(&host, result, diagnostics);
    });
}

std::int32_t create_deserializer(const std::uint8_t* blob, std::size_t size, const Iid* iid, void** out) {
    if (!blob || !iid || !out) return E_INVALIDARG;
    return D3D12CreateRootSignatureDeserializer(blob, size, iid->value, out);
}

HRESULT WINAPI create(const Object*, UINT, const std::uint8_t* blob, std::size_t size,
                      const Iid* iid, const Object** out) {
    if (!blob || size == 0) return E_INVALIDARG;
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    try {
        auto* root = new RootSignature{{functions.data()}, {blob, blob + size}};
        return object::answer(&root->object, out);
    } catch (const std::bad_alloc&) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
}

std::span<const std::uint8_t> serialized_bytes(const Object* root) {
    if (!root || root->table != functions.data()) return {};
    return reinterpret_cast<const RootSignature*>(root)->blob;
}

std::expected<Microsoft::WRL::ComPtr<ID3D12RootSignature>, HRESULT>
create_host_signature(ID3D12Device& device, std::span<const D3D12_ROOT_PARAMETER> parameters) {
    if (parameters.size() > (std::numeric_limits<UINT>::max)()) return std::unexpected(E_INVALIDARG);

    const D3D12_ROOT_SIGNATURE_DESC desc{
        static_cast<UINT>(parameters.size()), parameters.data(), 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE,
    };
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    auto hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, blob.GetAddressOf(), nullptr);
    if (FAILED(hr)) return std::unexpected(hr);
    if (!blob) return std::unexpected(E_FAIL);

    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    hr = device.CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(root.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);
    return root;
}

} // namespace larp::gpu::root
