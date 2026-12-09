// Our implementation of the Xbox system API surface (the port of the Rust
// crate larp-hle).
//
// A title imports from three kinds of DLLs, and each gets its own policy:
//
//   Windows API sets the console shares with PC (`api-ms-win-core-synch-*`,
//   `ws2_32.dll`): host pass-through, overridden here where console behaviour
//   differs (paths, memory); console-only system APIs (`xgameruntime.dll`,
//   `xmem.dll`, `d3d12_xs.dll`): implemented here, in modules; anything
//   else: an unimplemented-import stub from the loader.
//
// Resolution order for every import: an implementation in the modules, then
// the host if HostPolicy allows that DLL, then nothing.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "larp/pe/pe.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace larp::hle {

using HRESULT = std::int32_t; // S_OK, E_POINTER and the rest are windows.h's macros

// One function we implement, under the name the title imports (`#n` for an
// ordinal).
struct HleExport {
    std::string_view name;
    std::uintptr_t address;
};

// An export under an explicit name (for functions whose C++ name would clash
// with the host's).
template <class F>
HleExport hle_export(std::string_view name, F* f) {
    return {name, reinterpret_cast<std::uintptr_t>(f)};
}

// A group of implementations and the DLL names they answer for.
struct HleModule {
    // Human-readable name, e.g. "kernel".
    std::string_view name;
    // Lower-case DLL names served. A trailing `*` matches a prefix, which
    // covers versioned API sets (`api-ms-win-core-libraryloader-l1-2-0.dll`).
    std::vector<std::string_view> dlls;
    std::vector<HleExport> exports;

    bool serves(std::string_view dll) const;
};

// Declares an export whose C++ name equals the imported name.
#define LARP_HLE_EXPORT(f)                                                                                        \
    ::larp::hle::HleExport {                                                                                      \
        #f, reinterpret_cast<std::uintptr_t>(&f)                                                                  \
    }

// All modules we implement.
const std::vector<HleModule>& registry();

// Whether `dll` (any case) matches a pattern list: a trailing `*` matches a
// prefix.
bool matches_pattern(std::string_view dll, std::string_view pattern);

// The address of the export `name` of the module serving `dll`, if any.
std::optional<std::uintptr_t> lookup(std::string_view dll, std::string_view name);

// Which DLLs may be satisfied by the host's own implementation.
struct HostPolicy {
    // Lower-case patterns; a trailing `*` matches a prefix.
    std::vector<std::string> allow;

    // The default list.
    static HostPolicy standard();
    // No pass-through at all: shows the full surface a title needs.
    static HostPolicy none() { return HostPolicy{}; }

    bool allows(std::string_view dll) const;
    std::optional<std::uintptr_t> resolve(std::string_view dll, const pe::ImportSymbol& symbol) const;
};

// The host's own `name` from the System32 DLL `dll`: what a title import of
// it is bound to when we do not override it.
std::optional<std::uintptr_t> host_function(std::string_view dll, std::string_view name);

// Where an import comes from (larp-loader's `Provenance`).
enum class Provenance : std::uint8_t { Hle, Host };

struct Resolved {
    std::uintptr_t address;
    Provenance provenance;
};

// Resolves a title's imports against our runtime and the host. The loader's
// ImportResolver is this `resolve`: `nullopt` is its `Missing`.
class HleResolver {
public:
    HostPolicy host;

    HleResolver() : host(HostPolicy::standard()) {}
    explicit HleResolver(HostPolicy policy) : host(std::move(policy)) {}

    std::optional<Resolved> resolve(std::string_view dll, const pe::ImportSymbol& symbol) const;
    // Where an import would come from, without binding anything.
    std::optional<Provenance> classify(std::string_view dll, const pe::ImportSymbol& symbol) const;
};

} // namespace larp::hle
