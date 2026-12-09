// The spilled user-data table of a compute program (the Rust module `spill`).
//
// A compute program has as many user SGPRs as `COMPUTE_PGM_RSRC2` says. A root
// signature that needs more dwords than that keeps none of its parameters in
// registers: user-data dwords 0 and 1 then hold the 40-bit address of a table
// in memory (`s0`, and `s1 & 0xff` as bits 32-39), and the parameter the
// layout declares at user-data index N (16 or above) is at byte `4 * (N - 16)`
// of that table. The code reads it with `s_load_dword*` through that pointer.
// (Every compute program of the console's ray-tracing structure builder,
// `XboxBvhBuilder.dll`, is of this kind.)
//
// user_data rewrites those loads away: each dword they read becomes the entry
// value of the SGPR its user-data index names, as if the parameter had arrived
// in a register.
#pragma once

#include "larp/shader/ir.hpp"
#include "larp/shader/native.hpp"

namespace larp::shader::spill {

// ir::build of `native`'s code as the hardware runs it, with the loads of a
// spilled user-data table rewritten (user_data).
Result<ir::Program> build(const NativeProgram& native);

// Whether `native` reads its root parameters from a spilled user-data table.
bool is_spilled(const NativeProgram& native);

// Rewrites the loads of `native`'s spilled user-data table in `p`; returns how
// many loads it replaced.
std::size_t user_data(ir::Program& p, const NativeProgram& native);

} // namespace larp::shader::spill
