#include "larp/hle/firstperson.hpp"

#include <atomic>
#include <cstring>

namespace larp::hle::firstperson {

namespace {
constexpr std::uint32_t FIRST_PERSON = 2;
std::atomic<bool> enabled{false};
std::atomic<bool> held{false};
std::atomic<std::uint32_t> saved{0};
}

void set(bool value) { enabled.store(value, std::memory_order_release); }

bool on() { return enabled.load(std::memory_order_acquire); }

void selecting(std::uint32_t* mode) {
    std::uint32_t current;
    std::memcpy(&current, mode, sizeof(current));
    if (on()) {
        if (current != FIRST_PERSON) {
            if (!held.exchange(true, std::memory_order_relaxed)) {
                saved.store(current, std::memory_order_relaxed);
            }
            std::memcpy(mode, &FIRST_PERSON, sizeof(FIRST_PERSON));
        }
    } else if (held.exchange(false, std::memory_order_relaxed)) {
        const auto previous = saved.load(std::memory_order_relaxed);
        std::memcpy(mode, &previous, sizeof(previous));
    }
}

} // namespace larp::hle::firstperson
