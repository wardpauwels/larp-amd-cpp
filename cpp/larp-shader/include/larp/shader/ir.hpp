// One-to-one SSA form of a native program (the Rust module `ir`; decision
// 0003, step 1).
//
// Every machine instruction becomes one Inst, except scheduling-only ones
// (`s_nop`, `s_waitcnt*`, `s_inst_prefetch`...), which are dropped. Each
// register dword is a variable: a read names the Value it sees, a write
// defines a new one, and Phis merge values where control flow joins. Nothing
// is raised: an instruction keeps its opcode and decoded fields, so its exact
// semantics stay with it.
//
// Implicit operands are explicit: SCC, M0, and EXEC, which every vector
// instruction reads. A write to a VGPR also reads the register's old value,
// because lanes disabled in EXEC keep it.
//
// M0-relative VGPR access (`v_movrels/d/sd_b32`, `v_swaprel_b32`) names its
// operand's whole possible range: from the encoded register up to the
// program's VGPR count, all read (and all written, for a destination).
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/shader/error.hpp"
#include "larp/shader/gfx10.hpp"

namespace larp::shader::ir {

// One register dword. Scalar codes as in Operand::Scalar: 0-105 SGPRs,
// 106/107 VCC, 108-123 trap temporaries, 124 M0, 126/127 EXEC. Codes from
// PARKED up are scalars the compiler parked in VGPR lanes (`unspill`): no
// machine instruction names them.
struct Reg {
    enum class Kind : std::uint8_t { S, Scc, V };
    Kind kind = Kind::S;
    std::uint8_t n = 0;

    static constexpr Reg s(std::uint8_t code) { return {Kind::S, code}; }
    static constexpr Reg scc() { return {Kind::Scc, 0}; }
    static constexpr Reg v(std::uint8_t reg) { return {Kind::V, reg}; }
    bool is_s() const { return kind == Kind::S; }
    bool is_v() const { return kind == Kind::V; }
    // Position in the order S(0..255), Scc, V(0..255) (also the Rust order).
    constexpr std::size_t index() const {
        return kind == Kind::S ? n : kind == Kind::Scc ? 256 : 257 + std::size_t{n};
    }
    std::string debug() const;
    friend constexpr bool operator==(const Reg& a, const Reg& b) { return a.index() == b.index(); }
    friend constexpr auto operator<=>(const Reg& a, const Reg& b) { return a.index() <=> b.index(); }
};

inline constexpr std::uint8_t VCC = 106;
inline constexpr std::uint8_t M0 = 124;
inline constexpr std::uint8_t EXEC = 126;
// The first scalar code past the machine's (0-127): see Reg.
inline constexpr std::uint8_t PARKED = 128;

// An SSA value: the content of one register dword (SCC: one bit).
struct Value {
    std::uint32_t id = 0;
    std::string debug() const;
    friend constexpr auto operator<=>(const Value&, const Value&) = default;
};

// Placeholder before renaming.
inline constexpr Value NONE{std::numeric_limits<std::uint32_t>::max()};

// An exit's successors (none, one or two), without allocating.
struct Succs {
    std::array<std::size_t, 2> at{};
    std::size_t n = 0;
    const std::size_t* begin() const { return at.data(); }
    const std::size_t* end() const { return at.data() + n; }
    std::size_t size() const { return n; }
    bool empty() const { return n == 0; }
    std::size_t operator[](std::size_t i) const { return at[i]; }
    std::vector<std::size_t> to_vec() const { return {begin(), end()}; }
};

struct Exit {
    enum class Kind : std::uint8_t {
        Jump,
        // `s_cbranch_*`, the block's last instruction.
        Branch,
        // `s_endpgm` and its variants.
        End,
        // `s_setpc_b64` to an address held in registers.
        Indirect,
    };
    Kind kind = Kind::End;
    // Jump: the target. Branch: taken.
    std::size_t taken = 0;
    std::size_t not_taken = 0;

    static Exit jump(std::size_t b) { return {Kind::Jump, b, 0}; }
    static Exit branch(std::size_t taken, std::size_t not_taken) { return {Kind::Branch, taken, not_taken}; }
    static Exit end() { return {Kind::End, 0, 0}; }
    static Exit indirect() { return {Kind::Indirect, 0, 0}; }
    Succs successors() const;
    std::string debug() const;
    friend bool operator==(const Exit& a, const Exit& b) {
        if (a.kind != b.kind) return false;
        if (a.kind == Kind::Jump) return a.taken == b.taken;
        if (a.kind == Kind::Branch) return a.taken == b.taken && a.not_taken == b.not_taken;
        return true;
    }
};

struct Phi {
    Reg reg;
    Value value;
    // One per predecessor, in Block::preds order.
    std::vector<Value> args;
    std::string debug() const;
    friend bool operator==(const Phi&, const Phi&) = default;
};

struct Inst {
    gfx10::Instruction machine;
    gfx10::Fields fields;
    // Every register dword read, with the value it holds.
    std::vector<std::pair<Reg, Value>> reads;
    // Every register dword written, with the value it receives.
    std::vector<std::pair<Reg, Value>> writes;

