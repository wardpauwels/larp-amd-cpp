// Scaleform GFx movies: the `GFX` container around a SWF tag stream.
//
// C++ port of crates/larp-formats/src/gfx.rs.
//
// Reads an uncompressed movie's shapes, sprites, placements and class names,
// writes solid vector shapes, and builds a copy of a movie with some of its
// shapes replaced. It does not read compressed (`CFX`) movies, and it does
// not interpret scripts, fonts, bitmaps or placement matrices.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace larp::formats::gfx {

// The bytes of a movie's header: `GFX`, a version and the movie's length.
inline constexpr size_t HEADER_BYTES = 8;

// A position in twips (a twentieth of a pixel), y down.
struct Point {
    int32_t x = 0;
    int32_t y = 0;
    bool operator==(const Point&) const = default;
};

// One edge of a contour, from where the previous one ended, in points of some
// kind `P` (twips for a shape): a line, or a quadratic curve.
template <class P = Point>
struct Edge {
    enum class Kind : uint8_t { Line, Curve };
    Kind kind = Kind::Line;
    // A line's control is its end.
    P control{};
    P to{};

    static Edge line(P to) { return {Kind::Line, to, to}; }
    static Edge curve(P control, P to) { return {Kind::Curve, control, to}; }

    // The edge's control and end; a line's control is its end.
    std::array<P, 2> points() const { return {kind == Kind::Line ? to : control, to}; }

    // The same edge with every point moved by `place`.
    template <class F>
    auto map(F&& place) const -> Edge<decltype(place(to))> {
        using Q = decltype(place(to));
        if (kind == Kind::Line) {
            return Edge<Q>::line(place(to));
        }
        auto c = place(control);
        return Edge<Q>::curve(c, place(to));
    }

    bool operator==(const Edge& o) const {
        return kind == o.kind && to == o.to && (kind == Kind::Line || control == o.control);
    }
};

// One closed outline, in points of some kind `P` (twips for a shape).
template <class P = Point>
struct Contour {
    P start{};
    std::vector<Edge<P>> edges;

    // Its start, then each edge's control and end.
    std::vector<P> points() const {
        std::vector<P> out;
        out.reserve(1 + 2 * edges.size());
        out.push_back(start);
        for (const auto& e : edges) {
            const auto p = e.points();
            out.push_back(p[0]);
            out.push_back(p[1]);
        }
        return out;
    }

    // The same outline with every point moved by `place`.
    template <class F>
    auto map(F&& place) const -> Contour<decltype(place(start))> {
        Contour<decltype(place(start))> out;
        out.start = place(start);
        out.edges.reserve(edges.size());
        for (const auto& e : edges) {
            out.edges.push_back(e.map(place));
        }
        return out;
    }

    // Whether its last edge ends where it starts.
    bool closed() const { return !edges.empty() && edges.back().points()[1] == start; }

    bool operator==(const Contour&) const = default;
};

// The body of a `DefineShape3` tag, made by shape(). It carries the id of the
// shape it defines.
class ShapeBody {
public:
    ShapeBody(uint16_t id, std::vector<uint8_t> bytes) : id_(id), bytes_(std::move(bytes)) {}
    uint16_t id() const { return id_; }
    const std::vector<uint8_t>& bytes() const { return bytes_; }
    bool operator==(const ShapeBody&) const = default;

private:
    uint16_t id_;
    std::vector<uint8_t> bytes_;
};

// What one placement tag does at its depth.
struct Change {
    enum class Kind : uint8_t {
        // A character placed at a free depth.
        Place,
        // A character placed at a free depth as a mask over deeper ones.
        Mask,
        // The character at the depth replaced by this one.
        Replace,
        // The character at the depth moved or recoloured.
        Modify,
        // The character at the depth removed.
        Remove,
        // A placement this module does not read (`PlaceObject3`).
        Unread,
    };
    Kind kind = Kind::Modify;
    // The character, for Place, Mask and Replace; 0 otherwise.
    uint16_t character = 0;
    bool operator==(const Change&) const = default;
};

