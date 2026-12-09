// Prints what larp-formats makes of generated inputs, one line per case, so
// the output can be compared byte for byte with the Rust crate's
// crates/larp-formats/examples/formats-dump.rs, which draws the same cases
// from the same generator. Every random draw happens in the order the Rust
// tool makes it (C++ leaves the order of function arguments open, so each
// draw is a statement of its own).
//
// formats-dump MODE SEED COUNT with MODE texture, bcpack, bcpack-tables, gfx
// or xma; formats-dump gfx-file [SEED COUNT] FILE... and
// formats-dump xma-file CHANNELS RATE [SEED COUNT] FILE... read real files
// (and damaged copies of them when SEED and COUNT are given).
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "larp/formats/bcpack.hpp"
#include "larp/formats/gfx.hpp"
#include "larp/formats/texture.hpp"
#include "larp/formats/xma.hpp"

namespace bcpack = larp::formats::bcpack;
namespace gfx = larp::formats::gfx;
namespace texture = larp::formats::texture;
namespace xma = larp::formats::xma;

namespace {

using Bytes = std::vector<uint8_t>;

// xorshift64*, the same sequence as the Rust tool.
struct Rng {
    uint64_t s;
    uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 2685821657736338717ull;
    }
    uint64_t below(uint64_t n) { return next() % n; }
    Bytes bytes(size_t len, uint64_t density) {
        Bytes out;
        out.reserve(len);
        for (size_t k = 0; k < len; ++k) {
            const uint8_t v = uint8_t(next());
            switch (density) {
                case 0:
                    out.push_back(v);
                    break;
                case 1:
                    out.push_back(uint8_t(v & uint8_t(next())));
                    break;
                case 2:
                    out.push_back(below(16) == 0 ? v : 0);
                    break;
                default:
                    out.push_back(uint8_t(v | uint8_t(next())));
                    break;
            }
        }
        return out;
    }
};

uint64_t fnv1a(std::span<const uint8_t> bytes) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const uint8_t c : bytes) {
        h = (h ^ c) * 0x100000001b3ull;
    }
    return h;
}

uint64_t fnv1a(const std::string& s) {
    return fnv1a(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(s.data()), s.size()));
}

uint64_t hash_i16(const std::vector<int16_t>& v) {
    Bytes bytes;
    bytes.reserve(v.size() * 2);
    for (const int16_t s : v) {
        bytes.push_back(uint8_t(uint16_t(s)));
        bytes.push_back(uint8_t(uint16_t(s) >> 8));
    }
    return fnv1a(bytes);
}

std::string hex(uint64_t v) { return std::format("{:016x}", v); }
const char* tf(bool v) { return v ? "true" : "false"; }

// A copy with a few bytes changed and sometimes cut short.
Bytes damage(const Bytes& original, Rng& rng) {
    Bytes d = original;
    if (d.empty()) {
        return d;
    }
    const uint64_t changes = 1 + rng.below(8);
    for (uint64_t k = 0; k < changes; ++k) {
        const uint64_t r = rng.next();
        const uint64_t window = (r & 1) ? uint64_t(d.size()) : std::min<uint64_t>(d.size(), 1024);
        const size_t at = size_t((r >> 8) % window);
        d[at] = uint8_t(rng.next());
    }
    if (rng.below(10) == 0) {
        const size_t n = size_t(rng.below(d.size()));
        d.resize(n);
    }
    return d;
}

Bytes read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct Out {
    std::string buf;
    void line(const std::string& s) {
        buf += s;
        buf += '\n';
        if (buf.size() > (1 << 20)) {
            flush();
        }
    }
    void flush() {
        std::fwrite(buf.data(), 1, buf.size(), stdout);
        buf.clear();
    }
};

// Texture.

const char* tex_error(texture::Error e) {
    switch (e) {
        case texture::Error::Invalid:
            return "Invalid";
        case texture::Error::Unsupported:
            return "Unsupported";
        default:
            return "TooSmall";
    }
}

texture::Dimension dimension(Rng& rng) {
    switch (rng.below(3)) {
        case 0:
            return texture::Dimension::Tex1d;
        case 1:
            return texture::Dimension::Tex2d;
        default:
            return texture::Dimension::Tex3d;
    }
}

uint32_t dim_name(texture::Dimension d) {
    switch (d) {
        case texture::Dimension::Tex1d:
            return 1;
        case texture::Dimension::Tex2d:
            return 2;
        default:
            return 3;
    }
}

constexpr uint32_t SWIZZLES[16] = {0, 1, 2, 5, 6, 9, 10, 17, 18, 21, 22, 23, 24, 25, 26, 27};

