// BCPack: lossless packing of BC1-BC7 block streams, as the console's
// DirectStorage hardware unpacks them. Decode only; BC2 is left out (no title
// data uses it).
//
// C++ port of crates/larp-formats/src/bcpack.rs.
//
// A packed stream has no header. It is 12 or 16 interleaved rANS *lanes*; each
// lane is a run of fragments (header byte, length, payload) coded with one of
// 128 static models, and a fixed schedule decides which lane takes the next
// input byte. The lanes' symbols form one record per block: two back
// references (to one of the last 256 blocks, or to a per-format dictionary
// that stands in for blocks -1 to -255) and the residuals of the endpoints and
// indices against them. The models, the index rank tables, the BC7 control
// codes and the dictionaries are constants of the format, kept in
// crates/larp-formats/src/bcpack-tables.bin (Tables::builtin()).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace larp::formats::bcpack {

struct Error {
    const char* message;
    // "BCPack: ..." (Rust's Display).
    std::string to_string() const { return std::string("BCPack: ") + message; }
    bool operator==(const Error& o) const;
};

template <class T>
using Result = std::expected<T, Error>;

inline constexpr size_t MODELS = 128;
inline constexpr size_t BUCKETS = 9;
inline constexpr size_t DICTIONARY = 255;

// Bytes of the table file (see Tables::parse).
inline constexpr size_t TABLES_SIZE = MODELS * BUCKETS * 2 + 256 + 64 + 256 + 64 + 64 + 512 * 2 +
                                      DICTIONARY * (6 + 16 + 8 + 32 + 2 + 16 + 4 + 32 + 25 + 33 + 50 + 66);

// What decides this decoder's output: its source and its tables. The storage
// module's store of decoded results is valid only for the decoder that filled
// it, and is emptied when either changes. (Here: this port's source, and the
// tables.)
std::array<std::span<const uint8_t>, 2> identity();

// Endpoints and indices of BC1, BC3, BC4 and BC5: small unsigned values,
// summed per element modulo the element's width.
struct Plain {
    std::array<uint8_t, 8> ep{};
    std::array<uint8_t, 32> ix{};
};

struct Bc6Ep {
    // Endpoint 0 R G B, then endpoints 1-3, left-aligned and biased.
    std::array<std::array<uint16_t, 3>, 4> e{};
};

struct Bc6Ix {
    uint8_t mode = 0;
    std::array<int16_t, 16> ix{};
};

struct Bc7Ep {
    uint16_t ctrl = 0;
    // Per subset: R0 R1 G0 G1 B0 B1 A0 A1, left-aligned.
    std::array<std::array<uint16_t, 8>, 3> rows{};
};

struct Bc7Ix {
    std::array<uint8_t, 2> bits{};
    std::array<std::array<int16_t, 16>, 2> ix{};
};

// The format's constant tables.
struct Tables {
    std::array<std::array<uint32_t, BUCKETS>, MODELS> freq{};
    // Each bucket's first slot; 65536 past the model's last, and one more
    // 65536 at the end so a bucket always has a next start.
    std::array<std::array<uint32_t, BUCKETS + 1>, MODELS> start{};
    // Per model, the bucket of the first slot of each 256-slot window: the
    // search for a slot's bucket starts there and seldom moves on.
    std::array<std::array<uint8_t, 256>, MODELS> bucket{};
    // ceil(2^32 / freq): exact division for the offsets inside a bucket.
    std::array<std::array<uint64_t, BUCKETS>, MODELS> recip{};
    std::array<uint8_t, 256> rank1{};
    std::array<uint8_t, 64> rank3a{};
    std::array<uint8_t, 256> rank3c{};
    std::array<uint8_t, 64> rank4{};
    std::array<uint8_t, 64> rank5{};
    std::array<uint16_t, 512> ctrl7{};
    std::vector<Plain> bc1, bc3, bc4, bc5;
    std::vector<std::pair<Bc6Ep, Bc6Ix>> bc6;
    std::vector<std::pair<Bc7Ep, Bc7Ix>> bc7;

    // The tables larp ships with. (Large: keep it on the heap.)
    static Result<std::unique_ptr<Tables>> builtin();

    // Reads the table file: 128 x 9 u16 model frequencies (per bucket, the
    // frequency of each of its symbols), the rank tables (BC1 256 B, BC3 alpha
    // 64 B and colour 256 B, BC4 64 B, BC5 64 B), 512 u16 BC7 control words,
    // then 255 dictionary entries per format in format order: BC1 6 + 16 B,
    // BC3 8 + 32 B, BC4 2 + 16 B, BC5 4 + 32 B, BC6H (u8 mode, 12 u16, u8
    // mode, 16 i16), BC7 (u16 control, 24 u16, 2 u8, 32 i16). Little-endian,
    // no padding. Every model must tile 65536.
    static Result<std::unique_ptr<Tables>> parse(std::span<const uint8_t> bytes);

    // parse(), with the BC7 dictionary's indices read as before the fix when
    // `old_bc7` is set (see old_bc7_reading()).
    static Result<std::unique_ptr<Tables>> parse_with(std::span<const uint8_t> bytes, bool old_bc7);
};

// The table file's bytes, as built in.
std::span<const uint8_t> builtin_bytes();

// `LARP_BCPACK_OLD_BC7=1`: read the BC7 dictionary's indices as before the fix
// (skip the word after the widths, 31 indices), for an A/B. Off by default:
// that reading differs from the console's decoder.
bool old_bc7_reading();

// Unpacks `src` (BC number `bc`, 1 and 3-7) into `dst`, whose length gives the
// block count. The stream carries no size: bytes after the last one the lanes
// need are ignored, a stream that runs out is an error.
Result<void> decode(uint8_t bc, std::span<const uint8_t> src, std::span<uint8_t> dst, const Tables& tables);

}  // namespace larp::formats::bcpack
