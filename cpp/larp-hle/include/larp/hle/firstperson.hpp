#pragma once

#include <cstdint>

namespace larp::hle::firstperson {

void set(bool enabled);
bool on();
// Called on the camera thread with its readable and writable view mode.
void selecting(std::uint32_t* mode);

} // namespace larp::hle::firstperson
