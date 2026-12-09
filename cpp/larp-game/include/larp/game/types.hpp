// The small types the tables of larp-game share.
//
// C++ port of crates/larp-game, where Rust has tuples, `Option` and `&'static [T]`
// fields: tuples become the aggregates T2 and T3 (so a table can be written as
// a braced list), slices become vectors.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace larp::game {

template <class A, class B>
struct T2 {
    A _0;
    B _1;
};

template <class A, class B, class C>
struct T3 {
    A _0;
    B _1;
    C _2;
};

// A title function to detour.
struct Function {
    // Its offset in the image.
    size_t rva;
    // Its first whole instructions, five bytes or more: what the detour's
    // jump displaces. None is a relative branch or a branch's target.
    std::vector<uint8_t> entry;
    // Offsets in `entry` of the 32-bit displacements of RIP-relative
    // operands.
    std::vector<size_t> rip_relative;
};

// A direct call in title code: where it is and its five bytes.
struct CallSite {
    size_t rva;
    std::array<uint8_t, 5> bytes;
};

// Rust's `eq_ignore_ascii_case`.
inline bool eq_ignore_ascii_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; };
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

}  // namespace larp::game
