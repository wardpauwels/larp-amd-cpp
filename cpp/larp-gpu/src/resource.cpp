#include <larp/gpu/resource.hpp>

#include <algorithm>

namespace larp::gpu {
namespace {

using Resource = Microsoft::WRL::ComPtr<ID3D12Resource>;

std::expected<Resource, HRESULT> create_buffer(const Host& host, UINT64 size,
                                              D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = (std::max)(UINT64{1}, size);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    Resource resource;
    const HRESULT hr = host.device->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(resource.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);
    return resource;
}

} // namespace

std::expected<Microsoft::WRL::ComPtr<ID3D12Resource>, HRESULT>
create_upload_buffer(const Host& host, UINT64 size) {
    return create_buffer(host, size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
}

std::expected<Microsoft::WRL::ComPtr<ID3D12Resource>, HRESULT>
create_readback_buffer(const Host& host, UINT64 size) {
    return create_buffer(host, size, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
}

std::expected<Microsoft::WRL::ComPtr<ID3D12Resource>, HRESULT>
create_default_buffer(const Host& host, UINT64 size) {
    return create_buffer(host, size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
}

} // namespace larp::gpu
