// The prompts part of game-dump: key caps, PlayStation symbols, the font and
// the hook, on generated movies, as the Rust twin
// (crates/larp-game/examples/game-dump/prompts_dump.rs, font_dump.rs and
// hook_dump.rs) does. Every random draw happens in the order the Rust code
// makes it, each as a statement of its own.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "game-dump.hpp"
#include "larp/core/pad.hpp"
#include "larp/core/rust.hpp"
#include "larp/formats/gfx.hpp"
#include "larp/game/font.hpp"
#include "larp/game/hook.hpp"
#include "larp/game/prompts.hpp"

namespace gfx = larp::formats::gfx;
namespace pad = larp::core::pad;
namespace rust = larp::core::rust;
namespace prompts = larp::game::prompts;
namespace detail = larp::game::prompts::detail;
namespace hook = larp::game::prompts::hook;
namespace hd = larp::game::prompts::hook::detail;
namespace font = larp::game::prompts::font;

namespace dump {
namespace {

using prompts::EmPoint;
using prompts::Glyph;
using prompts::PadControl;

// ---- the movies the tests of the module build by hand ------------------------

constexpr uint16_t END = 0;
constexpr uint16_t SHOW_FRAME = 1;
constexpr uint16_t PLACE_OBJECT_2 = 26;
constexpr uint16_t DEFINE_SHAPE_3 = 32;
constexpr uint16_t DEFINE_SPRITE = 39;
constexpr uint16_t PLACE_OBJECT_3 = 70;
constexpr uint16_t SYMBOL_CLASS = 76;
constexpr uint16_t FIRST_SPRITE = 60000;

void le16(Bytes& out, uint16_t v) {
    out.push_back(uint8_t(v));
    out.push_back(uint8_t(v >> 8));
}

void le32(Bytes& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(uint8_t(v >> (8 * i)));
    }
}

void append(Bytes& out, const Bytes& more) {
    out.insert(out.end(), more.begin(), more.end());
}

Bytes tag(uint16_t code, const Bytes& body) {
    Bytes bytes;
    le16(bytes, uint16_t((code << 6) | 0x3F));
    le32(bytes, uint32_t(body.size()));
    append(bytes, body);
    return bytes;
}

Bytes place(uint16_t depth, uint16_t shape) {
    Bytes body = {0b110};
    le16(body, depth);
    le16(body, shape);
    return tag(PLACE_OBJECT_2, body);
}

Bytes mask(uint16_t depth, uint16_t shape) {
    Bytes body = {0x46};
    le16(body, depth);
    le16(body, shape);
    return tag(PLACE_OBJECT_2, body);
}

Bytes picture(uint16_t id) {
    Bytes out;
    le16(out, id);
    out.push_back(0xAB);
    out.push_back(0xCD);
    return out;
}

using Sprite = std::pair<uint16_t, std::vector<Bytes>>;
using Class = std::pair<uint16_t, std::string>;

Bytes movie(const std::vector<uint16_t>& shapes, const std::vector<Sprite>& sprites,
            const std::vector<Class>& classes) {
    Bytes bytes = {'G', 'F', 'X', 0x0b, 0, 0, 0, 0, 0, 0, 0x1e, 0x01, 0};
    for (uint16_t shape : shapes) {
        append(bytes, tag(DEFINE_SHAPE_3, picture(shape)));
    }
    for (const auto& [id, own] : sprites) {
        Bytes body;
        le16(body, id);
        body.push_back(0);
        body.push_back(0);
        for (const Bytes& piece : own) {
            append(body, piece);
        }
        append(body, tag(END, {}));
        append(bytes, tag(DEFINE_SPRITE, body));
    }
    Bytes table;
    le16(table, uint16_t(classes.size()));
    for (const auto& [id, name] : classes) {
        le16(table, id);
        table.insert(table.end(), name.begin(), name.end());
        table.push_back(0);
    }
    append(bytes, tag(SYMBOL_CLASS, table));
    append(bytes, tag(END, {}));
    const uint32_t len = uint32_t(bytes.size());
    for (int i = 0; i < 4; ++i) {
        bytes[4 + size_t(i)] = uint8_t(len >> (8 * i));
    }
    return bytes;
}

using Icon = std::pair<uint32_t, std::vector<uint16_t>>;

struct Parts {
    std::vector<uint16_t> shapes;
    std::vector<Sprite> sprites;
    std::vector<Class> classes;
    Bytes movie() const { return dump::movie(shapes, sprites, classes); }
};

Parts parts(const std::vector<Icon>& icons) {
    Parts p;
    for (const auto& [number, shapes] : icons) {
        p.shapes.insert(p.shapes.end(), shapes.begin(), shapes.end());
    }
    std::sort(p.shapes.begin(), p.shapes.end());
    p.shapes.erase(std::unique(p.shapes.begin(), p.shapes.end()), p.shapes.end());
    for (size_t index = 0; index < icons.size(); ++index) {
        const uint16_t sprite = uint16_t(FIRST_SPRITE + index);
        std::vector<Bytes> placed;
        uint16_t depth = 1;
        for (uint16_t shape : icons[index].second) {
            placed.push_back(place(depth++, shape));
        }
        p.sprites.push_back({sprite, placed});
        p.classes.push_back({sprite, "icon_" + std::to_string(icons[index].first)});
    }
    return p;
}

// ---- generators ---------------------------------------------------------------

double value(Rng& rng) {
    return (double(rng.below(2001)) - 500.0) / 1000.0;
}

EmPoint em_point(Rng& rng) {
    const double x = value(rng);
    const double y = value(rng);
    return {x, y};
}

// A glyph of `character` made from the seed alone, so that the order the
// characters are asked in does not matter; nullopt for `absent` in 1000.
std::optional<Glyph> glyph_for(uint64_t seed, char32_t character, uint64_t absent) {
    Rng rng{(seed ^ (uint64_t(character) * 0x9E3779B97F4A7C15ull)) | 1};
    rng.next();
    rng.next();
    if (rng.below(1000) < absent) {
        return std::nullopt;
    }
    const uint64_t count = 1 + rng.below(3);
    Glyph glyph;
    for (uint64_t c = 0; c < count; ++c) {
        gfx::Contour<EmPoint> contour;
        contour.start = em_point(rng);
        const uint64_t edges_count = 3 + rng.below(5);
        for (uint64_t e = 0; e < edges_count; ++e) {
            if (rng.below(3) == 0) {
                const EmPoint control = em_point(rng);
                const EmPoint to = em_point(rng);
                contour.edges.push_back(gfx::Edge<EmPoint>::curve(control, to));
            } else {
                const EmPoint to = em_point(rng);
                contour.edges.push_back(gfx::Edge<EmPoint>::line(to));
            }
        }
        if (rng.below(2) == 0) {
            contour.edges.push_back(gfx::Edge<EmPoint>::line(contour.start));
        }
        glyph.contours.push_back(std::move(contour));
    }
    glyph.advance_ems = double(rng.below(1000)) / 1000.0 + 0.2;
    return glyph;
}

std::vector<Icon> icon_set(Rng& rng) {
    std::vector<Icon> icons;
    for (const auto& [number, controls] : detail::icons_table()) {
        if (rng.below(30) == 0) {
            continue;
        }
        const uint16_t first = uint16_t(100 * number);
        uint16_t count;
        switch (rng.below(40)) {
            case 0:
                count = 2;
                break;
            case 1:
                count = 4;
                break;
            case 2:
                count = 1;
                break;
            default:
                count = 3;
                break;
        }
        std::vector<uint16_t> shapes;
        for (uint16_t i = 0; i < count; ++i) {
            shapes.push_back(uint16_t(first + i));
        }
        icons.push_back({number, shapes});
    }
    if (rng.below(4) == 0) {
        icons.push_back({3, {1, 2}});
    }
    if (rng.below(10) == 0 && icons.size() >= 2) {
        const size_t a = size_t(rng.below(icons.size()));
        const size_t b = size_t(rng.below(icons.size()));
        const uint16_t shape = icons[b].second[0];
        icons[a].second[0] = shape;
    }
    return icons;
}

gfx::Contour<> rect(int32_t left, int32_t top, int32_t right, int32_t bottom) {
    gfx::Contour<> c;
    c.start = {left, top};
    c.edges.push_back(gfx::Edge<>::line({right, top}));
    c.edges.push_back(gfx::Edge<>::line({right, bottom}));
    c.edges.push_back(gfx::Edge<>::line({left, bottom}));
    c.edges.push_back(gfx::Edge<>::line({left, top}));
    return c;
}

bool is_trigger(uint32_t number) {
    const auto found = detail::controls(number);
    return found && found->size() == 1 &&
           ((*found)[0] == PadControl::LeftTrigger || (*found)[0] == PadControl::RightTrigger);
}

std::array<uint8_t, 4> random_rgba(Rng& rng) {
    const uint8_t r = uint8_t(rng.next());
    const uint8_t g = uint8_t(rng.next());
    const uint8_t b = uint8_t(rng.next());
    uint8_t a;
    if (rng.below(8) == 0) {
        a = uint8_t(rng.next());
    } else {
        a = 255;
    }
    return {r, g, b, a};
}

// A movie of the fixtures' shape, its shapes drawn: like the title's (a frame
// filling the cell, a shape, then the letter) or at random.
std::pair<std::vector<Icon>, Bytes> icon_movie_case(Rng& rng) {
    std::vector<Icon> icons = icon_set(rng);
    Parts p = parts(icons);
    switch (rng.below(14)) {
        case 0:
            if (!p.sprites.empty()) {
                p.sprites[0].second.insert(p.sprites[0].second.begin(), mask(5, 7777));
            }
            break;
        case 1:
            if (!p.classes.empty()) {
                const Class first = p.classes[0];
                p.classes.push_back(first);
            }
            break;
        case 2:
            if (!p.sprites.empty()) {
                p.sprites[0].second.push_back(tag(PLACE_OBJECT_3, {0b110, 9, 0, 1, 0}));
            }
            break;
        case 3:
            p.classes.clear();
            break;
        case 4:
            if (!p.shapes.empty()) {
                const uint16_t shape = p.shapes[0];
                p.shapes.push_back(shape);
            }
            break;
        case 5:
            if (!p.sprites.empty()) {
                p.sprites[0].second.push_back(tag(SHOW_FRAME, {}));
                p.sprites[0].second.push_back(place(3, 8888));
            }
            break;
        default:
            break;
    }
    Bytes fixture = p.movie();
    const auto parsed = gfx::Movie::parse(fixture);
    if (!parsed) {
        return {icons, fixture};
    }
    std::vector<gfx::ShapeBody> bodies;
    std::set<uint16_t> seen;
    for (const auto& [number, shapes] : icons) {
        const bool title_like = rng.below(2) == 0;
        for (size_t index = 0; index < shapes.size(); ++index) {
            const uint16_t shape = shapes[index];
            std::array<uint8_t, 4> rgba;
            std::array<int32_t, 4> rectangle;
            if (title_like) {
                std::array<int32_t, 4> next, front;
                if (is_trigger(number)) {
                    next = {300, 320, 600, 960};
                    front = {680, 320, 980, 960};
                } else {
                    next = {200, 200, 1080, 1080};
                    front = {440, 320, 840, 960};
                }
                if (index == 0) {
                    rgba = {0xFF, 0xFF, 0xFF, 0xFF};
                    rectangle = {0, 0, 1280, 1280};
                } else if (index == 1) {
                    rgba = {10, 20, 30, 0xFF};
                    rectangle = next;
                } else {
                    rgba = {10, 20, 30, 0xFF};
                    rectangle = front;
                }
            } else {
                rgba = random_rgba(rng);
                const int32_t left = int32_t(rng.below(600));
                const int32_t top = int32_t(rng.below(600));
                const int32_t right = left + 1 + int32_t(rng.below(1400));
                const int32_t bottom = top + 1 + int32_t(rng.below(1400));
                rectangle = {left, top, right, bottom};
            }
            if (!seen.insert(shape).second) {
                continue;
            }
            const std::array<gfx::Contour<>, 1> contours = {
                rect(rectangle[0], rectangle[1], rectangle[2], rectangle[3])};
            if (auto body = gfx::shape(shape, rgba, contours)) {
                bodies.push_back(std::move(*body));
            }
        }
    }
    if (auto made = parsed->replace_shapes(bodies)) {
        return {icons, std::move(*made)};
    }
    return {icons, fixture};
}

// ---- printing ------------------------------------------------------------------

std::string em(const EmPoint& p) {
    return "(" + f64text(p[0]) + "," + f64text(p[1]) + ")";
}

std::string glyph_text(const std::optional<Glyph>& glyph) {
    if (!glyph) {
        return "None";
    }
    std::string out = "Glyph adv " + f64text(glyph->advance_ems);
    for (const auto& contour : glyph->contours) {
        out += " [" + em(contour.start);
        for (const auto& edge : contour.edges) {
            if (edge.kind == gfx::Edge<EmPoint>::Kind::Line) {
                out += " L" + em(edge.to);
            } else {
                out += " Q" + em(edge.control) + em(edge.to);
            }
        }
        out += "]";
    }
    return out;
}

std::string twip(const gfx::Point& p) {
    return "(" + std::to_string(p.x) + "," + std::to_string(p.y) + ")";
}

std::string twips(const std::optional<std::vector<gfx::Contour<>>>& contours) {
    if (!contours) {
        return "None";
    }
    std::string out = "Some";
    for (const auto& contour : *contours) {
        out += " [" + twip(contour.start);
        for (const auto& edge : contour.edges) {
            if (edge.kind == gfx::Edge<>::Kind::Line) {
                out += " L" + twip(edge.to);
            } else {
                out += " Q" + twip(edge.control) + twip(edge.to);
            }
        }
        out += "]";
    }
    return out;
}

std::string control_names(std::span<const PadControl> controls) {
    std::string out = "[";
    for (size_t i = 0; i < controls.size(); ++i) {
        out += i ? ", " : "";
        out += pad::name(controls[i]);
    }
    return out + "]";
}

template <class T>
std::string list(const std::vector<T>& items) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) {
        out += i ? ", " : "";
        out += std::to_string(int64_t(items[i]));
    }
    return out + "]";
}