texture::Swizzle swizzle(Rng& rng) {
    if (rng.below(10) == 0) {
        return texture::Swizzle{uint32_t(rng.below(32))};
    }
    return texture::Swizzle{SWIZZLES[rng.below(16)]};
}

uint32_t side(Rng& rng) {
    switch (rng.below(10)) {
        case 0:
            return 0;
        case 1:
            return 1 + uint32_t(rng.below(2048));
        case 2:
            return 1 + uint32_t(rng.below(5));
        default:
            return 1 + uint32_t(rng.below(130));
    }
}

void layout_text(std::string& out, const texture::Layout& l) {
    out += std::format(" block [{}, {}, {}] thick {} slices {} slice_size {} size {} align {} tail {} addr {}",
                       l.block[0], l.block[1], l.block[2], tf(l.thick), l.slices, l.slice_size, l.size, l.alignment,
                       l.first_tail_mip, tf(l.addressable()));
    for (size_t k = 0; k < l.mips.size(); ++k) {
        const auto& m = l.mips[k];
        out += std::format(" [{} {}x{}x{} p{} r{} dp{} @{}", k, m.width, m.height, m.depth, m.pitch, m.rows,
                           m.depth_pitch, m.offset);
        if (m.tail) {
            out += std::format(" t{},{},{}", m.tail->offset, m.tail->x, m.tail->y);
        }
        out += std::format(" sd{} bf{}]", l.subresource_depth(uint32_t(k)), l.bytes_from(uint32_t(k)));
    }
}

