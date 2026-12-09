// The title's own id (from its manifest), which runtime areas exist, and game
// invites and events. Offline no invite arrives and events go nowhere.
#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xgame {

extern const xgameruntime::Guid TITLE_PROVIDER;
extern const xgameruntime::Guid TITLE_IID;
extern const xgameruntime::Guid FEATURES;
extern const xgameruntime::Guid INVITES;
extern const xgameruntime::Guid EVENTS;
extern const std::span<const xgameruntime::Interface> INTERFACES;

// Our own arguments for the relaunch: the title's executable `current`
// replaced by `exe`, earlier title arguments dropped, `args` after `--`.
std::vector<std::wstring> relaunch_args(std::vector<std::wstring> ours, const std::wstring& current,
                                        std::string_view exe, std::string_view args);

// Runtime areas by number that we serve.
extern const std::span<const std::uint32_t> AVAILABLE;

} // namespace larp::hle::xgame
