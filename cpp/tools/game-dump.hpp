// What the two sources of game-dump share: the generator of the Rust tool
// (xorshift64*) and the small printing helpers.
#pragma once

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "larp/core/rust.hpp"

namespace dump {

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
    Bytes bytes(size_t len) {
        Bytes out;
        out.reserve(len);
        for (size_t k = 0; k < len; ++k) {
            out.push_back(uint8_t(next()));
        }
        return out;
    }
};

// FNV-1a, 64 bits.
inline uint64_t fnv(std::span<const uint8_t> bytes) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint8_t b : bytes) {
        h ^= b;
        h *= 0x100000001b3ull;
    }
    return h;
}

inline std::string hex16(uint64_t v) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", (unsigned long long)v);
    return text;
}

// Rust's `{:?}` of an f64. larp-core's debug_f64 takes std::to_chars's
// shortest digits, which break a tie (the exact value halfway between two
// shortest candidates) toward the even digit where Rust breaks it upward (to the larger);
// the ties come up when the dumps print values like 0.57846832275390625.
inline std::string f64text(double v) {
    std::string s = larp::core::rust::debug_f64(v);
    if (!std::isfinite(v) || s.find_first_of("eE") != std::string::npos) {
        return s;
    }
    char shortest[64];
    char exact[256];
    const auto a = std::to_chars(shortest, shortest + sizeof shortest, std::fabs(v), std::chars_format::scientific);
    const auto b = std::to_chars(exact, exact + sizeof exact, std::fabs(v), std::chars_format::scientific, 100);
    const auto digits = [](const char* begin, const char* end) {
        std::string d;
        for (const char* c = begin; c != end && *c != 'e'; ++c) {
            if (*c >= '0' && *c <= '9') {
                d += *c;
            }
        }
        return d;
    };
    const std::string d = digits(shortest, a.ptr);
    const std::string e = digits(exact, b.ptr);
    if (d.size() < 15 || e.size() <= d.size() || e[d.size()] != '5' ||
        e.find_first_not_of('0', d.size() + 1) != std::string::npos || d != e.substr(0, d.size()) ||
        s.back() != d.back()) {
        return s;
    }
    s.back() = char(s.back() + 1);
    return s;
}

inline void line(const std::string& text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
}

void run_prompts(uint64_t seed, uint64_t count);
void run_font(uint64_t seed, uint64_t count);
void run_hook(uint64_t seed, uint64_t count);

}  // namespace dump