std::string names(const std::optional<std::vector<std::string_view>>& found) {
    if (!found) {
        return "None";
    }
    std::string out = "Some([";
    for (size_t i = 0; i < found->size(); ++i) {
        out += i ? ", " : "";
        out += rust::debug_str((*found)[i]);
    }
    return out + "])";
}

std::string strings(const std::vector<std::string_view>& items) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) {
        out += i ? ", " : "";
        out += rust::debug_str(items[i]);
    }
    return out + "]";
}

std::string result_text(const prompts::Redrawn& result) {
    if (result) {
        return "Ok " + std::to_string(result->size()) + " " + hex16(fnv(*result));
    }
    switch (result.error()) {
        case prompts::Refusal::NotIconMovie:
            return "Err(NotIconMovie)";
        case prompts::Refusal::Unreadable:
            return "Err(Unreadable)";
        case prompts::Refusal::NothingDrawn:
            return "Err(NothingDrawn)";
    }
    return {};
}

std::vector<PadControl> all_controls() {
    std::vector<PadControl> all;
    for (const auto& [number, controls] : detail::icons_table()) {
        for (PadControl control : controls) {
            if (std::find(all.begin(), all.end(), control) == all.end()) {
                all.push_back(control);
            }
        }
    }
    return all;
}

constexpr uint8_t KEYS[20] = {0x01, 0x02, 0x04, 0x05, 0x06, 0x08, 0x09, 0x0D, 0x10, 0x11,
                              0x12, 0x1B, 0x20, 0x25, 0x26, 0x27, 0x28, 0x30, 0x39, 0x41};

