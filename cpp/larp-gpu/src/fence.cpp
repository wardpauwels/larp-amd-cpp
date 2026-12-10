#include <larp/gpu/fence.hpp>

#include <larp/gpu/device.hpp>
#include <larp/gpu/queue.hpp>

#include <d3d12.h>
#include <map>
#include <memory>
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

namespace {

using object::Iid;
using object::Object;
using object::method;

const std::array supported{
    Iid{__uuidof(ID3D12Fence)}, Iid{__uuidof(ID3D12Object)},
    Iid{__uuidof(ID3D12DeviceChild)}, Iid{__uuidof(ID3D12Pageable)},
};

struct FenceObject {
    Object object;
    TitleFence fence;
};

static_assert(offsetof(FenceObject, object) == 0);

std::mutex fence_addresses_mutex;
std::map<UINT64, TitleFence*> fence_addresses;

FenceObject& fence_object(const Object* object) {
    return *reinterpret_cast<FenceObject*>(const_cast<Object*>(object));
}

HRESULT WINAPI query(const Object* self, const Iid* iid, const Object** out) {
    return object::answer(object::is(iid, supported) ? self : nullptr, out);
}

UINT WINAPI release(const Object* self) {
    const auto previous = object::drop_reference(self);
    if (previous == 1) {
        object::clear_private_data(self);
        auto& dying = fence_object(self);
        {
            std::scoped_lock lock(fence_addresses_mutex);
            fence_addresses.erase(dying.fence.value_address());
        }
        delete &dying;
    }
    return previous == 0 ? 0 : previous - 1;
}

HRESULT WINAPI parent(const Object*, const Iid* iid, const Object** out) {
    return object::answer(device::is_device(iid) ? device::title_device() : nullptr, out);
}

UINT64 WINAPI completed(const Object* self) {
    return fence_object(self).fence.completed_value();
}

HRESULT WINAPI set_event_on_completion(const Object* self, UINT64 value, HANDLE event) {
    return fence_object(self).fence.set_event_on_completion(value, event);
}

HRESULT WINAPI signal(const Object* self, UINT64 value) {
    signal_title_fence(fence_object(self).fence, value);
    return S_OK;
}

UINT WINAPI flags(const Object* self) { return fence_object(self).fence.flags(); }

UINT64 WINAPI gpu_address(const Object* self) { return fence_object(self).fence.value_address(); }

const auto functions = [] {
    std::array<object::Method, 24> table{};
    object::initialize_table(table);
    table[0] = method(query);
    table[2] = method(release);
    table[7] = method(parent);
    table[8] = method(completed);
    table[9] = method(set_event_on_completion);
    table[10] = method(signal);
    table[11] = method(flags);
    table[12] = method(gpu_address);
    return table;
}();

} // namespace

std::optional<UINT64> read_fence_address(UINT64 address) {
    std::scoped_lock lock(fence_addresses_mutex);
    const auto found = fence_addresses.find(address);
    if (found == fence_addresses.end()) return std::nullopt;
    return found->second->completed_value();
}

bool write_fence_address(UINT64 address, UINT64 value, UINT bytes) {
    std::scoped_lock lock(fence_addresses_mutex);
    const auto found = fence_addresses.find(address);
    if (found == fence_addresses.end()) return false;
    auto& fence = *found->second;
    if (bytes == 4) value = (fence.completed_value() & 0xffff'ffff'0000'0000ull) | static_cast<UINT>(value);
    fence.set(value);
    return true;
}

TitleFence* title_fence(const Object* fence) {
    return fence && fence->table == functions.data() ? &fence_object(fence).fence : nullptr;
}

HRESULT WINAPI create_title_fence(const Object*, UINT64 initial, UINT flags, const Iid* iid, const Object** out) {
    if (!object::is(iid, supported)) return object::answer(nullptr, out);
    if (!out) return S_FALSE;

    try {
        auto created = std::unique_ptr<FenceObject>(new FenceObject{{functions.data()}, {initial, flags}});
        {
            std::scoped_lock lock(fence_addresses_mutex);
            fence_addresses.emplace(created->fence.value_address(), &created->fence);
        }
        return object::answer(&created.release()->object, out);
    } catch (const std::bad_alloc&) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
}

} // namespace larp::gpu