void texture_mode(Rng& rng, uint64_t count, Out& out) {
    std::string formats = "formats";
    for (uint32_t dxgi = 0; dxgi < 131; ++dxgi) {
        if (const auto f = texture::format(dxgi)) {
            formats += std::format(" {}:{},{},{}", dxgi, f->bytes, f->block, tf(f->stencil));
        } else {
            formats += std::format(" {}:-", dxgi);
        }
    }
    out.line(formats);
    for (uint64_t i = 0; i < count; ++i) {
        texture::Desc desc;
        desc.dimension = dimension(rng);
        desc.width = side(rng);
        desc.height = side(rng);
        if (rng.below(12) == 0) {
            desc.depth = 0;
        } else if (desc.dimension == texture::Dimension::Tex3d) {
            desc.depth = 1 + uint32_t(rng.below(40));
        } else {
            desc.depth = 1 + uint32_t(rng.below(6));
        }
        if (rng.below(4) == 0) {
            desc.mips = uint32_t(rng.below(13));
        } else {
            desc.mips = 1 + uint32_t(rng.below(4));
        }
        static constexpr uint32_t EB[10] = {1, 2, 4, 8, 16, 1, 4, 8, 3, 0};
        desc.element_bytes = EB[rng.below(10)];
        desc.block = rng.below(4) == 0 ? 4 : 1;
        static constexpr uint32_t SAMPLES[10] = {1, 1, 1, 1, 1, 1, 1, 2, 4, 0};
        desc.samples = SAMPLES[rng.below(10)];
        desc.swizzle = swizzle(rng);
        std::string line =
            std::format("T{} d{} {}x{}x{} m{} e{} b{} s{} sw{} ->", i, dim_name(desc.dimension), desc.width,
                        desc.height, desc.depth, desc.mips, desc.element_bytes, desc.block, desc.samples,
                        desc.swizzle.value);
        const auto made = texture::Layout::create(desc);
        if (!made) {
            out.line(line + " err " + tex_error(made.error()));
            continue;
        }
        const texture::Layout& layout = *made;
        layout_text(line, layout);
        out.line(line);
        // Offsets of a few elements of each mip, some past its edges.
        line = std::format("T{} offsets", i);
        for (uint32_t mip = 0; mip <= uint32_t(layout.mips.size()); ++mip) {
            for (int k = 0; k < 3; ++k) {
                const uint32_t x = uint32_t(rng.below(1 + 2 * uint64_t(std::max(desc.width, 1u))));
                const uint32_t y = uint32_t(rng.below(1 + 2 * uint64_t(std::max(desc.height, 1u))));
                const uint32_t z = uint32_t(rng.below(1 + 2 * uint64_t(std::max(desc.depth, 1u))));
                const auto v = layout.offset(mip, x, y, z);
                line += v ? std::format(" {}", *v) : std::format(" {}", tex_error(v.error()));
            }
        }
        out.line(line);
        if (layout.size > (8u << 20)) {
            continue;
        }
        const uint64_t density = rng.below(4);
        const Bytes tiled = rng.bytes(size_t(layout.size), density);
        const size_t eb = desc.element_bytes;
        for (size_t mip = 0; mip <= layout.mips.size(); ++mip) {
            size_t w = 1, h = 1;
            if (mip < layout.mips.size()) {
                w = layout.mips[mip].width;
                h = layout.mips[mip].height;
            }
            const size_t depth = layout.subresource_depth(uint32_t(mip));
            std::vector<uint32_t> slices{0};
            if (desc.dimension != texture::Dimension::Tex3d) {
                slices.push_back(desc.depth == 0 ? 0 : desc.depth - 1);
                slices.push_back(desc.depth);
            }
            for (const uint32_t slice : slices) {
                const size_t row = w * eb;
                const size_t row_pitch = row + size_t(rng.below(4)) * std::max<size_t>(eb, 1);
                size_t depth_pitch;
                if (depth <= 1 && rng.below(2) == 0) {
                    depth_pitch = 0;
                } else {
                    depth_pitch = row_pitch * h + size_t(rng.below(3));
                }
                size_t need = (depth == 0 ? 0 : depth - 1) * depth_pitch + (std::max<size_t>(h, 1) - 1) * row_pitch + row;
                if (rng.below(8) == 0) {
                    need = need == 0 ? 0 : need - 1;
                }
                if (need > (8u << 20)) {
                    out.line(std::format("T{} m{} s{} big", i, mip, slice));
                    continue;
                }
                Bytes linear(need, 0xcc);
                const auto d = layout.detile(tiled, uint32_t(mip), slice, linear, row_pitch, depth_pitch);
                Bytes back = tiled;
                const auto t = layout.tile(back, uint32_t(mip), slice, linear, row_pitch, depth_pitch);
                // A tiled buffer one byte short.
                Bytes scratch = linear;
                const auto short_ = layout.detile(
                    std::span<const uint8_t>(tiled.data(), tiled.empty() ? 0 : tiled.size() - 1), uint32_t(mip),
                    slice, scratch, row_pitch, depth_pitch);
                auto r = [](const texture::Result<void>& v) { return v ? "ok" : tex_error(v.error()); };
                out.line(std::format("T{} m{} s{} rp{} dp{} n{} detile {} {} tile {} {} short {}", i, mip, slice,
                                     row_pitch, depth_pitch, need, r(d), hex(fnv1a(linear)), r(t), hex(fnv1a(back)),
                                     r(short_)));
            }
        }
    }
    for (uint64_t i = 0; i < count; ++i) {
        texture::TextureDesc desc;
        desc.dimension = dimension(rng);
        desc.width = side(rng);
        desc.height = side(rng);
        desc.depth_or_array = 1 + uint32_t(rng.below(8));
        desc.mips = uint32_t(rng.below(14));
        desc.format = uint32_t(rng.below(131));
        static constexpr uint32_t SAMPLES[6] = {1, 1, 1, 2, 4, 0};
        desc.samples = SAMPLES[rng.below(6)];
        desc.swizzle = swizzle(rng);
        std::string line = std::format("X{} d{} {}x{}x{} m{} f{} s{} sw{} ->", i, dim_name(desc.dimension),
                                       desc.width, desc.height, desc.depth_or_array, desc.mips, desc.format,
                                       desc.samples, desc.swizzle.value);
        const auto t = texture::Texture::create(desc);
        if (t) {
            line += std::format(" size {} align {}", t->size, t->alignment);
            for (const auto& p : t->planes) {
                line += std::format(" | @{} st{}", p.offset, tf(p.stencil));
                layout_text(line, p.layout);
            }
        } else {
            line += std::format(" err {}", tex_error(t.error()));
        }
        out.line(line);
    }
}

// BCPack.

void bc_case(Rng& rng, const bcpack::Tables& tables, const std::string& tag, uint64_t i, Out& out) {
    static constexpr uint8_t BCS[11] = {1, 3, 4, 5, 6, 7, 1, 7, 6, 2, 0};
    const uint8_t bc = BCS[rng.below(11)];
    const size_t block = (bc == 1 || bc == 4) ? 8 : 16;
    const size_t blocks = 1 + size_t(rng.below(64));
    size_t dst_len;
    switch (rng.below(40)) {
        case 0:
            dst_len = 0;
            break;
        case 1:
            dst_len = blocks * block + 1;
            break;
        default:
            dst_len = blocks * block;
            break;
    }
    const size_t src_len = size_t(rng.below(uint64_t(blocks) * 40 + 64));
    const uint64_t density = rng.below(4);
    const Bytes src = rng.bytes(src_len, density);
    Bytes dst(dst_len, 0);
    const auto r = bcpack::decode(bc, src, dst, tables);
    out.line(std::format("{}{} bc{} n{} src{}/{} {} {}", tag, i, bc, dst_len, src_len, density,
                         r ? std::string("ok") : r.error().to_string(), hex(fnv1a(dst))));
}

