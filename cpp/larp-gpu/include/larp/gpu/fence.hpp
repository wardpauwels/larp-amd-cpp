#pragma once

#include <larp/gpu/object.hpp>

#include <atomic>
#include <mutex>
#include <optional>
#include <vector>

namespace larp::gpu {

// The value and CPU event registrations of a title fence. The queue sets the
// value only after the work preceding its signal has finished.
class TitleFence {
public:
    using Settle = void (*)(void*);

    TitleFence(UINT64 initial, UINT flags) : value_(initial), flags_(flags) {}
    [[nodiscard]] UINT64 completed_value() const;
    [[nodiscard]] UINT flags() const { return flags_; }
    [[nodiscard]] UINT64 value_address() const;

    // The title retains ownership of event through notification.
    HRESULT set_event_on_completion(UINT64 target, HANDLE event, Settle settle = nullptr, void* context = nullptr);
    void set(UINT64 value);

private:
    struct Waiter {
        UINT64 target;
        HANDLE event;
    };

    std::atomic<UINT64> value_;
    const UINT flags_;
    std::mutex mutex_;
    std::vector<Waiter> waiters_;
};

[[nodiscard]] std::optional<UINT64> read_fence_address(UINT64 address);
bool write_fence_address(UINT64 address, UINT64 value, UINT bytes);
TitleFence* title_fence(const object::Object* fence);

HRESULT WINAPI create_title_fence(const object::Object* device, UINT64 initial, UINT flags,
                                  const object::Iid* iid, const object::Object** out);

} // namespace larp::gpu