uint8_t random_key(Rng& rng) {
    if (rng.below(3) == 0) {
        return uint8_t(rng.next());
    }
    if (rng.below(2) == 0) {
        return uint8_t(0x41 + rng.below(26));
    }
    return KEYS[rng.below(20)];
}

std::vector<char32_t> characters(std::string_view text) {
    std::vector<char32_t> out;
    for (size_t i = 0; i < text.size();) {
        const uint8_t b = uint8_t(text[i]);
        const size_t n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
        char32_t c = n == 1 ? b : char32_t(b & (0xFF >> (n + 1)));
        for (size_t k = 1; k < n; ++k) {
            c = (c << 6) | (uint8_t(text[i + k]) & 0x3F);
        }
        out.push_back(c);
        i += n;
    }
    return out;
}

std::string hex_upper(uint64_t v, int min_digits) {
    char text[32];
    std::snprintf(text, sizeof text, "%0*llX", min_digits, (unsigned long long)v);
    return text;
}

std::string hex_lower(uint64_t v) {
    char text[32];
    std::snprintf(text, sizeof text, "%llx", (unsigned long long)v);
    return text;
}

std::string name_list(const std::optional<std::span<const PadControl>>& found) {
    return found ? "Some(" + control_names(*found) + ")" : "None";
}

}  // namespace