void bcpack_mode(Rng& rng, uint64_t count, Out& out) {
    const auto builtin = bcpack::Tables::parse_with(bcpack::builtin_bytes(), false).value();
    const auto old = bcpack::Tables::parse_with(bcpack::builtin_bytes(), true).value();
    for (uint64_t i = 0; i < count; ++i) {
        const bcpack::Tables& tables = rng.below(8) == 0 ? *old : *builtin;
        bc_case(rng, tables, "B", i, out);
    }
}

void bcpack_tables_mode(Rng& rng, uint64_t count, Out& out) {
    const auto builtin = bcpack::builtin_bytes();
    for (uint64_t i = 0; i < count; ++i) {
        Bytes bytes(builtin.begin(), builtin.end());
        const uint64_t changes = 1 + rng.below(4);
        for (uint64_t k = 0; k < changes; ++k) {
            const size_t at = size_t(rng.below(bytes.size()));
            bytes[at] = uint8_t(rng.next());
        }
        if (rng.below(20) == 0) {
            const size_t n = size_t(rng.below(bytes.size()));
            bytes.resize(n);
        }
        const bool old = rng.below(4) == 0;
        const auto t = bcpack::Tables::parse_with(bytes, old);
        if (t) {
            out.line(std::format("P{} ok", i));
            for (uint64_t k = 0; k < 4; ++k) {
                bc_case(rng, **t, std::format("P{}.", i), k, out);
            }
        } else {
            out.line(std::format("P{} {}", i, t.error().to_string()));
        }
    }
}

// GFx.

void put16(Bytes& b, uint16_t v) {
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(v >> 8));
}

void put32(Bytes& b, uint32_t v) {
    for (int k = 0; k < 4; ++k) {
        b.push_back(uint8_t(v >> (8 * k)));
    }
}

Bytes tag(uint16_t code, const Bytes& body, bool long_) {
    Bytes bytes;
    if (long_ || body.size() >= 0x3f) {
        put16(bytes, uint16_t((code << 6) | 0x3f));
        put32(bytes, uint32_t(body.size()));
    } else {
        put16(bytes, uint16_t((code << 6) | uint16_t(body.size())));
    }
    bytes.insert(bytes.end(), body.begin(), body.end());
    return bytes;
}

gfx::Point point(Rng& rng, bool wide) {
    const uint64_t span = wide ? (1u << 20) : 2000;
    auto v = [&]() -> int32_t {
        if (rng.below(60) == 0) {
            static constexpr int32_t E[4] = {std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max(),
                                             -1, 0};
            return E[rng.below(4)];
        }
        return int32_t(rng.below(2 * span + 1)) - int32_t(span);
    };
    gfx::Point p;
    p.x = v();
    p.y = v();
    return p;
}

std::vector<gfx::Contour<>> contours(Rng& rng) {
    const bool wide = rng.below(6) == 0;
    std::vector<gfx::Contour<>> out;
    const uint64_t n = rng.below(4);
    for (uint64_t c = 0; c < n; ++c) {
        gfx::Contour<> contour;
        contour.start = point(rng, wide);
        const uint64_t edges = rng.below(6);
        for (uint64_t e = 0; e < edges; ++e) {
            if (rng.below(3) == 0) {
                const gfx::Point control = point(rng, wide);
                const gfx::Point to = point(rng, wide);
                contour.edges.push_back(gfx::Edge<>::curve(control, to));
            } else {
                const gfx::Point to = rng.below(8) == 0 ? contour.start : point(rng, wide);
                contour.edges.push_back(gfx::Edge<>::line(to));
            }
        }
        if (rng.below(10) != 0) {
            contour.edges.push_back(gfx::Edge<>::line(contour.start));
        }
        out.push_back(std::move(contour));
    }
    return out;
}

Bytes placement_tag(Rng& rng) {
    const uint16_t depth = uint16_t(rng.below(6));
    const uint16_t ch = uint16_t(rng.below(40));
    const bool long_ = rng.below(4) == 0;
    const uint8_t d0 = uint8_t(depth), d1 = uint8_t(depth >> 8), c0 = uint8_t(ch), c1 = uint8_t(ch >> 8);
    switch (rng.below(9)) {
        case 0:
            return tag(1, {}, long_);
        case 1:
            return tag(4, {c0, c1, d0, d1, 0}, long_);
        case 2:
            return tag(5, {c0, c1, d0, d1}, long_);
        case 3:
            return tag(28, {d0, d1}, long_);
        case 4:
            return tag(70, {0, 0, d0, d1}, long_);
        case 5: {
            const uint8_t flags = uint8_t(rng.next());
            return tag(26, {flags, d0, d1, c0, c1}, long_);
        }
        case 6: {
            const size_t n = size_t(rng.below(6));
            const Bytes body = rng.bytes(n, 0);
            return tag(26, body, long_);
        }
        case 7: {
            static constexpr uint8_t F[4] = {0b10, 0b11, 0x42, 0b01};
            const uint8_t flags = F[rng.below(4)];
            return tag(26, {flags, d0, d1, c0, c1}, long_);
        }
        default: {
            const size_t n = size_t(rng.below(10));
            const Bytes body = rng.bytes(n, 0);
            const uint16_t code = uint16_t(rng.below(80));
            return tag(code, body, long_);
        }
    }
}

