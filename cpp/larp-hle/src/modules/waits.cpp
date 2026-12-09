#include "larp/hle/modules/waits.hpp"

#include <intrin.h>

#include "larp/hle/deps.hpp"
#include "larp/hle/runtime.hpp"

namespace larp::hle::waits {

namespace {

void host_sleep(std::uint32_t ms) { ::Sleep(ms); }

// `Sleep(ms)`: the return address is the place.
#pragma optimize("", off)
void __stdcall Sleep(std::uint32_t ms) {
    auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    // An offset past the image's end is a caller above the title, and reads as
    // one.
    std::uintptr_t place = 0;
    if (auto base = runtime::main_image(); base && caller >= *base) {
        place = caller - *base;
    }
    gpu::framewaits::title_sleep(place, ms, host_sleep);
}
#pragma optimize("", on)

} // namespace

HleModule module() {
    HleModule m;
    m.name = "waits";
    m.dlls = {"kernel32.dll", "kernelbase.dll", "api-ms-win-core-synch-*"};
    m.exports = {LARP_HLE_EXPORT(Sleep)};
    return m;
}

} // namespace larp::hle::waits