void run_prompts(uint64_t seed, uint64_t count) {
    Rng rng{seed | 1};
    const auto table = detail::icons_table();
    line("icons " + std::to_string(table.size()));
    for (const auto& [number, controls] : table) {
        line("icon " + std::to_string(number) + " " + control_names(controls));
    }
    for (uint32_t number = 0; number < 300; ++number) {
        const auto found = detail::controls(number);
        if (found || number < 3) {
            line("controls " + std::to_string(number) + " " + name_list(found));
        }
    }
    const auto key_text = [](uint8_t key) {
        const auto label = detail::key_label(key);
        return label ? "Some(" + rust::debug_str(*label) + ")" : std::string("None");
    };
    for (int key = 0; key <= 255; ++key) {
        line("key " + std::to_string(key) + " " + key_text(uint8_t(key)));
    }
    const std::vector<PadControl> all = all_controls();
    line("before: " + std::to_string(all.size()));
    for (PadControl control : all) {
        const PadControl one[1] = {control};
        line("input_labels " + std::string(pad::name(control)) + " " + names(detail::input_labels(one)));
    }
    std::array<uint8_t, 26> printed{};
    for (size_t at = 0; at < 26; ++at) {
        if (rng.below(4) == 0) {
            printed[at] = uint8_t(rng.next());
        } else {
            printed[at] = uint8_t('A' + rng.below(26));
        }
    }
    prompts::BoundKeys bound;
    for (PadControl control : all) {
        const uint64_t entries = rng.below(3);
        for (uint64_t e = 0; e < entries; ++e) {
            const uint64_t keys_count = rng.below(4);
            std::vector<uint8_t> keys;
            for (uint64_t k = 0; k < keys_count; ++k) {
                keys.push_back(random_key(rng));
            }
            bound.push_back({control, keys});
        }
    }
    {
        std::string text = "[";
        for (size_t i = 0; i < printed.size(); ++i) {
            text += (i ? ", " : "") + std::to_string(printed[i]);
        }
        line("printed " + text + "]");
        text = "[";
        for (size_t i = 0; i < bound.size(); ++i) {
            text += (i ? ", (" : "(") + std::string(pad::name(bound[i].first)) + ", " + list(bound[i].second) + ")";
        }
        line("bound " + text + "]");
    }
    const auto yes = [](bool b) { return std::string(b ? "true" : "false"); };
    line("use_printed " + yes(prompts::use_printed_letters(printed)));
    std::array<uint8_t, 26> plain;
    plain.fill('A');
    line("use_printed " + yes(prompts::use_printed_letters(plain)));
    for (int key = 0; key <= 255; ++key) {
        if (key >= 0x41 && key <= 0x5A) {
            line("key " + std::to_string(key) + " " + key_text(uint8_t(key)));
        }
    }
    for (PadControl control : all) {
        const PadControl one[1] = {control};
        line("labels_for " + std::string(pad::name(control)) + " " + names(detail::labels_for(&bound, one)));
        line("labels_for " + std::string(pad::name(control)) + " " + names(detail::labels_for(nullptr, one)));
    }
    line("use_bound " + yes(prompts::use_bound_keys(bound)));
    line("use_bound " + yes(prompts::use_bound_keys({})));
    for (const auto& [number, controls] : table) {
        line("input_labels " + std::to_string(number) + " " + names(detail::input_labels(controls)));
    }
    for (uint64_t c = 0; c < count; ++c) {
        line("case " + std::to_string(c));
        const uint64_t gseed = rng.next();
        static constexpr uint64_t ABSENT[] = {0, 0, 0, 200, 1000};
        const uint64_t absent = ABSENT[rng.below(5)];
        Bytes name;
        const auto text_bytes = [&](const std::string& s) { name.assign(s.begin(), s.end()); };
        switch (rng.below(5)) {
            case 0:
                text_bytes("icon_" + std::to_string(rng.below(400)));
                break;
            case 1:
                text_bytes("a_b_" + std::to_string(rng.next()));
                break;
            case 2: {
                const size_t len = size_t(rng.below(8));
                for (size_t i = 0; i < len; ++i) {
                    name.push_back(uint8_t("_0123456789ab"[rng.below(13)]));
                }
                break;
            }
            case 3:
                text_bytes("icon_");
                break;
            default: {
                const size_t len = size_t(rng.below(6));
                name = rng.bytes(len);
                break;
            }
        }
        {
            const auto number = detail::icon_number(name);
            line("  icon_number " + list(name) + " " + (number ? "Some(" + std::to_string(*number) + ")" : "None"));
        }
        const uint64_t key_count = 1 + rng.below(4);
        std::vector<std::string_view> keys;
        for (uint64_t k = 0; k < key_count; ++k) {
            const uint8_t key = random_key(rng);
            if (const auto text = detail::key_label(key)) {
                keys.push_back(*text);
            }
        }
        detail::Glyphs glyphs;
        for (std::string_view key : keys) {
            for (char32_t ch : characters(key)) {
                if (auto glyph = glyph_for(gseed, ch, absent)) {
                    glyphs.insert_or_assign(ch, std::move(*glyph));
                }
            }
        }
        line("  label " + strings(keys) + " " + twips(detail::label(keys, glyphs)));
        const auto [icons, bytes] = icon_movie_case(rng);
        line("  movie " + std::to_string(bytes.size()) + " icons " + std::to_string(icons.size()) + " hash " +
             hex16(fnv(bytes)));
        const prompts::GlyphFn glyph = [&](char32_t ch) { return glyph_for(gseed, ch, absent); };
        line("  key_caps " + result_text(prompts::key_caps(bytes, glyph)));
        line("  playstation " + result_text(prompts::playstation(bytes, glyph)));
        if (rng.below(4) == 0 && !bytes.empty()) {
            Bytes damaged = bytes;
            const size_t at = size_t(rng.below(damaged.size()));
            damaged[at] ^= uint8_t(1u << rng.below(8));
            line("  damaged key_caps " + result_text(prompts::key_caps(damaged, glyph)));
            line("  damaged playstation " + result_text(prompts::playstation(damaged, glyph)));
        }
    }
}