Bytes movie(Rng& rng) {
    std::vector<Bytes> tags;
    const uint64_t n = rng.below(14);
    for (uint64_t t = 0; t < n; ++t) {
        switch (rng.below(8)) {
            case 0:
            case 1: {
                const uint16_t id = uint16_t(rng.below(12));
                // A placeholder of some bytes; written shapes replace them.
                const size_t len = size_t(rng.below(24));
                const uint64_t density = rng.below(4);
                Bytes body;
                put16(body, id);
                const Bytes rest = rng.bytes(len, density);
                body.insert(body.end(), rest.begin(), rest.end());
                const bool long_ = rng.below(3) == 0;
                tags.push_back(tag(32, body, long_));
                break;
            }
            case 2: {
                Bytes body;
                put16(body, uint16_t(rng.below(40)));
                put16(body, uint16_t(rng.below(5)));
                const uint64_t inner = rng.below(8);
                for (uint64_t k = 0; k < inner; ++k) {
                    const Bytes p = placement_tag(rng);
                    body.insert(body.end(), p.begin(), p.end());
                }
                if (rng.below(4) != 0) {
                    const Bytes e = tag(0, {}, false);
                    body.insert(body.end(), e.begin(), e.end());
                }
                const bool long_ = rng.below(3) == 0;
                tags.push_back(tag(39, body, long_));
                break;
            }
            case 3: {
                const uint64_t entries = rng.below(4);
                Bytes body;
                put16(body, uint16_t(entries));
                for (uint64_t k = 0; k < entries; ++k) {
                    put16(body, uint16_t(rng.below(40)));
                    const std::string name = std::format("class{}.{}", k, rng.below(1000));
                    body.insert(body.end(), name.begin(), name.end());
                    body.push_back(0);
                }
                if (rng.below(5) == 0) {
                    body.pop_back();
                }
                tags.push_back(tag(76, body, false));
                break;
            }
            case 4: {
                static constexpr uint16_t B[2] = {7, 34};
                const uint16_t code = B[rng.below(2)];
                tags.push_back(tag(code, {1, 0, 0, 0}, false));
                break;
            }
            default:
                tags.push_back(placement_tag(rng));
                break;
        }
    }
    if (rng.below(6) != 0) {
        tags.push_back(tag(0, {}, false));
    }
    static constexpr uint8_t FB[5] = {0, 5, 11, 15, 31};
    const uint8_t field_bits = FB[rng.below(5)];
    const size_t rect_bytes = (5 + 4 * size_t(field_bits) + 7) / 8;
    Bytes bytes = {'G', 'F', 'X', 0x0a, 0, 0, 0, 0};
    bytes.push_back(uint8_t(field_bits << 3));
    const Bytes rect = rng.bytes(rect_bytes - 1, 0);
    bytes.insert(bytes.end(), rect.begin(), rect.end());
    bytes.insert(bytes.end(), {0, 30, 1, 0});
    for (const auto& t : tags) {
        bytes.insert(bytes.end(), t.begin(), t.end());
    }
    const uint32_t len = uint32_t(bytes.size());
    for (int k = 0; k < 4; ++k) {
        bytes[4 + k] = uint8_t(len >> (8 * k));
    }
    return bytes;
}

std::string change_text(const gfx::Change& c) {
    switch (c.kind) {
        case gfx::Change::Kind::Place:
            return std::format("P{}", c.character);
        case gfx::Change::Kind::Mask:
            return std::format("K{}", c.character);
        case gfx::Change::Kind::Replace:
            return std::format("R{}", c.character);
        case gfx::Change::Kind::Modify:
            return "mod";
        case gfx::Change::Kind::Remove:
            return "rm";
        default:
            return "un";
    }
}

void placements_text(std::string& out, const std::vector<gfx::Placement>& ps) {
    for (const auto& p : ps) {
        out += std::format(" {}:{}:{}", p.frame, p.depth.value, change_text(p.change));
    }
}

