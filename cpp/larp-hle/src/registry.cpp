// The table of everything we implement and the title import resolver.
#include "larp/hle/hle.hpp"

#include <algorithm>

#include "larp/hle/modules.hpp"

namespace larp::hle {

bool HleModule::serves(std::string_view dll) const {
    return std::any_of(dlls.begin(), dlls.end(), [&](std::string_view p) { return matches_pattern(dll, p); });
}

const std::vector<HleModule>& registry() {
    static const std::vector<HleModule> REGISTRY = modules::all();
    return REGISTRY;
}

std::optional<std::uintptr_t> lookup(std::string_view dll, std::string_view name) {
    for (const HleModule& m : registry()) {
        if (!m.serves(dll)) {
            continue;
        }
        for (const HleExport& e : m.exports) {
            if (e.name == name) {
                return e.address;
            }
        }
    }
    return std::nullopt;
}

std::optional<Resolved> HleResolver::resolve(std::string_view dll, const pe::ImportSymbol& symbol) const {
    // Ordinal imports look up `#n`.
    if (auto address = lookup(dll, pe::to_string(symbol))) {
        return Resolved{*address, Provenance::Hle};
    }
    if (auto address = host.resolve(dll, symbol)) {
        return Resolved{*address, Provenance::Host};
    }
    return std::nullopt;
}

std::optional<Provenance> HleResolver::classify(std::string_view dll, const pe::ImportSymbol& symbol) const {
    if (auto r = resolve(dll, symbol)) {
        return r->provenance;
    }
    return std::nullopt;
}

} // namespace larp::hle
