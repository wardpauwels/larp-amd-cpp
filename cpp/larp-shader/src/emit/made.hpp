// First-lane reads of values made of scalars (the Rust `emit::made`).
#pragma once

#include <string_view>
#include <unordered_set>
#include <vector>

#include "larp/shader/ir.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::emit {

// What `find_made` proved.
struct Made {
    // Values for which the lowering keeps what the scalars make beside the register's value.
    std::unordered_set<ir::Value> needed;
    // Compares (block, instruction) of such values that a select among them reads.
    structure::SiteSet compares;
    // The first-lane reads (block, instruction) that are given it.
    structure::SiteSet reads;
};

// Whether `name` writes 16 bits of its destination and keeps the rest.
bool partial(std::string_view name);
// The registers an instruction reads as operands and, for one that adds into
// its destination, the destination.
std::vector<ir::Reg> operands(const ir::Program& p, const ir::Inst& inst);
// The values made of scalars and the first-lane reads they serve. `all`: per
// block, whether every lane runs it.
Made find_made(const ir::Program& p, const structure::Structured& st, const std::vector<bool>& all);

}  // namespace larp::shader::emit
