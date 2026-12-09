// Native GFX10 programs that the console compiler stores in a `DXIL` part
// (the Rust module `native`; the layout is described in native.cpp).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "larp/shader/dxbc.hpp"
#include "larp/shader/error.hpp"

namespace larp::shader {

// Hardware shader stage a native program runs as.
enum class HwStage : std::uint8_t { Ls, Hs, Es, Gs, Vs, Ps, Ms, Cs };
std::string_view debug(HwStage s);

// The SGPR holding user-data dword `index`: merged stages (and mesh shaders,
// which run as one) have 8 system SGPRs first.
std::uint8_t user_sgpr(HwStage s, std::uint8_t index);

// What a semantic is, as the stage data names it: 6 Generic, 7 ClipDistance,
// anything else Other(n).
struct Usage {
    std::uint8_t raw = 6;
    bool generic() const { return raw == 6; }
    bool clip_distance() const { return raw == 7; }
    std::string debug() const;
    friend bool operator==(const Usage&, const Usage&) = default;
};

struct PsInput {
    Usage usage;
    std::uint8_t row = 0;
    std::uint8_t mask = 0;
    std::uint8_t attr = 0;
    bool flat = false;
    bool fp16 = false;
    bool pack2 = false;
    std::uint8_t row2 = 0;
    std::string debug() const;
    friend bool operator==(const PsInput&, const PsInput&) = default;
};

struct VsInput {
    Usage usage;
    std::uint8_t row = 0;
    std::uint8_t mask = 0;
    std::uint8_t vgpr = 0;
    std::string debug() const;
    friend bool operator==(const VsInput&, const VsInput&) = default;
};

struct VsOutput {
    Usage usage;
    std::uint8_t row = 0;
    std::uint8_t param = 0;
    bool fp16 = false;
    bool pack2 = false;
    std::string debug() const;
    friend bool operator==(const VsOutput&, const VsOutput&) = default;
};

struct ExportPatch {
    std::uint8_t mrt = 0;
    std::uint32_t offset = 0;
    std::vector<std::uint32_t> code;
    std::string debug() const;
    friend bool operator==(const ExportPatch&, const ExportPatch&) = default;
};

struct MeshIo {
    std::vector<VsOutput> outputs;
    std::uint32_t clip_cntl = 0;
    std::uint32_t threads = 0;
    std::uint32_t max_vertices = 0;
    std::uint32_t max_primitives = 0;
    std::uint8_t topology = 0;
    std::uint32_t lds_bytes = 0;
    std::string debug() const;
    friend bool operator==(const MeshIo&, const MeshIo&) = default;
};

struct ComputeIo {
    std::uint32_t rsrc2 = 0;
    std::array<std::uint32_t, 3> threads{};

    std::uint8_t user_sgprs() const { return static_cast<std::uint8_t>(rsrc2 >> 1 & 0x1F); }
    // The SGPR of each enabled thread-group id component, then the
    // thread-group info SGPR if enabled.
    std::pair<std::array<std::optional<std::uint8_t>, 3>, std::optional<std::uint8_t>> system_sgprs() const;
    std::uint8_t initialized_sgprs() const;
    std::uint8_t thread_id_vgprs() const { return static_cast<std::uint8_t>((rsrc2 >> 11 & 3) + 1); }
    std::uint32_t lds_bytes() const { return (rsrc2 >> 15 & 0x1FF) * 512; }
    std::string debug() const;
    friend bool operator==(const ComputeIo&, const ComputeIo&) = default;
};

namespace stage_io {
struct None {
    friend bool operator==(const None&, const None&) = default;
};
struct Vs {
    std::vector<VsInput> inputs;
    std::vector<VsOutput> outputs;
    friend bool operator==(const Vs&, const Vs&) = default;
};
struct Ps {
    std::vector<PsInput> inputs;
    std::uint32_t input_addr = 0;
    std::uint32_t db_shader_control = 0;
    std::vector<ExportPatch> patches;
    friend bool operator==(const Ps&, const Ps&) = default;
};
} // namespace stage_io

// The Rust enum `StageIo`.
using StageIo = std::variant<stage_io::None, stage_io::Vs, stage_io::Ps, ComputeIo, MeshIo>;
std::string debug(const StageIo& io);

// Constants 0, Descriptor 1, Table 3, ImmediateSampler 4, ResourceHeap 5,
// SamplerHeap 6, else Other(n).
struct RootType {
    enum class Kind : std::uint8_t { Constants, Descriptor, Table, ImmediateSampler, ResourceHeap, SamplerHeap, Other };
    Kind kind = Kind::Constants;
    std::uint32_t other = 0;
    static RootType from_raw(std::uint32_t raw);
    std::string debug() const;
    friend bool operator==(const RootType&, const RootType&) = default;
};

struct RootParam {
    RootType root;
    std::uint32_t table_offset_dwords = 0;
    std::uint32_t sgprs = 0;
    std::uint32_t base_register = 0;
    std::uint8_t user_data = 0;
    std::uint8_t slot = 0;
    std::string debug() const;
    friend bool operator==(const RootParam&, const RootParam&) = default;
};

// Srv 0, Sampler 1, Cbv 2, Uav 3, else Other(n).
struct ResourceType {
    enum class Kind : std::uint8_t { Srv, Sampler, Cbv, Uav, Other };
    Kind kind = Kind::Srv;
    std::uint8_t other = 0;
    std::string debug() const;
    friend bool operator==(const ResourceType&, const ResourceType&) = default;
};

struct UsedResource {
    ResourceType kind;
    RootType root;
    std::uint32_t table_offset_dwords = 0;
    std::uint32_t lower_bound = 0;
    std::uint32_t stride = 0;
    std::uint8_t dwords = 0;
    std::uint8_t user_data = 0;
    std::uint8_t slot = 0;
    std::string debug() const;
    friend bool operator==(const UsedResource&, const UsedResource&) = default;
};

struct NativeProgram {
    HwStage stage = HwStage::Ls;
    bool wave64 = true;
    std::uint16_t vgprs = 0;
    std::vector<RootParam> layout;
    std::vector<UsedResource> used;
    StageIo io;
    std::vector<std::uint8_t> code;

    // The code with each render target's export patched for its full 32-bit
    // format, and the code a rule by hash replaces (emit/by_hash).
    std::vector<std::uint8_t> patched_code() const;

    friend bool operator==(const NativeProgram&, const NativeProgram&) = default;
};

// The native programs in a `DXIL` part's data; empty for the PC layout.
Result<std::vector<NativeProgram>> native_programs(Bytes part);

// Inflates a zlib stream to exactly `expected` bytes; nothing if it is
// truncated, corrupt, shorter or longer.
std::optional<std::vector<std::uint8_t>> inflate_zlib_exact(Bytes source, std::size_t expected);

} // namespace larp::shader
