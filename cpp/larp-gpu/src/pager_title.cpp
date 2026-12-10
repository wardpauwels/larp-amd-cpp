#include <larp/gpu/pager.hpp>

#include <larp/tracy/tracy.hpp>

#include <algorithm>
#include <intrin.h>
#include <limits>
#include <new>

namespace larp::gpu::pager {
namespace {

constexpr auto maximum_u64 = (std::numeric_limits<std::uint64_t>::max)();
constexpr auto page_mask = std::uint64_t{page_size - 1};
constexpr auto pause_loan = std::uint64_t{384} << 20;
constexpr auto small_category = std::uint64_t{32} << 20;

class TitleLock {
public:
    explicit TitleLock(const TitleCounters& title) : title_(title) { title_.enter(title_.lock); }
    ~TitleLock() { title_.leave(title_.lock); }
    TitleLock(const TitleLock&) = delete;
    TitleLock& operator=(const TitleLock&) = delete;

private:
    const TitleCounters& title_;
};

std::uint64_t round_page(std::uint64_t bytes) { return (bytes + page_mask) & ~page_mask; }

std::uint64_t estimate(std::span<const ResourceChunk> chunks) {
    std::uint32_t slots = 0;
    std::uint64_t blocks = 0;
    for (const auto& chunk : chunks) {
        const auto raised = chunk.bytes + slot_size - 1;
        if (raised < page_size) slots += static_cast<std::uint32_t>(raised) & 0xf000;
        else blocks += round_page(chunk.bytes);
    }
    return blocks + ((slots + 0xffff) & 0xffff'0000);
}

std::uint64_t scale_category(std::uint64_t category, std::uint64_t from, std::uint64_t to) {
    if (category <= small_category) return category;
    std::uint64_t high = 0, remainder = 0;
    const auto low = _umul128(category, to, &high);
    return _udiv128(high, low, from, &remainder) & ~page_mask;
}

} // namespace

std::unique_ptr<TitlePager> TitlePager::open(
    void* base, std::size_t length, const TitleCounters& title, const TitlePagerOptions& options) {
    if (!title.lock || !title.enter || !title.leave || !title.used || !title.budget || !title.peak || !title.starved) {
        return nullptr;
    }
    try {
        auto pager = std::unique_ptr<TitlePager>(new TitlePager(base, length, title, options));
        if (!pager->arena_.valid()) return nullptr;
        return pager;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

TitlePager::TitlePager(void* base, std::size_t length, const TitleCounters& title, const TitlePagerOptions& options)
    : title_(title), options_(options), arena_(base, length, options.in_flight) {
    if (!arena_.valid()) return;
    const TitleLock lock(title_);
    const auto asked = auto_stream_budget(options_.asked_budget & ~page_mask, options_.process_budget, options_.physical);
    const auto original = *title_.budget;
    if (asked != 0 && asked < original) {
        original_budget_ = original;
        for (auto& category : title_.categories) category = scale_category(category, original, asked);
        *title_.budget = asked;
    }
}

std::uint64_t TitlePager::limit() {
    const auto budget = *title_.budget;
    if (original_budget_ == 0 || !options_.paused) return budget;
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_pause_probe_) {
        paused_ = options_.paused();
        next_pause_probe_ = now + std::chrono::milliseconds(200);
    }
    const auto loan = (std::min)(pause_loan, maximum_u64 - budget);
    return paused_ ? (std::min)(budget + loan, original_budget_) : budget;
}

bool TitlePager::allocate(ResourceMap& map, std::span<ResourceChunk> chunks) {
    const auto zone = LARP_TRACY_ZONE_FINE("streamed: allocate resource map");
    const auto virtuals = std::size_t{map.virtual_count};
    const auto count = virtuals + map.physical_count;
    if (count > chunks.size()) return false;
    const TitleLock lock(title_);
    const auto budget = limit();
    const auto used = *title_.used;
    if (used > budget || estimate(chunks.first(count)) > budget - used) {
        *title_.starved = 1;
        return false;
    }

    std::size_t done = 0;
    std::uint64_t blocks = 0;
    try {
        for (; done < count; ++done) {
            auto& chunk = chunks[done];
            const bool slotted = chunk.bytes < block_threshold;
            const auto arena_before = arena_.used();
            const auto title_before = *title_.used;
            const auto ceiling = slotted
                ? arena_before + (std::min)(budget - title_before, maximum_u64 - arena_before)
                : maximum_u64;
            const auto memory = arena_.take(chunk.bytes, done >= virtuals, ceiling);
            if (!memory) break;
            chunk.destination = reinterpret_cast<std::uintptr_t>(memory);
            if (slotted) *title_.used = title_before + arena_.used() - arena_before;
            else blocks += round_page(chunk.bytes);
        }
    } catch (const std::bad_alloc&) {
        // A new block could not obtain a bookkeeping node. The finished
        // allocations below can be returned without allocating memory.
    }

    if (done != count) {
        while (done != 0) {
            --done;
            const auto& chunk = chunks[done];
            if (chunk.bytes < block_threshold) {
                give(chunk.destination, chunk.bytes, done >= virtuals);
            } else {
                (void)arena_.give(reinterpret_cast<void*>(chunk.destination), chunk.bytes, done >= virtuals);
            }
        }
        return false;
    }
    const auto total = *title_.used + blocks;
    *title_.used = total;
    if (*title_.peak < total) *title_.peak = total;
    if (!chunks.empty()) map.base = chunks.front().destination;
    return true;
}

void TitlePager::give(std::uint64_t address, std::uint64_t bytes, bool gpu) {
    const auto before = arena_.used();
    if (!arena_.give(reinterpret_cast<void*>(address), bytes, gpu)) return;
    *title_.used = *title_.used - (before - arena_.used());
    if (options_.released) {
        const auto length = bytes < block_threshold ? small_slots(bytes) * slot_size : page_size << block_order(bytes);
        options_.released(reinterpret_cast<void*>(address), length, gpu);
    }
}

void TitlePager::trim(const ResourceChunk& chunk, unsigned kept) {
    const auto address = chunk.destination;
    const auto bytes = chunk.bytes;
    if (bytes >= block_threshold) {
        if (block_order(bytes) == 0 && kept < page_size / slot_size) {
            give(address + kept * slot_size, page_size - kept * slot_size, false);
        }
    } else {
        const auto slots = small_slots(bytes);
        if (kept < slots) give(address + kept * slot_size, (slots - kept) * slot_size, false);
    }
}

void TitlePager::release(const ResourceMap& map, std::span<const ResourceChunk> chunks) {
    const auto zone = LARP_TRACY_ZONE_FINE("streamed: free resource map");
    const auto first_physical = std::size_t{map.virtual_count};
    auto count = first_physical + map.physical_count;
    if (count > chunks.size()) return;
    const TitleLock lock(title_);
    if (map.kept_slots != 0 && first_physical != 0) {
        trim(chunks[first_physical - 1], map.kept_slots);
        --count;
    }
    for (std::size_t index = 0; index < count; ++index) {
        const auto& chunk = chunks[index];
        give(chunk.destination, chunk.bytes, index >= first_physical);
    }
}

} // namespace larp::gpu::pager
