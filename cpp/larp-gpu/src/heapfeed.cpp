#include <larp/gpu/heapfeed.hpp>

#include <algorithm>
#include <limits>

namespace larp::gpu::heapfeed {

void UploadRanges::cards_own(std::span<const Range> ranges) {
    std::vector<Range> ordered;
    ordered.reserve(ranges.size());
    for (const auto& range : ranges) {
        if (range.first < range.second) ordered.push_back(range);
    }
    std::sort(ordered.begin(), ordered.end());

    std::size_t joined = 0;
    for (const auto& range : ordered) {
        if (joined != 0 && range.first <= ordered[joined - 1].second) {
            ordered[joined - 1].second = (std::max)(ordered[joined - 1].second, range.second);
        } else {
            ordered[joined++] = range;
        }
    }
    ordered.resize(joined);
    owned_.swap(ordered);
}

std::vector<UploadRanges::Range> UploadRanges::written(Range heap, std::size_t address, std::size_t length) const {
    constexpr auto maximum = (std::numeric_limits<std::size_t>::max)();
    auto at = (std::max)(heap.first, address);
    const auto to = (std::min)(heap.second, address + (std::min)(length, maximum - address));
    std::vector<Range> result;
    for (const auto& [first, end] : owned_) {
        if (first >= to || at >= to) break;
        if (end <= at) continue;
        if (at < first) result.emplace_back(at, first);
        at = end;
    }
    if (at < to) result.emplace_back(at, to);
    return result;
}

} // namespace larp::gpu::heapfeed
