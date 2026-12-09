// Persistent local storage: a host folder of the title's own with the quota
// its manifest declares, seen by the title as a drive (`files`).
#pragma once

#include <filesystem>
#include <span>

#include "larp/hle/modules/xgameruntime.hpp"

namespace larp::hle::storage {

extern const xgameruntime::Guid PROVIDER;
extern const xgameruntime::Guid IID;
// As the title (2026) asks for it.
extern const xgameruntime::Guid IID_2026;
extern const xgameruntime::Object OBJECT;
extern const std::span<const xgameruntime::Interface> INTERFACES;

struct SpaceInfo {
    std::uint64_t available_free; // writable now
    std::uint64_t total_free;     // left in the quota
    std::uint64_t used;
    std::uint64_t total; // the quota
};

// What the host disk under `dir` has free (unlimited if unknown).
std::uint64_t disk_free(const std::filesystem::path& dir);

} // namespace larp::hle::storage