std::string look_text(const std::optional<gfx::ShapeLook>& look) {
    if (!look) {
        return "-";
    }
    std::string rgba = "none";
    if (look->rgba) {
        const auto& c = *look->rgba;
        rgba = std::format("[{}, {}, {}, {}]", c[0], c[1], c[2], c[3]);
    }
    return std::format("{},{}..{},{} {}", look->low.x, look->low.y, look->high.x, look->high.y, rgba);
}

std::string movie_text(const Bytes& bytes, Rng& rng) {
    std::string out;
    bool names = false;
    if (bytes.size() >= 8) {
        std::array<uint8_t, 8> h;
        std::copy_n(bytes.begin(), 8, h.begin());
        names = gfx::names_movie(h, bytes.size());
    }
    out += std::format("names {}", tf(names));
    const auto m = gfx::Movie::parse(bytes);
    if (!m) {
        out += " parse -";
        return out;
    }
    std::vector<std::pair<uint16_t, size_t>> counts(m->shape_counts().begin(), m->shape_counts().end());
    std::sort(counts.begin(), counts.end());
    out += std::format(" buttons {} counts [", tf(m->defines_buttons()));
    for (size_t k = 0; k < counts.size(); ++k) {
        out += std::format("{}({}, {})", k ? ", " : "", counts[k].first, counts[k].second);
    }
    out += "]";
    for (const auto& [id, n] : counts) {
        out += std::format(" look{} {}", id, look_text(m->shape_look(id)));
    }
    out += std::format(" look? {}", look_text(m->shape_look(uint16_t(rng.below(20)))));
    if (const auto t = m->timeline()) {
        out += " timeline";
        placements_text(out, *t);
    } else {
        out += " timeline -";
    }
    if (const auto s = m->sprites()) {
        for (const auto& sprite : *s) {
            out += std::format(" sprite{}", sprite.id);
            placements_text(out, sprite.placements);
        }
    } else {
        out += " sprites -";
    }
    if (const auto c = m->classes()) {
        for (const auto& [id, name] : *c) {
            out += std::format(" class{}={}/{}", id, hex(fnv1a(name)), name.size());
        }
    } else {
        out += " classes -";
    }
    // Replace some shapes with new bodies.
    std::vector<gfx::ShapeBody> bodies;
    const uint64_t n = rng.below(4);
    for (uint64_t k = 0; k < n; ++k) {
        uint16_t id;
        if (!counts.empty() && rng.below(4) != 0) {
            id = counts[size_t(rng.below(counts.size()))].first;
        } else {
            id = uint16_t(rng.below(12));
        }
        const uint8_t r0 = uint8_t(rng.next());
        const std::array<uint8_t, 4> rgba{r0, 7, 8, 9};
        const auto cs = contours(rng);
        if (auto b = gfx::shape(id, rgba, cs)) {
            bodies.push_back(std::move(*b));
        } else {
            out += " shape -";
        }
    }
    if (const auto r = m->replace_shapes(bodies)) {
        out += std::format(" replaced {} {}", r->size(), hex(fnv1a(*r)));
        // The replaced shapes read back.
        if (const auto again = gfx::Movie::parse(*r)) {
            std::vector<uint16_t> ids;
            for (const auto& [id, c] : again->shape_counts()) {
                ids.push_back(id);
            }
            std::sort(ids.begin(), ids.end());
            for (const uint16_t id : ids) {
                out += std::format(" back{} {}", id, look_text(again->shape_look(id)));
            }
        }
    } else {
        out += " replaced -";
    }
    return out;
}

void gfx_mode(Rng& rng, uint64_t count, Out& out) {
    for (uint64_t i = 0; i < count; ++i) {
        Bytes bytes = movie(rng);
        if (rng.below(3) == 0) {
            bytes = damage(bytes, rng);
        }
        const std::string text = movie_text(bytes, rng);
        out.line(std::format("G{} {} {} {}", i, bytes.size(), hex(fnv1a(bytes)), text));
    }
}

void gfx_file_mode(Rng& rng, uint64_t count, const std::vector<std::string>& files, Out& out) {
    for (const auto& path : files) {
        const Bytes original = read_file(path);
        const std::string text = movie_text(original, rng);
        out.line(std::format("{} {}", path, hex(fnv1a(text))));
        out.line("  " + text);
        for (uint64_t n = 0; n < count; ++n) {
            const Bytes copy = damage(original, rng);
            const std::string t = movie_text(copy, rng);
            out.line(std::format("{} {} {} {}", path, n, hex(fnv1a(copy)), hex(fnv1a(t))));
        }
    }
}

// XMA.

constexpr size_t PACKET_BITS = xma::PACKET_BYTES * 8;

