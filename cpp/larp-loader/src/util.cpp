#include <format>

#include "internal.hpp"

namespace larp::loader::detail {

std::string hex_debug(std::span<const std::uint8_t> bytes) {
    std::string out = "[";
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i) {
            out += ", ";
        }
        out += std::format("{:02x}", bytes[i]);
    }
    out += "]";
    return out;
}

std::string last_error_text() { return core::rust::os_error(GetLastError()); }

void flush_code(const void* at, std::size_t len) { FlushInstructionCache(GetCurrentProcess(), at, len); }

}  // namespace larp::loader::detail
