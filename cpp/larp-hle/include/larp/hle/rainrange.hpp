#pragma once

#include <cstdint>

namespace larp::game::hooks {
struct RainHeightRange;
}

namespace larp::hle::rainrange {

// The hook table outlives the title.
void hooked(const game::hooks::RainHeightRange& table);
void prepared(std::uintptr_t phase);
std::uintptr_t read();

} // namespace larp::hle::rainrange
