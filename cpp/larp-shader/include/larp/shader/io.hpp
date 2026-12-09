// I/O raising (the Rust module `io`; decision 0003): what a program's input
// registers, its interpolation and its exports mean.
//
// Pixel shaders get the VGPRs `SPI_PS_INPUT_ADDR` enables, in a fixed order
// (barycentrics, then position, front face...). `v_interp_p1`/`v_interp_p2`
// (and their f16 forms) evaluate an attribute from a pair of barycentrics;
// `v_interp_mov` reads one vertex's value. After the 32-bit export patch
// exports carry plain 32-bit values. Vertex shaders that run as the hardware
// VS get the vertex id in v0, the primitive id in v2 and the instance id in
// v3; compute programs the thread id in the group in v0-v2 and the group id in
// the SGPRs after the user data; mesh programs run as one NGG stage.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "larp/shader/ir.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/resource.hpp"

namespace larp::shader::io {

using resource::Site;

enum class Barycentric : std::uint8_t {
    PerspectiveSample,
    PerspectiveCenter,
    PerspectiveCentroid,
    PerspectivePullModel,
    LinearSample,
    LinearCenter,
    LinearCentroid,
};
std::string_view debug(Barycentric b);

struct Input {
    enum class Kind : std::uint8_t {
        VertexId,
        PrimitiveId,
        InstanceId,
        // A vertex attribute the fetch shader loads (row, channel).
        Attribute,
        // `index` 0 is i, 1 is j (2 the pull model's w).
        Barycentric,
        // Pixel position channel (0-3: x, y, z, w) in `index`.
        Position,
        FrontFace,
        Ancillary,
        SampleCoverage,
        FixedPosition,
        LineStipple,
        // Compute: thread-group id component `index` (an SGPR).
        GroupId,
        // Compute: thread id within the group, component `index` (a VGPR).
        ThreadIdInGroup,
        // Compute: the thread-group info SGPR.
        GroupInfo,
        // Mesh: v5, the group id times the group size.
        MeshGroup,
        // Mesh: s3, the wave's index in the group in bits 24-27.
        MergedWaveInfo,
    };
    Kind kind = Kind::VertexId;
    // Attribute: the row. Barycentric: the kind.
    std::uint8_t row = 0;
    Barycentric barycentric = Barycentric::PerspectiveSample;
    // Attribute: the channel. Barycentric, Position, GroupId, ThreadIdInGroup: the index.
    std::uint8_t index = 0;

    static Input of(Kind k, std::uint8_t index = 0) {
        Input i;
        i.kind = k;
        i.index = index;
        return i;
    }
    std::string debug() const;
    friend bool operator==(const Input&, const Input&) = default;
};

// An attribute channel of the input signature.
struct Attribute {
    Usage usage;
    std::uint8_t row = 0;
    std::uint8_t channel = 0;
    // The upper f16 half of the channel (packed fp16 inputs).
    bool high = false;
    std::string debug() const;
    friend bool operator==(const Attribute&, const Attribute&) = default;
};

struct Interp {
    enum class Kind : std::uint8_t {
        // This site's result (`v_interp_p2*`) is the attribute interpolated with
        // `barycentric`; `first` are the `v_interp_p1*` halves it completes.
        Interpolated,
        // One vertex's value (`v_interp_mov_f32`): 0 P10, 1 P20, 2 P0.
        Vertex,
        // A half of an interpolation whose i or j is computed: each half
        // evaluates as the hardware does, from the attribute's vertex values.
        Weighted,
    };
    Kind kind = Kind::Weighted;
    Attribute attribute;
    Barycentric barycentric = Barycentric::PerspectiveSample;
    std::vector<Site> first;
    std::uint8_t vertex = 0;
    std::string debug() const;
    friend bool operator==(const Interp&, const Interp&) = default;
};

struct Target {
    enum class Kind : std::uint8_t {
        Color,
        // Depth, stencil, sample mask.
        Depth,
        Null,
        Position,
        Param,
        // `param0` of a vertex shader without outputs.
        Unread,
        // The primitive export of a merged or mesh stage.
        Primitive,
        // A mesh program's per-primitive output.
        PrimitiveParam,
    };
    Kind kind = Kind::Null;
    // Color, Position: the index.
    std::uint8_t index = 0;
    // Param, PrimitiveParam.
    Usage usage;
    std::uint8_t row = 0;
    std::string debug() const;
    friend bool operator==(const Target&, const Target&) = default;
};

struct Export {
    Site site{};
    Target target;
    // Per channel, as the instruction enables them.
    std::array<std::optional<ir::Value>, 4> values;
    // Two f16 values per dword.
    bool compressed = false;
    // The program's last export.
    bool done = false;
    std::string debug() const;
    friend bool operator==(const Export&, const Export&) = default;
};

struct Io {
    // Input values the hardware loads, with their meaning.
    std::vector<std::pair<ir::Value, Input>> inputs;
    std::vector<std::pair<Site, Interp>> interps;
    std::vector<Export> exports;
    // Compute: how many SGPRs the hardware initializes.
    std::optional<std::uint8_t> initialized_sgprs;
    std::string debug() const;
    friend bool operator==(const Io&, const Io&) = default;
};

// Raises the I/O of `p`, built from `native`'s patched code. Fails for stages
// whose stage data is not read and on constructs not covered yet.
Result<Io> raise(const ir::Program& p, const NativeProgram& native);

} // namespace larp::shader::io