// ---- font ----------------------------------------------------------------------

namespace {

Bytes fixed_point(Rng& rng) {
    const int32_t x = int32_t(rng.below(1 << 26)) - (1 << 25);
    const int32_t y = int32_t(rng.below(1 << 26)) - (1 << 25);
    Bytes bytes;
    le32(bytes, uint32_t(x));
    le32(bytes, uint32_t(y));
    return bytes;
}

Bytes outline(Rng& rng) {
    Bytes bytes;
    const uint64_t polygons = rng.below(4);
    for (uint64_t p = 0; p < polygons; ++p) {
        Bytes body;
        const uint64_t curves = rng.below(4);
        for (uint64_t c = 0; c < curves; ++c) {
            uint16_t kind;
            if (rng.below(8) == 0) {
                kind = 3;
            } else {
                kind = uint16_t(1 + rng.below(2));
            }
            const uint16_t points = uint16_t(rng.below(5));
            le16(body, kind);
            le16(body, points);
            for (uint16_t i = 0; i < points; ++i) {
                append(body, fixed_point(rng));
            }
        }
        uint32_t size = uint32_t(16 + body.size());
        switch (rng.below(8)) {
            case 0:
                size += 1 + uint32_t(rng.below(8));
                break;
            case 1: {
                const uint32_t less = 1 + uint32_t(rng.below(8));
                size = size > less ? size - less : 0;
                break;
            }
            default:
                break;
        }
        le32(bytes, size);
        le32(bytes, 24);
        append(bytes, fixed_point(rng));
        append(bytes, body);
    }
    switch (rng.below(6)) {
        case 0: {
            const size_t cut = size_t(rng.below(bytes.size() + 1));
            bytes.resize(bytes.size() - cut);
            break;
        }
        case 1:
            if (!bytes.empty()) {
                const size_t at = size_t(rng.below(bytes.size()));
                bytes[at] ^= uint8_t(1u << rng.below(8));
            }
            break;
        default:
            break;
    }
    return bytes;
}

}  // namespace

