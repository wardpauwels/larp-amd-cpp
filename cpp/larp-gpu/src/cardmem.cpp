#include <larp/gpu/cardmem.hpp>

#include <algorithm>

namespace larp::gpu {
namespace {

constexpr UINT64 minimum_margin = UINT64{256} << 20;
constexpr UINT64 minimum_reserve = UINT64{256} << 20;
constexpr UINT64 maximum_reserve = UINT64{1} << 30;

UINT64 saturating_sub(UINT64 value, UINT64 subtract) {
    return value > subtract ? value - subtract : 0;
}

} // namespace

std::optional<VideoMemory> query_video_memory(const Host& host) {
    if (!host.adapter) return std::nullopt;

    DXGI_QUERY_VIDEO_MEMORY_INFO local{};
    DXGI_QUERY_VIDEO_MEMORY_INFO shared{};
    if (FAILED(host.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) ||
        FAILED(host.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared))) {
        return std::nullopt;
    }
    return VideoMemory{local.Budget, local.CurrentUsage, shared.Budget, shared.CurrentUsage};
}

CardMemoryFigures card_memory_figures(VideoMemory memory, UINT64 requested_budget) {
    const auto budget = requested_budget == 0 ? memory.local_budget : (std::min)(requested_budget, memory.local_budget);
    return {budget, memory.local_budget, memory.local_used};
}

UINT64 CardMemoryFigures::target() const {
    return saturating_sub(budget, (std::max)(budget / 16, minimum_margin));
}

UINT64 CardMemoryFigures::reserve() const {
    return std::clamp(budget / 16, minimum_reserve, maximum_reserve);
}

bool CardMemoryFigures::may_grow(UINT64 heap_bytes_at_sample, UINT64 current_heap_bytes, UINT64 requested) const {
    const auto limit = target();
    const auto grown = saturating_sub(current_heap_bytes, heap_bytes_at_sample);
    return used <= limit && grown <= limit - used && requested <= limit - used - grown;
}

void CardMemoryPlacement::reset() {
    placed_.store(0, std::memory_order_relaxed);
}

bool CardMemoryPlacement::reserve(std::optional<CardMemoryFigures> figures, UINT64 bytes) {
    if (!figures) return true;
    const UINT64 limit = figures->budget / 10 * 8;
    if (figures->used > limit) return false;

    const UINT64 available = limit - figures->used;
    auto current = placed_.load(std::memory_order_relaxed);
    while (current <= available && bytes <= available - current) {
        if (placed_.compare_exchange_weak(current, current + bytes, std::memory_order_relaxed)) return true;
    }
    return false;
}

} // namespace larp::gpu
