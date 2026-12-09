// Keyboard key caps or PlayStation symbols in place of the title's Xbox button
// pictures.
//
// The title draws a control's prompt as an icon of one UI movie, picked by an
// icon number, and has icons for gamepad controls only. `key_caps` redraws
// that movie: each icon becomes the key that the keyboard's stand-in gamepad
// binds to the icon's control. `playstation` redraws the letters of the
// buttons as a PlayStation pad's symbols. The hook (hook.hpp) hands the
// redrawn movie to the title. The movie is recognised by its structure, and
// nothing of it is kept here. Prompts do not follow rebinding or a device
// change, and the title's animated prompts keep their own pictures.
//
// C++ port of crates/larp-game/src/prompts.rs and prompts/playstation.rs.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "larp/core/pad.hpp"
#include "larp/formats/gfx.hpp"

namespace larp::game::prompts {

using core::pad::PadControl;

// What the icon movie's button pictures become.
enum class Style : uint8_t {
    // Key caps of the keys the keyboard's stand-in gamepad binds.
    KeyCaps,
    // A PlayStation pad's symbols, in the title's own button frames.
    PlayStation,
};

// An offset from an image's base to an 8-byte pointer.
struct PointerOffset {
    uint32_t value;
};

// An offset from an image's base to a function's first instruction.
struct CodeOffset {
    uint32_t value;
};

// Where a build keeps what the hook needs.
struct HookOffsets {
    // The pointer through which the UI runtime calls the function that builds
    // a movie's address from a request.
    PointerOffset movie_address_builder;
    // The function that assigns C text to a UI runtime string.
    CodeOffset string_assign;
};

// A position in ems, x right; y up from the baseline in a glyph, down from the
// first row's baseline once placed in a label.
using EmPoint = std::array<double, 2>;

// A character's outline, outer contours clockwise, and how far the pen moves
// after it.
struct Glyph {
    std::vector<formats::gfx::Contour<EmPoint>> contours;
    double advance_ems = 0.0;
};

// Why a movie was not redrawn.
enum class Refusal : uint8_t {
    // It is not the icon movie.
    NotIconMovie,
    // It is the icon movie, but it places something this module cannot read.
    Unreadable,
    // It is the icon movie, but no icon of it could be drawn: a glyph is
    // missing, or a shape is drawn elsewhere too.
    NothingDrawn,
};

// The font: a character's outline, or nothing if it has none.
using GlyphFn = std::function<std::optional<Glyph>(char32_t)>;

using Redrawn = std::expected<std::vector<uint8_t>, Refusal>;

// `movie` redrawn in this style, its lettering from `glyph`.
Redrawn redraw(Style style, std::span<const uint8_t> movie, const GlyphFn& glyph);

// `movie` with each known icon drawn as a key cap, labelled with `glyph`'s
// outlines.
Redrawn key_caps(std::span<const uint8_t> movie, const GlyphFn& glyph);

// `movie` with PlayStation symbols in the known icons, the lettering of L1,
// R1, L2, R2, L3 and R3 drawn with `glyph`'s outlines.
Redrawn playstation(std::span<const uint8_t> movie, const GlyphFn& glyph);

// Has the prompts name letters as `printed` gives them
// (`gameinput::printed_letters`): the letter the player's keyboard prints where
// the US layout has each of A to Z. Called before the hook is placed; false
// when given already.
bool use_printed_letters(const std::array<uint8_t, 26>& printed);

// The keys F1's MOUSE AND KEYBOARD binds to each control (`bindings.ini`).
using BoundKeys = std::vector<std::pair<PadControl, std::vector<uint8_t>>>;

// Has the prompts show `keys` (each control's keys, first choice first) instead
// of the stand-in pad's. Called before the hook is placed; false when keys were
// given already. A control that none of its keys can name (bound to the mouse
// wheel, or not at all: the right stick is the mouse) keeps its gamepad
// picture.
bool use_bound_keys(BoundKeys keys);

// What the module works with, shared with playstation.cpp and the tests.
namespace detail {

// One icon cell: 64 pixels of 20 twips, the size of the title's own icon
// pictures (Series 1.0.2.1).
inline constexpr int32_t CELL_TWIPS = 1280;

// What a key cap shows for a virtual key; nullopt for a key without one.
std::optional<std::string_view> key_label(uint8_t virtual_key);

// The labels of the controls' keys, from `bound` when given, else the stand-in
// pad's; nullopt if a control has none.
std::optional<std::vector<std::string_view>> labels_for(const BoundKeys* bound, std::span<const PadControl> controls);

// `labels_for` with the keys given to `use_bound_keys`.
std::optional<std::vector<std::string_view>> input_labels(std::span<const PadControl> controls);

// The labels of `keys` placed in the cell, from `glyphs`.
using Glyphs = std::unordered_map<char32_t, Glyph>;
std::optional<std::vector<formats::gfx::Contour<>>> label(std::span<const std::string_view> keys, const Glyphs& glyphs);

// The icon number a class name ends in, after its last `_`.
std::optional<uint32_t> icon_number(std::span<const uint8_t> name);

// The controls an icon number pictures.
std::optional<std::span<const PadControl>> controls(uint32_t number);

// The icon movie, read: the movie, and each icon that may be drawn anew, as
// its number and its shapes back to front.
struct Icons {
    formats::gfx::Movie movie;
    std::vector<std::pair<uint32_t, std::vector<uint16_t>>> icons;
};

// Reads `movie` as the icon movie.
std::expected<Icons, Refusal> read_icons(std::span<const uint8_t> movie);

// Every icon number with its controls, in the order of the table.
std::vector<std::pair<uint32_t, std::vector<PadControl>>> icons_table();

}  // namespace detail

}  // namespace larp::game::prompts
