#include "native_descriptor.hpp"

#include <larp/gpu/resource.hpp>
#include <larp/gpu/title_resource.hpp>

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

namespace larp::gpu::descriptors {
namespace {

using Microsoft::WRL::ComPtr;

DXGI_FORMAT native_format(UINT format) {
    return static_cast<DXGI_FORMAT>(format >= 118 && format <= 120 ? format - 73 : format);
}

D3D12_SHADER_RESOURCE_VIEW_DESC plain_srv() {
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Texture2D.MipLevels = 1;
    return desc;
}

D3D12_SAMPLER_DESC plain_sampler() {
    D3D12_SAMPLER_DESC desc{};
    desc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    desc.AddressU = desc.AddressV = desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    desc.MaxAnisotropy = 1;
    desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    return desc;
}

D3D12_SAMPLER_DESC console_sampler(const ShaderView& view) {
    const auto& w = view.words;
    const auto as_float = [&](std::size_t word) { return std::bit_cast<float>(w[word]); };
    const auto linear = [](UINT filter) { return filter == 1 || filter == 3; };
    const bool aniso = w[1] >= 2 || w[2] >= 2;
    const UINT compare = w[16];
    const UINT reduction = w[5] == 1 ? 2 : w[5] == 2 ? 3 : static_cast<UINT>(compare >= 2 && compare <= 7);
    const UINT filter = aniso ? 0x55u : (static_cast<UINT>(linear(w[2])) << 4) |
        (static_cast<UINT>(linear(w[1])) << 2) | static_cast<UINT>(w[3] == 2);
    return {
        static_cast<D3D12_FILTER>((reduction << 7) | filter),
        static_cast<D3D12_TEXTURE_ADDRESS_MODE>(w[6]), static_cast<D3D12_TEXTURE_ADDRESS_MODE>(w[7]),
        static_cast<D3D12_TEXTURE_ADDRESS_MODE>(w[8]), as_float(11), aniso ? std::clamp(w[13], 1u, 16u) : 1u,
        static_cast<D3D12_COMPARISON_FUNC>((std::max)(1u, compare)),
        {as_float(17), as_float(18), as_float(19), as_float(20)}, as_float(9), as_float(w[3] == 0 ? 9 : 10),
    };
}

ComPtr<ID3D12Resource> copy_title_bytes(const Host& host, UINT64 address, UINT64 size, UINT64 padded) {
    if (!address || !size || padded < size) return {};
    auto resource = create_upload_buffer(host, padded);
    if (!resource) return {};

    void* data = nullptr;
    constexpr D3D12_RANGE empty{0, 0};
    if (FAILED((*resource)->Map(0, &empty, &data))) return {};
    SIZE_T read = 0;
    const bool copied = ReadProcessMemory(
        GetCurrentProcess(), reinterpret_cast<const void*>(address), data, size, &read) && read == size;
    if (copied && padded != size) std::memset(static_cast<unsigned char*>(data) + size, 0, padded - size);
    const D3D12_RANGE written{0, copied ? padded : 0};
    (*resource)->Unmap(0, &written);
    if (!copied) return {};
    return std::move(*resource);
}

UINT element_bytes(DXGI_FORMAT format) {
    resource::ResourceDesc desc{};
    desc.dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.width = 1;
    desc.height = 1;
    desc.mip_levels = 1;
    desc.depth_or_array_size = 1;
    desc.format = format;
    UINT64 row_size = 0;
    resource::copyable_footprints(nullptr, &desc, 0, 1, 0, nullptr, nullptr, &row_size, nullptr);
    return row_size < 32 ? static_cast<UINT>(row_size) : 0;
}

ComPtr<ID3D12Resource> buffer_srv(const Host& host, const resource::BufferBytes& bytes,
                                 D3D12_SHADER_RESOURCE_VIEW_DESC& desc) {
    if (desc.ViewDimension != D3D12_SRV_DIMENSION_BUFFER) return {};
    auto& buffer = desc.Buffer;
    const auto stride = buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW ? 4u
        : buffer.StructureByteStride ? buffer.StructureByteStride : element_bytes(desc.Format);
    if (!stride || buffer.FirstElement > bytes.size / stride) return {};
    const auto start = buffer.FirstElement * stride;
    const auto count = (std::min)(UINT64{buffer.NumElements}, (bytes.size - start) / stride);
    const UINT64 length = count * stride;
    if (start > (std::numeric_limits<UINT64>::max)() - bytes.address) return {};
    auto resource = copy_title_bytes(host, bytes.address + start, length, length);
    if (resource) {
        buffer.FirstElement = 0;
        buffer.NumElements = static_cast<UINT>(count);
    }
    return resource;
}

D3D12_SHADER_RESOURCE_VIEW_DESC typed_texture_srv(const resource::HostTitleTexture& texture) {
    const auto resource = texture.texture->GetDesc();
    auto desc = plain_srv();
    desc.Format = texture.view_format;
    switch (resource.Dimension) {
    case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
        if (resource.DepthOrArraySize > 1) {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1DARRAY;
            desc.Texture1DArray = {0, resource.MipLevels, 0, resource.DepthOrArraySize, 0.0f};
        } else {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
            desc.Texture1D = {0, resource.MipLevels, 0.0f};
        }
        break;
    case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        desc.Texture3D = {0, resource.MipLevels, 0.0f};
        break;
    default:
        if (resource.SampleDesc.Count > 1) {
            if (resource.DepthOrArraySize > 1) {
                desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
                desc.Texture2DMSArray = {0, resource.DepthOrArraySize};
            } else {
                desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
                desc.Texture2DMS = {};
            }
        } else if (resource.DepthOrArraySize > 1) {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray = {0, resource.MipLevels, 0, resource.DepthOrArraySize, 0, 0.0f};
        } else {
            desc.Texture2D = {0, resource.MipLevels, 0, 0.0f};
        }
        break;
    }
    return desc;
}

} // namespace

UINT shader_buffer_stride(const ShaderView* view) {
    if (!view || !view->words_used || view->words[1] != D3D12_SRV_DIMENSION_BUFFER) return 0;
    UINT structure = 0;
    bool raw = false;
    const auto format = native_format(view->words[0]);
    if (view->kind == ViewKind::shader || view->kind == ViewKind::placed_shader) {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        std::memcpy(&desc, view->words.data(), sizeof(desc));
        structure = desc.Buffer.StructureByteStride;
        raw = (desc.Buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0;
    } else if (view->kind == ViewKind::unordered || view->kind == ViewKind::placed_unordered) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
        std::memcpy(&desc, view->words.data(), sizeof(desc));
        structure = desc.Buffer.StructureByteStride;
        raw = (desc.Buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0;
    } else {
        return 0;
    }
    if (structure || raw) return structure ? structure : 1;

    constexpr UINT integer = 1u << 31;
    constexpr UINT signed_integer = integer | (1u << 30);
    UINT kind = 0;
    switch (format) {
    case 3: case 7: case 12: case 17: case 25: case 30: case 36: case 42: case 50: case 57: case 62:
        kind = integer;
        break;
    case 4: case 8: case 14: case 18: case 32: case 38: case 43: case 52: case 59: case 64:
        kind = signed_integer;
        break;
    default:
        break;
    }
    return element_bytes(format) | kind;
}

void mirror_sampler(ID3D12Device& device, D3D12_CPU_DESCRIPTOR_HANDLE dst, const ShaderView* view) {
    auto desc = plain_sampler();
    if (view && view->kind == ViewKind::console_sampler) {
        desc = console_sampler(*view);
    } else if (view && view->kind == ViewKind::sampler) {
        static_assert(sizeof(desc) == 13 * sizeof(UINT));
        std::memcpy(&desc, view->words.data(), sizeof(desc));
    }
    device.CreateSampler(&desc, dst);
}

ComPtr<ID3D12Resource> mirror_view(
    const Host& host, D3D12_CPU_DESCRIPTOR_HANDLE dst, const ShaderView* view, const object::Object* resource) {
    auto& device = *host.device.Get();
    if (view && view->kind == ViewKind::constant) {
        const auto size = (std::min)(view->words[0], 65536u);
        const auto padded = (size + 255u) & ~255u;
        auto native = copy_title_bytes(host, view->resource, size, padded);
        D3D12_CONSTANT_BUFFER_VIEW_DESC desc{};
        if (native) desc = {native->GetGPUVirtualAddress(), padded};
        device.CreateConstantBufferView(&desc, dst);
        return native;
    }
    if (view && (view->kind == ViewKind::shader || view->kind == ViewKind::placed_shader)) {
        auto desc = plain_srv();
        if (view->words_used) {
            static_assert(sizeof(desc) == 10 * sizeof(UINT));
            std::memcpy(&desc, view->words.data(), sizeof(desc));
            desc.Format = native_format(desc.Format);
        }
        auto texture = resource::host_texture(resource);
        ComPtr<ID3D12Resource> native;
        if (texture) {
            native = (*texture)->texture;
            if (!view->words_used) desc = typed_texture_srv(**texture);
            else if (resource::format_family(desc.Format) != resource::format_family(native->GetDesc().Format)) {
                desc.Format = (*texture)->view_format;
            }
        } else if (view->kind == ViewKind::placed_shader && view->placement[0] == D3D12_RESOURCE_DIMENSION_BUFFER) {
            const auto width = UINT64{view->placement[4]} | (UINT64{view->placement[5]} << 32);
            native = buffer_srv(host, {view->resource, width}, desc);
        } else if (const auto bytes = resource::buffer_bytes(resource); bytes && view->words_used) {
            native = buffer_srv(host, *bytes, desc);
        }
        device.CreateShaderResourceView(native.Get(), &desc, dst);
        return native;
    }
    if (view && (view->kind == ViewKind::unordered || view->kind == ViewKind::placed_unordered)) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        if (view->words_used) {
            static_assert(sizeof(desc) == 10 * sizeof(UINT));
            std::memcpy(&desc, view->words.data(), sizeof(desc));
            desc.Format = native_format(desc.Format);
        }
        auto texture = resource::host_texture(resource);
        ComPtr<ID3D12Resource> native;
        if (texture && ((*texture)->texture->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
            native = (*texture)->texture;
            if (resource::format_family(desc.Format) != resource::format_family(native->GetDesc().Format)) {
                desc.Format = (*texture)->view_format;
            }
        }
        device.CreateUnorderedAccessView(native.Get(), nullptr, &desc, dst);
        return native;
    }
    const auto desc = plain_srv();
    device.CreateShaderResourceView(nullptr, &desc, dst);
    return {};
}

} // namespace larp::gpu::descriptors
