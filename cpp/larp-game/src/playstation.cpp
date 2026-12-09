// PlayStation prompts in place of the title's Xbox button pictures, drawn here
// from lines and arcs into the shapes each icon already has (the hook can
// redraw an icon's shapes, not add any).
//
// A, B, X and Y keep their disc and the colour of their letters, which become
// cross, circle, square and triangle outlines about two thirds of the disc
// across. The shoulders and triggers become near-square tags in the frame's
// colour reading L1, R1, L2 and R2 in the host's font, in the colour of the
// title's letters, outlined in that colour where the icon has a shape to spare
// for it. The stick clicks read L3 and R3 in a plain disc. View becomes the
// touchpad, outlined in the colour of View's lines, and Menu the Options
// button, both silhouettes in the frame's colour with no disc, and the
// direction pad four separate arrows, the pressed ones bright and the others
// dim. The sticks' directions keep their pictures.
//
// C++ port of crates/larp-game/src/prompts/playstation.rs.
#include <algorithm>
#include <cmath>
#include <compare>
#include <limits>
#include <numbers>
#include <string>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/game/prompts.hpp"

namespace larp::game::prompts {

namespace gfx = formats::gfx;

namespace {

using detail::CELL_TWIPS;
using detail::Glyphs;
using C = PadControl;

// A point in twips, y down, before it is rounded.
using Twips = std::array<double, 2>;
using TwipsContour = gfx::Contour<Twips>;
using Rgba = std::array<uint8_t, 4>;
// The left, top, right and bottom edges of a shape or of contours.
using Room = std::array<double, 4>;

constexpr double TAU = 2.0 * std::numbers::pi;
constexpr double FRAC_1_SQRT_2 = 0.707106781186547524400844362104849039;

// The middle of an icon's cell, where the key caps are drawn too.
constexpr Twips CELL_MIDDLE = {double(CELL_TWIPS) / 2.0, double(CELL_TWIPS) / 2.0};

// The share of its disc a letter of the title's button pictures takes (14 to 15
// of 30 to 33 pixels at 1440p, Series 1.0.2.1). The face symbols are sized
// against the disc found from it.
constexpr double LETTER_IN_DISC = 0.46;
// Each face symbol's own width and its stroke (the cross's bars), as shares of
// the disc, as a PlayStation pad's symbols are drawn in prompts.
constexpr std::array<double, 2> CIRCLE = {0.715, 0.105};
constexpr std::array<double, 2> TRIANGLE = {0.755, 0.12};
constexpr std::array<double, 2> SQUARE = {0.62, 0.10};
constexpr std::array<double, 2> CROSS = {0.63, 0.12};
// The triangle's height, as a share of its width.
constexpr double TRIANGLE_HEIGHT = 0.9;
// How far the triangle's bounds are raised from the frame's middle, as a share
// of its height, so that it looks centred: its centroid is a sixth of its
// height low in its bounds, and a PlayStation pad's prompts leave it about 4%
// of the disc low.
constexpr double TRIANGLE_RAISE = 0.11;
// The room of a stick click's L3 or R3, its width and height as shares of its
// plain disc.
constexpr std::array<double, 2> STICK_LETTERING = {0.71, 0.46};
// The touchpad, as shares of the frame: its top edge's width, its bottom
// edge's, its height, and how far its bottom edge bows down.
constexpr double TOUCHPAD_TOP = 1.2;
constexpr double TOUCHPAD_BOTTOM = 1.0;
constexpr double TOUCHPAD_HEIGHT = 0.5;
constexpr double TOUCHPAD_BOW = 0.06;
// The Options button, as shares of the frame: a pill (its width and height)
// under three short lines (their width, thickness and the gap between them, and
// the gap above the pill), all about a capital letter of the title's text tall.
constexpr std::array<double, 2> OPTIONS_PILL = {0.32, 0.544};
constexpr std::array<double, 3> OPTIONS_LINES = {0.48, 0.096, 0.08};
constexpr double OPTIONS_GAP = 0.112;
// A shoulder's tag: its height as a multiple of the title's lettering's (the
// lettering is 56% of the tag), its width as a share of its height, its
// corners' radius as a share of its height, and the room of its lettering as
// shares of its width and height.
constexpr double TAG_HEIGHT = 1.0 / 0.56;
constexpr double TAG_WIDTH = 1.2;
constexpr double TAG_CORNER = 0.2;
constexpr std::array<double, 2> TAG_LETTERING = {0.76, 0.56};
// How much larger a bumper's tag is than a trigger's: as tall as a capital
// letter of the title's text beside it.
constexpr double BUMPER_TAG = 1.5;
// The direction pad's arrows, as shares of the icon's cell: how far each
// reaches from the middle (each 40% of the cell long), its width, and the gap
// from the middle to its point; the pressed arrows' colour and the others'.
constexpr double DPAD_REACH = 0.45;
constexpr double DPAD_WIDTH = 0.28;
constexpr double DPAD_GAP = 0.05;
constexpr Rgba DPAD_PRESSED = {0xFF, 0xFF, 0xFF, 0xFF};
constexpr Rgba DPAD_IDLE = {0x8A, 0x8A, 0x8A, 0xFF};

// The width of the band along the edge of a tag or the touchpad, drawn in a
// shape the icon no longer needs, as the title's own pictures have a thin edge:
// as a share of the tag's height and of the frame.
constexpr double TAG_RING = 0.09;
constexpr double TOUCHPAD_RING = 0.06;
// The least difference in `lightness` lettering is read on.
constexpr double READABLE = 96.0;

// The face buttons' symbols.
enum class Symbol : uint8_t { Cross, Circle, Square, Triangle };

// What an icon becomes.
struct Redraw {
    enum class Kind : uint8_t {
        // The front shape becomes the symbol.
        Face,
        // The back shape becomes a tag in the frame's colour and the front
        // shape the lettering on it; the shapes between go.
        Bumper,
        // The back shape becomes a tag and the two front shapes, the title's
        // two letters, the two characters on it; the shapes between (the rest
        // of the Xbox trigger) go. A hold ring is not one of them: the title
        // draws one around some of the prompts that use this icon.
        Trigger,
        // The back shape becomes a plain disc in the frame's colour, as large
        // as the disc of the sticks' own icons, and the front shape the
        // lettering on it; the shapes between (the click's arrow tabs) go. A
        // hold ring is not one of them: the title draws one around some of the
        // prompts that use this icon and not around others.
        Stick,
        // The back shape becomes the touchpad, in the frame's colour; the
        // others go.
        Touchpad,
        // The back shape becomes the Options button, in the frame's colour; the
        // others go.
        Options,
        // The back shape becomes the arrows not pressed, dim, and the front
        // shape the pressed ones, both in the frame's colour; the others go.
        Dpad,
    };
    Kind kind = Kind::Face;
    Symbol symbol = Symbol::Cross;        // Face
    std::string_view text;                // Bumper, Trigger, Stick
    std::span<const PadControl> pressed;  // Dpad
};

// What `{:?}` writes of a redraw.
std::string debug_redraw(const Redraw& r) {
    static constexpr std::string_view SYMBOLS[] = {"Cross", "Circle", "Square", "Triangle"};
    switch (r.kind) {
        case Redraw::Kind::Face:
            return "Face(" + std::string(SYMBOLS[size_t(r.symbol)]) + ")";
        case Redraw::Kind::Bumper:
            return "Bumper(" + core::rust::debug_str(r.text) + ")";
        case Redraw::Kind::Trigger:
            return "Trigger(" + core::rust::debug_str(r.text) + ")";
        case Redraw::Kind::Stick:
            return "Stick(" + core::rust::debug_str(r.text) + ")";
        case Redraw::Kind::Touchpad:
            return "Touchpad";
        case Redraw::Kind::Options:
            return "Options";
        case Redraw::Kind::Dpad: {
            std::string out = "Dpad([";
            for (size_t i = 0; i < r.pressed.size(); ++i) {
                if (i != 0) {
                    out += ", ";
                }
                out += core::pad::name(r.pressed[i]);
            }
            return out + "])";
        }
    }
    return {};
}

std::optional<Redraw> redraw_of(std::span<const PadControl> controls) {
    const auto pad = [](PadControl control) {
        return control == C::Up || control == C::Down || control == C::Left || control == C::Right;
    };
    if (controls.size() == 1) {
        Redraw r;
        switch (controls[0]) {
            case C::A:
                r.kind = Redraw::Kind::Face;
                r.symbol = Symbol::Cross;
                return r;
            case C::B:
                r.kind = Redraw::Kind::Face;
                r.symbol = Symbol::Circle;
                return r;
            case C::X:
                r.kind = Redraw::Kind::Face;
                r.symbol = Symbol::Square;
                return r;
            case C::Y:
                r.kind = Redraw::Kind::Face;
                r.symbol = Symbol::Triangle;
                return r;
            case C::LeftShoulder:
                r.kind = Redraw::Kind::Bumper;
                r.text = "L1";
                return r;
            case C::RightShoulder:
                r.kind = Redraw::Kind::Bumper;
                r.text = "R1";
                return r;
            case C::LeftTrigger:
                r.kind = Redraw::Kind::Trigger;
                r.text = "L2";
                return r;
            case C::RightTrigger:
                r.kind = Redraw::Kind::Trigger;
                r.text = "R2";
                return r;
            case C::LeftStick:
                r.kind = Redraw::Kind::Stick;
                r.text = "L3";
                return r;
            case C::RightStick:
                r.kind = Redraw::Kind::Stick;
                r.text = "R3";
                return r;
            case C::View:
                r.kind = Redraw::Kind::Touchpad;
                return r;
            case C::Menu:
                r.kind = Redraw::Kind::Options;
                return r;
            default:
                break;
        }
    }
    if (!controls.empty() && std::all_of(controls.begin(), controls.end(), pad)) {
        Redraw r;
        r.kind = Redraw::Kind::Dpad;
        r.pressed = controls;
        return r;
    }
    return std::nullopt;
}

// Twice the signed area of a polygon: above zero when it runs clockwise on the
// screen (y down).
double turning(std::span<const Twips> points) {
    double sum = 0.0;
    for (size_t i = 0; i < points.size(); ++i) {
        const Twips& a = points[i];
        const Twips& b = points[(i + 1) % points.size()];
        sum += a[0] * b[1] - b[0] * a[1];
    }
    return sum;
}

// A closed polygon through `points`, turned clockwise for a filled outline or
// the other way for a hole, as `gfx::shape` fills them.
TwipsContour polygon(std::span<const Twips> given, bool filled) {
    std::vector<Twips> points(given.begin(), given.end());
    if ((turning(points) > 0.0) != filled) {
        std::reverse(points.begin(), points.end());
    }
    const Twips start = points[0];
    TwipsContour out;
    out.start = start;
    for (size_t i = 1; i < points.size(); ++i) {
        out.edges.push_back(gfx::Edge<Twips>::line(points[i]));
    }
    out.edges.push_back(gfx::Edge<Twips>::line(start));
    return out;
}

// A circle of eight curves, clockwise when `filled`.
TwipsContour circle(Twips middle, double radius, bool filled) {
    constexpr uint32_t CURVES = 8;
    const double step = TAU / double(CURVES) * (filled ? 1.0 : -1.0);
    const double reach = radius / std::cos(step / 2.0);
    const auto at = [&](double angle, double from) {
        return Twips{middle[0] + from * std::cos(angle), middle[1] + from * std::sin(angle)};
    };
    const Twips start = at(0.0, radius);
    TwipsContour out;
    out.start = start;
    for (uint32_t index = 1; index <= CURVES; ++index) {
        const Twips control = at((double(index) - 0.5) * step, reach);
        const Twips to = index == CURVES ? start : at(double(index) * step, radius);
        out.edges.push_back(gfx::Edge<Twips>::curve(control, to));
    }
    return out;
}

// The triangle's three corners, apex first, `width` wide, its bounds raised
// from `middle` so that it looks centred there.
std::array<Twips, 3> triangle_corners(Twips middle, double width) {
    const double height = width * TRIANGLE_HEIGHT;
    const double x = middle[0];
    const double y = middle[1] - height * TRIANGLE_RAISE;
    return {Twips{x, y - height / 2.0}, Twips{x + width / 2.0, y + height / 2.0},
            Twips{x - width / 2.0, y + height / 2.0}};
}

// `corners` drawn in by `by` on every side: scaled about their incentre.
std::array<Twips, 3> inset(const std::array<Twips, 3>& corners, double by) {
    const auto length = [](const Twips& a, const Twips& b) { return std::hypot(a[0] - b[0], a[1] - b[1]); };
    const Twips& a = corners[0];
    const Twips& b = corners[1];
    const Twips& c = corners[2];
    const std::array<double, 3> sides = {length(b, c), length(c, a), length(a, b)};
    const double perimeter = sides[0] + sides[1] + sides[2];
    Twips centre{};
    for (size_t axis = 0; axis < 2; ++axis) {
        double sum = 0.0;
        for (size_t i = 0; i < 3; ++i) {
            sum += sides[i] * corners[i][axis];
        }
        centre[axis] = sum / perimeter;
    }
    const double inradius = std::fabs(turning(corners)) / perimeter;
    const double scale = (inradius - by) / inradius;
    std::array<Twips, 3> out{};
    for (size_t i = 0; i < 3; ++i) {
        for (size_t axis = 0; axis < 2; ++axis) {
            out[i][axis] = centre[axis] + (corners[i][axis] - centre[axis]) * scale;
        }
    }
    return out;
}

// A face button's symbol around `middle`, in a disc `disc` across.
std::vector<TwipsContour> symbol(Symbol which, Twips middle, double disc) {
    const std::array<double, 2>& shares = [&]() -> const std::array<double, 2>& {
        switch (which) {
            case Symbol::Cross:
                return CROSS;
            case Symbol::Circle:
                return CIRCLE;
            case Symbol::Square:
                return SQUARE;
            case Symbol::Triangle:
                return TRIANGLE;
        }
        return CROSS;
    }();
    const double size = shares[0] * disc;
    const double stroke = shares[1] * disc;
    const double x = middle[0];
    const double y = middle[1];
    switch (which) {
        case Symbol::Cross: {
            // A plus of arms `reach` long and `stroke` wide, with flat ends,
            // turned an eighth of a turn: its corners then reach half the
            // cross's side.
            const double half = stroke / 2.0;
            const double reach = size * FRAC_1_SQRT_2 - half;
            const std::array<Twips, 12> plus = {
                Twips{half, reach},   Twips{half, half},    Twips{reach, half},   Twips{reach, -half},
                Twips{half, -half},   Twips{half, -reach},  Twips{-half, -reach}, Twips{-half, -half},
                Twips{-reach, -half}, Twips{-reach, half},  Twips{-half, half},   Twips{-half, reach},
            };
            std::array<Twips, 12> turned{};
            for (size_t i = 0; i < plus.size(); ++i) {
                const double u = plus[i][0];
                const double v = plus[i][1];
                turned[i] = Twips{x + (u - v) * FRAC_1_SQRT_2, y + (u + v) * FRAC_1_SQRT_2};
            }
            return {polygon(turned, true)};
        }
        case Symbol::Circle: {
            const double radius = size / 2.0;
            return {circle(middle, radius, true), circle(middle, radius - stroke, false)};
        }
        case Symbol::Square: {
            const auto square = [&](double half) {
                return std::array<Twips, 4>{Twips{x - half, y - half}, Twips{x + half, y - half},
                                            Twips{x + half, y + half}, Twips{x - half, y + half}};
            };
            return {polygon(square(size / 2.0), true), polygon(square(size / 2.0 - stroke), false)};
        }
        case Symbol::Triangle: {
            const auto corners = triangle_corners(middle, size);
            return {polygon(corners, true), polygon(inset(corners, stroke), false)};
        }
    }
    return {};
}

// The touchpad around `middle`, `grow` larger on every side.
TwipsContour touchpad_grown(Twips middle, double frame, double grow) {
    const double x = middle[0];
    const double y = middle[1];
    const double top = y - frame * TOUCHPAD_HEIGHT / 2.0 - grow;
    const double bottom = y + frame * TOUCHPAD_HEIGHT / 2.0 + grow;
    const double wide = frame * TOUCHPAD_TOP / 2.0 + grow;
    const double narrow = frame * TOUCHPAD_BOTTOM / 2.0 + grow;
    const Twips start = {x - wide, top};
    TwipsContour out;
    out.start = start;
    out.edges = {
        gfx::Edge<Twips>::line({x + wide, top}),
        gfx::Edge<Twips>::line({x + narrow, bottom}),
        // A quadratic bows half as far as its control point.
        gfx::Edge<Twips>::curve({x, bottom + 2.0 * frame * TOUCHPAD_BOW}, {x - narrow, bottom}),
        gfx::Edge<Twips>::line(start),
    };
    return out;
}

// The touchpad around `middle`, sized against a frame `frame` across: a filled
// silhouette wider than the frame and short, its top edge wider than its bottom
// one, which bows down.
TwipsContour touchpad(Twips middle, double frame) {
    return touchpad_grown(middle, frame, 0.0);
}

// `contour` run the other way round: a filled outline becomes a hole.
TwipsContour reversed(const TwipsContour& contour) {
    // The points the edges run through, the start first and last.
    std::vector<Twips> points = {contour.start};
    for (const auto& edge : contour.edges) {
        points.push_back(edge.to);
    }
    TwipsContour out;
    out.start = points.back();
    for (size_t index = contour.edges.size(); index-- > 0;) {
        const auto& edge = contour.edges[index];
        if (edge.kind == gfx::Edge<Twips>::Kind::Line) {
            out.edges.push_back(gfx::Edge<Twips>::line(points[index]));
        } else {
            out.edges.push_back(gfx::Edge<Twips>::curve(edge.control, points[index]));
        }
    }
    return out;
}

// A band along the inside of a filled outline: the outline with `shrunk` (the
// outline drawn smaller by the band's width) as its hole. Drawn over the
// outline's own fill, it is that fill's edge in another colour, and nothing
// grows past the outline.
std::vector<TwipsContour> ring(TwipsContour outline, const TwipsContour& shrunk) {
    std::vector<TwipsContour> out;
    out.push_back(std::move(outline));
    out.push_back(reversed(shrunk));
    return out;
}

// A filled box around `middle`, `half` its width and height, its corners
// rounded by `radius`; clockwise.
TwipsContour rounded_box(Twips middle, std::array<double, 2> half, double radius) {
    const double x = middle[0];
    const double y = middle[1];
    const double left = x - half[0];
    const double right = x + half[0];
    const double top = y - half[1];
    const double bottom = y + half[1];
    const auto corner = [](Twips control, Twips to) { return gfx::Edge<Twips>::curve(control, to); };
    const Twips start = {left + radius, top};
    TwipsContour out;
    out.start = start;
    out.edges = {
        gfx::Edge<Twips>::line({right - radius, top}),
        corner({right, top}, {right, top + radius}),
        gfx::Edge<Twips>::line({right, bottom - radius}),
        corner({right, bottom}, {right - radius, bottom}),
        gfx::Edge<Twips>::line({left + radius, bottom}),
        corner({left, bottom}, {left, bottom - radius}),
        gfx::Edge<Twips>::line({left, top + radius}),
        corner({left, top}, start),
    };
    return out;
}

// The Options button around `middle`, in a frame `frame` across: three short
// lines over a small upright pill.
std::vector<TwipsContour> options(Twips middle, double frame) {
    const double x = middle[0];
    const double y = middle[1];
    const double pill_width = OPTIONS_PILL[0] * frame;
    const double pill_height = OPTIONS_PILL[1] * frame;
    const double width = OPTIONS_LINES[0] * frame;
    const double thickness = OPTIONS_LINES[1] * frame;
    const double gap = OPTIONS_LINES[2] * frame;
    const double lines = 3.0 * thickness + 2.0 * gap;
    const double top = y - (lines + OPTIONS_GAP * frame + pill_height) / 2.0;
    std::vector<TwipsContour> contours;
    for (int index = 0; index < 3; ++index) {
        const double upper = top + double(index) * (thickness + gap);
        const std::array<Twips, 4> bar = {Twips{x - width / 2.0, upper}, Twips{x + width / 2.0, upper},
                                          Twips{x + width / 2.0, upper + thickness},
                                          Twips{x - width / 2.0, upper + thickness}};
        contours.push_back(polygon(bar, true));
    }
    const Twips pill_middle = {x, top + lines + OPTIONS_GAP * frame + pill_height / 2.0};
    contours.push_back(rounded_box(pill_middle, {pill_width / 2.0, pill_height / 2.0}, pill_width / 2.0));
    return contours;
}

// The direction pad's arrow for `direction` around `middle`, in a frame `frame`
// across: an arm pointing at the middle.
TwipsContour arrow(Twips middle, double frame, PadControl direction) {
    const double reach = DPAD_REACH * frame;
    const double half = DPAD_WIDTH * frame / 2.0;
    const double gap = DPAD_GAP * frame;
    // Up's arrow, then turned a quarter at a time (y down).
    const std::array<Twips, 5> up = {Twips{-half, -reach}, Twips{half, -reach}, Twips{half, -gap - half},
                                     Twips{0.0, -gap}, Twips{-half, -gap - half}};
    const auto turn = [&](const Twips& p) -> Twips {
        const double u = p[0];
        const double v = p[1];
        switch (direction) {
            case PadControl::Right:
                return {-v, u};
            case PadControl::Down:
                return {-u, -v};
            case PadControl::Left:
                return {v, -u};
            default:
                return {u, v};
        }
    };
    std::array<Twips, 5> points{};
    for (size_t i = 0; i < up.size(); ++i) {
        const Twips t = turn(up[i]);
        points[i] = Twips{middle[0] + t[0], middle[1] + t[1]};
    }
    return polygon(points, true);
}

Twips middle_of(const Room& r) {
    return {(r[0] + r[2]) / 2.0, (r[1] + r[3]) / 2.0};
}

const Glyph* find_glyph(const Glyphs& glyphs, char32_t character) {
    const auto it = glyphs.find(character);
    return it == glyphs.end() ? nullptr : &it->second;
}

using Characters = std::vector<std::vector<gfx::Contour<EmPoint>>>;

// The characters of `text` set in one row from `glyphs`, each its own
// contours, y down from the baseline; and the room they take.
std::optional<std::pair<Characters, Room>> set_text(std::string_view text, const Glyphs& glyphs) {
    double pen = 0.0;
    Characters characters;
    size_t pos = 0;
    while (pos < text.size()) {
        const char32_t character = core::rust::next_char(text, pos);
        const Glyph* glyph = find_glyph(glyphs, character);
        if (glyph == nullptr) {
            return std::nullopt;
        }
        const auto place = [&](const EmPoint& p) { return EmPoint{p[0] + pen, -p[1]}; };
        std::vector<gfx::Contour<EmPoint>> contours;
        for (const auto& contour : glyph->contours) {
            contours.push_back(contour.map(place));
        }
        characters.push_back(std::move(contours));
        pen += glyph->advance_ems;
    }
    Room room = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
                 std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
    for (const auto& contours : characters) {
        for (const auto& contour : contours) {
            for (const EmPoint& p : contour.points()) {
                room = {std::fmin(room[0], p[0]), std::fmin(room[1], p[1]), std::fmax(room[2], p[0]),
                        std::fmax(room[3], p[1])};
            }
        }
    }
    if (room[2] > room[0] && room[3] > room[1]) {
        return std::pair<Characters, Room>{std::move(characters), room};
    }
    return std::nullopt;
}

// `text` from `glyphs`, as large as fits in `room` and centred in it, each
// character's contours apart.
std::optional<std::vector<std::vector<TwipsContour>>> lettering(std::string_view text, const Glyphs& glyphs,
                                                                const Room& room) {
    auto set = set_text(text, glyphs);
    if (!set) {
        return std::nullopt;
    }
    const auto& [characters, own] = *set;
    const double scale = std::fmin((room[2] - room[0]) / (own[2] - own[0]), (room[3] - room[1]) / (own[3] - own[1]));
    const Twips to = middle_of(room);
    const Twips from = middle_of(own);
    const auto place = [&](const EmPoint& p) {
        return Twips{to[0] + (p[0] - from[0]) * scale, to[1] + (p[1] - from[1]) * scale};
    };
    std::vector<std::vector<TwipsContour>> out;
    for (const auto& contours : characters) {
        std::vector<TwipsContour> placed;
        for (const auto& contour : contours) {
            placed.push_back(contour.map(place));
        }
        out.push_back(std::move(placed));
    }
    return out;
}

// Rust's `as i32` on a rounded f64: saturating, NaN is 0.
int32_t to_i32(double v) {
    if (std::isnan(v)) {
        return 0;
    }
    if (v <= double(std::numeric_limits<int32_t>::min())) {
        return std::numeric_limits<int32_t>::min();
    }
    if (v >= double(std::numeric_limits<int32_t>::max())) {
        return std::numeric_limits<int32_t>::max();
    }
    return int32_t(v);
}

// Every point lies near the title's own icons, so the conversion keeps it.
std::vector<gfx::Contour<>> rounded(std::span<const TwipsContour> contours) {
    std::vector<gfx::Contour<>> out;
    for (const auto& contour : contours) {
        out.push_back(contour.map(
            [](const Twips& p) { return gfx::Point{to_i32(std::round(p[0])), to_i32(std::round(p[1]))}; }));
    }
    return out;
}

std::vector<TwipsContour> concat(const std::vector<std::vector<TwipsContour>>& parts) {
    std::vector<TwipsContour> out;
    for (const auto& part : parts) {
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

struct Tag {
    TwipsContour tag;
    Room room;
    TwipsContour shrunk;
};

// A shoulder's tag in the middle of `frame`, for lettering `letters` tall and no
// larger than the frame, then `scale` times that; and the room of the lettering
// on it; and the tag drawn in by `TAG_RING` of its height, for a band along its
// edge.
Tag tag(const Room& frame, double letters, double scale) {
    const double height0 = std::fmin(letters * TAG_HEIGHT, frame[3] - frame[1]);
    const double width0 = std::fmin(height0 * TAG_WIDTH, frame[2] - frame[0]);
    const double width = width0 * scale;
    const double height = height0 * scale;
    const Twips mid = middle_of(frame);
    const double corner = height * TAG_CORNER;
    TwipsContour box = rounded_box(mid, {width / 2.0, height / 2.0}, corner);
    const double band = height * TAG_RING;
    TwipsContour shrunk = rounded_box(mid, {width / 2.0 - band, height / 2.0 - band}, std::fmax(corner - band, 0.0));
    const double w = width * TAG_LETTERING[0] / 2.0;
    const double h = height * TAG_LETTERING[1] / 2.0;
    return {std::move(box), Room{mid[0] - w, mid[1] - h, mid[0] + w, mid[1] + h}, std::move(shrunk)};
}

// How light a colour looks, 0 to 255 (the sRGB weights, alpha left out).
double lightness(const Rgba& c) {
    return 0.2126 * double(c[0]) + 0.7152 * double(c[1]) + 0.0722 * double(c[2]);
}

// Of `colours`, the one `letters` stand out on most (the last of equals, as
// `Iterator::max_by` has it).
Rgba to_read_on(const Rgba& letters, std::span<const Rgba> colours) {
    if (colours.empty()) {
        return letters;
    }
    const auto apart = [&](const Rgba& colour) { return std::fabs(lightness(colour) - lightness(letters)); };
    Rgba best = colours[0];
    for (size_t i = 1; i < colours.size(); ++i) {
        if (std::strong_order(apart(best), apart(colours[i])) != std::strong_ordering::greater) {
            best = colours[i];
        }
    }
    return best;
}

// What a tag is filled with under `letters`: one of `colours` they stand out
// on, else white under dark letters and black under light ones (no lettering on
// a tag of its own colour: the triggers' back shape is the title's black
// outline, and their letters are black too).
Rgba tag_fill(const Rgba& letters, std::span<const Rgba> colours) {
    const Rgba fill = to_read_on(letters, colours);
    if (std::fabs(lightness(fill) - lightness(letters)) >= READABLE) {
        return fill;
    }
    if (lightness(letters) < 128.0) {
        return {0xFF, 0xFF, 0xFF, 0xFF};
    }
    return {0, 0, 0, 0xFF};
}

// A shape's room and the colour of its fill, when that is one colour.
std::optional<std::pair<Room, Rgba>> look(const gfx::Movie& movie, uint16_t shape) {
    const auto found = movie.shape_look(shape);
    if (!found) {
        return std::nullopt;
    }
    const Room room = {double(found->low.x), double(found->low.y), double(found->high.x), double(found->high.y)};
    if (!found->rgba) {
        return std::nullopt;
    }
    if (room[2] > room[0] && room[3] > room[1]) {
        return std::pair<Room, Rgba>{room, *found->rgba};
    }
    return std::nullopt;
}

using Bodies = std::vector<gfx::ShapeBody>;

// Appends the empty shapes `shapes` as bodies drawn in `rgba`; false if one
// cannot be written.
bool append_empty(Bodies& bodies, std::span<const uint16_t> shapes, const Rgba& rgba) {
    for (const uint16_t shape : shapes) {
        auto body = gfx::shape(shape, rgba, {});
        if (!body) {
            return false;
        }
        bodies.push_back(std::move(*body));
    }
    return true;
}

// The new bodies of one icon's shapes, back to front; nullopt when the icon
// keeps its picture.
std::optional<Bodies> redrawn(const gfx::Movie& movie, const Redraw& redraw, std::span<const uint16_t> shapes,
                              const Glyphs& glyphs, std::optional<double> stick_disc) {
    if (shapes.size() < 2) {
        return std::nullopt;
    }
    const uint16_t back = shapes.front();
    const uint16_t front = shapes.back();
    const auto frame_look = look(movie, back);
    if (!frame_look) {
        return std::nullopt;
    }
    const Room frame = frame_look->first;
    const Rgba frame_rgba = frame_look->second;
    const auto front_look = look(movie, front);
    if (!front_look) {
        return std::nullopt;
    }
    const Room room = front_look->first;
    const Rgba rgba = front_look->second;
    const auto drawn = [&](std::span<const TwipsContour> contours) {
        const auto r = rounded(contours);
        return gfx::shape(front, rgba, r);
    };
    // The face symbols' disc, from the letter's height.
    const double disc = (room[3] - room[1]) / LETTER_IN_DISC;
    const double across = std::fmin(frame[2] - frame[0], frame[3] - frame[1]);
    // The shapes between the back and the front, drawn empty.
    const std::span<const uint16_t> between = shapes.subspan(1, shapes.size() - 2);
    Bodies bodies;
    const auto push = [&](std::optional<gfx::ShapeBody>&& body) {
        if (!body) {
            return false;
        }
        bodies.push_back(std::move(*body));
        return true;
    };
    switch (redraw.kind) {
        case Redraw::Kind::Face: {
            const auto contours = symbol(redraw.symbol, middle_of(frame), disc);
            if (!push(drawn(contours))) {
                return std::nullopt;
            }
            return bodies;
        }
        case Redraw::Kind::Stick: {
            const double x = CELL_MIDDLE[0];
            const double y = CELL_MIDDLE[1];
            const double stick = stick_disc.value_or(across);
            const double width = STICK_LETTERING[0] * stick / 2.0;
            const double height = STICK_LETTERING[1] * stick / 2.0;
            const Room letters_room = {x - width, y - height, x + width, y + height};
            const std::array<TwipsContour, 1> disc_contour = {circle({x, y}, stick / 2.0, true)};
            const auto disc_rounded = rounded(disc_contour);
            if (!push(gfx::shape(back, frame_rgba, disc_rounded))) {
                return std::nullopt;
            }
            const auto set = lettering(redraw.text, glyphs, letters_room);
            if (!set) {
                return std::nullopt;
            }
            const auto letters = concat(*set);
            if (!push(drawn(letters))) {
                return std::nullopt;
            }
            if (!append_empty(bodies, between, rgba)) {
                return std::nullopt;
            }
            return bodies;
        }
        case Redraw::Kind::Touchpad: {
            // The silhouette in the frame's colour, and around it, in the
            // colour of the title's own View lines (the front shape, which
            // goes otherwise), an outline that keeps it from reading as a dark
            // box on a dark scene.
            const TwipsContour silhouette = touchpad(middle_of(frame), across);
            const TwipsContour shrunk = touchpad_grown(middle_of(frame), across, -across * TOUCHPAD_RING);
            const auto outline = ring(silhouette, shrunk);
            const std::array<TwipsContour, 1> only = {silhouette};
            const auto only_rounded = rounded(only);
            if (!push(gfx::shape(back, frame_rgba, only_rounded))) {
                return std::nullopt;
            }
            if (!append_empty(bodies, between, rgba)) {
                return std::nullopt;
            }
            const auto outline_rounded = rounded(outline);
            if (!push(gfx::shape(front, rgba, outline_rounded))) {
                return std::nullopt;
            }
            return bodies;
        }
        case Redraw::Kind::Options: {
            const auto button = options(middle_of(frame), across);
            const auto button_rounded = rounded(button);
            if (!push(gfx::shape(back, frame_rgba, button_rounded))) {
                return std::nullopt;
            }
            if (!append_empty(bodies, between, rgba)) {
                return std::nullopt;
            }
            if (!push(gfx::shape(front, rgba, {}))) {
                return std::nullopt;
            }
            return bodies;
        }
        case Redraw::Kind::Dpad: {
            const std::array<PadControl, 4> directions = {PadControl::Up, PadControl::Right, PadControl::Down,
                                                          PadControl::Left};
            const auto arrows = [&](bool on) {
                std::vector<TwipsContour> out;
                for (const PadControl direction : directions) {
                    const bool is_pressed =
                        std::find(redraw.pressed.begin(), redraw.pressed.end(), direction) != redraw.pressed.end();
                    if (is_pressed == on) {
                        out.push_back(arrow(CELL_MIDDLE, double(CELL_TWIPS), direction));
                    }
                }
                return out;
            };
            const auto idle = rounded(arrows(false));
            if (!push(gfx::shape(back, DPAD_IDLE, idle))) {
                return std::nullopt;
            }
            if (!append_empty(bodies, between, rgba)) {
                return std::nullopt;
            }
            const auto pressed = rounded(arrows(true));
            if (!push(gfx::shape(front, DPAD_PRESSED, pressed))) {
                return std::nullopt;
            }
            return bodies;
        }
        case Redraw::Kind::Bumper: {
            Tag t = tag(frame, room[3] - room[1], BUMPER_TAG);
            const auto outline = ring(t.tag, t.shrunk);
            const std::array<TwipsContour, 1> only = {t.tag};
            const auto only_rounded = rounded(only);
            if (!push(gfx::shape(back, frame_rgba, only_rounded))) {
                return std::nullopt;
            }
            const auto set = lettering(redraw.text, glyphs, t.room);
            if (!set) {
                return std::nullopt;
            }
            const auto letters = concat(*set);
            if (!push(drawn(letters))) {
                return std::nullopt;
            }
            // The first shape between, when there is one, outlines the tag in
            // the letters' colour; the others go.
            if (!between.empty()) {
                const auto outline_rounded = rounded(outline);
                if (!push(gfx::shape(between[0], rgba, outline_rounded))) {
                    return std::nullopt;
                }
                if (!append_empty(bodies, between.subspan(1), rgba)) {
                    return std::nullopt;
                }
            }
            return bodies;
        }
        case Redraw::Kind::Trigger: {
            // The two front shapes, left one first.
            if (shapes.size() < 3) {
                return std::nullopt;
            }
            const uint16_t next = shapes[shapes.size() - 2];
            const auto other_look = look(movie, next);
            if (!other_look) {
                return std::nullopt;
            }
            const Room other = other_look->first;
            const Rgba other_rgba = other_look->second;
            struct Side {
                uint16_t shape;
                Room room;
                Rgba rgba;
            };
            std::array<Side, 2> pair = {Side{next, other, other_rgba}, Side{front, room, rgba}};
            std::stable_sort(pair.begin(), pair.end(), [](const Side& a, const Side& b) {
                return std::strong_order(middle_of(a.room)[0], middle_of(b.room)[0]) == std::strong_ordering::less;
            });
            const double letters = std::fmax(other[3], room[3]) - std::fmin(other[1], room[1]);
            Tag t = tag(frame, letters, 1.0);
            const auto set = lettering(redraw.text, glyphs, t.room);
            if (!set || set->size() != 2) {
                return std::nullopt;
            }
            const auto& first = (*set)[0];
            const auto& second = (*set)[1];
            const uint16_t left = pair[0].shape;
            const Rgba left_rgba = pair[0].rgba;
            const uint16_t right = pair[1].shape;
            const Rgba right_rgba = pair[1].rgba;
            // The title's trigger is a black outline (the back shape), a white
            // body (the first shape between) and black letters. The tag is
            // filled with whichever of those two colours the letters stand out
            // on, inside a band of the other along its edge: a white tag with a
            // thin black edge, as the other buttons are white discs. (Filled
            // with the back shape's black, it was a black box with black
            // letters.) With no shape between, the back shape is the tag, in a
            // colour the letters stand out on.
            const std::span<const uint16_t> rest = shapes.subspan(1, shapes.size() - 3);
            const std::array<TwipsContour, 1> tag_only = {t.tag};
            const auto tag_rounded = rounded(tag_only);
            if (!rest.empty()) {
                const uint16_t body = rest[0];
                const auto body_look = look(movie, body);
                const Rgba body_rgba = body_look ? body_look->second : frame_rgba;
                const std::array<Rgba, 2> both = {body_rgba, frame_rgba};
                const Rgba fill = tag_fill(left_rgba, both);
                const Rgba edge = fill == frame_rgba ? body_rgba : frame_rgba;
                if (!push(gfx::shape(back, edge, tag_rounded))) {
                    return std::nullopt;
                }
                const std::array<TwipsContour, 1> shrunk_only = {t.shrunk};
                const auto shrunk_rounded = rounded(shrunk_only);
                if (!push(gfx::shape(body, fill, shrunk_rounded))) {
                    return std::nullopt;
                }
            } else {
                const std::array<Rgba, 1> only = {frame_rgba};
                if (!push(gfx::shape(back, tag_fill(left_rgba, only), tag_rounded))) {
                    return std::nullopt;
                }
            }
            const auto first_rounded = rounded(first);
            if (!push(gfx::shape(left, left_rgba, first_rounded))) {
                return std::nullopt;
            }
            const auto second_rounded = rounded(second);
            if (!push(gfx::shape(right, right_rgba, second_rounded))) {
                return std::nullopt;
            }
            if (!rest.empty() && !append_empty(bodies, rest.subspan(1), rgba)) {
                return std::nullopt;
            }
            return bodies;
        }
    }
    return std::nullopt;
}

// What `{:?}` writes of an optional colour.
std::string debug_colour(const std::optional<Rgba>& colour) {
    if (!colour) {
        return "None";
    }
    return "Some([" + std::to_string((*colour)[0]) + ", " + std::to_string((*colour)[1]) + ", " +
           std::to_string((*colour)[2]) + ", " + std::to_string((*colour)[3]) + "])";
}

}  // namespace

Redrawn playstation(std::span<const uint8_t> bytes, const GlyphFn& glyph) {
    auto read = detail::read_icons(bytes);
    if (!read) {
        return std::unexpected(read.error());
    }
    auto& [movie, icons] = *read;
    Glyphs glyphs;
    for (const char32_t character : std::u32string_view(U"LR123")) {
        if (auto found = glyph(character)) {
            glyphs.insert_or_assign(character, std::move(*found));
        }
    }
    // The plain disc of the sticks' own icons (a stick's L or R), for the
    // clicks' L3 and R3: its back shape's smaller side.
    std::optional<double> stick_disc;
    for (const auto& [number, shapes] : icons) {
        const auto controls = detail::controls(number);
        if (controls && controls->size() == 4 &&
            std::find(controls->begin(), controls->end(), PadControl::LeftStickUp) != controls->end()) {
            if (!shapes.empty()) {
                if (const auto found = look(movie, shapes.front())) {
                    const Room& room = found->first;
                    stick_disc = std::fmin(room[2] - room[0], room[3] - room[1]);
                }
            }
            break;
        }
    }
    Bodies bodies;
    for (const auto& [number, shapes] : icons) {
        const auto controls = detail::controls(number);
        if (!controls) {
            continue;
        }
        const auto redraw = redraw_of(*controls);
        if (!redraw) {
            continue;
        }
        // What each redrawn icon was made of, once (the title reads the movie
        // once): a shape drawn in a colour that does not suit it is found from
        // here.
        const auto colour = [&](std::optional<uint16_t> shape) -> std::optional<Rgba> {
            if (!shape) {
                return std::nullopt;
            }
            const auto found = look(movie, *shape);
            if (!found) {
                return std::nullopt;
            }
            return found->second;
        };
        namespace log = core::logging;
        std::optional<uint16_t> first;
        std::optional<uint16_t> last;
        if (!shapes.empty()) {
            first = shapes.front();
            last = shapes.back();
        }
        log::info("larp_game::prompts::playstation",
                  {log::field("icon", number), log::debug_field("redraw", debug_redraw(*redraw)),
                   log::field("shapes", shapes.size()), log::debug_field("back", debug_colour(colour(first))),
                   log::debug_field("front", debug_colour(colour(last)))},
                  "prompts: PlayStation icon");
        if (auto made = redrawn(movie, *redraw, shapes, glyphs, stick_disc)) {
            for (auto& body : *made) {
                bodies.push_back(std::move(body));
            }
        }
    }
    if (bodies.empty()) {
        return std::unexpected(Refusal::NothingDrawn);
    }
    auto replaced = movie.replace_shapes(bodies);
    if (!replaced) {
        return std::unexpected(Refusal::Unreadable);
    }
    return std::move(*replaced);
}

}  // namespace larp::game::prompts
