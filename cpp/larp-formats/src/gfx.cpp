// C++ port of crates/larp-formats/src/gfx.rs (see gfx.hpp).
#include "larp/formats/gfx.hpp"

#include <algorithm>
#include <bit>
#include <limits>

namespace larp::formats::gfx {

namespace {

// Tag codes of the SWF tag stream.
constexpr uint16_t END = 0;
constexpr uint16_t SHOW_FRAME = 1;
constexpr uint16_t PLACE_OBJECT = 4;
constexpr uint16_t REMOVE_OBJECT = 5;
constexpr uint16_t DEFINE_BUTTON = 7;
constexpr uint16_t DEFINE_BUTTON_2 = 34;
constexpr uint16_t PLACE_OBJECT_2 = 26;
constexpr uint16_t REMOVE_OBJECT_2 = 28;
constexpr uint16_t DEFINE_SHAPE_3 = 32;
constexpr uint16_t DEFINE_SPRITE = 39;
constexpr uint16_t PLACE_OBJECT_3 = 70;
constexpr uint16_t SYMBOL_CLASS = 76;

// A tag header's length field when the real length follows as a u32.
constexpr uint16_t LONG_TAG = 0x3F;
// PlaceObject2 flags: the placement changes the character at its depth, and
// it names a character.
constexpr uint8_t PLACE_MOVES = 1;
constexpr uint8_t PLACE_NAMES_CHARACTER = 2;
// A PlaceObject2 flag: the placed character is a mask over deeper ones.
constexpr uint8_t PLACE_CLIPS = 0x40;
// Style change flags of a shape record.
constexpr uint32_t MOVE_TO = 0b00001;
constexpr uint32_t FILL_STYLE_0 = 0b00010;
// The widest signed field a shape's bounds or a move can have, bits.
constexpr uint32_t WIDEST_FIELD_BITS = 31;
// The widest signed delta an edge can have, bits (a 4-bit count plus 2).
constexpr uint32_t WIDEST_EDGE_BITS = 17;

using Bytes = std::span<const uint8_t>;

std::optional<uint16_t> u16_at(Bytes bytes, size_t at) {
    if (at > bytes.size() || bytes.size() - at < 2) {
        return std::nullopt;
    }
    return uint16_t(bytes[at] | (bytes[at + 1] << 8));
}

std::optional<uint32_t> u32_at(Bytes bytes, size_t at) {
    if (at > bytes.size() || bytes.size() - at < 4) {
        return std::nullopt;
    }
    return uint32_t(bytes[at]) | (uint32_t(bytes[at + 1]) << 8) | (uint32_t(bytes[at + 2]) << 16) |
           (uint32_t(bytes[at + 3]) << 24);
}

std::optional<size_t> checked_add(size_t a, size_t b) {
    if (a > std::numeric_limits<size_t>::max() - b) {
        return std::nullopt;
    }
    return a + b;
}

Bytes body_of(Bytes bytes, const detail::Tag& tag) {
    return bytes.subspan(tag.body_start, tag.body_end - tag.body_start);
}

// The placements among `tags` of `bytes`, frame by frame. nullopt when a
// placement's body is too short for its fields.
std::optional<std::vector<Placement>> placements(Bytes bytes, const std::vector<detail::Tag>& tags) {
    std::vector<Placement> found;
    uint16_t frame = 0;
    for (const auto& tag : tags) {
        if (tag.body_end > bytes.size() || tag.body_start > tag.body_end) {
            return std::nullopt;
        }
        const Bytes body = body_of(bytes, tag);
        std::optional<uint16_t> depth;
        Change change;
        switch (tag.code) {
            case SHOW_FRAME:
                if (frame != std::numeric_limits<uint16_t>::max()) {
                    ++frame;
                }
                continue;
            case PLACE_OBJECT: {
                // A character, then a depth.
                depth = u16_at(body, 2);
                if (!depth) {
                    return std::nullopt;
                }
                const auto ch = u16_at(body, 0);
                if (!ch) {
                    return std::nullopt;
                }
                change = {Change::Kind::Place, *ch};
                break;
            }
            case PLACE_OBJECT_2: {
                // Flags, a depth, then the character when the flags name one.
                if (body.empty()) {
                    return std::nullopt;
                }
                const uint8_t flags = body[0];
                const bool moves = (flags & PLACE_MOVES) != 0;
                const bool names = (flags & PLACE_NAMES_CHARACTER) != 0;
                if (names) {
                    const auto ch = u16_at(body, 3);
                    if (!ch) {
                        return std::nullopt;
                    }
                    if (moves) {
                        change = {Change::Kind::Replace, *ch};
                    } else if (flags & PLACE_CLIPS) {
                        change = {Change::Kind::Mask, *ch};
                    } else {
                        change = {Change::Kind::Place, *ch};
                    }
                } else {
                    change = {Change::Kind::Modify, 0};
                }
                depth = u16_at(body, 1);
                break;
            }
            case PLACE_OBJECT_3:
                // Two bytes of flags, then a depth.
                depth = u16_at(body, 2);
                change = {Change::Kind::Unread, 0};
                break;
            case REMOVE_OBJECT:
                // A character, then a depth; or the depth alone.
                depth = u16_at(body, 2);
                change = {Change::Kind::Remove, 0};
                break;
            case REMOVE_OBJECT_2:
                depth = u16_at(body, 0);
                change = {Change::Kind::Remove, 0};
                break;
            default:
                continue;
        }
        if (!depth) {
            return std::nullopt;
        }
        found.push_back({frame, Depth{*depth}, change});
    }
    return found;
}

// A shape's look from the bytes after its id: the bounds (a 5-bit field
// width, then x min, x max, y min, y max), then the fill styles (a count,
// 0xFF and a u16 for a long one; a solid one is a type 0 and RGBA).
std::optional<ShapeLook> look(Bytes bytes) {
    if (bytes.empty()) {
        return std::nullopt;
    }
    const uint32_t width = bytes[0] >> 3;
    auto field = [&](uint32_t index) -> std::optional<int32_t> {
        const uint32_t start = 5 + index * width;
        uint32_t value = 0;
        for (uint32_t bit = start; bit < start + width; ++bit) {
            if (bit / 8 >= bytes.size()) {
                return std::nullopt;
            }
            const uint8_t byte = bytes[bit / 8];
            value = (value << 1) | uint32_t((byte >> (7 - bit % 8)) & 1);
        }
        // Sign-extended from the field's top bit; a field of no bits is 0.
        const uint32_t unused = 32 - std::max(width, 1u);
        return int32_t(value << unused) >> unused;
    };
    std::array<int32_t, 4> f{};
    for (uint32_t k = 0; k < 4; ++k) {
        const auto v = field(k);
        if (!v) {
            return std::nullopt;
        }
        f[k] = *v;
    }
    const auto [left, right, top, bottom] = f;
    size_t at = (5 + 4 * width + 7) / 8;
    if (at >= bytes.size()) {
        return std::nullopt;
    }
    uint16_t count;
    if (bytes[at] == 0xFF) {
        at += 2;
        const auto c = u16_at(bytes, at - 1);
        if (!c) {
            return std::nullopt;
        }
        count = *c;
    } else {
        count = bytes[at];
    }
    std::optional<std::array<uint8_t, 4>> rgba;
    if (count >= 1 && at + 1 < bytes.size() && bytes[at + 1] == 0) {
        if (at + 2 > bytes.size() || bytes.size() - (at + 2) < 4) {
            return std::nullopt;
        }
        rgba = std::array<uint8_t, 4>{bytes[at + 2], bytes[at + 3], bytes[at + 4], bytes[at + 5]};
    }
    return ShapeLook{{left, top}, {right, bottom}, rgba};
}

// Bits written most significant first.
struct Bits {
    std::vector<uint8_t> bytes;
    // Bits still free in the last byte.
    uint32_t free = 0;