void run_font(uint64_t seed, uint64_t count) {
    Rng rng{seed | 1};
    const font::Fonts fonts = font::Fonts::open();
    for (int key = 0; key <= 255; ++key) {
        if (const auto text = detail::key_label(uint8_t(key))) {
            for (char32_t c : characters(*text)) {
                line("glyph U+" + hex_upper(c, 4) + " " + glyph_text(fonts.glyph(c)));
            }
        }
    }
    for (uint64_t k = 0; k < count; ++k) {
        uint32_t code;
        switch (rng.below(5)) {
            case 0:
                code = 0x20 + uint32_t(rng.below(0x5F));
                break;
            case 1:
                code = 0x2190 + uint32_t(rng.below(0x70));
                break;
            case 2:
                code = 0x2300 + uint32_t(rng.below(0x100));
                break;
            case 3:
                code = uint32_t(rng.below(0x3000));
                break;
            default:
                code = 0x1F000 + uint32_t(rng.below(0x800));
                break;
        }
        if (code < 0xD800 || code > 0xDFFF) {
            line("glyph U+" + hex_upper(code, 4) + " " + glyph_text(fonts.glyph(code)));
        }
        const Bytes bytes = outline(rng);
        std::optional<Glyph> found;
        if (auto contours = font::contours(bytes)) {
            found = Glyph{std::move(*contours), 0.0};
        }
        line("contours " + std::to_string(bytes.size()) + " " + glyph_text(found));
    }
}

// ---- hook ----------------------------------------------------------------------

