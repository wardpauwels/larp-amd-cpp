#include "larp/hle/rainrange.hpp"

#include <array>
#include <atomic>
#include <cstring>

#include "larp/game/hooks.hpp"
#include "larp/hle/deps.hpp"

#ifdef LARP_DIAGNOSTICS
#include "larp/core/logging.hpp"
#endif

namespace larp::hle::rainrange {

namespace {
std::atomic<const game::hooks::RainHeightRange*> table{nullptr};
std::array<std::atomic<std::uint32_t>, 2> range{};
static_assert(sizeof(range) == 2 * sizeof(std::uint32_t));

#ifdef LARP_DIAGNOSTICS
std::atomic<std::uintptr_t> last_phase{0};
std::atomic<std::uint64_t> reads{0};
std::atomic<std::uint64_t> moved{0};

void report() {
    const auto count = reads.exchange(0, std::memory_order_relaxed);
    const auto changes = moved.exchange(0, std::memory_order_relaxed);
    if (count != 0) {
        core::logging::debug("larp_hle::rainrange",
                             "rain height range since the last report: read {} times by the height map's build from "
                             "the copy taken at the phase's prepare, {} of them after the phase's own range had moved on",
                             count, changes);
    }
}
#endif
}

void hooked(const game::hooks::RainHeightRange& value) {
    const game::hooks::RainHeightRange* expected = nullptr;
    if (table.compare_exchange_strong(expected, &value, std::memory_order_release, std::memory_order_relaxed)) {
#ifdef LARP_DIAGNOSTICS
        gpu::on_report(report);
#endif
    }
}

void prepared(std::uintptr_t phase) {
    const auto* hooks = table.load(std::memory_order_acquire);
    if (!hooks) {
        return;
    }
    std::array<std::uint32_t, 2> pair;
    std::memcpy(pair.data(), reinterpret_cast<const void*>(phase + hooks->range_at), sizeof(pair));
    range[0].store(pair[0], std::memory_order_relaxed);
    range[1].store(pair[1], std::memory_order_relaxed);
#ifdef LARP_DIAGNOSTICS
    last_phase.store(phase, std::memory_order_relaxed);
#endif
}

std::uintptr_t read() {
    const auto* hooks = table.load(std::memory_order_acquire);
    const auto offset = hooks ? hooks->range_at : 0;
#ifdef LARP_DIAGNOSTICS
    reads.fetch_add(1, std::memory_order_relaxed);
    if (const auto phase = last_phase.load(std::memory_order_relaxed)) {
        const auto* live = reinterpret_cast<const volatile std::uint32_t*>(phase + offset);
        if (live[0] != range[0].load(std::memory_order_relaxed) ||
            live[1] != range[1].load(std::memory_order_relaxed)) {
            moved.fetch_add(1, std::memory_order_relaxed);
        }
    }
#endif
    return reinterpret_cast<std::uintptr_t>(range.data()) - offset;
}

} // namespace larp::hle::rainrange
