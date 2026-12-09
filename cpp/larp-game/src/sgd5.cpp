// C++ port of crates/larp-game/src/sgd5.rs.
#include "larp/game/sgd5.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

#include <zlib.h>

namespace larp::game::sgd5 {

namespace {

constexpr std::array<uint8_t, 4> MARKER = {0xE7, 0xDC, 0x0D, 0x00};
// Containers are at most a few MiB; refuse to allocate for absurd sizes.
constexpr size_t MAX_UNPACKED = size_t(64) << 20;

// Where `needle` starts in `hay`, from `from` on.
std::optional<size_t> find(std::span<const uint8_t> hay, std::span<const uint8_t> needle, size_t from) {
    if (from > hay.size()) {
        return std::nullopt;
    }
    const auto it = std::search(hay.begin() + ptrdiff_t(from), hay.end(), needle.begin(), needle.end());
    if (it == hay.end()) {
        return std::nullopt;
    }
    return size_t(it - hay.begin());
}

std::optional<size_t> u32_at(std::span<const uint8_t> file, size_t o) {
    if (o > file.size() || file.size() - o < 4) {
        return std::nullopt;
    }
    uint32_t v;
    std::memcpy(&v, file.data() + o, 4);
    return v;
}

bool ascii_graphic(uint8_t b) {
    return b >= 0x21 && b <= 0x7E;
}

// The printable name that ends at `nul` and follows its length byte.
std::optional<std::string_view> name_before(std::span<const uint8_t> file, size_t nul) {
    size_t run = 0;
    for (size_t p = nul; p-- > 0;) {
        if (!ascii_graphic(file[p])) {
            run = p + 1;
            break;
        }
    }
    // From 32 characters on, the length byte is printable too.
    for (size_t l = run == 0 ? 0 : run - 1; l < nul; ++l) {
        if (size_t(file[l]) == nul - l) {
            // Everything from `run` on is printable ASCII, so this is UTF-8.
            return std::string_view(reinterpret_cast<const char*>(file.data()) + l + 1, nul - l - 1);
        }
    }
    return std::nullopt;
}

std::optional<Record> record(std::span<const uint8_t> file, size_t at) {
    if (at < 4) {
        return std::nullopt;
    }
    const auto n = u32_at(file, at - 4);
    if (!n) {
        return std::nullopt;
    }
    const auto unpacked_size = u32_at(file, at + 8);
    if (!unpacked_size) {
        return std::nullopt;
    }
    const auto again = u32_at(file, at + 4);
    if (!again || *again != *n || *n < 12 || *unpacked_size > MAX_UNPACKED) {
        return std::nullopt;
    }
    if (at < 6) {
        return std::nullopt;
    }
    const size_t nul = at - 6;
    Record r;
    r.offset = at;
    if (file[nul] == 0) {
        r.name = name_before(file, nul);
    }
    r.kind = file[at - 5];
    if (at + 12 > file.size() || at + *n > file.size()) {
        return std::nullopt;
    }
    r.packed = file.subspan(at + 12, *n - 12);
    r.unpacked_size = *unpacked_size;
    return r;
}

// Closes the stream however the function ends.
struct Inflater {
    z_stream s{};
    bool ok = false;
    Inflater() { ok = inflateInit2(&s, -15) == Z_OK; }
    ~Inflater() {
        if (ok) {
            inflateEnd(&s);
        }
    }
};

}  // namespace

std::optional<std::vector<uint8_t>> Record::unpack() const {
    Inflater state;
    if (!state.ok) {
        return std::nullopt;
    }
    std::vector<uint8_t> out;
    size_t in_pos = 0;
    size_t out_pos = 0;
    // One call of `inflate`: the input from `in_pos`, room for `room` bytes at
    // `dest`; the zlib status, or nullopt for an error.
    const auto step = [&](uint8_t* dest, size_t room) -> std::optional<int> {
        z_stream& s = state.s;
        s.next_in = const_cast<Bytef*>(packed.data()) + in_pos;
        s.avail_in = uInt(std::min<size_t>(packed.size() - in_pos, std::numeric_limits<uInt>::max()));
        s.next_out = dest;
        s.avail_out = uInt(std::min<size_t>(room, std::numeric_limits<uInt>::max()));
        const int status = inflate(&s, Z_NO_FLUSH);
        if (status == Z_OK || status == Z_STREAM_END || status == Z_BUF_ERROR) {
            return status;
        }
        return std::nullopt;
    };
    for (;;) {
        if (out_pos == unpacked_size) {
            uint8_t extra[1] = {0};
            const auto status = step(extra, sizeof extra);
            if (!status) {
                return std::nullopt;
            }
            if (*status == Z_STREAM_END && state.s.total_out == unpacked_size) {
                return out;
            }
            return std::nullopt;
        }
        if (out_pos == out.size()) {
            size_t next_len;
            if (out.empty()) {
                const size_t packed4 = packed.size() > std::numeric_limits<size_t>::max() / 4 ? std::numeric_limits<size_t>::max() : packed.size() * 4;
                next_len = std::min(unpacked_size, std::max<size_t>(packed4, 4096));
            } else {
                const size_t twice = out.size() > std::numeric_limits<size_t>::max() / 2 ? std::numeric_limits<size_t>::max() : out.size() * 2;
                next_len = std::min(twice, unpacked_size);
            }
            out.resize(next_len, 0);
        }
        const auto status = step(out.data() + out_pos, out.size() - out_pos);
        if (!status) {
            return std::nullopt;
        }
        const size_t next_in = size_t(state.s.total_in);
        const size_t next_out = size_t(state.s.total_out);
        if (*status == Z_STREAM_END) {
            out.resize(next_out);
            if (next_out == unpacked_size) {
                return out;
            }
            return std::nullopt;
        }
        if (*status == Z_OK && (next_in != in_pos || next_out != out_pos)) {
            in_pos = next_in;
            out_pos = next_out;
        } else {
            return std::nullopt;
        }
    }
}

bool is_sgd5(std::span<const uint8_t> file) {
    return find(file, MAGIC, 0).has_value();
}

std::vector<Record> records(std::span<const uint8_t> file) {
    std::vector<Record> out;
    size_t from = 0;
    while (const auto at = find(file, MARKER, from)) {
        from = *at + MARKER.size();
        if (auto r = record(file, *at)) {
            out.push_back(*r);
        }
    }
    return out;
}

}  // namespace larp::game::sgd5