void set_bits(Bytes& data, size_t pos, uint32_t n, uint32_t value) {
    for (size_t i = 0; i < n; ++i) {
        const size_t at = (pos + i) / 8;
        if (at >= data.size()) {
            return;
        }
        const uint32_t bit = uint32_t(7 - (pos + i) % 8);
        if ((value >> (n - 1 - i)) & 1) {
            data[at] |= uint8_t(1u << bit);
        } else {
            data[at] &= uint8_t(~(1u << bit));
        }
    }
}

std::string frame_text(const xma::Frame& f) {
    return std::format("{}@{}->{} {}", f.bits, f.start, f.next ? std::to_string(*f.next) : std::string("-"),
                       hex(fnv1a(f.data)));
}

// Walks the frames from the first packet and decodes them.
std::optional<xma::Decoder> walk(const Bytes& data, size_t channels, uint32_t rate, std::string& line) {
    const auto first = xma::packet(data, 0);
    if (!first) {
        return std::nullopt;
    }
    xma::Decoder decoder(channels, rate);
    std::optional<size_t> at = 32 + size_t(first->first_frame_bit);
    std::vector<int16_t> pcm;
    uint64_t frames = 0, errors = 0;
    std::string errs;
    for (;;) {
        if (!at) {
            break;
        }
        const auto frame = xma::read_frame(data, *at);
        if (!frame) {
            break;
        }
        if (frames >= 400) {
            break;
        }
        const auto r = decoder.decode(frame->data, frame->bits, pcm);
        if (!r) {
            errors += 1;
            errs += std::format(" {}:{}", frames, r.error().message);
        }
        frames += 1;
        at = frame->next;
    }
    line += std::format(" ch{} frames {} errors {} pcm {} {}{}", decoder.channels(), frames, errors, pcm.size(),
                        hex(hash_i16(pcm)), errs);
    return decoder;
}

