// What the shader cache keys a translation on in place of the translator's
// sources, on a host whose settings the check tool verified (the Rust
// `emit::key`; see it for the scheme).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larp::shader::emit::key {

// Raised for a change to what the translation makes on every host.
inline constexpr std::uint32_t EPOCH = 1;

// The code paths only some hosts take, each with its revision.
struct Revision {
    std::string_view name;
    std::uint32_t revision;
};
inline constexpr Revision REVISIONS[] = {
    {"wave32", 1},          {"wave64_retry", 1},    {"heap_first_lane", 1}, {"heap_nonuniform", 1},
    {"bvh_fences", 1},      {"mesh_counts_exact", 1}, {"mesh_edge_flags", 1}, {"amd_split_joins", 1},
};

// The revisions of the paths this host takes, in REVISIONS' order.
std::vector<Revision> active();
// The epoch and the revisions in effect on this host, as one digest (hex).
std::string revisions_digest();
std::string digest_of(std::uint32_t epoch, const std::vector<Revision>& active);

// The manifest as the check tool last wrote it.
extern const std::string_view MANIFEST;

struct Profile {
    std::string name;
    std::string signature;
    std::string revisions;
    std::string outputs;
    friend bool operator==(const Profile&, const Profile&) = default;
};

struct Manifest {
    std::string sources;
    std::string cache_source;
    std::string corpus;
    std::vector<Profile> profiles;
    friend bool operator==(const Manifest&, const Manifest&) = default;

    static Manifest parse(std::string_view text);
    std::string render() const;
};

// MANIFEST, read once.
const Manifest& manifest();

}  // namespace larp::shader::emit::key