    void put(uint32_t value, uint32_t count) {
        for (uint32_t bit = count; bit-- > 0;) {
            if (free == 0) {
                bytes.push_back(0);
                free = 8;
            }
            free -= 1;
            bytes.back() |= uint8_t(((value >> bit) & 1) << free);
        }
    }

    void signed_(int32_t value, uint32_t count) { put(uint32_t(value), count); }
};

// The bits a signed field needs to hold every value.
uint32_t field_bits(std::span<const int32_t> values) {
    if (values.empty()) {
        return 1;
    }
    uint32_t most = 0;
    for (const int32_t v : values) {
        most = std::max(most, 33 - uint32_t(std::countl_zero(uint32_t(v ^ (v >> 31)))));
    }
    return most;
}

std::optional<std::array<int32_t, 2>> delta(Point from, Point to) {
    const int64_t x = int64_t(to.x) - from.x, y = int64_t(to.y) - from.y;
    constexpr int64_t lo = std::numeric_limits<int32_t>::min(), hi = std::numeric_limits<int32_t>::max();
    if (x < lo || x > hi || y < lo || y > hi) {
        return std::nullopt;
    }
    return std::array<int32_t, 2>{int32_t(x), int32_t(y)};
}

}  // namespace

namespace detail {

std::optional<std::vector<Tag>> tags(Bytes bytes, size_t begin, size_t end) {
    std::vector<Tag> found;
    size_t at = begin;
    while (at < end) {
        const auto head = u16_at(bytes, at);
        if (!head) {
            return std::nullopt;
        }
        const uint16_t code = *head >> 6;
        size_t body, len;
        if ((*head & LONG_TAG) == LONG_TAG) {
            const auto b = checked_add(at, 6);
            const auto l = checked_add(at, 2);
            if (!b || !l) {
                return std::nullopt;
            }
            const auto n = u32_at(bytes, *l);
            if (!n) {
                return std::nullopt;
            }
            body = *b;
            len = *n;
        } else {
            const auto b = checked_add(at, 2);
            if (!b) {
                return std::nullopt;
            }
            body = *b;
            len = *head & LONG_TAG;
        }
        const auto stop = checked_add(body, len);
        if (!stop || *stop > end) {
            return std::nullopt;
        }
        found.push_back({code, at, body, *stop});
        if (code == END) {
            break;
        }
        at = *stop;
    }
    return found;
}

}  // namespace detail

bool names_movie(const std::array<uint8_t, HEADER_BYTES>& header, size_t len) {
    if (header[0] != 'G' || header[1] != 'F' || header[2] != 'X') {
        return false;
    }
    const uint32_t length = uint32_t(header[4]) | (uint32_t(header[5]) << 8) | (uint32_t(header[6]) << 16) |
                            (uint32_t(header[7]) << 24);
    return size_t(length) == len;
}

std::optional<Movie> Movie::parse(Bytes bytes) {
    if (bytes.size() < HEADER_BYTES) {
        return std::nullopt;
    }
    std::array<uint8_t, HEADER_BYTES> header;
    std::copy_n(bytes.begin(), HEADER_BYTES, header.begin());
    if (!names_movie(header, bytes.size())) {
        return std::nullopt;
    }
    // The frame rectangle: a 5-bit field width, then four fields; the frame
    // rate and the frame count follow it.
    if (bytes.size() <= 8) {
        return std::nullopt;
    }
    const size_t field_bits = bytes[8] >> 3;
    const size_t first = 8 + (5 + 4 * field_bits + 7) / 8 + 4;
    auto tags = detail::tags(bytes, first, bytes.size());
    if (!tags) {
        return std::nullopt;
    }
    Movie m;
    m.bytes_ = bytes;
    m.first_ = first;
    m.tags_ = std::move(*tags);
    for (const auto& tag : m.tags_) {
        if (tag.code != DEFINE_SHAPE_3) {
            continue;
        }
        if (const auto id = u16_at(body_of(bytes, tag), 0)) {
            m.shape_counts_[*id] += 1;
        }
    }
    return m;
}

std::vector<Bytes> Movie::bodies(uint16_t code) const {
    std::vector<Bytes> out;
    for (const auto& tag : tags_) {
        if (tag.code == code) {
            out.push_back(body_of(bytes_, tag));
        }
    }
    return out;
}

std::optional<ShapeLook> Movie::shape_look(uint16_t id) const {
    const auto it = shape_counts_.find(id);
    if (it == shape_counts_.end() || it->second != 1) {
        return std::nullopt;
    }
    for (const Bytes body : bodies(DEFINE_SHAPE_3)) {
        if (u16_at(body, 0) == id) {
            if (body.size() < 2) {
                return std::nullopt;
            }
            return look(body.subspan(2));
        }
    }
    return std::nullopt;
}

bool Movie::defines_buttons() const {
    return std::ranges::any_of(tags_, [](const detail::Tag& t) {
        return t.code == DEFINE_BUTTON || t.code == DEFINE_BUTTON_2;
    });
}

std::optional<std::vector<Placement>> Movie::timeline() const { return placements(bytes_, tags_); }

std::optional<std::vector<Sprite>> Movie::sprites() const {
    std::vector<Sprite> out;
    for (const Bytes body : bodies(DEFINE_SPRITE)) {
        const auto own = detail::tags(body, 4, body.size());
        if (!own) {
            return std::nullopt;
        }
        const auto id = u16_at(body, 0);
        if (!id) {
            return std::nullopt;
        }
        auto placed = placements(body, *own);
        if (!placed) {
            return std::nullopt;
        }
        out.push_back({*id, std::move(*placed)});
    }
    return out;
}

std::optional<std::vector<std::pair<uint16_t, Bytes>>> Movie::classes() const {
    std::vector<std::pair<uint16_t, Bytes>> found;
    for (const Bytes body : bodies(SYMBOL_CLASS)) {
        if (body.size() < 2) {
            return std::nullopt;
        }
        Bytes rest = body.subspan(2);
        const auto count = u16_at(body, 0);
        if (!count) {
            return std::nullopt;
        }
        for (uint16_t k = 0; k < *count; ++k) {
            const auto id = u16_at(rest, 0);
            if (!id || rest.size() < 2) {
                return std::nullopt;
            }
            const Bytes named = rest.subspan(2);
            const auto nul = std::ranges::find(named, uint8_t(0));
            if (nul == named.end()) {
                return std::nullopt;
            }
            const size_t end = size_t(nul - named.begin());
            found.emplace_back(*id, named.first(end));
            rest = named.subspan(end + 1);
        }
    }
    return found;
}

std::optional<std::vector<uint8_t>> Movie::replace_shapes(std::span<const ShapeBody> bodies) const {
    std::unordered_map<uint16_t, const ShapeBody*> by_id;
    by_id.reserve(bodies.size());
    for (const auto& body : bodies) {
        const auto it = shape_counts_.find(body.id());
        if (it == shape_counts_.end() || it->second != 1 || !by_id.emplace(body.id(), &body).second) {
            return std::nullopt;
        }
    }
    if (first_ > bytes_.size()) {
        return std::nullopt;
    }
    std::vector<uint8_t> out;
    out.reserve(bytes_.size());
    out.insert(out.end(), bytes_.begin(), bytes_.begin() + first_);
    for (const auto& tag : tags_) {
        const ShapeBody* body = nullptr;
        if (tag.code == DEFINE_SHAPE_3) {
            if (const auto id = u16_at(body_of(bytes_, tag), 0)) {
                if (const auto it = by_id.find(*id); it != by_id.end()) {
                    body = it->second;
                }
            }
        }
        if (body) {
            constexpr uint16_t head = uint16_t((DEFINE_SHAPE_3 << 6) | LONG_TAG);
            const size_t n = body->bytes().size();
            if (n > std::numeric_limits<uint32_t>::max()) {
                return std::nullopt;
            }
            out.push_back(uint8_t(head & 0xff));
            out.push_back(uint8_t(head >> 8));
            for (int k = 0; k < 4; ++k) {
                out.push_back(uint8_t(n >> (8 * k)));
            }
            out.insert(out.end(), body->bytes().begin(), body->bytes().end());
        } else {
            out.insert(out.end(), bytes_.begin() + tag.start, bytes_.begin() + tag.body_end);
        }
    }
    if (out.size() > std::numeric_limits<uint32_t>::max() || out.size() < 8) {
        return std::nullopt;
    }
    for (int k = 0; k < 4; ++k) {
        out[4 + k] = uint8_t(out.size() >> (8 * k));
    }
    return out;
}

std::optional<ShapeBody> shape(uint16_t id, std::array<uint8_t, 4> rgba, std::span<const Contour<>> contours) {
    if (!std::ranges::all_of(contours, [](const Contour<>& c) { return c.closed(); })) {
        return std::nullopt;
    }
    std::optional<std::array<int32_t, 4>> seen;
    for (const auto& c : contours) {
        for (const Point p : c.points()) {
            if (!seen) {
                seen = std::array<int32_t, 4>{p.x, p.x, p.y, p.y};
            } else {
                auto& s = *seen;
                s[0] = std::min(s[0], p.x);
                s[1] = std::max(s[1], p.x);
                s[2] = std::min(s[2], p.y);
                s[3] = std::max(s[3], p.y);
            }
        }
    }
    const std::array<int32_t, 4> bounds = seen.value_or(std::array<int32_t, 4>{0, 0, 0, 0});
    Bits bits;
    bits.bytes = {uint8_t(id), uint8_t(id >> 8)};
    const uint32_t count = field_bits(bounds);
    if (count > WIDEST_FIELD_BITS) {
        return std::nullopt;
    }
    bits.put(count, 5);
    for (const int32_t value : bounds) {
        bits.signed_(value, count);
    }
    // Byte-aligned from here: one solid fill style, no line styles, then one
    // fill-index bit and no line-index bits.
    bits.free = 0;
    bits.bytes.insert(bits.bytes.end(), {1, 0});
    bits.bytes.insert(bits.bytes.end(), rgba.begin(), rgba.end());
    bits.bytes.insert(bits.bytes.end(), {0, 0x10});
    for (size_t index = 0; index < contours.size(); ++index) {
        const Contour<>& contour = contours[index];
        const bool first = index == 0;
        bits.put(0, 1);
        bits.put(first ? (FILL_STYLE_0 | MOVE_TO) : MOVE_TO, 5);
        const std::array<int32_t, 2> start{contour.start.x, contour.start.y};
        const uint32_t n = field_bits(start);
        bits.put(n, 5);
        bits.signed_(contour.start.x, n);
        bits.signed_(contour.start.y, n);
        if (first) {
            bits.put(1, 1);
        }
        Point at = contour.start;
        for (const auto& edge : contour.edges) {
            bool straight;
            std::array<int32_t, 4> d{};
            size_t used;
            Point to;
            if (edge.kind == Edge<>::Kind::Line) {
                const auto line = delta(at, edge.to);
                if (!line) {
                    return std::nullopt;
                }
                if ((*line)[0] == 0 && (*line)[1] == 0) {
                    continue;
                }
                straight = true;
                d = {(*line)[0], (*line)[1], 0, 0};
                used = 2;
                to = edge.to;
            } else {
                const auto c = delta(at, edge.control);
                if (!c) {
                    return std::nullopt;
                }
                const auto e = delta(edge.control, edge.to);
                if (!e) {
                    return std::nullopt;
                }
                straight = false;
                d = {(*c)[0], (*c)[1], (*e)[0], (*e)[1]};
                used = 4;
                to = edge.to;
            }
            const std::span<const int32_t> deltas(d.data(), used);
            const uint32_t width = std::max(field_bits(deltas), 2u);
            if (width > WIDEST_EDGE_BITS) {
                return std::nullopt;
            }
            // An edge record: straight or curved, the deltas' width less two,
            // and for a straight edge its general form (both deltas).
            bits.put(straight ? 0b11 : 0b10, 2);
            bits.put(width - 2, 4);
            if (straight) {
                bits.put(1, 1);
            }
            for (const int32_t value : deltas) {
                bits.signed_(value, width);
            }
            at = to;
        }
    }
    // The end record: a non-edge record with no flags.
    bits.put(0, 6);
    return ShapeBody(id, std::move(bits.bytes));
}

}  // namespace larp::formats::gfx
