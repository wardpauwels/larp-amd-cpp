// Wave ORs that only steer a loop over each lane's own bits (the Rust
// `emit::own_bits`; see it for what is proved).
#pragma once

#include <unordered_set>

#include "larp/shader/ir.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::emit {

struct OwnBits {
    // Wave ORs (the values their sections leave) a host wave may take over its own lanes.
    std::unordered_set<ir::Value> totals;
    // VGPR values of those loops that every lane of a host wave holds alike.
    std::unordered_set<ir::Value> alike;
};

OwnBits find_own_bits(const ir::Program& p, const structure::Structured& st);

}  // namespace larp::shader::emit
