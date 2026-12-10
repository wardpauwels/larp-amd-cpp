#include <larp/gpu/pager.hpp>

#include <windows.h>

#include <cstdio>
#include <limits>
#include <map>
#include <mutex>

namespace larp::gpu::pager {
namespace {

constexpr std::uint64_t own_block = 61442;

unsigned pages_for(std::uint64_t size) {
    return static_cast<unsigned>(size / page_size + (size % page_size != 0));
}

std::uint16_t slot_mask(unsigned first, unsigned count) {
    return static_cast<std::uint16_t>(((1u << count) - 1) << first);
}

} // namespace

struct Arena::State {
    struct Page {
        unsigned order;
        unsigned committed;
        bool gpu;
        bool slotted;
        std::uint16_t used;
    };

    State(void* address, std::uint32_t pages, InFlight in_flight)
        : base(static_cast<std::byte*>(address)), count(pages), probe(in_flight), free(pages) {}

    std::byte* address(std::uint32_t page) const { return base + page_size * page; }

    bool busy(std::uint32_t page, unsigned order) const {
        return probe && probe(address(page), page_size << order);
    }

    void reclaim(std::uint32_t page, const Page& info) {
        free.give(page, info.order);
        if (!VirtualFree(address(page), page_size * info.committed, MEM_DECOMMIT)) {
            std::fprintf(stderr, "streamed memory: the host refused to decommit pages of the arena (error %lu)\n",
                         GetLastError());
        }
    }

    void settle() {
        for (auto item = resting.begin(); item != resting.end();) {
            const auto& [page, info] = *item;
            if (busy(page, info.order)) {
                ++item;
            } else {
                reclaim(page, info);
                item = resting.erase(item);
            }
        }
    }

    std::byte* base;
    std::uint32_t count;
    InFlight probe;
    std::mutex mutex;
    PageBlocks free;
    std::map<std::uint32_t, Page> live;
    std::map<std::uint32_t, Page> resting;
    std::size_t active_bytes = 0;
};

Arena::Arena(void* base, std::size_t length, InFlight probe) {
    const auto at = reinterpret_cast<std::uintptr_t>(base);
    if (at == 0 || at % page_size != 0 || length < page_size ||
        length > (std::numeric_limits<std::uintptr_t>::max)() - at ||
        length / page_size > (std::numeric_limits<std::uint32_t>::max)()) return;
    state_ = std::make_unique<State>(base, static_cast<std::uint32_t>(length / page_size), probe);
}

Arena::~Arena() = default;

std::byte* Arena::take(std::uint64_t bytes, bool gpu, std::uint64_t budget) {
    if (!state_) return nullptr;
    auto& state = *state_;
    std::scoped_lock lock(state.mutex);
    const bool slotted = bytes < own_block;
    const auto slots = slotted ? small_slots(bytes) : 0;
    if (slotted && slots < 16) {
        for (auto& [page, info] : state.live) {
            if (!info.slotted || info.gpu != gpu) continue;
            const auto slot = first_free_slots(info.used, slots);
            if (!slot) continue;
            info.used |= slot_mask(*slot, slots);
            return state.address(page) + *slot * slot_size;
        }
    }

    const auto order = slotted ? 0 : block_order(bytes);
    if (order > maximum_order) return nullptr;
    const auto committed = slotted ? 1 : pages_for(bytes);
    const auto length = committed * page_size;
    if (state.active_bytes > budget || length > budget - state.active_bytes) return nullptr;
    state.settle();

    // Reserve the map node before taking a block or committing system pages.
    std::map<std::uint32_t, State::Page> pending;
    pending.emplace(0, State::Page{order, committed, gpu, slotted, slot_mask(0, slots)});
    auto record = pending.extract(pending.begin());
    const auto page = state.free.take(order);
    if (!page) return nullptr;
    auto* address = state.address(*page);
    if (!VirtualAlloc(address, length, MEM_COMMIT, PAGE_READWRITE)) {
        const auto error = GetLastError();
        state.free.give(*page, order);
        std::fprintf(stderr, "streamed memory: the host refused to commit pages of the arena (error %lu)\n", error);
        return nullptr;
    }

    record.key() = *page;
    state.live.insert(std::move(record));
    state.active_bytes += length;
    return address;
}

bool Arena::give(void* address, std::uint64_t bytes, bool gpu) {
    if (!state_ || !address) return false;
    auto& state = *state_;
    std::scoped_lock lock(state.mutex);
    const auto base = reinterpret_cast<std::uintptr_t>(state.base);
    const auto at = reinterpret_cast<std::uintptr_t>(address);
    if (at < base || (at - base) / page_size >= state.count || at % slot_size != 0) return false;

    const auto page = static_cast<std::uint32_t>((at - base) / page_size);
    const auto offset = (at - base) % page_size;
    const auto found = state.live.find(page);
    if (found == state.live.end() || found->second.gpu != gpu) return false;
    const auto info = found->second;
    if (bytes < own_block) {
        const auto slots = small_slots(bytes);
        const auto first = static_cast<unsigned>(offset / slot_size);
        if (first + slots > 16 || (!info.slotted && info.order != 0)) return false;
        const auto used = info.slotted ? info.used : std::uint16_t{0xffff};
        const auto mask = slot_mask(first, slots);
        if ((used & mask) != mask) return false;
        const auto remaining = static_cast<std::uint16_t>(used & ~mask);
        if (remaining != 0) {
            found->second.slotted = true;
            found->second.used = remaining;
            return true;
        }
    } else if (offset != 0 || info.slotted || block_order(bytes) != info.order ||
               pages_for(bytes) != info.committed) {
        return false;
    }

    if (state.busy(page, info.order)) {
        state.resting.insert(state.live.extract(found));
    } else {
        state.reclaim(page, info);
        state.live.erase(found);
    }
    state.active_bytes -= page_size * info.committed;
    return true;
}

std::uint64_t Arena::used() const {
    if (!state_) return 0;
    std::scoped_lock lock(state_->mutex);
    return state_->active_bytes;
}

} // namespace larp::gpu::pager
