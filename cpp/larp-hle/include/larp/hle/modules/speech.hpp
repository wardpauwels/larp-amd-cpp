// Accessibility: speech synthesis for the title's narration. No voice is
// installed here, and every stream is valid WAVE audio of no length, so
// narration is silent.
#pragma once

#include <span>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::speech {

extern const xgameruntime::Guid PROVIDER;
extern const xgameruntime::Guid IID;
extern const xgameruntime::Object OBJECT;
extern const std::span<const xgameruntime::Interface> INTERFACES;

} // namespace larp::hle::speech
