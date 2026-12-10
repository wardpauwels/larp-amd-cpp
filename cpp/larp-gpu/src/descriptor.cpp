#include <larp/gpu/descriptor.hpp>
#include <larp/tracy/tracy.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace larp::gpu {
namespace {

UINT checked_count(UINT base, UINT count) {
    if (count != 0 && count - 1 > (std::numeric_limits<UINT>::max)() - base) {
        throw std::invalid_argument("dynamic descriptor slot indices overflow");
    }
    return count;
}

} // namespace

DynamicDescriptorSlots::DynamicDescriptorSlots(UINT base, UINT count)
    : base_(base), count_(checked_count(base, count)), slots_(count_), free_(count_) {}

std::optional<UINT> DynamicDescriptorSlots::take(UINT count) {
    const auto zone = LARP_TRACY_ZONE_FINE("tables: take dynamic slots");
    std::scoped_lock lock(mutex_);
    if (count == 0 || count > free_ || (shortest_refused_ && count >= *shortest_refused_)) {
        return std::nullopt;
    }

    UINT run = 0;
    UINT index = next_;
    for (UINT visited = 0; visited < count_; ++visited) {
        run = slots_[index].taken ? 0 : run + 1;
        if (run == count) {
            const UINT end = index + 1;
            const UINT first = end - count;
            for (UINT slot = first; slot < end; ++slot) slots_[slot].taken = true;
            next_ = end == count_ ? 0 : end;
            free_ -= count;
            return base_ + first;
        }
        ++index;
        if (index == count_) {
            index = 0;
            run = 0;
        }
    }
    shortest_refused_ = count;
    return std::nullopt;
}

bool DynamicDescriptorSlots::keep(UINT index, Resource resource) {
    {
        std::scoped_lock lock(mutex_);
        if (index < base_ || index - base_ >= count_) return false;
        auto& slot = slots_[index - base_];
        if (!slot.taken) return false;
        slot.resource.Swap(resource);
    }
    return true;
}

std::vector<DynamicDescriptorSlots::Resource> DynamicDescriptorSlots::release(UINT first, UINT count) {
    std::vector<Resource> retired;
    std::scoped_lock lock(mutex_);
    if (first < base_ || first - base_ >= count_) return retired;

    const UINT at = first - base_;
    const UINT end = at + (std::min)(count, count_ - at);
    retired.reserve(end - at);
    for (UINT index = at; index < end; ++index) {
        auto& slot = slots_[index];
        if (!slot.taken) continue;
        // Detach the old reference before another caller can take the slot.
        if (slot.resource) retired.push_back(std::move(slot.resource));
        slot.taken = false;
        ++free_;
        shortest_refused_.reset();
    }
    return retired;
}

} // namespace larp::gpu
