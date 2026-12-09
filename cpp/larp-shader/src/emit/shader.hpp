// A DXIL vertex, pixel, compute, geometry or mesh shader under construction
// (the Rust `emit::shader`): the module, the `dx.op` declarations it calls, its
// signatures and bound resources, and the metadata and container that wrap it
// up (SM 6.6, validator 1.6).
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "emit/bitcode.hpp"
#include "emit/container.hpp"
#include "emit/slots.hpp"

namespace larp::shader::emit {

using bitcode::Attr;
using bitcode::Md;
using bitcode::Module;
using bitcode::Ty;
using bitcode::V;
using container::SigElement;

struct Types {
    Ty void_;
    Ty i1;
    Ty i32;
    Ty f32;
    Ty handle;
    Ty props;
    Ty bind;
    Ty cbuf_ret;
    Ty res_ret;
};

class Shader {
public:
    Module m;
    Types t;
    bool pixel = false;
    std::vector<SigElement> inputs;
    std::vector<SigElement> outputs;
    // A mesh shader's per-primitive outputs.
    std::vector<SigElement> prims;
    // A mesh shader (`threads` is its thread-group size).
    std::optional<Mesh> mesh;
    // A geometry shader (the rectangle stage); `pixel` is false.
    std::optional<Geometry> geometry;
    // Dwords of user data the shader reads (0: no user-data buffer).
    std::uint32_t user_data = 0;
    // Immediate samplers, bound as `s0..` in SAMPLER_SPACE.
    std::uint32_t samplers = 0;
    // Bit n: immediate sampler n is a comparison sampler.
    std::uint64_t cmp_samplers = 0;
    // Root CBVs, SRVs and UAVs read, by root parameter index, with their handles.
    std::vector<std::pair<std::uint8_t, V>> root_cbvs;
    std::vector<std::pair<std::uint8_t, V>> root_srvs;
    std::vector<std::pair<std::uint8_t, V>> root_uavs;
    std::uint64_t flags = 0;
    // Every UAV heap handle is rasterizer ordered.
    bool ordered_views = false;
    // A compute shader with this thread-group size.
    std::optional<std::array<std::uint32_t, 3>> threads;
    // The wave size a compute shader requires (`WaveSize`).
    std::optional<std::uint32_t> wave_size;
    // Thread-group shared memory, in dwords.
    std::uint32_t lds_dwords = 0;

private:
    std::optional<V> lds_;
    V main_;

public:
    std::size_t entry = 0;

    explicit Shader(bool pixel);

    // Whether a compute shader's thread group is declared as one row.
    bool flat_group() const;
    // The thread group the DXIL declares.
    std::optional<std::array<std::uint32_t, 3>> host_threads() const;
    // A compute shader of 64-lane waves rewritten for host waves of 32.
    std::expected<void, std::string_view> pair_lanes(std::uint32_t mode);
    // The thread-group shared memory: `[lds_dwords x i32]` in address space 3.
    V lds();
    // Calls `dx.op.<name>` with `opcode` and `args`.
    V op(std::size_t block, std::string_view name, Attr attr, Ty ret, std::uint32_t opcode, std::span<const V> args);
    V op(std::size_t block, std::string_view name, Attr attr, Ty ret, std::uint32_t opcode,
         std::initializer_list<V> args) {
        return op(block, name, attr, ret, opcode, std::span<const V>(args.begin(), args.size()));
    }
    V user_data_handle();
    V root_cbv_handle(std::uint8_t slot);
    V root_srv_handle(std::uint8_t slot);
    V rtas_handle(std::uint8_t slot);
    V root_uav_handle(std::uint8_t slot);
    V sampler_handle(std::size_t block, std::uint32_t n);
    V annotate(std::size_t block, V h, std::uint32_t props0, std::uint32_t props1);
    V heap_handle(std::size_t block, V index, bool sampler, bool nonuniform, std::pair<std::uint32_t, std::uint32_t> props);
    void report_loop(std::size_t block, std::uint64_t hash, std::uint32_t offset);
    void kill_by_quad_mask(std::size_t block, std::size_t position, V mask);
    // The finished container.
    std::vector<std::uint8_t> finish() &&;

private:
    void fix_user_data_size(std::uint32_t size);
    std::optional<Md> signature_md(const std::vector<SigElement>& elements);
};

}  // namespace larp::shader::emit
