#pragma once

#include <filesystem>

#include "larp/hle/hle.hpp"

namespace larp::hle::d3d12x {

void use_shader_cache(std::filesystem::path dir);
void feed_watchdog_at(std::uintptr_t address);
HleModule module();

} // namespace larp::hle::d3d12x
