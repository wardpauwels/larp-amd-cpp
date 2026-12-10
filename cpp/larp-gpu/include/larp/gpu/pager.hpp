#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>

namespace larp::gpu::pager {

inline constexpr std::size_t page_size = 64 << 10;
inline constexpr std::size_t slot_size = 4 << 10;
inline constexpr unsigned maximum_order = 20;
inline constexpr unsigned block_threshold = 61442;

[[nodiscard]] unsigned block_order(std::uint64_t bytes);
[[nodiscard]] unsigned small_slots(std::uint64_t bytes);
[[nodiscard]] std::optional<unsigned> first_free_slots(std::uint16_t used, unsigned slots);
[[nodiscard]] std::uint64_t auto_stream_budget(std::uint64_t asked, std::uint64_t process_budget,
                                               std::uint64_t physical);

// The caller serializes access and returns each block with its original order.
class PageBlocks {
public:
    explicit PageBlocks(std::uint32_t pages);

    [[nodiscard]] std::optional<std::uint32_t> take(unsigned order);
    void give(std::uint32_t page, unsigned order);

private:
    std::array<std::set<std::uint32_t>, maximum_order + 1> free_;
    std::set<std::uint32_t> loaned_;
};

// Allocates from an existing, privately reserved Windows address range. The
// caller owns the reservation and keeps it alive until the arena is idle.
// The probe reports whether a storage read can still write the entire block.
class Arena {
public:
    using InFlight = bool (*)(const void*, std::size_t);

    Arena(void* base, std::size_t length, InFlight probe = nullptr);
    ~Arena();
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    [[nodiscard]] std::byte* take(std::uint64_t bytes, bool gpu, std::uint64_t budget);
    [[nodiscard]] bool give(void* address, std::uint64_t bytes, bool gpu);
    [[nodiscard]] std::uint64_t used() const;
    [[nodiscard]] bool valid() const { return state_ != nullptr; }

private:
    struct State;
    std::unique_ptr<State> state_;
};

struct ResourceMap {
    std::uint8_t virtual_count;
    std::uint8_t physical_count;
    std::uint16_t kept_slots;
    std::uint32_t reserved;
    std::uint64_t base;
};

struct ResourceChunk {
    std::uint64_t source;
    std::uint64_t destination;
    std::uint64_t bytes;
};

static_assert(sizeof(ResourceMap) == 16 && offsetof(ResourceMap, base) == 8);
static_assert(sizeof(ResourceChunk) == 24 && offsetof(ResourceChunk, destination) == 8);

struct TitleCounters {
    void* lock;
    void (*enter)(void*);
    void (*leave)(void*);
    volatile std::uint64_t* used;
    volatile std::uint64_t* budget;
    volatile std::uint64_t* peak;
    volatile std::uint8_t* starved;
    std::span<volatile std::uint64_t, 10> categories;
};

struct TitlePagerOptions {
    std::uint64_t asked_budget = 0;
    std::uint64_t process_budget = 0;
    std::uint64_t physical = 0;
    Arena::InFlight in_flight = nullptr;
    bool (*paused)() = nullptr;
    // Called with the title lock held for a range whose hand-out ended.
    void (*released)(void*, std::size_t, bool gpu) = nullptr;
};

class TitlePager {
public:
    // The title retains ownership of its reservation and counters.
    [[nodiscard]] static std::unique_ptr<TitlePager> open(
        void* base, std::size_t length, const TitleCounters& title, const TitlePagerOptions& options = {});

    [[nodiscard]] bool allocate(ResourceMap& map, std::span<ResourceChunk> chunks);
    void release(const ResourceMap& map, std::span<const ResourceChunk> chunks);

private:
    TitlePager(void* base, std::size_t length, const TitleCounters& title, const TitlePagerOptions& options);
    std::uint64_t limit();
    void give(std::uint64_t address, std::uint64_t bytes, bool gpu);
    void trim(const ResourceChunk& chunk, unsigned kept);

    TitleCounters title_;
    TitlePagerOptions options_;
    Arena arena_;
    std::uint64_t original_budget_ = 0;
    std::chrono::steady_clock::time_point next_pause_probe_{};
    bool paused_ = false;
};

} // namespace larp::gpu::pager
