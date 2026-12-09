// Per-lane branch regions and the block sets made from them (the region
// functions of the Rust `emit::lower`).
#pragma once

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "larp/shader/structure.hpp"

namespace larp::shader::emit {

using Region = std::pair<std::size_t, std::vector<bool>>;

// Every branch (by its block) with its region: the blocks reachable from it
// that do not post-dominate it. `every`: wave-wide and uniform ones too.
// None with an indirect exit.
std::optional<std::vector<Region>> branch_regions(const structure::Structured& st, bool every);
// Per-lane branches only.
std::optional<std::vector<Region>> lane_regions(const structure::Structured& st);
// Per block: every lane of the wave that started the program runs it.
std::optional<std::vector<bool>> all_lane_blocks(const structure::Structured& st);
// Per block: every thread of the group reaches it.
std::optional<std::vector<bool>> every_thread_blocks(const structure::Structured& st);
// Per block: a thread that runs to an end passes it exactly once.
std::optional<std::vector<bool>> once_per_thread(const structure::Structured& st);
// Per block: the test of a loop each lane leaves on its own.
std::optional<std::vector<bool>> own_loop_tests(const structure::Structured& st);
// Per block: the lanes of a quad are in it together.
std::optional<std::vector<bool>> quad_blocks(const structure::Structured& st);

// Whether `i` reads a lane mask (not EXEC implicitly, not a lane's bit) as a number.
bool reads_mask_as_data(const structure::Structured& st, const ir::Inst& i);

}  // namespace larp::shader::emit