    std::string_view name() const { return machine.name_or_empty(); }
    // The value `reg` holds when this instruction reads it.
    std::optional<Value> read(Reg reg) const;
    // The value this instruction writes to `reg`.
    std::optional<Value> write(Reg reg) const;
    std::string debug() const;
    friend bool operator==(const Inst&, const Inst&) = default;
};

struct Block {
    // Byte offset of the block's first machine instruction (shared by a block
    // and its copies).
    std::size_t offset = 0;
    std::vector<std::size_t> preds;
    std::vector<Phi> phis;
    std::vector<Inst> insts;
    Exit exit;
    std::string debug() const;
    friend bool operator==(const Block&, const Block&) = default;
};

struct Program {
    bool wave64 = true;
    // VGPRs v0 up to this exist; bounds M0-relative access.
    std::uint16_t vgprs = 0;
    // In code order, then copies made to give every loop one entry; block 0
    // is the entry.
    std::vector<Block> blocks;
    // Registers read before any write, with their value on entry.
    std::vector<std::pair<Reg, Value>> inputs;
    std::string debug() const;
    friend bool operator==(const Program&, const Program&) = default;
};

// Decodes `code` and builds its SSA form; `vgprs` is the program's VGPR
// count. Fails on instructions the IR cannot express yet (Unsupported).
Result<Program> build(Bytes code, bool wave64, std::uint16_t vgprs);

// `p` with its blocks changed by `edit` (emit/sites), in SSA form anew:
// `edit` sees the blocks without phis and may change instructions and exits
// (it returns an error text to fail); the predecessors are recomputed.
Result<Program> rebuilt(const Program& p,
                        const std::function<std::optional<std::string_view>(std::vector<Block>&)>& edit);

// The IR instruction of `machine`, as build makes it (values unset); nothing
// if the IR drops it.
Result<std::optional<Inst>> inst_of(gfx10::Instruction machine, bool wave64, std::uint16_t vgprs);

// Duplicate a join for each proven (predecessor, join, destination) edge.
Result<Program> thread_edges(const Program& p, const std::vector<std::array<std::size_t, 3>>& edges);

// The program without its early-outs (`s_cbranch_execz` to a block that only
// ends the program); nothing if it has none.
std::optional<Program> without_early_outs(const Program& p);

// As without_early_outs, and also without the branches that only skip a
// region when no lane is left for it. Nothing if nothing changes.
std::optional<Program> without_skips(const Program& p, bool deep);

// Whether the stripped forms keep the branches they leave out as marks
// (emit::by_hash::STRIPPED_GONE); per thread.
bool gone_on();
// Sets gone_on() on this thread; returns what it was.
bool gone_on_swap(bool on);
// Runs `f` with gone_on() set to `on` on this thread.
template <class F>
auto with_gone(bool on, F&& f) {
    struct Restore {
        bool before;
        ~Restore() { gone_on_swap(before); }
    } restore{gone_on_swap(on)};
    return f();
}

// The way out of a loop for a lane that has no part in it: see ways.
struct Way {
    std::size_t to = 0;
    std::size_t header = 0;
    bool against = false;
    std::string debug() const;
    friend bool operator==(const Way&, const Way&) = default;
};

// Per block closed by a conditional branch inside a loop: the successor a
// lane takes that was out of EXEC at a branch a stripped form left out.
std::vector<std::optional<Way>> ways(const Program& p);

// An `s_cbranch_execz` that a stripped form left out.
struct Left {
    std::size_t block = 0;
    std::vector<bool> region;
    bool ends = false;
    std::optional<std::size_t> to;
    std::string debug() const;
    friend bool operator==(const Left&, const Left&) = default;
};

std::vector<Left> left(const Program& p);

std::vector<std::size_t> reverse_postorder(const std::vector<Block>& blocks);

std::optional<std::pair<std::size_t, std::size_t>> irreducible_edge(const std::vector<Block>& blocks,
                                                                     const std::vector<std::size_t>& order,
                                                                     const std::vector<std::size_t>& index);

std::vector<std::size_t> idoms(const std::vector<Block>& blocks, const std::vector<std::size_t>& order,
                               const std::vector<std::size_t>& index);

// Registers an instruction reads and writes, one per dword; nothing if the
// IR drops it.
using Effects = std::pair<std::vector<Reg>, std::vector<Reg>>;
Result<std::optional<Effects>> effects(const gfx10::Instruction& inst, const gfx10::Fields& fields,
                                       std::string_view name, std::uint8_t lanes, std::uint16_t vgprs);

// The registers `inst` of `p` reads as operands: its reads without the old
// value of a VGPR it only writes (defined with emit/sites).
std::vector<Reg> operand_reads(const Program& p, const Inst& inst);

} // namespace larp::shader::ir

template <>
struct std::hash<larp::shader::ir::Value> {
    std::size_t operator()(larp::shader::ir::Value v) const noexcept { return v.id; }
};
template <>
struct std::hash<larp::shader::ir::Reg> {
    std::size_t operator()(larp::shader::ir::Reg r) const noexcept { return r.index(); }
};

namespace larp::shader {
// Hash for pairs of small hashable keys (Value pairs, sites).
struct PairHash {
    template <class A, class B>
    std::size_t operator()(const std::pair<A, B>& p) const noexcept {
        return std::hash<A>{}(p.first) * 0x9E3779B97F4A7C15ULL ^ std::hash<B>{}(p.second);
    }
};
} // namespace larp::shader
