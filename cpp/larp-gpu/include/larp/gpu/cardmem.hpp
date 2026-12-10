#pragma once

#include <larp/gpu/host.hpp>

#include <atomic>
#include <optional>

namespace larp::gpu {

struct VideoMemory {
    UINT64 local_budget;
    UINT64 local_used;
    UINT64 shared_budget;
    UINT64 shared_used;
};

[[nodiscard]] std::optional<VideoMemory> query_video_memory(const Host& host);

struct CardMemoryFigures {
    UINT64 budget;
    UINT64 system;
    UINT64 used;

    [[nodiscard]] UINT64 target() const;
    [[nodiscard]] UINT64 reserve() const;
    [[nodiscard]] bool may_grow(UINT64 heap_bytes_at_sample, UINT64 current_heap_bytes, UINT64 requested) const;
};

// A zero limit leaves the effective budget at the system's value.
[[nodiscard]] CardMemoryFigures card_memory_figures(VideoMemory memory, UINT64 requested_budget);

class CardMemoryPlacement {
public:
    // Start a new sampling period before accepting reservations for it.
    void reset();
    [[nodiscard]] bool reserve(std::optional<CardMemoryFigures> figures, UINT64 bytes);

private:
    std::atomic<UINT64> placed_{0};
};

} // namespace larp::gpu
