#include <larp/gpu/pager.hpp>

#include <algorithm>
#include <bit>
#include <iterator>

namespace larp::gpu::pager {

unsigned block_order(std::uint64_t bytes) {
    const auto pages = bytes / page_size + (bytes % page_size != 0);
    return static_cast<unsigned>(std::bit_width((std::max)(std::uint64_t{1}, pages) - 1));
}

unsigned small_slots(std::uint64_t bytes) {
    return static_cast<unsigned>(std::clamp((bytes + slot_size - 1) / slot_size,
                                           std::uint64_t{1}, std::uint64_t{16}));
}

std::optional<unsigned> first_free_slots(std::uint16_t used, unsigned slots) {
    if (slots == 0 || slots > 16) return std::nullopt;
    const auto mask = (1u << slots) - 1;
    for (unsigned slot = 0; slot <= 16 - slots; ++slot) {
        if ((used & (mask << slot)) == 0) return slot;
    }
    return std::nullopt;
}

std::uint64_t auto_stream_budget(std::uint64_t asked, std::uint64_t process_budget, std::uint64_t physical) {
    if (asked != 0) return asked;
    if (physical == 0 || physical >= (std::uint64_t{10} << 30)) return 0;
    return ((std::min)(process_budget, physical) / 3) & ~std::uint64_t{0xffff};
}

PageBlocks::PageBlocks(std::uint32_t pages) {
    for (std::uint32_t at = 0; at < pages;) {
        const auto room = static_cast<unsigned>(std::bit_width(pages - at) - 1);
        const auto alignment = static_cast<unsigned>(std::countr_zero(at));
        const auto order = (std::min)({maximum_order, room, alignment});
        free_[order].insert(at);
        at += 1u << order;
    }
}

std::optional<std::uint32_t> PageBlocks::take(unsigned order) {
    auto selected = free_.end();
    auto lowest = std::uint32_t{0};
    for (unsigned k = order; k <= maximum_order; ++k) {
        const auto& candidates = free_[k];
        if (!candidates.empty() && (selected == free_.end() || *candidates.begin() < lowest)) {
            selected = free_.begin() + k;
            lowest = *candidates.begin();
        }
    }
    if (selected == free_.end()) return std::nullopt;

    // Keep the original free block until all split siblings have been inserted.
    auto split = static_cast<unsigned>(std::distance(free_.begin(), selected));
    const auto original_order = split;
    try {
        while (split > order) {
            const auto sibling_order = split - 1;
            free_[sibling_order].insert(lowest + (1u << sibling_order));
            split = sibling_order;
        }
    } catch (...) {
        for (auto k = split; k < original_order; ++k) free_[k].erase(lowest + (1u << k));
        throw;
    }
    selected->erase(selected->begin());
    return lowest;
}

void PageBlocks::give(std::uint32_t page, unsigned order) {
    auto base = page;
    auto combined = order;
    while (combined < maximum_order) {
        const auto buddy = base ^ (1u << combined);
        if (!free_[combined].contains(buddy)) break;
        base = (std::min)(base, buddy);
        ++combined;
    }

    free_[combined].insert(base);
    while (order < combined) {
        const auto buddy = page ^ (1u << order);
        free_[order].erase(buddy);
        page = (std::min)(page, buddy);
        ++order;
    }
}

} // namespace larp::gpu::pager
