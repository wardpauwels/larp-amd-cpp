#include <larp/gpu/fence.hpp>

#include <new>

namespace larp::gpu {

UINT64 TitleFence::completed_value() const {
    return value_.load(std::memory_order_acquire);
}

UINT64 TitleFence::value_address() const {
    static_assert(sizeof(value_) == sizeof(UINT64));
    static_assert(std::atomic<UINT64>::is_always_lock_free);
    return reinterpret_cast<UINT64>(&value_);
}

HRESULT TitleFence::set_event_on_completion(UINT64 target, HANDLE event, Settle settle, void* context) {
    {
        std::scoped_lock lock(mutex_);
        if (completed_value() >= target) {
            if (event) SetEvent(event);
            return S_OK;
        }
        if (event) {
            try {
                waiters_.push_back({target, event});
            } catch (const std::bad_alloc&) {
                return E_OUTOFMEMORY;
            }
            return S_OK;
        }
    }

    // A null event can only succeed if settling the submitted work reaches
    // the requested value. Settle may signal this fence itself.
    if (settle) {
        settle(context);
        if (completed_value() >= target) return S_OK;
    }
    return E_NOTIMPL;
}

void TitleFence::set(UINT64 value) {
    std::scoped_lock lock(mutex_);
    value_.store(value, std::memory_order_release);
    std::erase_if(waiters_, [value](const Waiter& waiter) {
        if (waiter.target > value) return false;
        SetEvent(waiter.event);
        return true;
    });
}

} // namespace larp::gpu
