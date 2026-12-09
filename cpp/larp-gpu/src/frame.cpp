#include <larp/gpu/frame.hpp>
#include <larp/gpu/slotfree.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <mutex>
#include <string_view>
#include <thread>

namespace larp::gpu::frame {
namespace {

using Clock = std::chrono::steady_clock;
using Duration = Clock::duration;
using namespace std::chrono_literals;

constexpr auto default_interval = 16667us;
constexpr UINT origin_event = 0;
constexpr UINT token_on_timeout = 2;

struct Schedule {
    Clock::time_point start;
    Duration interval;
    UINT64 first;
};

std::mutex clock_mutex;
std::optional<Schedule> clock_schedule;
std::array<std::atomic<UINT64>, 3> last_tick{};
std::atomic<UINT64> frame{0};
std::mutex begin_mutex;
std::optional<Clock::time_point> last_begin;

std::atomic<UINT64>& last(UINT kind) {
    return last_tick[(std::min)(static_cast<std::size_t>(kind), last_tick.size() - 1)];
}

bool even_pacing() {
    static const bool enabled = [] {
        wchar_t value[32]{};
        const auto count = GetEnvironmentVariableW(L"LARP_EVEN_PACING", value, ARRAYSIZE(value));
        if (count == 0 || count >= ARRAYSIZE(value)) return false;
        const std::wstring_view text(value, count);
        const auto first = text.find_first_not_of(L" \t\r\n\v\f");
        return first != std::wstring_view::npos && first == text.find_last_not_of(L" \t\r\n\v\f") && text[first] == L'1';
    }();
    return enabled;
}

struct Tick {
    UINT64 number;
    Duration wait;
    Duration interval;
};

Tick next_tick(UINT kind) {
    std::scoped_lock lock(clock_mutex);
    const auto now = Clock::now();
    if (!clock_schedule) clock_schedule = Schedule{now, default_interval, 0};

    const auto& clock = *clock_schedule;
    const auto elapsed = now - clock.start;
    const auto elapsed_tick = static_cast<UINT64>(elapsed / clock.interval);
    const auto tick = (std::max)(clock.first + elapsed_tick + 1, last(kind).load(std::memory_order_relaxed) + 1);
    const auto at = clock.interval * static_cast<Duration::rep>(tick - clock.first);
    return {tick, (std::max)(Duration::zero(), at - elapsed), clock.interval};
}

void advance(std::atomic<UINT64>& last_event, UINT64 tick) {
    auto previous = last_event.load(std::memory_order_relaxed);
    while (previous < tick && !last_event.compare_exchange_weak(previous, tick, std::memory_order_relaxed)) {}
}

} // namespace

UINT64 current() { return frame.load(std::memory_order_relaxed); }

HRESULT WINAPI set_interval(const object::Object*, const object::Object*, UINT length, UINT, UINT) {
    UINT64 first = 0;
    for (const auto& tick : last_tick) first = (std::max)(first, tick.load(std::memory_order_relaxed));
    std::scoped_lock lock(clock_mutex);
    const auto interval = length == 0 ? default_interval : std::chrono::microseconds(length);
    clock_schedule = Schedule{Clock::now(), interval, first};
    return S_OK;
}

HRESULT WINAPI schedule(const object::Object*, UINT, UINT, const void*, UINT) { return S_OK; }

HRESULT WINAPI wait(const object::Object*, UINT kind, UINT timeout_ms, const void*, UINT flags, UINT64* token) {
    const bool origin = kind == origin_event;
    auto tick = next_tick(kind);
    const auto limit = std::chrono::milliseconds(timeout_ms);
    const bool even = origin && even_pacing() && limit >= tick.interval;
    if (even) {
        std::scoped_lock lock(begin_mutex);
        tick.wait = last_begin
            ? (std::max)(Duration::zero(), *last_begin + tick.interval - Clock::now()) : Duration::zero();
    } else if (limit >= tick.wait && tick.number > last(kind).load(std::memory_order_relaxed) + 1) {
        --tick.number;
        tick.wait = Duration::zero();
    }

    HRESULT hr = S_FALSE;
    if (tick.wait > limit) {
        if (limit != 0ms) std::this_thread::sleep_for(limit);
    } else {
        if (tick.wait != Duration::zero()) std::this_thread::sleep_for(tick.wait);
        advance(last(kind), tick.number);
        if (even) {
            const auto now = Clock::now();
            std::scoped_lock lock(begin_mutex);
            const auto target = last_begin ? *last_begin + tick.interval : now;
            last_begin = now - target < 2ms ? target : now;
        }
        hr = S_OK;
    }

    if (origin && (hr == S_OK || (flags & token_on_timeout))) {
        const auto next_frame = frame.fetch_add(1, std::memory_order_relaxed) + 1;
        if (token) *token = next_frame;
        slotfree::send();
    }
    return hr;
}

HRESULT WINAPI statistics(const object::Object*, UINT64, UINT, UINT* count, void*) {
    if (count) *count = 0;
    return S_OK;
}

} // namespace larp::gpu::frame
