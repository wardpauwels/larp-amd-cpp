#pragma once

#include <larp/gpu/host.hpp>
#include <larp/gpu/object.hpp>

#include <cstdint>

namespace larp::gpu::root {

struct Desc {
    std::uint32_t parameter_count;
    const void* parameters;
    std::uint32_t sampler_count;
    const void* samplers;
    std::uint32_t flags;
};

struct VersionedDesc {
    std::uint32_t version;
    Desc desc;
};

std::int32_t serialize(const Desc* desc, std::uint32_t version, void** blob, void** error);
std::int32_t serialize_versioned(const VersionedDesc* desc, void** blob, void** error);
std::int32_t create_deserializer(const std::uint8_t* blob, std::size_t size, const object::Iid* iid, void** out);

HRESULT WINAPI create(const object::Object* device, UINT nodes, const std::uint8_t* blob, std::size_t size,
                      const object::Iid* iid, const object::Object** out);
std::span<const std::uint8_t> serialized_bytes(const object::Object* root);

[[nodiscard]] std::expected<Microsoft::WRL::ComPtr<ID3D12RootSignature>, HRESULT>
create_host_signature(ID3D12Device& device, std::span<const D3D12_ROOT_PARAMETER> parameters);

} // namespace larp::gpu::root
