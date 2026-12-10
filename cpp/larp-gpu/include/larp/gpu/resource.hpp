#pragma once

#include <larp/gpu/host.hpp>

namespace larp::gpu {

// Committed buffers used when a pooled allocation is unavailable.
[[nodiscard]] std::expected<Microsoft::WRL::ComPtr<ID3D12Resource>, HRESULT>
create_upload_buffer(const Host& host, UINT64 size);

[[nodiscard]] std::expected<Microsoft::WRL::ComPtr<ID3D12Resource>, HRESULT>
create_readback_buffer(const Host& host, UINT64 size);

[[nodiscard]] std::expected<Microsoft::WRL::ComPtr<ID3D12Resource>, HRESULT>
create_default_buffer(const Host& host, UINT64 size);

} // namespace larp::gpu
