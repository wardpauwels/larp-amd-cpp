#include <larp/gpu/regions.hpp>

#include <algorithm>
#include <limits>
#include <mutex>

namespace larp::gpu {
namespace {

std::size_t range_end(std::size_t base, std::size_t length) {
    constexpr auto max = (std::numeric_limits<std::size_t>::max)();
    return length > max - base ? max : base + length;
}

} // namespace

bool RegionRanges::add(std::size_t base, std::size_t length) {
    const auto end = range_end(base, length);
    const auto covers = [=](const Range& range) { return range.first <= base && end <= range.second; };
    std::unique_lock lock(mutex_);
    const auto count = count_.load(std::memory_order_relaxed);
    for (std::size_t index = 0; index < (std::min)(count, inline_capacity); ++index) {
        if (covers(slots_[index])) return false;
    }
    if (std::any_of(overflow_.begin(), overflow_.end(), covers)) return false;

    if (count < inline_capacity) slots_[count] = {base, end};
    else overflow_.emplace_back(base, end);
    count_.store(count + 1, std::memory_order_release);
    return true;
}

template<class Predicate>
bool RegionRanges::any(Predicate predicate) const {
    const auto count = count_.load(std::memory_order_acquire);
    for (std::size_t index = 0; index < (std::min)(count, inline_capacity); ++index) {
        if (predicate(slots_[index])) return true;
    }
    if (count <= inline_capacity) return false;

    std::shared_lock lock(mutex_);
    return std::any_of(overflow_.begin(), overflow_.end(), predicate);
}

bool RegionRanges::contains(std::size_t address, std::size_t length) const {
    const auto end = range_end(address, (std::max)(length, std::size_t{1}));
    return any([=](const Range& range) { return range.first <= address && end <= range.second; });
}

bool RegionRanges::meets(std::size_t address, std::size_t length) const {
    const auto end = range_end(address, (std::max)(length, std::size_t{1}));
    return any([=](const Range& range) { return range.first < end && address < range.second; });
}

std::vector<RegionRanges::Range> RegionRanges::parts(std::size_t from, std::size_t to) const {
    std::vector<Range> result;
    if (from >= to) return result;
    const auto append = [&](const Range& range) {
        if (range.first < to && from < range.second) {
            result.emplace_back((std::max)(from, range.first), (std::min)(to, range.second));
        }
    };
    const auto count = count_.load(std::memory_order_acquire);
    for (std::size_t index = 0; index < (std::min)(count, inline_capacity); ++index) {
        append(slots_[index]);
    }
    if (count > inline_capacity) {
        std::shared_lock lock(mutex_);
        for (const auto& range : overflow_) append(range);
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace larp::gpu
