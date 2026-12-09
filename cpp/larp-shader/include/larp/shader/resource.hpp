// Resource tracking (the Rust module `resource`; decision 0003): where each
// descriptor a program uses comes from, in terms of the root signature.
//
// Root parameters arrive in user SGPRs (RootParam): a descriptor table as the
// 32-bit heap address of its range, a root descriptor as a 64-bit buffer
// address, root constants as themselves. A root signature with dynamic
// resources adds the 32-bit base addresses of both heaps. Each descriptor
// operand and each scalar memory address is traced through the SSA values
// back to those parameters, by data flow: copies, phis that agree, additions.
#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "larp/shader/ir.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::resource {

// An instruction: block and index in ir::Block::insts.
using Site = std::pair<std::size_t, std::size_t>;

// A byte address: a root parameter's, plus a constant and at most one value
// the program computes.
struct Address {
    // Index into the layout, or CODE / MEMORY.
    std::size_t param = 0;
    // Added modulo 2^32.
    std::uint32_t offset = 0;
    std::optional<ir::Value> dynamic;
    std::string debug() const;
    friend bool operator==(const Address&, const Address&) = default;
};

// Address::param of the program's own code: the offset is then the byte offset
// in the code.
inline constexpr std::size_t CODE = std::numeric_limits<std::size_t>::max();
// Address::param of title memory at an address no root parameter gives
// (compute programs only).
inline constexpr std::size_t MEMORY = std::numeric_limits<std::size_t>::max() - 1;

struct Source {
    enum class Kind : std::uint8_t {
        // Dwords `first..` of what the scalar load at `load` reads.
        Loaded,
        // A buffer descriptor built around an address: `bits` OR-ed into dword
        // 1, dwords 2 and 3 as given.
        Built,
        // Fixed in the code.
        Constant,
        // Chosen by control flow: one source per predecessor of `block`.
        Phi,
        // Chosen by SCC (`value`): the source when it is set, then when clear.
        Select,
        // Dwords `first..` of what the vector load at `load` reads, per lane.
        Fetched,
        // Picked per lane by `v_cndmask_b32` reading the mask whose low dword
        // is `value`: where the lane's bit is set, then where it is clear.
        Lanes,
        // Per-lane dwords chosen by control flow: one source per predecessor of
        // `block`, none (`present` false) on an edge no accessing lane takes.
        LanePhi,
    };
    Kind kind = Kind::Constant;
    Site load{};
    std::uint8_t first = 0;
    Address address;
    std::uint32_t bits = 0;
    std::array<std::uint32_t, 2> words{};
    std::vector<std::uint32_t> constant;
    std::size_t block = 0;
    ir::Value value;
    std::vector<Source> args;
    // LanePhi: whether args[i] is there.
    std::vector<bool> present;

    static Source loaded(Site load, std::uint8_t first) {
        Source s;
        s.kind = Kind::Loaded;
        s.load = load;
        s.first = first;
        return s;
    }
    static Source fetched(Site load, std::uint8_t first) {
        Source s = loaded(load, first);
        s.kind = Kind::Fetched;
        return s;
    }
    // The sources this one picks from (itself unless a phi).
    std::vector<const Source*> leaves() const;
    std::string debug() const;
    friend bool operator==(const Source&, const Source&) = default;
};

enum class Role : std::uint8_t {
    // Image, buffer or `s_buffer_load` resource.
    Resource,
    Sampler,
};
std::string_view debug(Role r);

struct Descriptor {
    Site site{};
    Role role = Role::Resource;
    Source source;
    std::string debug() const;
    friend bool operator==(const Descriptor&, const Descriptor&) = default;
};

// A view-heap descriptor whose byte address can be evaluated when binding the
// draw, using a table base and a root constant.
struct RootIndexedView {
    std::uint8_t table_slot = 0;
    std::uint8_t constant_slot = 0;
    std::uint32_t constant_dword = 0;
    std::uint32_t byte_offset = 0;
    std::uint8_t shift = 0;
    std::string debug() const;
    friend bool operator==(const RootIndexedView&, const RootIndexedView&) = default;
};

// Where a ray-tracing node test reads its nodes.
struct BvhNodes {
    enum class Kind : std::uint8_t {
        // A buffer of the host: the descriptor is among Resources::descriptors.
        Resource,
        // Title memory by address: dwords 1 and 3 of the descriptor.
        Memory,
    };
    Kind kind = Kind::Resource;
    std::uint32_t word1 = 0;
    std::uint32_t word3 = 0;
    std::string debug() const;
    friend bool operator==(const BvhNodes&, const BvhNodes&) = default;
};

// Waterfall loops over descriptors that differ between lanes.
struct Waterfall {
    // The compares, true in every lane.
    std::vector<Site> compares;
    // The `v_readfirstlane_b32` results they compare.
    std::vector<ir::Value> reads;
    // Descriptor loads at a table offset among `reads`.
    std::vector<Site> loads;
    std::string debug() const;
    friend bool operator==(const Waterfall&, const Waterfall&) = default;
};

struct Resources {
    // Every scalar memory access by address, and every global memory access.
    std::vector<std::pair<Site, Address>> scalar;
    std::vector<Descriptor> descriptors;
    // Direct descriptor sources with a draw-evaluable index.
    std::vector<RootIndexedView> root_indexed_views;
    // User SGPRs holding root parameters: value on entry, layout index, dword.
    std::vector<std::tuple<ir::Value, std::size_t, std::uint32_t>> params;
    // Scalar loads of one descriptor the code keeps per lane in VGPRs.
    std::vector<Site> lane_copied;
    Waterfall waterfall;
    // Every `image_bvh*_intersect_ray`: where its nodes are.
    std::vector<std::pair<Site, BvhNodes>> bvh;
    std::string debug() const;
    friend bool operator==(const Resources&, const Resources&) = default;
};

// Traces every descriptor and scalar address of `p`, which runs as `stage`, to
// the root parameters in `layout`. Fails on the first one it cannot trace.
// `lanes`, `p` as one lane runs it, tells which paths the lanes that access a
// per-lane descriptor took and which writes they ran.
Result<Resources> track(const ir::Program& p, std::span<const RootParam> layout, HwStage stage,
                        const structure::Structured* lanes);

// The 32-bit value of an inline constant operand.
std::optional<std::uint32_t> inline_constant(std::uint8_t code);

} // namespace larp::shader::resource