// A depth of a timeline: deeper characters are drawn first.
struct Depth {
    uint16_t value = 0;
    auto operator<=>(const Depth&) const = default;
};

// One placement tag of a timeline.
struct Placement {
    // The frame it is in, counted from 0.
    uint16_t frame = 0;
    Depth depth;
    Change change;
    bool operator==(const Placement&) const = default;
};

// A sprite and its own timeline.
struct Sprite {
    uint16_t id = 0;
    std::vector<Placement> placements;
    bool operator==(const Sprite&) const = default;
};

// A defined shape seen from outside: its bounds in twips, and the colour of
// its first fill style when that fill is solid.
struct ShapeLook {
    // The left and top edges.
    Point low;
    // The right and bottom edges.
    Point high;
    std::optional<std::array<uint8_t, 4>> rgba;
    bool operator==(const ShapeLook&) const = default;
};

namespace detail {

// One tag of a tag stream: its code, where its header starts and its body.
struct Tag {
    uint16_t code = 0;
    size_t start = 0;
    size_t body_start = 0;
    size_t body_end = 0;
    bool operator==(const Tag&) const = default;
};

// The tags in [begin, end) of `bytes`, up to and including the first end tag.
// nullopt when a tag runs past the range.
std::optional<std::vector<Tag>> tags(std::span<const uint8_t> bytes, size_t begin, size_t end);

}  // namespace detail

// Whether `header` starts an uncompressed movie `len` bytes long.
bool names_movie(const std::array<uint8_t, HEADER_BYTES>& header, size_t len);

// An uncompressed movie with its top-level tags listed. It refers to the
// bytes it was parsed from, which must outlive it.
class Movie {
public:
    // Lists the tags of `bytes`. nullopt when they are not an uncompressed
    // movie, the length in the header is not theirs, or a tag runs past the end.
    static std::optional<Movie> parse(std::span<const uint8_t> bytes);

    // How many `DefineShape3` tags define each shape id.
    const std::unordered_map<uint16_t, size_t>& shape_counts() const { return shape_counts_; }

    // The bounds and the first fill of the shape `id`, when one `DefineShape3`
    // defines it and its fields can be read.
    std::optional<ShapeLook> shape_look(uint16_t id) const;

    // Whether the movie defines buttons, whose records place characters this
    // module does not read.
    bool defines_buttons() const;

    // The placements of the movie's own timeline. nullopt when one is too
    // short for its fields.
    std::optional<std::vector<Placement>> timeline() const;

    // The movie's sprites: an id, a frame count, then tags of their own.
    // nullopt when a sprite's tags run past its body or a placement is too short.
    std::optional<std::vector<Sprite>> sprites() const;

    // The class name the movie gives each character it exports, without its
    // NUL: a count, then a character id and a name each. nullopt when a table
    // is cut short.
    std::optional<std::vector<std::pair<uint16_t, std::span<const uint8_t>>>> classes() const;

    // A copy of the movie in which each body replaces the shape it names, and
    // every other tag is as it was. nullopt when two bodies name one shape, or
    // a body names no `DefineShape3` or more than one.
    std::optional<std::vector<uint8_t>> replace_shapes(std::span<const ShapeBody> bodies) const;

    // Where the first tag starts, after the header; and the tags.
    size_t first() const { return first_; }
    const std::vector<detail::Tag>& tags() const { return tags_; }

private:
    std::vector<std::span<const uint8_t>> bodies(uint16_t code) const;

    std::span<const uint8_t> bytes_;
    size_t first_ = 0;
    std::vector<detail::Tag> tags_;
    std::unordered_map<uint16_t, size_t> shape_counts_;
};

// A `DefineShape3` body: `contours` filled with one solid colour, holes
// running the other way to the outer contours. Every edge carries the colour
// as fill style 0. nullopt when a contour does not end where it starts, or a
// coordinate does not fit the record's fields.
std::optional<ShapeBody> shape(uint16_t id, std::array<uint8_t, 4> rgba, std::span<const Contour<>> contours);

}  // namespace larp::formats::gfx
