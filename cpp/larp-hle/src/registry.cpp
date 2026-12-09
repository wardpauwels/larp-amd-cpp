// The table of everything we implement, host pass-through and the resolver.
#include "larp/hle/hle.hpp"

#include <algorithm>
#include <map>
#include <mutex>

#include "larp/hle/modules.hpp"
#include "larp/core/rust.hpp"

#include <windows.h>

namespace larp::hle {

namespace {

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c + 32);
        }
    }
    return out;
}

} // namespace

bool matches_pattern(std::string_view dll, std::string_view pattern) {
    std::string lower = ascii_lower(dll);
    if (!pattern.empty() && pattern.back() == '*') {
        return lower.starts_with(pattern.substr(0, pattern.size() - 1));
    }
    return lower == pattern;
}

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

HostPolicy HostPolicy::standard() {
    static constexpr std::string_view allow[] = {
        "api-ms-win-core-*",
        "api-ms-win-eventing-*",
        "api-ms-win-security-*",
        "api-ms-win-crt-*",
        "kernel32.dll",
        "kernelbase.dll",
        "ntdll.dll",
        "ucrtbase.dll",
        "vcruntime140*",
        "msvcp140*",
        // Off-machine traffic is refused in `modules::net`.
        "ws2_32.dll",
        "bcrypt.dll",
        "crypt32.dll",
        "ncrypt.dll",
        "winhttp.dll",
        "sspicli.dll",
        "cabinet.dll",
        "avrt.dll",
        // Window, message and shell APIs: the host's desktop window
        // stands in for the console's single core window.
        "ext-ms-win-rtcore-ntuser-*",
        "api-ms-win-shcore-*",
        "msvcp_win.dll",
        "ole32.dll",
        "advapi32.dll",
        "iphlpapi.dll",
        // The title's crash handler writes minidumps with it (loaded by name).
        "dbghelp.dll",
        // Same APIs as the console's (XAudio2 ordinal 1 is XAudio2Create
        // on both); Media Foundation reads local media files.
        "xaudio2_9.dll",
        "mfplat.dll",
        "mfreadwrite.dll",
    };
    HostPolicy p;
    for (std::string_view s : allow) {
        p.allow.emplace_back(s);
    }
    return p;
}

bool HostPolicy::allows(std::string_view dll) const {
    return std::any_of(allow.begin(), allow.end(), [&](const std::string& p) { return matches_pattern(dll, p); });
}

namespace {

// Module handles by lower-case DLL name.
std::optional<std::uintptr_t> host_module(std::string_view dll) {
    static std::mutex lock;
    static std::map<std::string, std::uintptr_t, std::less<>> modules;
    std::string key = ascii_lower(dll);
    std::lock_guard guard(lock);
    if (auto it = modules.find(key); it != modules.end()) {
        return it->second;
    }
    if (key.find('\0') != std::string::npos) {
        return std::nullopt;
    }
    // System32 only: never pick up a same-named DLL from the current folder or PATH.
    auto handle = reinterpret_cast<std::uintptr_t>(LoadLibraryExA(key.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (handle == 0) {
        return std::nullopt;
    }
    return modules.emplace(key, handle).first->second;
}

std::optional<std::uintptr_t> host_resolve(std::string_view dll, const pe::ImportSymbol& symbol) {
    auto module = host_module(dll);
    if (!module) {
        return std::nullopt;
    }
    FARPROC proc;
    if (const auto* n = std::get_if<pe::ImportByName>(&symbol)) {
        if (n->name.find('\0') != std::string::npos) {
            return std::nullopt;
        }
        proc = GetProcAddress(reinterpret_cast<HMODULE>(*module), n->name.c_str());
    } else {
        std::uintptr_t ordinal = std::get<pe::ImportByOrdinal>(symbol).ordinal;
        proc = GetProcAddress(reinterpret_cast<HMODULE>(*module), reinterpret_cast<LPCSTR>(ordinal));
    }
    if (!proc) {
        return std::nullopt;
    }
    return reinterpret_cast<std::uintptr_t>(proc);
}

} // namespace

std::optional<std::uintptr_t> HostPolicy::resolve(std::string_view dll, const pe::ImportSymbol& symbol) const {
    if (!allows(dll)) {
        return std::nullopt;
    }
    return host_resolve(dll, symbol);
}

std::optional<std::uintptr_t> host_function(std::string_view dll, std::string_view name) {
    return host_resolve(dll, pe::ImportByName{0, std::string(name)});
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
