// XPackage: the title's own installation, complete and launchable, with every
// chunk ready; no other package (content, add-ons) is installed. The package
// is the folder of the title's executable (`G:` to the title).
#pragma once

#include <span>
#include <string>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xpackage {

extern const xgameruntime::Guid PROVIDER;
// As the title (2026) asks for it.
extern const xgameruntime::Guid IID_2026;
extern const xgameruntime::Object OBJECT;
extern const std::span<const xgameruntime::Interface> INTERFACES;

// The documented "could not resolve an identifier for the package".
inline constexpr HRESULT NO_PACKAGE = static_cast<HRESULT>(0x89245208u);

struct Progress {
    std::uint64_t total_bytes;
    std::uint64_t installed_bytes;
    std::uint64_t launch_bytes;
    bool launchable;
    bool completed;
};

// Our installation's identifier: the title id in hex.
std::string identifier();

} // namespace larp::hle::xpackage
