// C++ port of crates/larp-game/src/prompts/font.rs.
#include "larp/game/font.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <limits>
#include <string>

namespace larp::game::prompts::font {

namespace gfx = formats::gfx;

namespace {

// The size outlines are taken at.
constexpr int32_t EM_PIXELS = 1024;
// The largest outline taken.
constexpr uint32_t LARGEST_OUTLINE_BYTES = 1u << 20;
// The glyph index GDI gives a character the font lacks.
constexpr uint16_t MISSING_GLYPH = 0xFFFF;
// What `GetGlyphOutlineW` returns on failure (`GDI_ERROR`).
constexpr uint32_t OUTLINE_FAILED = std::numeric_limits<uint32_t>::max();

const wchar_t* face_name(Font::Face face) {
    switch (face) {
        case Font::Face::Letters:
            return L"Segoe UI";
        case Font::Face::Signs:
            return L"Segoe UI Symbol";
    }
    return L"";
}

// The 16 bits at `at`, little endian.
std::optional<uint16_t> word(std::span<const uint8_t> bytes, size_t at) {
    if (at > bytes.size() || bytes.size() - at < 2) {
        return std::nullopt;
    }
    return uint16_t(bytes[at] | (bytes[at + 1] << 8));
}

std::optional<uint32_t> lng(std::span<const uint8_t> bytes, size_t at) {
    if (at > bytes.size() || bytes.size() - at < 4) {
        return std::nullopt;
    }
    return uint32_t(bytes[at]) | (uint32_t(bytes[at + 1]) << 8) | (uint32_t(bytes[at + 2]) << 16) |
           (uint32_t(bytes[at + 3]) << 24);
}

std::optional<EmPoint> point(std::span<const uint8_t> bytes, size_t at) {
    const auto fixed = [&](size_t where) -> std::optional<double> {
        const auto v = lng(bytes, where);
        if (!v) {
            return std::nullopt;
        }
        return double(int32_t(*v)) / 65536.0 / double(EM_PIXELS);
    };
    const auto x = fixed(at);
    if (!x) {
        return std::nullopt;
    }
    const auto y = fixed(at + 4);
    if (!y) {
        return std::nullopt;
    }
    return EmPoint{*x, *y};
}

}  // namespace

std::optional<std::vector<gfx::Contour<EmPoint>>> contours(std::span<const uint8_t> bytes) {
    std::vector<gfx::Contour<EmPoint>> found;
    size_t at = 0;
    while (at < bytes.size()) {
        const auto size_v = lng(bytes, at);
        if (!size_v) {
            return std::nullopt;
        }
        const size_t size = *size_v;
        const size_t end = at + size;
        if (!(size >= 16 && end <= bytes.size())) {
            return std::nullopt;
        }
        const auto start = point(bytes, at + 8);
        if (!start) {
            return std::nullopt;
        }
        std::vector<gfx::Edge<EmPoint>> edges;
        EmPoint from = *start;
        size_t record = at + 16;
        while (record < end) {
            const auto kind_w = word(bytes, record);
            if (!kind_w) {
                return std::nullopt;
            }
            const auto count_w = word(bytes, record + 2);
            if (!count_w) {
                return std::nullopt;
            }
            const uint32_t kind = *kind_w;
            const size_t count = *count_w;
            const size_t next = record + 4 + count * 8;
            if (next > end) {
                return std::nullopt;
            }
            std::vector<EmPoint> points;
            for (size_t i = 0; i < count; ++i) {
                const auto p = point(bytes, record + 4 + i * 8);
                if (!p) {
                    return std::nullopt;
                }
                points.push_back(*p);
            }
            if (kind == TT_PRIM_LINE) {
                for (const EmPoint& to : points) {
                    edges.push_back(gfx::Edge<EmPoint>::line(to));
                }
            } else if (kind == TT_PRIM_QSPLINE) {
                // A spline's points are controls, each curve ending midway to
                // the next control, and the last point is the last end.
                for (size_t i = 0; i + 1 < points.size(); ++i) {
                    const EmPoint control = points[i];
                    const EmPoint next_point = points[i + 1];
                    const EmPoint to = i + 2 == points.size()
                                           ? next_point
                                           : EmPoint{(control[0] + next_point[0]) / 2.0, (control[1] + next_point[1]) / 2.0};
                    edges.push_back(gfx::Edge<EmPoint>::curve(control, to));
                }
            } else {
                return std::nullopt;
            }
            if (!edges.empty()) {
                from = edges.back().points()[1];
            }
            record = next;
        }
        if (from != *start) {
            edges.push_back(gfx::Edge<EmPoint>::line(*start));
        }
        gfx::Contour<EmPoint> contour;
        contour.start = *start;
        contour.edges = std::move(edges);
        found.push_back(std::move(contour));
        at = end;
    }
    return found;
}

std::optional<Font> Font::open(Face face) {
    const std::wstring name = face_name(face);
    HDC dc = CreateCompatibleDC(nullptr);
    if (dc == nullptr) {
        return std::nullopt;
    }
    HFONT font = CreateFontW(-EM_PIXELS, 0, 0, 0, int(FW_BOLD), 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, name.c_str());
    if (font == nullptr) {
        DeleteDC(dc);
        return std::nullopt;
    }
    SelectObject(dc, font);
    return Font(dc, font);
}

Font::Font(Font&& other) noexcept : dc_(other.dc_), font_(other.font_) {
    other.dc_ = nullptr;
    other.font_ = nullptr;
}

Font& Font::operator=(Font&& other) noexcept {
    if (this != &other) {
        Font old(std::move(other));
        std::swap(dc_, old.dc_);
        std::swap(font_, old.font_);
    }
    return *this;
}

Font::~Font() {
    if (dc_ != nullptr) {
        DeleteDC(static_cast<HDC>(dc_));
    }
    if (font_ != nullptr) {
        DeleteObject(static_cast<HFONT>(font_));
    }
}

std::optional<Glyph> Font::glyph(char32_t character) const {
    // One UTF-16 unit only.
    if (character > 0xFFFF || (character >= 0xD800 && character <= 0xDFFF)) {
        return std::nullopt;
    }
    const wchar_t unit = wchar_t(character);
    const FIXED one = {0, 1};
    const FIXED zero = {0, 0};
    const MAT2 identity = {one, zero, zero, one};
    const UINT format = GGO_NATIVE | GGO_UNHINTED;
    WORD index = MISSING_GLYPH;
    GLYPHMETRICS metrics{};
    HDC dc = static_cast<HDC>(dc_);
    GetGlyphIndicesW(dc, &unit, 1, &index, GGI_MARK_NONEXISTING_GLYPHS);
    if (index == MISSING_GLYPH) {
        return std::nullopt;
    }
    const DWORD size = GetGlyphOutlineW(dc, unit, format, &metrics, 0, nullptr, &identity);
    if (size == OUTLINE_FAILED || size > LARGEST_OUTLINE_BYTES) {
        return std::nullopt;
    }
    std::vector<uint8_t> bytes(size, 0);
    const DWORD written = GetGlyphOutlineW(dc, unit, format, &metrics, size, bytes.data(), &identity);
    if (written != size) {
        return std::nullopt;
    }
    auto parsed = contours(bytes);
    if (!parsed) {
        return std::nullopt;
    }
    return Glyph{std::move(*parsed), double(metrics.gmCellIncX) / double(EM_PIXELS)};
}

Fonts Fonts::open() {
    Fonts fonts;
    fonts.letters_ = Font::open(Font::Face::Letters);
    fonts.signs_ = Font::open(Font::Face::Signs);
    return fonts;
}

std::optional<Glyph> Fonts::glyph(char32_t character) const {
    if (letters_) {
        if (auto g = letters_->glyph(character)) {
            return g;
        }
    }
    if (signs_) {
        return signs_->glyph(character);
    }
    return std::nullopt;
}

}  // namespace larp::game::prompts::font
