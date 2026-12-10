#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>

namespace larp::gpu::pager {

inline constexpr std::size_t page_size = 64 << 10;
inline constexpr std::size_t slot_size = 4 << 10;
inline constexpr unsigned maximum_order = 20;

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

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace larp::gpu::pager
