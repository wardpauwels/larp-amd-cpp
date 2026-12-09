// Xbox Series shaders to host shaders (the port of the Rust crate
// larp-shader): the error every parser and the translator return.
#pragma once

#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "larp/core/rust.hpp"

namespace larp::shader {

// `ShaderError`. The texts are static (`&'static str` in Rust).
struct ShaderError {
    enum class Kind { NotDxbc, Malformed, Isa, Unsupported };
    Kind kind = Kind::NotDxbc;
    // Malformed: the reason. Isa: the reason. Unsupported: what.
    std::string_view text;
    // Isa and Unsupported: the code offset.
    std::size_t offset = 0;

    static ShaderError not_dxbc() { return {}; }
    static ShaderError malformed(std::string_view why) { return {Kind::Malformed, why, 0}; }
    static ShaderError isa(std::size_t offset, std::string_view reason) { return {Kind::Isa, reason, offset}; }
    static ShaderError unsupported(std::size_t offset, std::string_view what) {
        return {Kind::Unsupported, what, offset};
    }

    // `{}`.
    std::string to_string() const {
        switch (kind) {
        case Kind::NotDxbc: return "not a DXBC container";
        case Kind::Malformed: return std::format("malformed shader: {}", text);
        case Kind::Isa: return std::format("GFX10 code at {:#x}: {}", offset, text);
        case Kind::Unsupported: return std::format("GFX10 code at {:#x}: {} is not supported", offset, text);
        }
        return {};
    }
    // `{:?}`.
    std::string debug() const {
        switch (kind) {
        case Kind::NotDxbc: return "NotDxbc";
        case Kind::Malformed: return std::format("Malformed({})", core::rust::debug_str(text));
        case Kind::Isa: return std::format("Isa {{ offset: {}, reason: {} }}", offset, core::rust::debug_str(text));
        case Kind::Unsupported:
            return std::format("Unsupported {{ offset: {}, what: {} }}", offset, core::rust::debug_str(text));
        }
        return {};
    }

    friend bool operator==(const ShaderError& a, const ShaderError& b) {
        return a.kind == b.kind && a.text == b.text && a.offset == b.offset;
    }
};

template <class T>
using Result = std::expected<T, ShaderError>;

} // namespace larp::shader
