// Loops that count to a literal (the Rust `emit::counted`): the lowering
// leaves the iteration limit off a loop whose passes the code states.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <utility>

#include "larp/shader/ir.hpp"

namespace larp::shader::emit {

// A program's values by the instruction that makes each.
class Counted {
public:
    explicit Counted(const ir::Program& p);
    // The passes the loop at `header` makes each time it is entered, if it
    // counts to a literal. `back` tells the header's predecessors that are back edges.
    std::optional<std::uint32_t> passes(std::size_t header, const std::function<bool(std::size_t)>& back) const;

private:
    const ir::Inst* inst(ir::Value v) const;
    ir::Value source(ir::Value v) const;
    std::pair<ir::Value, std::uint32_t> plus(ir::Value v) const;
    std::optional<std::uint32_t> constant(ir::Value v) const;

    const ir::Program* p_;
    std::unordered_map<ir::Value, std::pair<std::size_t, std::size_t>> made_;
};

}  // namespace larp::shader::emit
