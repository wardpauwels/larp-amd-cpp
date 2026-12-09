// What the translation is made for and with: the host GPU (as larp-gpu tells
// the translator), the switches read from the environment, and the modes one
// translation runs the lowering in on its thread (the Rust `emit::lower`
// statics and thread locals).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larp::shader::emit {

// --- the host ---

// The host GPU's `WaveLaneCountMax`: 32 lets console wave64 compute programs
// whose cross-lane code stays inside 32-lane halves run in waves of 32.
void set_host_max_wave(std::uint32_t lanes);
// The widest waves the host runs, as set_host_max_wave was told (0: not told).
std::uint32_t host_max_wave();
// Whether lowering uses the forms for an adapter limited to 32 lanes.
bool host_uses_wave32();
// Whether the host runs waves of 64 lanes as its widest (and so 32 too).
bool host_runs_wave64();

// Whether the host GPU is AMD (`VendorId == 0x1002`).
void set_host_amd(bool on);
bool host_is_amd();
// Whether the host GPU is AMD RDNA 2 under Windows (see the Rust doc).
void set_host_rdna2(bool on);

// --- switches (environment) ---

// BVH builder atomics emit a UAV fence: AMD by default, `LARP_BVH_FENCES=0|1`.
bool bvh_fences_enabled();
// A heap index not marked non-uniform is read as one value for the wave: AMD by
// default, `LARP_HEAP_FIRST_LANE=0|1`.
bool heap_first_lane();
// `LARP_DEFER_DISCARDS=1`: a pixel program's discard exits made one.
bool defer_pixel_discards();
// The programs whose non-constant heap indices are all marked non-uniform
// (`LARP_HEAP_NONUNIFORM`).
std::vector<std::uint64_t> heap_nonuniform_programs();
std::vector<std::uint64_t> parse_heap_nonuniform(std::string_view value, std::vector<std::uint64_t> host,
                                                 const std::vector<std::uint64_t>& forced);
// Whether the program being emitted is one of heap_nonuniform_programs.
bool heap_nonuniform_here();

// `LARP_MESH_COUNTS=exact`: mesh programs declare the counts they write.
bool mesh_counts_exact();
// `LARP_MESH_EDGE_FLAGS=1`: a corner's edge flag is no part of its index.
bool mesh_edge_flags();
// `LARP_SHADER_LOOP_LIMIT` (diagnostics builds): the iterations after which a loop is left.
std::uint32_t loop_limit();
std::uint32_t parse_loop_limit(const std::string* value);
// `LARP_LOOP_REPORT` (diagnostics builds): a lane the limit stops reports its loop.
bool loop_report();

// `LARP_SHADER_OPT`: the module passes (`bitcode::opt`), every pass when unset.
std::uint32_t shader_opt();
std::uint32_t parse_shader_opt(const std::string* value);

// --- per-thread modes ---

// Each mode is a flag of this thread; `with(flag, on, f)` runs `f` with it set
// and puts it back after.
enum class Mode : std::uint8_t {
    LanePairs,
    QuadMask,
    ForcedWave32,
    ConsoleBranches,
    LocalWaves,
    IdleLdsReads,
    LocalAny,
    Made,
    Measured,
    SplitJoins,
    Count,
};

bool mode_on(Mode m);
bool swap_mode(Mode m, bool on);

template <class F>
auto with_mode(Mode m, bool on, F&& f) {
    struct Restore {
        Mode m;
        bool before;
        ~Restore() { swap_mode(m, before); }
    } restore{m, swap_mode(m, on)};
    return f();
}

template <class F> auto with_lane_pairs(F&& f) { return with_mode(Mode::LanePairs, true, std::forward<F>(f)); }
template <class F> auto with_quad_mask(F&& f) { return with_mode(Mode::QuadMask, true, std::forward<F>(f)); }
template <class F> auto with_forced_wave32(F&& f) { return with_mode(Mode::ForcedWave32, true, std::forward<F>(f)); }
template <class F> auto with_console_branches(F&& f) {
    return with_mode(Mode::ConsoleBranches, true, std::forward<F>(f));
}
template <class F> auto with_local_waves(F&& f) { return with_mode(Mode::LocalWaves, true, std::forward<F>(f)); }
template <class F> auto with_local_waves_any(F&& f) {
    return with_mode(Mode::LocalAny, true, [&] { return with_local_waves(std::forward<F>(f)); });
}
template <class F> auto with_idle_lds_reads(bool on, F&& f) {
    return with_mode(Mode::IdleLdsReads, on, std::forward<F>(f));
}
template <class F> auto with_made(F&& f) { return with_mode(Mode::Made, true, std::forward<F>(f)); }
template <class F> auto with_measured_descriptors(F&& f) { return with_mode(Mode::Measured, true, std::forward<F>(f)); }
template <class F> auto with_split_joins(F&& f) { return with_mode(Mode::SplitJoins, true, std::forward<F>(f)); }

inline bool in_lane_pairs() { return mode_on(Mode::LanePairs); }
inline bool made_on() { return mode_on(Mode::Made); }

} // namespace larp::shader::emit