void carry_text(xma::Decoder& decoder, std::string& line) {
    const xma::Carry carry = decoder.carry();
    xma::Decoder other(decoder.channels(), 48'000);
    const bool resumed = other.resume(carry);
    std::vector<int16_t> a, b;
    decoder.flush(a);
    other.flush(b);
    line += std::format(" carry [{}, {}] {} resume {} flush {} {}", carry.block_len[0], carry.block_len[1],
                        hex(hash_i16(carry.samples)), tf(resumed), hex(hash_i16(a)), hex(hash_i16(b)));
}

void xma_mode(Rng& rng, uint64_t count, Out& out) {
    for (uint64_t i = 0; i < count; ++i) {
        // Packets with plausible headers and chained frame lengths.
        const size_t packets = 1 + size_t(rng.below(6));
        const uint64_t density = rng.below(4);
        Bytes data = rng.bytes(packets * xma::PACKET_BYTES, density);
        size_t first = 0;
        for (size_t p = 0; p < packets; ++p) {
            const uint32_t frames = uint32_t(rng.below(4));
            const uint32_t ffb = rng.below(8) == 0 ? 0x7fff : uint32_t(rng.below(600));
            const uint32_t skip = rng.below(8) == 0 ? uint32_t(rng.below(2)) : 0;
            const uint32_t meta = uint32_t(rng.below(8));
            const uint32_t h = (frames << 26) | (ffb << 11) | (meta << 8) | skip;
            for (int k = 0; k < 4; ++k) {
                data[p * xma::PACKET_BYTES + k] = uint8_t(h >> (24 - 8 * k));
            }
            if (p == 0) {
                first = ffb;
            }
        }
        size_t pos = 32 + first;
        const uint64_t lengths = rng.below(8);
        for (uint64_t k = 0; k < lengths; ++k) {
            const size_t len = 16 + size_t(rng.below(3000));
            set_bits(data, pos, 15, uint32_t(len));
            pos += len;
        }
        const size_t channels = 1 + size_t(rng.below(2));
        static constexpr uint32_t RATES[5] = {24'000, 32'000, 44'100, 48'000, 22'050};
        const uint32_t rate = RATES[rng.below(5)];
        std::string line = std::format("A{} p{} d{}", i, packets, density);
        for (size_t p = 0; p <= packets; ++p) {
            if (const auto h = xma::packet(data, p)) {
                line += std::format(" {}/{}/{}", h->frames, h->first_frame_bit, h->skip);
            } else {
                line += " -";
            }
        }
        if (auto decoder = walk(data, channels, rate, line)) {
            carry_text(*decoder, line);
        }
        for (int k = 0; k < 6; ++k) {
            const size_t start = size_t(rng.below(packets * PACKET_BITS));
            if (const auto f = xma::read_frame(data, start)) {
                line += " rf " + frame_text(*f);
            } else {
                line += std::format(" rf{} -", start);
            }
        }
        out.line(line);
        // A raw frame straight into a decoder.
        const size_t len = 1 + size_t(rng.below(700));
        const uint64_t fdensity = rng.below(4);
        Bytes frame = rng.bytes(len, fdensity);
        size_t bits;
        if (rng.below(4) == 0) {
            bits = size_t(rng.below(70'000));
        } else {
            bits = len * 8 - size_t(rng.below(8));
        }
        set_bits(frame, 0, 15, uint32_t(bits) & 0x7fff);
        if (rng.below(2) == 0) {
            // A well-formed start: fixed tiling of one 512-sample subframe,
            // no trim, fill or reserved bits, coefficients sent.
            set_bits(frame, 15, 2, 0b10);
            if (channels == 1) {
                set_bits(frame, 25, 3, 0);
                set_bits(frame, 28, 1, 1);
            } else {
                set_bits(frame, 17, 1, 0);
                set_bits(frame, 26, 3, 0);
                set_bits(frame, 29, 3, 0b001);
                set_bits(frame, 32, 2, 0b11);
            }
        }
        xma::Decoder decoder(channels, rate);
        std::vector<int16_t> pcm;
        line = std::format("F{} n{} b{}", i, len, bits);
        for (int k = 0; k < 3; ++k) {
            const auto r = decoder.decode(frame, bits, pcm);
            line += " " + (r ? std::string("ok") : r.error().to_string());
        }
        line += " " + hex(hash_i16(pcm));
        carry_text(decoder, line);
        out.line(line);
    }
}

void xma_file_mode(Rng& rng, uint64_t count, size_t channels, uint32_t rate, const std::vector<std::string>& files,
                   Out& out) {
    for (const auto& path : files) {
        const Bytes original = read_file(path);
        std::string line = path;
        if (auto d = walk(original, channels, rate, line)) {
            carry_text(*d, line);
        }
        out.line(line);
        for (uint64_t n = 0; n < count; ++n) {
            const Bytes copy = damage(original, rng);
            line = std::format("{} {} {}", path, n, hex(fnv1a(copy)));
            if (auto d = walk(copy, channels, rate, line)) {
                carry_text(*d, line);
            }
            out.line(line);
        }
    }
}

std::optional<uint64_t> num(const std::vector<std::string>& args, size_t at) {
    if (at >= args.size()) {
        return std::nullopt;
    }
    const std::string& s = args[at];
    uint64_t v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || end != s.data() + s.size() || s.empty() || s[0] == '+') {
        return std::nullopt;
    }
    return v;
}

}  // namespace

int main(int argc, char** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    std::vector<std::string> args(argv + 1, argv + argc);
    Out out;
    const std::string mode = args.empty() ? "" : args[0];
    if (mode == "gfx-file" || mode == "xma-file") {
        std::vector<std::string> rest(args.begin() + 1, args.end());
        size_t channels = 2;
        uint32_t rate = 48'000;
        if (mode == "xma-file" && rest.size() >= 2) {
            channels = size_t(num(rest, 0).value_or(2));
            rate = uint32_t(num(rest, 1).value_or(48'000));
            rest.erase(rest.begin(), rest.begin() + 2);
        }
        uint64_t seed = 1, count = 0;
        const auto s = num(rest, 0), c = num(rest, 1);
        if (s && c) {
            seed = *s | 1;
            count = *c;
            rest.erase(rest.begin(), rest.begin() + 2);
        }
        Rng rng{seed};
        if (mode == "gfx-file") {
            gfx_file_mode(rng, count, rest, out);
        } else {
            xma_file_mode(rng, count, channels, rate, rest, out);
        }
    } else {
        const auto seed = num(args, 1), count = num(args, 2);
        if (!seed || !count) {
            std::fprintf(stderr, "usage: formats-dump texture|bcpack|bcpack-tables|gfx|xma SEED COUNT\n");
            std::fprintf(stderr, "       formats-dump gfx-file [SEED COUNT] FILE...\n");
            std::fprintf(stderr, "       formats-dump xma-file CHANNELS RATE [SEED COUNT] FILE...\n");
            return 2;
        }
        Rng rng{*seed | 1};
        if (mode == "texture") {
            texture_mode(rng, *count, out);
        } else if (mode == "bcpack") {
            bcpack_mode(rng, *count, out);
        } else if (mode == "bcpack-tables") {
            bcpack_tables_mode(rng, *count, out);
        } else if (mode == "gfx") {
            gfx_mode(rng, *count, out);
        } else if (mode == "xma") {
            xma_mode(rng, *count, out);
        } else {
            std::fprintf(stderr, "unknown mode %s\n", mode.c_str());
            return 2;
        }
    }
    out.flush();
    return 0;
}
