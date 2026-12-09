// System dialogs a title opens (XGameUi). A profile card has nothing to show
// and closes at once. Text entry opens a small host dialog on a thread of its
// own and completes the call with what the user typed, or as cancelled
// (`E_ABORT`) when the dialog is dismissed or cannot open.
#pragma once

#include <optional>
#include <span>
#include <string>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xgameui {

extern const xgameruntime::Guid PROVIDER;
// As the title (2026) asks for it.
extern const xgameruntime::Guid IID_2026;
extern const xgameruntime::Object OBJECT;
extern const std::span<const xgameruntime::Interface> INTERFACES;

// At most `max` characters (0: no limit).
std::string limit(const std::string& typed, std::uint32_t max);

} // namespace larp::hle::xgameui
