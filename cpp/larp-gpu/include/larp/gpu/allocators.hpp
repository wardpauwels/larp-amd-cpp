#pragma once

#include <larp/gpu/host.hpp>

#include <memory>

namespace larp::gpu {

struct AllocatorRecord;

class AllocatorLease {
public:
    AllocatorLease(AllocatorLease&& other) noexcept;
    AllocatorLease& operator=(AllocatorLease&& other) noexcept;
    ~AllocatorLease();

    [[nodiscard]] ID3D12CommandAllocator* get() const;
    // Marks recording closed. The lease still owns the allocator's
    // recorded commands until their submission completes or is discarded.
    void closed() const;
    void invalidate() const;

private:
    explicit AllocatorLease(std::shared_ptr<AllocatorRecord> record);
    void release() noexcept;

    friend std::expected<AllocatorLease, HRESULT> take_host_allocator(
        ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type, UINT64 frame);
    std::shared_ptr<AllocatorRecord> record_;
    mutable bool recording_ = true;
};

[[nodiscard]] std::expected<AllocatorLease, HRESULT> take_host_allocator(
    ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type, UINT64 frame);

} // namespace larp::gpu