namespace {

std::optional<Bytes> ANSWER;
size_t FLAG = 0;

// A UI runtime string holding `text`: its block is aligned, and the flag bits
// are set.
hd::UiString block(const Bytes& text) {
    const size_t words = (12 + text.size() + 1 + 3) / 4;
    uint32_t* memory = new uint32_t[words]();
    auto* base = reinterpret_cast<uint8_t*>(memory);
    if (!text.empty()) {
        std::memcpy(base + 12, text.data(), text.size());
    }
    return hd::UiString{reinterpret_cast<size_t>(base) | FLAG};
}

void fake_build(void*, hd::UiString* out, const hd::Location*) {
    hd::UiString string{0};
    if (ANSWER) {
        string = block(*ANSWER);
    }
    *out = string;
}

void fake_assign(hd::UiString* out, const char* text) {
    const size_t len = std::strlen(text);
    *out = block(Bytes(reinterpret_cast<const uint8_t*>(text), reinterpret_cast<const uint8_t*>(text) + len));
}

std::string parse_text(const std::optional<hd::InMemory>& parsed) {
    if (!parsed) {
        return "None";
    }
    return "Some(InMemory { address: " + std::to_string(parsed->address) + ", len: " + std::to_string(parsed->len) +
           ", tag: " + rust::debug_str(parsed->tag) + " })";
}

std::string random_text(Rng& rng) {
    std::string address;
    switch (rng.below(6)) {
        case 0:
            address = hex_lower(rng.next());
            break;
        case 1:
            address = hex_upper(rng.below(uint64_t(1) << 40), 1);
            break;
        case 2:
            address = "0";
            break;
        case 3:
            address = "+" + hex_lower(rng.below(1 << 20) + 1);
            break;
        case 4:
            address = "zz";
            break;
        default:
            break;
    }
    std::string len;
    switch (rng.below(8)) {
        case 0:
            len = std::to_string(rng.below(20));
            break;
        case 1:
            len = "8";
            break;
        case 2:
            len = "262144";
            break;
        case 3:
            len = "262145";
            break;
        case 4:
            len = std::to_string(rng.below(30000));
            break;
        case 5:
            len = "-5";
            break;
        case 6:
            len = "x";
            break;
        default:
            len = "+" + std::to_string(rng.below(30000));
            break;
    }
    static constexpr const char* TAGS[] = {"a", "b:c", "", "darner:x"};
    const std::string tag = TAGS[rng.below(4)];
    switch (rng.below(8)) {
        case 0:
            return "memory:$" + address + "," + len;
        case 1:
            return "memory:" + address + "," + len + ",0:" + tag;
        case 2:
            return "memory:$" + address + "," + len + ",0,5:" + tag;
        case 3:
            return "memory:$" + address + ":" + tag;
        default:
            return "memory:$" + address + "," + len + ",0:" + tag;
    }
}

Bytes bytes_of(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

Bytes memory_text(const Bytes& bytes, const std::string& tag, uint64_t variant) {
    const uint64_t address = reinterpret_cast<uint64_t>(bytes.data());
    const size_t len = bytes.size();
    switch (variant) {
        case 0:
            return bytes_of("memory:$" + hex_upper(address, 16) + "," + std::to_string(len + 1) + ",0:" + tag);
        case 1:
            return bytes_of("memory:$0," + std::to_string(len) + ",0:" + tag);
        case 2:
            return bytes_of("memory:$" + hex_lower(address) + "," + std::to_string(len) + ",7:" + tag);
        case 3: {
            Bytes text = bytes_of("memory:$" + hex_upper(address, 16) + "," + std::to_string(len) + ",0:" + tag);
            text.push_back(0xFF);
            return text;
        }
        case 4:
            return {};
        case 5:
            return Bytes(600, 'x');
        case 6:
            return bytes_of("memory:$" + hex_upper(address + 1, 16) + "," + std::to_string(len) + ",0:" + tag);
        default:
            return bytes_of("memory:$" + hex_upper(address, 16) + "," + std::to_string(len) + ",0:" + tag);
    }
}

std::string describe(hd::UiString out, const std::vector<Bytes>& buffers) {
    const auto text = hd::read_text(out);
    if (!text) {
        return "None";
    }
    const auto memory = hd::parse_in_memory(*text);
    if (!memory) {
        return "Some(" + rust::debug_str(*text) + ")";
    }
    for (size_t index = 0; index < buffers.size(); ++index) {
        if (reinterpret_cast<size_t>(buffers[index].data()) == memory->address) {
            return "memory store " + std::to_string(index) + " len " + std::to_string(memory->len) + " tag " +
                   rust::debug_str(memory->tag);
        }
    }
    for (size_t index = 0; index < buffers.size(); ++index) {
        const size_t start = reinterpret_cast<size_t>(buffers[index].data());
        if (memory->address > start && memory->address < start + buffers[index].size()) {
            return "memory inside " + std::to_string(index) + " +" + std::to_string(memory->address - start) +
                   " len " + std::to_string(memory->len) + " tag " + rust::debug_str(memory->tag);
        }
    }
    const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(memory->address), memory->len);
    return "memory copy len " + std::to_string(memory->len) + " hash " + hex16(fnv(bytes)) + " tag " +
           rust::debug_str(memory->tag);
}

}  // namespace

