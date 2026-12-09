#include "larp/shader/dxbc.hpp"

#include <algorithm>
#include <cstring>

namespace larp::shader {

namespace {

constexpr std::size_t HEADER_SIZE = 0x20;
constexpr std::size_t MAX_PARTS = 256;

// `data.get(at..at + n)`: nothing if it does not fit.
std::optional<Bytes> slice(Bytes data, std::size_t at, std::size_t n) {
    if (at > data.size() || n > data.size() - at) {
        return std::nullopt;
    }
    return data.subspan(at, n);
}

} // namespace

std::string FourCC::to_string() const {
    std::string s;
    for (std::uint8_t b : bytes) {
        s += (b >= 0x21 && b <= 0x7E) ? static_cast<char>(b) : '.';
    }
    return s;
}

Result<std::uint16_t> u16_at(Bytes data, std::size_t at) {
    auto b = slice(data, at, 2);
    if (!b) {
        return std::unexpected(ShaderError::malformed("truncated"));
    }
    return static_cast<std::uint16_t>((*b)[0] | (*b)[1] << 8);
}

Result<std::uint32_t> u32_at(Bytes data, std::size_t at) {
    auto b = slice(data, at, 4);
    if (!b) {
        return std::unexpected(ShaderError::malformed("truncated"));
    }
    std::uint32_t v;
    std::memcpy(&v, b->data(), 4);
    return v;
}

Result<std::uint64_t> u64_at(Bytes data, std::size_t at) {
    auto b = slice(data, at, 8);
    if (!b) {
        return std::unexpected(ShaderError::malformed("truncated"));
    }
    std::uint64_t v;
    std::memcpy(&v, b->data(), 8);
    return v;
}

Result<Container> Container::parse(Bytes data) {
    if (data.size() < HEADER_SIZE || std::memcmp(data.data(), "DXBC", 4) != 0) {
        return std::unexpected(ShaderError::not_dxbc());
    }
    Container c;
    std::copy_n(data.data() + 4, 16, c.digest.begin());
    auto major = u16_at(data, 0x14);
    if (!major) {
        return std::unexpected(major.error());
    }
    auto minor = u16_at(data, 0x16);
    if (!minor) {
        return std::unexpected(minor.error());
    }
    c.version = {*major, *minor};
    auto total = u32_at(data, 0x18);
    if (!total) {
        return std::unexpected(total.error());
    }
    if (*total > data.size() || *total < HEADER_SIZE) {
        return std::unexpected(ShaderError::malformed("container size disagrees with data"));
    }
    data = data.first(*total);
    auto count = u32_at(data, 0x1C);
    if (!count) {
        return std::unexpected(count.error());
    }
    if (*count > MAX_PARTS) {
        return std::unexpected(ShaderError::malformed("implausible part count"));
    }
    c.parts.reserve(*count);
    for (std::size_t i = 0; i < *count; ++i) {
        auto offset = u32_at(data, HEADER_SIZE + 4 * i);
        if (!offset) {
            return std::unexpected(offset.error());
        }
        auto tag = slice(data, *offset, 4);
        if (!tag) {
            return std::unexpected(ShaderError::malformed("part header out of bounds"));
        }
        FourCC fourcc;
        std::copy_n(tag->data(), 4, fourcc.bytes.begin());
        auto size = u32_at(data, std::size_t{*offset} + 4);
        if (!size) {
            return std::unexpected(size.error());
        }
        auto body = slice(data, std::size_t{*offset} + 8, *size);
        if (!body) {
            return std::unexpected(ShaderError::malformed("part data out of bounds"));
        }
        c.parts.push_back({fourcc, *offset, *body});
    }
    c.size = *total;
    c.raw = data;
    return c;
}

const Part* Container::part(FourCC fourcc) const {
    for (const Part& p : parts) {
        if (p.fourcc == fourcc) {
            return &p;
        }
    }
    return nullptr;
}

} // namespace larp::shader
