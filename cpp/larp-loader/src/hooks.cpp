// Per-build addresses in known title builds.
//
// Only per-build offsets live here (nothing of the title itself). Every
// lookup checks the build's hash first.
#include <cstring>

#include "internal.hpp"

namespace larp::loader {
namespace {

// First 16 hex digits of the BLAKE3 of the Series X 1.0.2.1 executable.
constexpr std::string_view BUILD_1_0_2_1 = "b99f876b74d4a77f";

// The watchdog's heartbeat (title+0x71b6338): a time three of the title's
// functions store there as it advances. The watchdog thread looks at it once a
// second and ends the process when it has not changed for 30 looks in a row,
// or when a section the title marked as GPU work has been open for 300 s (the
// loop's first form only). The handler it calls decodes "GPU Loc Sig" and
// writes 0x4d8bd421 to address 0: the kill the crash reports show. Only the
// watchdog reads the heartbeat, and only to see whether it changed, so a value
// written to it from outside counts as the title advancing.
constexpr std::size_t HEARTBEAT = 0x71b6338;

// The watchdog's quit flag (bit 0 of the byte at title+0x71b6340): set, its
// thread leaves before it counts (found in VIctory-NVIDIA #1428).
constexpr std::size_t WATCHDOG_QUIT = 0x71b6340;

// Where the watchdog kills the process (title+0x23cf683):
// `mov dword ptr [0], 0x4d8bd421`.
constexpr std::size_t WATCHDOG_TRAP = 0x23cf683;
constexpr std::uint8_t WATCHDOG_TRAP_BYTES[11] = {0xc7, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0x21, 0xd4, 0x8b, 0x4d};

bool is_build(const Hash& hash) { return hash_hex(hash).starts_with(BUILD_1_0_2_1); }

}  // namespace

std::optional<std::size_t> watchdog_heartbeat(std::size_t base, const Hash& hash) {
    if (!is_build(hash)) {
        return std::nullopt;
    }
    return base + HEARTBEAT;
}

std::optional<std::size_t> watchdog_quit_flag(std::size_t base, const Hash& hash) {
    if (!is_build(hash)) {
        return std::nullopt;
    }
    // Inside the mapped image of the build the offsets were read from; code is readable.
    if (std::memcmp(reinterpret_cast<const void*>(base + WATCHDOG_TRAP), WATCHDOG_TRAP_BYTES,
                    sizeof WATCHDOG_TRAP_BYTES) != 0) {
        return std::nullopt;
    }
    return base + WATCHDOG_QUIT;
}

}  // namespace larp::loader
