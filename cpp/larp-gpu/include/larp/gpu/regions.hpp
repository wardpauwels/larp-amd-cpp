#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <shared_mutex>
#include <utility>
#include <vector>

namespace larp::gpu {

// Append-only address ranges for long-lived graphics reservations.
class RegionRanges {
public:
    using Range = std::pair<std::size_t, std::size_t>;

    bool add(std::size_t base, std::size_t length);
    [[nodiscard]] bool contains(std::size_t address, std::size_t length) const;
    [[nodiscard]] bool meets(std::size_t address, std::size_t length) const;
    [[nodiscard]] std::vector<Range> parts(std::size_t from, std::size_t to) const;

private:
    template<class Predicate>
    bool any(Predicate predicate) const;

    static constexpr std::size_t inline_capacity = 8;
    // The writer lock guards every insertion. The release store publishes
    // immutable inline slots to readers that acquire the count.
    mutable std::shared_mutex mutex_;
    std::atomic<std::size_t> count_{0};
    std::array<Range, inline_capacity> slots_{};
    std::vector<Range> overflow_;
};

} // namespace larp::gpu
