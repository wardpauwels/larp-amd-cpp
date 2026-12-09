// XSystem: the console's identity and sandbox, and how analytics describe the
// device. Fixed values: one offline retail console, the model the user chose.
#pragma once

#include <span>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::xsystem {

extern const xgameruntime::Guid PROVIDER;
extern const xgameruntime::Guid IID;
extern const xgameruntime::Guid ANALYTICS;
extern const xgameruntime::Guid IID_2026;
extern const xgameruntime::Object OBJECT;
extern const xgameruntime::Object ANALYTICS_OBJECT;
extern const std::span<const xgameruntime::Interface> INTERFACES;

struct Version {
    std::uint16_t major, minor, build, revision;
};

struct AnalyticsInfo {
    Version os;
    Version hosting_os;
    char family[64]; // NUL-terminated
    char form[64];
};

// What the title's code maps to each model's device type (`ConsoleMode`).
std::uint32_t console_mode(bool series_s);

// The registry functions that answer the device type.
HleModule module();

} // namespace larp::hle::xsystem
