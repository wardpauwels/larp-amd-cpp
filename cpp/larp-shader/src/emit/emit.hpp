// Translation of a console shader container into a host DXIL container (the Rust
// `emit` module's entry points).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "emit/host_shader.hpp"
#include "larp/shader/dxbc.hpp"
#include "larp/shader/error.hpp"
#include "larp/shader/io.hpp"
#include "larp/shader/ir.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/resource.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::emit {

// The loop limit without `LARP_SHADER_LOOP_LIMIT`.
inline constexpr std::uint32_t DEFAULT_LOOP_LIMIT = 1u << 20;

// The digest D3D12 checks in a DXBC container's header (bytes 4..20).
std::array<std::uint8_t, 16> container_digest(Bytes container);

// Translates the vertex, pixel, compute or mesh program of a console shader container.
Result<HostShader> translate(Bytes container);
// The variant of a pixel program that takes the quad sample mask.
Result<HostShader> translate_quad_masked(Bytes container);
// The pixel stage of the quad mask variant of a pipeline that has none.
Result<HostShader> quad_mask_ps(Bytes first);
// Whether translate of `container` can differ between diagnostics and other builds.
bool differs_by_diagnostics(Bytes container);

// The pixel programs an earlier run on this PC removed the device at; the first call holds.
void set_learned_no_live_quads(std::vector<std::uint64_t> programs);
bool host_is_amd_now();
bool learned_takes(Bytes container);
// `LARP_NO_LIVE_QUADS` as it comes out on this host, for the cache key and the log.
std::optional<std::string> no_live_quads_key();
std::optional<std::string> no_live_quads_key_of(std::string_view value, bool host_amd);
bool no_live_quads_takes(std::string_view value, bool host_amd, std::uint64_t hash);

// translate with every pixel program's killed lanes leaving at the kill.
Result<HostShader> translate_leaving_at_kills(Bytes container);
// Why the last translation on this thread fell back to killed lanes leaving at the kill.
std::optional<ShaderError> live_quads_fell_back();
// The kills of the last emission on this thread whose branch a lane takes by its quad.
std::array<std::uint32_t, 2> live_quads_lowered();
std::size_t live_quad_kills(Bytes container);
std::array<std::size_t, 3> lane_reads(Bytes container);

// Emits a program whose earlier stages already ran.
Result<HostShader> emit(const Container& c, const NativeProgram& native, const ir::Program& p,
                        const structure::Structured& st, const io::Io& io, const resource::Resources& res);

}  // namespace larp::shader::emit
