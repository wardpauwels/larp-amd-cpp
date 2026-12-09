// Jump threading for uniform diamonds (the Rust `emit::threading`): one arm
// can set a flag that fixes the join's next branch.
#pragma once

#include <cstddef>
#include <tuple>
#include <vector>

#include "larp/shader/ir.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::emit {

// (predecessor, join, successor): the join's branch as that edge decides it.
std::vector<std::tuple<std::size_t, std::size_t, std::size_t>> constant_edges(const ir::Program& p,
                                                                             const structure::Structured& st);

}  // namespace larp::shader::emit
