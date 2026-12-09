#pragma once

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xstore {

extern const std::span<const xgameruntime::Interface> INTERFACES;
inline constexpr HRESULT NETWORK_ERROR = static_cast<HRESULT>(0x89245301u);

} // namespace larp::hle::xstore
