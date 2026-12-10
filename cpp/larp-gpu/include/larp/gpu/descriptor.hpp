#pragma once

#include <larp/gpu/host.hpp>

#include <mutex>
#include <optional>
#include <vector>

namespace larp::gpu {

// Dynamic slots use absolute heap indices. Callers hold slots until the GPU
// has finished using them and keep the returned references as long as needed.
class DynamicDescriptorSlots {
public:
    DynamicDescriptorSlots(UINT base, UINT count);

    [[nodiscard]] std::optional<UINT> take(UINT count);
    [[nodiscard]] bool keep(UINT index, Microsoft::WRL::ComPtr<ID3D12Resource> resource);
    [[nodiscard]] std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> release(UINT first, UINT count);

private:
    using Resource = Microsoft::WRL::ComPtr<ID3D12Resource>;
    struct Slot {
        Resource resource;
        bool taken = false;
    };

    std::mutex mutex_;
    const UINT base_;
    const UINT count_;
    std::vector<Slot> slots_;
    UINT next_ = 0;
    UINT free_;
    std::optional<UINT> shortest_refused_;
};

} // namespace larp::gpu
