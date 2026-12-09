#include <larp/gpu/allocators.hpp>

#include <algorithm>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace larp::gpu {

struct AllocatorRecord {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    ID3D12Device* device;
    D3D12_COMMAND_LIST_TYPE type;
    std::mutex mutex;
    std::size_t leases = 0;
    bool attached = false;
    bool recording = false;
    bool invalid = false;
};

namespace {

struct Reusable {
    std::mutex mutex;
    std::vector<std::shared_ptr<AllocatorRecord>> records;
};

Reusable& reusable() {
    // Recorder threads, including the queue watcher, may exit after static
    // teardown starts. Keep the free allocators for the lifetime of the runtime.
    static auto* pool = new Reusable;
    return *pool;
}

void recycle(std::shared_ptr<AllocatorRecord> record) noexcept {
    if (record->invalid) return;
    const auto hr = record->allocator->Reset();
    if (FAILED(hr)) {
        report_device_failure(hr);
        return;
    }
    try {
        auto& pool = reusable();
        std::scoped_lock lock(pool.mutex);
        pool.records.push_back(std::move(record));
    } catch (const std::bad_alloc&) {
        // The idle allocator is released if the free list cannot grow.
    }
}

struct HeldForFrame {
    UINT64 frame = 0;
    std::vector<std::shared_ptr<AllocatorRecord>> records;

    void retire() noexcept {
        for (auto& record : records) {
            bool idle;
            {
                std::scoped_lock lock(record->mutex);
                record->attached = false;
                idle = record->leases == 0;
            }
            if (idle) recycle(std::move(record));
        }
        records.clear();
    }

    ~HeldForFrame() { retire(); }
};

thread_local HeldForFrame recorder;

bool claim(const std::shared_ptr<AllocatorRecord>& record) {
    std::scoped_lock lock(record->mutex);
    if (record->recording || record->invalid) return false;
    record->recording = true;
    ++record->leases;
    return true;
}

std::expected<std::shared_ptr<AllocatorRecord>, HRESULT> new_record(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type) {
    auto& pool = reusable();
    {
        std::scoped_lock lock(pool.mutex);
        const auto available = std::find_if(pool.records.rbegin(), pool.records.rend(), [&](const auto& candidate) {
            return candidate->device == &device && candidate->type == type;
        });
        if (available != pool.records.rend()) {
            auto record = std::move(*available);
            pool.records.erase(std::prev(available.base()));
            return record;
        }
    }

    auto record = std::make_shared<AllocatorRecord>();
    record->device = &device;
    record->type = type;
    const auto hr = device.CreateCommandAllocator(type, IID_PPV_ARGS(record->allocator.GetAddressOf()));
    if (FAILED(hr)) return std::unexpected(hr);
    return record;
}

} // namespace

AllocatorLease::AllocatorLease(std::shared_ptr<AllocatorRecord> record) : record_(std::move(record)) {}

AllocatorLease::AllocatorLease(AllocatorLease&& other) noexcept
    : record_(std::move(other.record_)), recording_(other.recording_) {}

AllocatorLease& AllocatorLease::operator=(AllocatorLease&& other) noexcept {
    if (this != &other) {
        release();
        record_ = std::move(other.record_);
        recording_ = other.recording_;
    }
    return *this;
}

AllocatorLease::~AllocatorLease() { release(); }

ID3D12CommandAllocator* AllocatorLease::get() const { return record_->allocator.Get(); }

void AllocatorLease::closed() const {
    if (!recording_ || !record_) return;
    std::scoped_lock lock(record_->mutex);
    record_->recording = false;
    recording_ = false;
}

void AllocatorLease::invalidate() const {
    if (!record_) return;
    std::scoped_lock lock(record_->mutex);
    record_->invalid = true;
}

void AllocatorLease::release() noexcept {
    if (!record_) return;
    bool idle;
    {
        std::scoped_lock lock(record_->mutex);
        if (recording_) record_->recording = false;
        --record_->leases;
        idle = record_->leases == 0 && !record_->attached;
    }
    if (idle) recycle(std::move(record_));
    else record_.reset();
}

std::expected<AllocatorLease, HRESULT> take_host_allocator(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type, UINT64 frame) {
    try {
        if (recorder.frame != frame) {
            recorder.retire();
            recorder.frame = frame;
        }
        for (const auto& current : recorder.records) {
            if (current->device == &device && current->type == type && claim(current)) return AllocatorLease(current);
        }
        auto record = new_record(device, type);
        if (!record) return std::unexpected(record.error());
        recorder.records.push_back(*record);
        (*record)->attached = true;
        claim(*record);
        return AllocatorLease(std::move(*record));
    } catch (const std::bad_alloc&) {
        return std::unexpected(E_OUTOFMEMORY);
    }
}

} // namespace larp::gpu
