#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>

namespace larp::hle::dstorage {

// The pager queries while holding its allocator lock. Index reads by size
// class so a query need only consider starts that can reach it. Duplicate
// requests retain their own counts until each has landed or been cancelled.
class Destinations {
public:
    using Destination = std::pair<std::size_t, std::uint32_t>;

    void add(std::optional<Destination> dest) {
        if (dest) {
            const auto [bucket, range] = key(*dest);
            ++ranges_[bucket][range];
            nonempty_ |= std::uint32_t{1} << bucket;
        }
    }

    void remove(std::optional<Destination> dest) {
        if (!dest) {
            return;
        }
        const auto [bucket, range] = key(*dest);
        auto& index = ranges_[bucket];
        if (auto it = index.find(range); it != index.end() && --it->second == 0) {
            index.erase(it);
        }
        if (index.empty()) {
            nonempty_ &= ~(std::uint32_t{1} << bucket);
        }
    }

    bool meets(std::size_t at, std::size_t length) const {
        const auto end = sat_add(at, std::max<std::size_t>(length, 1));
        for (auto active = nonempty_; active != 0; active &= active - 1) {
            const auto bucket = std::countr_zero(active);
            const auto reach = (std::size_t{1} << (bucket + 1)) - 2;
            const auto first = at > reach ? at - reach : 0;
            const auto& index = ranges_[bucket];
            for (auto it = index.lower_bound({first, 0}); it != index.end() && it->first.first < end; ++it) {
                if (at < it->first.second) {
                    return true;
                }
            }
        }
        return false;
    }

private:
    using Range = std::pair<std::size_t, std::size_t>;
    std::array<std::map<Range, std::size_t>, 32> ranges_;
    std::uint32_t nonempty_ = 0;

    static std::size_t sat_add(std::size_t a, std::size_t b) {
        const auto max = (std::numeric_limits<std::size_t>::max)();
        return b > max - a ? max : a + b;
    }

    static std::pair<int, Range> key(Destination dest) {
        const auto [at, bytes] = dest;
        const auto length = std::max<std::uint32_t>(bytes, 1);
        return {std::bit_width(length) - 1, {at, sat_add(at, length)}};
    }
};

} // namespace larp::hle::dstorage
