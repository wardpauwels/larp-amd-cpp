// Glyph outlines from the host's fonts, for the key caps' labels. It reads
// outlines through GDI and draws nothing. Windows only.
//
// C++ port of crates/larp-game/src/prompts/font.rs.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "larp/game/prompts.hpp"

namespace larp::game::prompts::font {

// A face of the host the labels are drawn with, selected into a memory device
// context.
class Font {
public:
    enum class Face : uint8_t {
        // Segoe UI in bold, for letters and arrows: heavy, like the letters of
        // the title's own button pictures.
        Letters,
        // Segoe UI Symbol, for the signs of Enter and Backspace, which the
        // first face lacks.
        Signs,
    };
    static std::optional<Font> open(Face face);
    Font(Font&& other) noexcept;
    Font& operator=(Font&& other) noexcept;
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;
    ~Font();

    // The character's outline; nullopt when the font has no glyph for it.
    std::optional<Glyph> glyph(char32_t character) const;

private:
    Font(void* dc, void* font) : dc_(dc), font_(font) {}
    void* dc_ = nullptr;
    void* font_ = nullptr;
};

// The faces labels are drawn with, each opened when the host has it.
class Fonts {
public:
    static Fonts open();
    // The character's outline from the first face that has it.
    std::optional<Glyph> glyph(char32_t character) const;

private:
    std::optional<Font> letters_;
    std::optional<Font> signs_;
};

// The contours of a native glyph outline: polygon records (a size, a type and
// a start point) of curve records (a kind, a count and that many points),
// every point a pair of 16.16 fixed-point pixels.
std::optional<std::vector<formats::gfx::Contour<EmPoint>>> contours(std::span<const uint8_t> bytes);

}  // namespace larp::game::prompts::font
