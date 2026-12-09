// The host's own function: what an import would have been bound to
// (`host!` in the Rust crate).
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "larp/hle/hle.hpp"

namespace larp::hle {

// A string literal as a template argument.
template <std::size_t N>
struct FixedString {
    char text[N]{};
    constexpr FixedString(const char (&s)[N]) { std::copy_n(s, N, text); }
    constexpr std::string_view view() const { return std::string_view(text, N - 1); }
};

// The host's `Name` from the System32 DLL `Dll`, as a function of type `F`.
// Panics (aborts) if the host lacks it.
//
//   host<void* (*)(), "kernel32.dll", "GetCurrentThread">()()
template <class F, FixedString Dll, FixedString Name>
F host() {
    static const F function = [] {
        auto address = host_function(Dll.view(), Name.view());
        if (!address) {
            std::fprintf(stderr, "the host lacks %s!%s\n", Dll.text, Name.text);
            std::abort();
        }
        return reinterpret_cast<F>(*address);
    }();
    return function;
}

} // namespace larp::hle
