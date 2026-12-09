#include "larp/shader/dxil.hpp"

#include <cstring>
#include <format>

namespace larp::shader {

namespace {
constexpr std::uint8_t LLVM_BITCODE_MAGIC[4] = {0x42, 0x43, 0xC0, 0xDE};
constexpr const char* KIND_NAMES[] = {
    "Pixel",        "Vertex",     "Geometry", "Hull",     "Domain", "Compute",       "Library", "RayGeneration",
    "Intersection", "AnyHit",     "ClosestHit", "Miss",   "Callable", "Mesh", "Amplification", "Node",
};
} // namespace

std::string ShaderKind::debug() const {
    return known() ? KIND_NAMES[raw] : std::format("Unknown({})", raw);
}

std::string XboxExtras::debug() const {
    return std::format("XboxExtras {{ xdat: {}, xbop: {} }}", xdat, xbop);
}

Result<DxilProgram> DxilProgram::parse(Bytes part) {
    auto version = u32_at(part, 0);
    if (!version) {
        return std::unexpected(version.error());
    }
    auto dwords = u32_at(part, 4);
    if (!dwords) {
        return std::unexpected(dwords.error());
    }
    // A u32 times 4 cannot overflow a 64-bit usize.
    std::size_t size = std::size_t{*dwords} * 4;
    if (size > part.size() || size < 24) {
        return std::unexpected(ShaderError::malformed("program size disagrees with part size"));
    }
    part = part.first(size);
    if (std::memcmp(part.data() + 8, "DXIL", 4) != 0) {
        return std::unexpected(ShaderError::malformed("missing DXIL magic"));
    }
    std::uint32_t dxil_version = *u32_at(part, 12);
    std::uint32_t offset = *u32_at(part, 16);
    std::size_t len = *u32_at(part, 20);
    std::size_t start = 8 + std::size_t{offset};
    if (start > part.size() || len > part.size() - start) {
        return std::unexpected(ShaderError::malformed("bitcode out of bounds"));
    }
    Bytes bitcode = part.subspan(start, len);
    if (bitcode.size() < 4 || std::memcmp(bitcode.data(), LLVM_BITCODE_MAGIC, 4) != 0) {
        return std::unexpected(ShaderError::malformed("bitcode lacks LLVM magic"));
    }
    if (start < 24) {
        return std::unexpected(ShaderError::malformed("bitcode offset too small"));
    }
    DxilProgram d;
    d.kind = ShaderKind{static_cast<std::uint16_t>(*version >> 16)};
    d.shader_model = {static_cast<std::uint8_t>((*version >> 4) & 0xF), static_cast<std::uint8_t>(*version & 0xF)};
    d.dxil_version = dxil_version;
    d.bitcode = bitcode;
    d.prefix = part.subspan(24, start - 24);
    d.trailer = part.subspan(start + len);
    return d;
}

XboxExtras DxilProgram::xbox_extras() const {
    XboxExtras x;
    x.xdat = prefix.size() >= 4 && std::memcmp(prefix.data(), "XDAT", 4) == 0;
    for (std::size_t i = 0; i + 4 <= trailer.size(); ++i) {
        if (std::memcmp(trailer.data() + i, "xbop", 4) == 0) {
            x.xbop = true;
            break;
        }
    }
    return x;
}

} // namespace larp::shader
