// C++ port of crates/larp-game/src/prompts.rs.
#include "larp/game/prompts.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <unordered_set>

#include "larp/core/rust.hpp"

namespace larp::game::prompts {

namespace gfx = formats::gfx;
using core::pad::fallback_key;

namespace {

using detail::CELL_TWIPS;
using detail::Glyphs;

using C = PadControl;

// The icon numbers and the gamepad controls each one pictures: the numbers in
// the class names of the icon movie's sprites (Series 1.0.2.1), matched to the
// pictures the title's own icons show.
const std::vector<std::pair<uint32_t, std::vector<PadControl>>>& ICONS() {
    static const std::vector<std::pair<uint32_t, std::vector<PadControl>>> table = [] {
        const std::vector<PadControl> LEFT = {C::LeftStickUp, C::LeftStickLeft, C::LeftStickDown, C::LeftStickRight};
        const std::vector<PadControl> RIGHT = {C::RightStickUp, C::RightStickLeft, C::RightStickDown,
                                               C::RightStickRight};
        const std::vector<PadControl> PAD = {C::Up, C::Down, C::Left, C::Right};
        return std::vector<std::pair<uint32_t, std::vector<PadControl>>>{
            {4, {C::Up}},
            {5, {C::Down}},
            {6, {C::Left}},
            {7, {C::Right}},
            {8, PAD},
            {9, PAD},
            {10, {C::Up, C::Down}},
            {11, {C::Left, C::Right}},
            {12, {C::LeftStickUp}},
            {13, {C::LeftStickDown}},
            {14, {C::LeftStickLeft}},
            {15, {C::LeftStickRight}},
            {16, {C::LeftStick}},
            {17, LEFT},
            {18, {C::LeftStickUp, C::LeftStickDown}},
            {19, {C::LeftStickLeft, C::LeftStickRight}},
            {20, LEFT},
            {21, {C::RightStickUp}},
            {22, {C::RightStickDown}},
            {23, {C::RightStickLeft}},
            {24, {C::RightStickRight}},
            {25, {C::RightStick}},
            {26, RIGHT},
            {27, {C::RightStickUp, C::RightStickDown}},
            {28, {C::RightStickLeft, C::RightStickRight}},
            {29, RIGHT},
            {30, {C::A}},
            {31, {C::B}},
            {32, {C::X}},
            {33, {C::Y}},
            {34, {C::LeftShoulder}},
            {35, {C::LeftTrigger}},
            {36, {C::RightShoulder}},
            {37, {C::RightTrigger}},
            {38, {C::Menu}},
            {39, {C::View}},
            {58, LEFT},
            {59, RIGHT},
        };
    }();
    return table;
}

// A movie with fewer icons than this is not the icon movie.
constexpr size_t FEWEST_ICONS = 20;
// Controls whose icons the icon movie has besides.
constexpr std::array<PadControl, 4> FACE_BUTTONS = {PadControl::A, PadControl::B, PadControl::X, PadControl::Y};

// The cap's distance from the cell's edge and its corner radius.
constexpr int32_t CAP_MARGIN_TWIPS = 50;
constexpr int32_t CAP_RADIUS_TWIPS = 220;
// The label's distance from the cell's edge.
constexpr int32_t LABEL_MARGIN_TWIPS = 250;
// The tallest a row of a label is drawn: half the cell, so that a letter and a
// sign of one key are drawn the same height.
constexpr double TALLEST_ROW_TWIPS = 640.0;
// The distance between a label's two rows, in ems.
constexpr double ROW_EMS = 1.05;

constexpr std::array<uint8_t, 4> WHITE = {0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::array<uint8_t, 4> BLACK = {0, 0, 0, 0xFF};

// The letter the player's keyboard prints where the US layout has each of A to
// Z, for the letters read by their place (`larp_core::pad::LETTER_POSITIONS`):
// on AZERTY the prompt for forward shows Z, the key pressed, not W. Unset: the
// US letters.
std::mutex PRINTED_LOCK;
std::optional<std::array<uint8_t, 26>> PRINTED;
// The keys F1's MOUSE AND KEYBOARD binds to each control (`bindings.ini`),
// when it is on: the prompts show those in place of the stand-in pad's.
std::mutex BOUND_LOCK;
std::optional<BoundKeys> BOUND_KEYS;

std::optional<std::array<uint8_t, 26>> printed() {
    const std::lock_guard lock(PRINTED_LOCK);
    return PRINTED;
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

// The key cap: a rounded square, clockwise.
gfx::Contour<> cap() {
    const int32_t low = CAP_MARGIN_TWIPS;
    const int32_t high = CELL_TWIPS - CAP_MARGIN_TWIPS;
    const int32_t near_ = low + CAP_RADIUS_TWIPS;
    const int32_t far_ = high - CAP_RADIUS_TWIPS;
    const auto point = [](int32_t x, int32_t y) { return gfx::Point{x, y}; };
    const auto corner = [&](int32_t cx, int32_t cy, int32_t x, int32_t y) {
        return gfx::Edge<>::curve(point(cx, cy), point(x, y));
    };
    gfx::Contour<> c;
    c.start = point(near_, low);
    c.edges = {
        gfx::Edge<>::line(point(far_, low)),
        corner(high, low, high, near_),
        gfx::Edge<>::line(point(high, far_)),
        corner(high, high, far_, high),
        gfx::Edge<>::line(point(near_, high)),
        corner(low, high, low, far_),
        gfx::Edge<>::line(point(low, near_)),
        corner(low, low, near_, low),
    };
    return c;
}

// Each row's extent along `axis`.
std::pair<double, double> extent(const std::vector<gfx::Contour<EmPoint>>& contours, size_t axis) {
    double low = std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::lowest();
    for (const auto& contour : contours) {
        for (const EmPoint& point : contour.points()) {
            low = std::fmin(low, point[axis]);
            high = std::fmax(high, point[axis]);
        }
    }
    return {low, high};
}

const Glyph* find_glyph(const Glyphs& glyphs, char32_t character) {
    const auto it = glyphs.find(character);
    return it == glyphs.end() ? nullptr : &it->second;
}

// Whether `bytes` are all ASCII digits.
bool all_digits(std::span<const uint8_t> bytes) {
    return std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b >= '0' && b <= '9'; });
}

// The shapes a sprite places, back to front, when it is one still frame of
// placements; nullopt when it changes over time or masks.
std::optional<std::vector<uint16_t>> still_shapes(const gfx::Sprite& sprite) {
    std::vector<std::pair<uint16_t, uint16_t>> placed;
    placed.reserve(sprite.placements.size());
    for (const gfx::Placement& placement : sprite.placements) {
        if (placement.change.kind == gfx::Change::Kind::Place && placement.frame == 0) {
            placed.emplace_back(placement.depth.value, placement.change.character);
        } else {
            return std::nullopt;
        }
    }
    std::sort(placed.begin(), placed.end());
    for (size_t i = 1; i < placed.size(); ++i) {
        if (placed[i - 1].first == placed[i].first) {
            return std::nullopt;
        }
    }
    std::vector<uint16_t> shapes;
    shapes.reserve(placed.size());
    for (const auto& [depth, shape] : placed) {
        shapes.push_back(shape);
    }
    return shapes;
}

// How many times each character is placed, anywhere in a movie. nullopt when
// a placement does not say what it places.
std::optional<std::unordered_map<uint16_t, uint32_t>> uses(const std::vector<gfx::Sprite>& sprites,
                                                           const std::vector<gfx::Placement>& timeline) {
    std::unordered_map<uint16_t, uint32_t> counts;
    const auto count = [&](const gfx::Placement& placement) -> bool {
        switch (placement.change.kind) {
            case gfx::Change::Kind::Place:
            case gfx::Change::Kind::Mask:
            case gfx::Change::Kind::Replace:
                ++counts[placement.change.character];
                return true;
            case gfx::Change::Kind::Modify:
            case gfx::Change::Kind::Remove:
                return true;
            case gfx::Change::Kind::Unread:
                return false;
        }
        return true;
    };
    for (const gfx::Sprite& sprite : sprites) {
        for (const gfx::Placement& placement : sprite.placements) {
            if (!count(placement)) {
                return std::nullopt;
            }
        }
    }
    for (const gfx::Placement& placement : timeline) {
        if (!count(placement)) {
            return std::nullopt;
        }
    }
    return counts;
}

}  // namespace

namespace detail {

std::optional<std::string_view> key_label(uint8_t virtual_key) {
    static constexpr std::string_view LETTERS = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static constexpr std::string_view DIGITS = "0123456789";
    switch (virtual_key) {
        case 0x01:
            return "LMB";
        case 0x02:
            return "RMB";
        case 0x04:
            return "MMB";
        case 0x05:
            return "M4";
        case 0x06:
            return "M5";
        case core::pad::KEY_BACK:
            return "⌫";
        case core::pad::KEY_TAB:
            return "Tab";
        case core::pad::KEY_RETURN:
            return "↵";
        case 0x10:
        case 0xA0:
        case 0xA1:
            return "Shift";
        case 0x11:
        case 0xA2:
        case 0xA3:
            return "Ctrl";
        case 0x12:
        case 0xA4:
        case 0xA5:
            return "Alt";
        case core::pad::KEY_ESCAPE:
            return "Esc";
        case 0x20:
            return "Space";
        case core::pad::KEY_LEFT:
            return "←";
        case core::pad::KEY_UP:
            return "↑";
        case core::pad::KEY_RIGHT:
            return "→";
        case core::pad::KEY_DOWN:
            return "↓";
        default:
            break;
    }
    if (virtual_key >= '0' && virtual_key <= '9') {
        const size_t at = virtual_key - '0';
        return DIGITS.substr(at, 1);
    }
    if (virtual_key >= 'A' && virtual_key <= 'Z') {
        // As the player's keyboard prints it (`use_printed_letters`).
        const auto p = printed();
        const uint8_t letter = p ? (*p)[virtual_key - 'A'] : virtual_key;
        const uint8_t at = uint8_t(letter - 'A');
        if (at >= LETTERS.size()) {
            return std::nullopt;
        }
        return LETTERS.substr(at, 1);
    }
    return std::nullopt;
}

std::optional<std::vector<std::string_view>> labels_for(const BoundKeys* bound, std::span<const PadControl> controls) {
    std::vector<std::string_view> labels;
    labels.reserve(controls.size());
    for (const PadControl control : controls) {
        std::optional<std::string_view> found;
        if (bound != nullptr) {
            for (const auto& [bound_to, keys] : *bound) {
                if (bound_to != control) {
                    continue;
                }
                for (const uint8_t key : keys) {
                    found = key_label(key);
                    if (found) {
                        break;
                    }
                }
                if (found) {
                    break;
                }
            }
        } else {
            found = key_label(fallback_key(control));
        }
        if (!found) {
            return std::nullopt;
        }
        labels.push_back(*found);
    }
    return labels;
}

std::optional<std::vector<std::string_view>> input_labels(std::span<const PadControl> controls) {
    const std::lock_guard lock(BOUND_LOCK);
    return labels_for(BOUND_KEYS ? &*BOUND_KEYS : nullptr, controls);
}

std::optional<std::vector<gfx::Contour<>>> label(std::span<const std::string_view> keys, const Glyphs& glyphs) {
    std::vector<std::string> rows;
    if (keys.size() == 4) {
        for (size_t i = 0; i < keys.size(); i += 2) {
            rows.emplace_back(std::string(keys[i]) + std::string(keys[i + 1]));
        }
    } else {
        std::string all;
        for (const auto key : keys) {
            all += key;
        }
        rows.push_back(std::move(all));
    }
    // Each row's contours, x from the row's start, y down from the first row's
    // baseline.
    std::vector<std::vector<gfx::Contour<EmPoint>>> placed;
    double down = 0.0;
    for (const std::string& row : rows) {
        std::vector<gfx::Contour<EmPoint>> contours;
        double pen = 0.0;
        size_t pos = 0;
        while (pos < row.size()) {
            const char32_t character = core::rust::next_char(row, pos);
            const Glyph* glyph = find_glyph(glyphs, character);
            if (glyph == nullptr) {
                return std::nullopt;
            }
            const auto place = [&](const EmPoint& p) { return EmPoint{p[0] + pen, down - p[1]}; };
            for (const auto& contour : glyph->contours) {
                contours.push_back(contour.map(place));
            }
            pen += glyph->advance_ems;
        }
        placed.push_back(std::move(contours));
        down += ROW_EMS;
    }
    std::vector<std::pair<double, double>> widths;
    std::vector<std::pair<double, double>> heights;
    for (const auto& row : placed) {
        widths.push_back(extent(row, 0));
    }
    for (const auto& row : placed) {
        heights.push_back(extent(row, 1));
    }
    double widest = 0.0;
    for (const auto& [low, high] : widths) {
        widest = std::fmax(widest, high - low);
    }
    double tallest_row = 0.0;
    for (const auto& [low, high] : heights) {
        tallest_row = std::fmax(tallest_row, high - low);
    }
    double top = std::numeric_limits<double>::max();
    double bottom = std::numeric_limits<double>::lowest();
    for (const auto& [a, b] : heights) {
        top = std::fmin(top, a);
        bottom = std::fmax(bottom, b);
    }
    if (!(widest > 0.0 && tallest_row > 0.0)) {
        return std::nullopt;
    }
    const double room = double(CELL_TWIPS - 2 * LABEL_MARGIN_TWIPS);
    const double scale = std::fmin(std::fmin(room / widest, room / (bottom - top)), TALLEST_ROW_TWIPS / tallest_row);
    const double middle = double(CELL_TWIPS) / 2.0;
    std::vector<gfx::Contour<>> contours;
    for (size_t i = 0; i < placed.size(); ++i) {
        const double low = widths[i].first;
        const double high = widths[i].second;
        const auto twips = [&](const EmPoint& p) {
            return gfx::Point{to_i32(std::round(middle + (p[0] - (low + high) / 2.0) * scale)),
                              to_i32(std::round(middle + (p[1] - (top + bottom) / 2.0) * scale))};
        };
        for (const auto& contour : placed[i]) {
            contours.push_back(contour.map(twips));
        }
    }
    return contours;
}

std::optional<uint32_t> icon_number(std::span<const uint8_t> name) {
    size_t underscore = name.size();
    for (size_t i = name.size(); i-- > 0;) {
        if (name[i] == '_') {
            underscore = i;
            break;
        }
    }
    if (underscore == name.size()) {
        return std::nullopt;
    }
    const auto digits = name.subspan(underscore + 1);
    if (digits.empty() || !all_digits(digits)) {
        return std::nullopt;
    }
    uint64_t value = 0;
    for (const uint8_t d : digits) {
        value = value * 10 + (d - '0');
        if (value > std::numeric_limits<uint32_t>::max()) {
            return std::nullopt;
        }
    }
    return uint32_t(value);
}

std::optional<std::span<const PadControl>> controls(uint32_t number) {
    for (const auto& [known, controls] : ICONS()) {
        if (known == number) {
            return std::span<const PadControl>(controls);
        }
    }
    return std::nullopt;
}

std::vector<std::pair<uint32_t, std::vector<PadControl>>> icons_table() {
    return ICONS();
}

std::expected<Icons, Refusal> read_icons(std::span<const uint8_t> bytes) {
    auto movie = gfx::Movie::parse(bytes);
    if (!movie) {
        return std::unexpected(Refusal::NotIconMovie);
    }
    // The class table first: it alone tells most movies apart. The first class
    // of each known number names that icon's sprite.
    std::unordered_set<uint32_t> numbers;
    std::unordered_map<uint16_t, uint32_t> wanted;
    const auto classes = movie->classes();
    if (!classes) {
        return std::unexpected(Refusal::NotIconMovie);
    }
    for (const auto& [sprite, name] : *classes) {
        const auto number = icon_number(name);
        if (!number || !controls(*number)) {
            continue;
        }
        if (numbers.insert(*number).second) {
            wanted.emplace(sprite, *number);
        }
    }
    const auto has_icon = [&](PadControl button) {
        for (const auto& [number, controls] : ICONS()) {
            if (controls.size() == 1 && controls[0] == button && numbers.contains(number)) {
                return true;
            }
        }
        return false;
    };
    if (numbers.size() < FEWEST_ICONS || !std::all_of(FACE_BUTTONS.begin(), FACE_BUTTONS.end(), has_icon)) {
        return std::unexpected(Refusal::NotIconMovie);
    }
    if (movie->defines_buttons()) {
        return std::unexpected(Refusal::Unreadable);
    }
    const auto sprites = movie->sprites();
    if (!sprites) {
        return std::unexpected(Refusal::Unreadable);
    }
    const auto timeline = movie->timeline();
    if (!timeline) {
        return std::unexpected(Refusal::Unreadable);
    }
    const auto used = uses(*sprites, *timeline);
    if (!used) {
        return std::unexpected(Refusal::Unreadable);
    }
    std::vector<std::pair<uint32_t, std::vector<uint16_t>>> icons;
    for (const gfx::Sprite& sprite : *sprites) {
        const auto it = wanted.find(sprite.id);
        if (it == wanted.end()) {
            continue;
        }
        const uint32_t number = it->second;
        wanted.erase(it);
        auto shapes = still_shapes(sprite);
        if (!shapes) {
            continue;
        }
        icons.emplace_back(number, std::move(*shapes));
    }
    const auto drawable = std::count_if(icons.begin(), icons.end(), [](const auto& icon) { return icon.second.size() >= 2; });
    if (size_t(drawable) < FEWEST_ICONS) {
        return std::unexpected(Refusal::NotIconMovie);
    }
    const auto& definitions = movie->shape_counts();
    std::erase_if(icons, [&](const auto& icon) {
        return !std::all_of(icon.second.begin(), icon.second.end(), [&](uint16_t shape) {
            const auto u = used->find(shape);
            const auto d = definitions.find(shape);
            return u != used->end() && u->second == 1 && d != definitions.end() && d->second == 1;
        });
    });
    return Icons{std::move(*movie), std::move(icons)};
}

}  // namespace detail

bool use_printed_letters(const std::array<uint8_t, 26>& letters) {
    const std::lock_guard lock(PRINTED_LOCK);
    if (PRINTED) {
        return false;
    }
    PRINTED = letters;
    return true;
}

bool use_bound_keys(BoundKeys keys) {
    const std::lock_guard lock(BOUND_LOCK);
    if (BOUND_KEYS) {
        return false;
    }
    BOUND_KEYS = std::move(keys);
    return true;
}

Redrawn redraw(Style style, std::span<const uint8_t> movie, const GlyphFn& glyph) {
    switch (style) {
        case Style::KeyCaps:
            return key_caps(movie, glyph);
        case Style::PlayStation:
            return playstation(movie, glyph);
    }
    return std::unexpected(Refusal::NotIconMovie);
}

Redrawn key_caps(std::span<const uint8_t> bytes, const GlyphFn& glyph) {
    auto read = detail::read_icons(bytes);
    if (!read) {
        return std::unexpected(read.error());
    }
    auto& [movie, icons] = *read;
    // The font is asked for each character once.
    std::unordered_set<char32_t> asked;
    Glyphs glyphs;
    for (const auto& [number, shapes] : icons) {
        const auto controls = detail::controls(number);
        if (!controls) {
            continue;
        }
        const auto labels = detail::input_labels(*controls);
        if (!labels) {
            continue;
        }
        for (const std::string_view text : *labels) {
            size_t pos = 0;
            while (pos < text.size()) {
                const char32_t character = core::rust::next_char(text, pos);
                if (asked.insert(character).second) {
                    if (auto found = glyph(character)) {
                        glyphs.insert_or_assign(character, std::move(*found));
                    }
                }
            }
        }
    }
    std::vector<gfx::ShapeBody> bodies;
    for (const auto& [number, shapes] : icons) {
        // The back shape becomes the cap, the next one the label, and any
        // further ones nothing.
        if (shapes.size() < 2) {
            continue;
        }
        const uint16_t back = shapes[0];
        const uint16_t front = shapes[1];
        const auto controls = detail::controls(number);
        if (!controls) {
            continue;
        }
        const auto keys = detail::input_labels(*controls);
        if (!keys) {
            continue;
        }
        const auto drawn = detail::label(*keys, glyphs);
        if (!drawn) {
            continue;
        }
        auto label = gfx::shape(front, BLACK, *drawn);
        if (!label) {
            continue;
        }
        // Fill style 0, as the title's own shapes have it: with the cap's
        // colour as style 1, the first screen stayed black in one run.
        const std::array<gfx::Contour<>, 1> caps = {cap()};
        auto back_body = gfx::shape(back, WHITE, caps);
        if (!back_body) {
            return std::unexpected(Refusal::Unreadable);
        }
        bodies.push_back(std::move(*back_body));
        bodies.push_back(std::move(*label));
        for (size_t i = 2; i < shapes.size(); ++i) {
            auto body = gfx::shape(shapes[i], BLACK, {});
            if (!body) {
                return std::unexpected(Refusal::Unreadable);
            }
            bodies.push_back(std::move(*body));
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
