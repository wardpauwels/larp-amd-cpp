// What every lane of a console wave holds alike, and where the whole wave
// stands together (the Rust `emit::alike`; see it for the rules).
#pragma once

#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "larp/shader/ir.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::emit {

class Alike {
public:
    // Whether `v` is the same in every lane of the console wave that reads it in block `at`.
    bool holds(ir::Value v, std::size_t at) const;
    // The branches (by block) at which lanes may part whose regions hold a block of `needs`.
    std::optional<std::vector<std::size_t>> branches_around(const structure::Structured& st,
                                                            const std::vector<std::size_t>& needs) const;

    // Per block closed by a branch: the whole wave goes one way.
    std::vector<bool> together;
    // Per block: every lane of the console wave that has not ended runs it together.
    std::vector<bool> all;

    struct Loop {
        std::size_t header = 0;
        std::vector<bool> blocks;
        std::vector<std::size_t> exits;
    };

    std::unordered_set<ir::Value> same;
    std::unordered_map<ir::Value, std::size_t> def;
    std::vector<Loop> loops;
    std::vector<std::vector<std::size_t>> inside;
    std::vector<bool> left_together;
    std::vector<std::pair<std::size_t, std::vector<bool>>> regions;

private:
    bool one_round(ir::Value v, std::size_t at) const;
};

// The analysis of `p` as `st` structures it. `own_reads`: `v_readfirstlane`
// results that are the lane's own value by another rule. None with an indirect exit.
std::optional<Alike> find_alike(const ir::Program& p, const structure::Structured& st,
                                const std::vector<ir::Value>& own_reads);

}  // namespace larp::shader::emit
