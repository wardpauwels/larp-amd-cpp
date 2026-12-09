// The display and what the system shell does for a title: HDR mode, screen
// timeout deferrals, launching URIs, screenshots.
#pragma once

#include <span>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::display {

extern const xgameruntime::Guid HDR_PROVIDER;
extern const xgameruntime::Guid HDR_IID;
extern const xgameruntime::Guid SHELL;
extern const xgameruntime::Guid CAPTURE_PROVIDER;
extern const xgameruntime::Guid CAPTURE_IID_2026;
extern const std::span<const xgameruntime::Interface> INTERFACES;

} // namespace larp::hle::display
