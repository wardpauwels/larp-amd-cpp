// XNetworking as an offline console answers it: the network stack is up
// (titles wait for that before anything else) but reaches nothing, the
// connectivity hint never changes, and the title's security allow list, which
// comes from the service, cannot be fetched.
#pragma once

#include <span>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xnetworking {

extern const xgameruntime::Guid PROVIDER;
// As the title (2026) asks for it.
extern const xgameruntime::Guid IID_2026;
extern const xgameruntime::Object OBJECT;
extern const std::span<const xgameruntime::Interface> INTERFACES;

// `HRESULT_FROM_WIN32(ERROR_NETWORK_UNREACHABLE)`: what needs the service.
inline constexpr HRESULT UNREACHABLE = static_cast<HRESULT>(0x800704CFu);

// The connectivity hint: level, cost, interface type, then four flags.
struct ConnectivityHint {
    std::uint32_t level;
    std::uint32_t cost;
    std::uint32_t interface_type;
    bool initialized;
    bool approaching_data_limit;
    bool over_data_limit;
    bool roaming;
};

} // namespace larp::hle::xnetworking
