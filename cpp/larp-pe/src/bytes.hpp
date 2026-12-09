// Bounds-checked little-endian reads over a byte span: the parts of the
// `object` crate's `Bytes` and `ReadRef` that larp-pe relies on. A failed read
// empties the cursor, as `Bytes` does.
#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>

namespace larp::pe::detail {

using ByteSpan = std::span<const uint8_t>;

inline uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline uint64_t le64(const uint8_t* p) { return uint64_t(le32(p)) | (uint64_t(le32(p + 4)) << 32); }

// `size` bytes at `offset` of the whole file, if they are all there.
inline std::optional<ByteSpan> read_bytes_at(ByteSpan data, uint64_t offset, uint64_t size) {
    if (offset > data.size() || size > data.size() - offset) {
        return std::nullopt;
    }
    return data.subspan(size_t(offset), size_t(size));
}

struct Bytes {
    ByteSpan s;

    size_t len() const { return s.size(); }

    bool skip(size_t offset) {
        if (offset > s.size()) {
            s = {};
            return false;
        }
        s = s.subspan(offset);
        return true;
    }

    std::optional<ByteSpan> read_bytes(size_t count) {
        if (count > s.size()) {
            s = {};
            return std::nullopt;
        }
        ByteSpan r = s.first(count);
        s = s.subspan(count);
        return r;
    }

    std::optional<uint16_t> read_u16() {
        auto b = read_bytes(2);
        return b ? std::optional(le16(b->data())) : std::nullopt;
    }
    std::optional<uint32_t> read_u32() {
        auto b = read_bytes(4);
        return b ? std::optional(le32(b->data())) : std::nullopt;
    }
    std::optional<uint64_t> read_u64() {
        auto b = read_bytes(8);
        return b ? std::optional(le64(b->data())) : std::nullopt;
    }

    // Up to the next NUL, which is consumed; nothing if there is none.
    std::optional<ByteSpan> read_string() {
        const void* nul = s.empty() ? nullptr : std::memchr(s.data(), 0, s.size());
        if (!nul) {
            s = {};
            return std::nullopt;
        }
        size_t n = size_t(static_cast<const uint8_t*>(nul) - s.data());
        ByteSpan r = s.first(n);
        s = s.subspan(n + 1);
        return r;
    }

    std::optional<ByteSpan> read_string_at(size_t offset) const {
        Bytes b = *this;
        if (!b.skip(offset)) {
            return std::nullopt;
        }
        return b.read_string();
    }
};

// Rust's `String::from_utf8_lossy`: each maximal invalid subpart becomes U+FFFD.
std::string utf8_lossy(ByteSpan bytes);

}  // namespace larp::pe::detail
