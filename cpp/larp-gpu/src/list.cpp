#include <larp/gpu/list.hpp>

namespace larp::gpu {

std::expected<Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>, HRESULT>
create_closed_list(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type) {
    Microsoft::WRL::ComPtr<ID3D12Device4> device4;
    HRESULT hr = device.QueryInterface(IID_PPV_ARGS(device4.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);

    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> list;
    hr = device4->CreateCommandList1(0, type, D3D12_COMMAND_LIST_FLAG_NONE,
                                    IID_PPV_ARGS(list.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);
    return list;
}

} // namespace larp::gpu