void run_hook(uint64_t seed, uint64_t count) {
    Rng rng{seed | 1};
    for (uint64_t k = 0; k < std::min<uint64_t>(count, 40); ++k) {
        const std::string text = random_text(rng);
        line("parse " + rust::debug_str(text) + " " + parse_text(hd::parse_in_memory(text)));
    }
    std::vector<Bytes> buffers;
    const uint64_t movies = 2 + rng.below(3);
    for (uint64_t m = 0; m < movies; ++m) {
        buffers.push_back(icon_movie_case(rng).second);
    }
    buffers.push_back(rng.bytes(40));
    Bytes header = {'G', 'F', 'X', 0x0b};
    le32(header, 30);
    append(header, rng.bytes(22));
    buffers.push_back(header);
    for (size_t index = 0; index < buffers.size(); ++index) {
        line("buffer " + std::to_string(index) + " len " + std::to_string(buffers[index].size()) + " hash " +
             hex16(fnv(buffers[index])));
    }
    static const std::string TAGS[] = {"a", "b", "c", "d"};
    {
        hd::UiString out{0};
        const hd::Location location{0, hd::UiString{0}};
        hd::movie_address(nullptr, &out, &location);
        line("before " + std::to_string(out.value));
    }
    prompts::Style style;
    if (rng.below(2) == 0) {
        style = prompts::Style::KeyCaps;
    } else {
        style = prompts::Style::PlayStation;
    }
    line(std::string("style ") + (style == prompts::Style::KeyCaps ? "KeyCaps" : "PlayStation"));
    line(std::string("set title ") + (hd::set_title(fake_build, fake_assign) ? "true" : "false"));
    line(std::string("set style ") + (hd::set_style(style) ? "true" : "false"));
    for (uint64_t step = 0; step < count; ++step) {
        FLAG = size_t(rng.below(4));
        const size_t index = size_t(rng.below(buffers.size()));
        const std::string& tag = TAGS[rng.below(4)];
        uint64_t variant;
        if (rng.below(4) == 0) {
            variant = rng.below(8);
        } else {
            variant = 7;
        }
        uint32_t kind;
        switch (rng.below(6)) {
            case 0:
            case 1:
                kind = 0;
                break;
            case 2:
            case 3:
                kind = 3;
                break;
            case 4:
                kind = 1;
                break;
            default:
                kind = 5;
                break;
        }
        std::optional<Bytes> name;
        switch (rng.below(6)) {
            case 0:
                break;
            case 1:
                name = Bytes{0xFF, 0xFE};
                break;
            case 2:
                name = Bytes{};
                break;
            case 3:
                name = Bytes{'i', 'c', 'o', 'n', 0, 'x'};
                break;
            default:
                name = bytes_of("movie_" + std::to_string(rng.below(5)));
                break;
        }
        if (rng.below(10) == 0) {
            ANSWER.reset();
        } else {
            ANSWER = memory_text(buffers[index], tag, variant);
        }
        const bool given = ANSWER.has_value();
        const hd::UiString name_string = name ? block(*name) : hd::UiString{0};
        const hd::Location location{kind, name_string};
        hd::UiString out{0};
        hd::movie_address(nullptr, &out, &location);
        const hd::Counts counts = hd::counts();
        line("step " + std::to_string(step) + " kind " + std::to_string(kind) + " buffer " + std::to_string(index) +
             " tag " + tag + " variant " + std::to_string(variant) + " given " + (given ? "true" : "false") +
             " name " + (name ? "Some(" + list(*name) + ")" : std::string("None")) + " -> " + describe(out, buffers) +
             " kept (" + std::to_string(counts.drawn) + ", " + std::to_string(counts.refused) + ", " +
             std::to_string(counts.stored) + ")");
    }
}

}  // namespace dump
