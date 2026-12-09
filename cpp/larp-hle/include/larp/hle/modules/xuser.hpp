// XUser: one offline local user, signed in, never a guest, with every
// privilege. Adding a user completes through `xasync` like any other async
// call. No input device is associated with the user.
#pragma once

#include <span>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xuser {

extern const xgameruntime::Guid PROVIDER;
extern const xgameruntime::Guid IID;
extern const xgameruntime::Guid GAMERTAG_IID;
extern const xgameruntime::Guid DEVICE_PROVIDER;
extern const xgameruntime::Guid DEVICE_IID;
extern const xgameruntime::Object OBJECT;
extern const xgameruntime::Object GAMERTAG_OBJECT;
extern const xgameruntime::Object DEVICE_OBJECT;
extern const std::span<const xgameruntime::Interface> INTERFACES;

// The documented "no such user" error.
inline constexpr HRESULT USER_NOT_FOUND = static_cast<HRESULT>(0x89245104u);
// The documented "failed to get token": tokens come from the service.
inline constexpr HRESULT FAILED_TO_GET_TOKEN = static_cast<HRESULT>(0x89245111u);

inline constexpr std::uint64_t XUID = 0x0009000000000001ull;
inline constexpr std::uint64_t LOCAL_ID = 1;

} // namespace larp::hle::xuser
