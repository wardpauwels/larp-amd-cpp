// Control-flow structurisation (the Rust module `structure`; decision 0003):
// the program as one lane runs it, without EXEC.
//
// Lane masks (EXEC, compare and carry results, the SGPRs they are saved in)
// become per-lane booleans (Bools). A branch on a wave-wide test of a mask
// becomes a branch on the lane's own bit; a path-sensitive pass then proves,
// for each vector instruction, that EXEC holds in every lane that reaches it;
// what it cannot prove stays as the instruction's guard.
//
// A pixel program's kill is the exception (live_quad_sources): a killed lane
// of a quad that still has a live lane runs on in whole-quad mode, and its
// condition for leaving is that no lane of its quad is live (Atom::QuadLive).
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "larp/shader/flat_map.hpp"
#include "larp/shader/ir.hpp"

namespace larp::shader::structure {

// A per-lane boolean: a node of Bools. Equal functions are equal nodes.
struct Bool {
    std::uint32_t id = 0;
    static const Bool FALSE;
    static const Bool TRUE;
    std::string debug() const;
    friend constexpr auto operator<=>(const Bool&, const Bool&) = default;
};
inline constexpr Bool Bool::FALSE{0};
inline constexpr Bool Bool::TRUE{1};

// What a variable of Bools stands for.
struct Atom {
    enum class Kind : std::uint8_t {
        // The lane's bit of the compare or carry result in this VALU-written value.
        Lane,
        // An SCC value, the same in every lane.
        Uniform,
        // A lane mask joined at a block entry, by its low dword's phi.
        Phi,
        // `s_wqm` result: some lane of the quad is in the source mask.
        Quad,
        // Some lane of the quad has its bit of this mask value set.
        QuadLive,
        // A mask the pass cannot see into: (low dword, high dword) as read.
        Opaque,
        // A constant mask other than all lanes or none.
        Constant,
    };
    Kind kind = Kind::Lane;
    ir::Value a;
    ir::Value b;
    std::uint64_t constant = 0;

    static Atom lane(ir::Value v) { return {Kind::Lane, v, {}, 0}; }
    static Atom uniform(ir::Value v) { return {Kind::Uniform, v, {}, 0}; }
    static Atom phi(ir::Value v) { return {Kind::Phi, v, {}, 0}; }
    static Atom quad(ir::Value v) { return {Kind::Quad, v, {}, 0}; }
    static Atom quad_live(ir::Value v) { return {Kind::QuadLive, v, {}, 0}; }
    static Atom opaque(ir::Value lo, ir::Value hi) { return {Kind::Opaque, lo, hi, 0}; }
    static Atom constant_mask(std::uint64_t c) { return {Kind::Constant, {}, {}, c}; }

    // The values the atom's lane bit is read from.
    std::vector<ir::Value> values() const;
    std::string debug() const;
    friend bool operator==(const Atom&, const Atom&) = default;
};

struct AtomHash {
    std::size_t operator()(const Atom& a) const noexcept {
        return (static_cast<std::size_t>(a.kind) * 0x9E3779B97F4A7C15ULL) ^ (std::size_t{a.a.id} << 1) ^
               (std::size_t{a.b.id} << 33) ^ static_cast<std::size_t>(a.constant);
    }
};

struct Triple {
    std::uint32_t a, b, c;
    friend bool operator==(const Triple&, const Triple&) = default;
};
struct TripleHash {
    std::size_t operator()(const Triple& t) const noexcept {
        return (std::size_t{t.a} * 0x9E3779B97F4A7C15ULL) ^ (std::size_t{t.b} << 21) ^ (std::size_t{t.c} << 42) ^
               t.c;
    }
};
struct BoolHash {
    std::size_t operator()(Bool b) const noexcept { return b.id; }
};

// What Bools::meet found out about one Bools: the conditions no lane satisfies.
class Meets {
public:
    bool contains(std::span<const std::uint32_t> c) const;
    void insert(std::span<const std::uint32_t> c);
    std::size_t size() const { return none_.size(); }

private:
    struct Hash {
        using is_transparent = void;
        std::size_t operator()(std::span<const std::uint32_t> s) const noexcept;
        std::size_t operator()(const std::vector<std::uint32_t>& s) const noexcept {
            return (*this)(std::span<const std::uint32_t>(s));
        }
    };
    struct Eq {
        using is_transparent = void;
        bool operator()(std::span<const std::uint32_t> a, std::span<const std::uint32_t> b) const noexcept {
            return std::equal(a.begin(), a.end(), b.begin(), b.end());
        }
    };
    std::unordered_set<std::vector<std::uint32_t>, Hash, Eq> none_;
};

class Lanes;
class Reordered;

// Reduced ordered binary decision diagrams over Atoms.
class Bools {
public:
    Bools();

    // The atom tested at the top of `b` and the results when it is false and
    // true; nothing for the constants.
    struct Node {
        Atom atom;
        Bool lo;
        Bool hi;
    };
    std::optional<Node> node(Bool b) const;
    // The atoms `b` depends on, in variable order.
    std::vector<Atom> support(Bool b) const;

    Bool and_(Bool a, Bool b);
    Bool or_(Bool a, Bool b);
    Bool not_(Bool a);
    Bool xor_(Bool a, Bool b);
    Bool ite(Bool f, Bool g, Bool h);

    // Whether some lane can satisfy every (b, holds) of `all` at once. Yes when
    // the search grows too large to finish.
    bool meet(std::span<const std::pair<Bool, bool>> all) const;
    bool meet_seen(std::span<const std::pair<Bool, bool>> all, Meets& seen) const;

    bool implies(Bool a, Bool b);
    bool overflowed() const { return overflow_; }
    // The variable of `atom` as a boolean, if any function so far depends on it.
    std::optional<Bool> var(const Atom& atom);
    // `b` with the variable `var` replaced by the function `f`.
    Bool compose(Bool b, Bool var, Bool f);
    // `b` with every atom born at a reverse-postorder index for which `gone`
    // holds existentially quantified.
    template <class F>
    Bool forget_where(Bool b, F&& gone) {
        FlatMap<Bool, Bool, BoolHash> memo;
        return forget_where_go(b, gone, memo);
    }
    // `b` with each atom that `known` decides replaced by its value.
    Bool given(Bool b, Bool known);
    // How many nodes (constants included).
    std::size_t size() const { return nodes_.size(); }

private:
    friend class Lanes;
    friend class Reordered;
    using Memo = FlatMap<Bool, Bool, BoolHash>;

    Bools reversed() const;
    Bools same_nodes() const;
    Bool import(const Bools& other, Bool x, Memo& memo);
    std::vector<std::uint32_t> vars(Bool b) const;
    Bool atom(const Atom& atom, std::size_t born);
    Bool mk(std::uint32_t v, Bool lo, Bool hi);
    std::pair<Bool, Bool> split(Bool b, std::uint32_t v) const;
    bool meet_within(std::span<const std::pair<Bool, bool>> all, std::size_t budget, Meets& seen) const;
    bool meet_in(std::size_t at, std::vector<std::uint32_t>& work, std::size_t& budget, Meets& seen) const;
    Bool forget(Bool b, std::size_t from, Memo& memo);
    Bool restrict(Bool b, std::uint32_t v, bool value, Memo& memo);
    template <class F>
    Bool forget_where_go(Bool b, F& gone, Memo& memo) {
        Triple n = nodes_[b.id];
        if (n.a == TERMINAL) return b;
        if (const Bool* r = memo.find(b)) return *r;
        Bool lo = forget_where_go(Bool{n.b}, gone, memo);
        Bool hi = forget_where_go(Bool{n.c}, gone, memo);
        Bool r = gone(born_[n.a]) ? or_(lo, hi) : mk(n.a, lo, hi);
        memo.insert_or_assign(b, r);
        return r;
    }

    static constexpr std::uint32_t TERMINAL = 0xFFFFFFFFu;

    // (variable, low, high); nodes 0 and 1 are the constants.
    std::vector<Triple> nodes_;
    FlatMap<Triple, Bool, TripleHash> unique_;
    FlatMap<Triple, Bool, TripleHash> memo_;
    std::vector<Atom> atoms_;
    // Reverse-postorder index of the block that defines each atom.
    std::vector<std::size_t> born_;
    FlatMap<Atom, std::uint32_t, AtomHash> ids_;
    bool overflow_ = false;
};

// The lane booleans of a Bools in the opposite variable order, the latest atom
// at the root: the form they are lowered to code from.
class Reordered {
public:
    explicit Reordered(const Bools& of);
    // `x`, a node of `of`, as a node here; nothing once this table is full.
    std::optional<Bool> import(const Bools& of, Bool x);
    std::optional<Bools::Node> node(Bool b) const { return b_.node(b); }

private:
    Bools b_;
    Bools::Memo from_;
};

// How a lane leaves a block.
struct LaneExit {
    enum class Kind : std::uint8_t { Jump, Branch, End, Indirect };
    Kind kind = Kind::End;
    // Jump: the target. Branch: taken.
    std::size_t taken = 0;
    std::size_t not_taken = 0;
    // Branch: to `taken` in lanes where `when` holds.
    Bool when;
    std::string debug() const;
    friend bool operator==(const LaneExit&, const LaneExit&) = default;
};

using Key = std::pair<ir::Value, ir::Value>;
using SiteSet = std::unordered_set<std::pair<std::size_t, std::size_t>, PairHash>;

// A Program as one lane runs it: same blocks, per-lane branches.
struct Structured {
    Bools bools;
    // Per block.
    std::vector<LaneExit> exits;
    // Per block and instruction: the condition, beyond reaching it, under which
    // a lane runs a vector instruction; nothing when reaching it is enough.
    std::vector<std::vector<std::optional<Bool>>> guards;
    // Per block: what holds in every lane that enters it.
    std::vector<Bool> reach;
    // The lane's bit of each lane-mask value, by its low dword's value.
    std::unordered_map<ir::Value, Bool> masks;
    // Exact Wave64 pairs for checking masks at their uses.
    std::unordered_map<Key, Bool, PairHash> paired_masks;
    // Wave64 masks: low dword's value by the high dword's.
    std::unordered_map<ir::Value, ir::Value> highs;
    // Masks (low dwords) set only in lanes whose EXEC bit is set where they are written.
    std::unordered_set<ir::Value> active;
    // Incoming lane boolean per predecessor edge for each Atom::Phi id.
    std::unordered_map<ir::Value, std::vector<Bool>> phi_masks;
    // Blocks whose closing branch the whole wave takes together (structure_wide).
    std::unordered_set<std::size_t> wide;
    // Per block closed by a branch on a lane mask: whether the console takes it
    // when some lane's `when` holds (true) or when every lane's does (false).
    std::vector<std::optional<bool>> wave_any;
    // SCC values a mask operation sets when some lane's bit of its result is set.
    std::unordered_map<ir::Value, Bool> scc_some;
    // Per block closed by an `s_cbranch_execz` a stripped form left out: the
    // lane's own condition for it.
    std::unordered_map<std::size_t, Bool> left;
    // Instructions inside such a region whose EXEC is not known to hold only
    // lanes that were in EXEC at the branch.
    SiteSet revived;
    // Such branches (by block) whose region may hand on an EXEC with lanes
    // that were not in EXEC at the branch.
    std::unordered_set<std::size_t> leaks;

    std::optional<Bool> mask_bits(ir::Value low, std::optional<ir::Value> high) const;
};

// The mask values an `s_wqm` reads (low and high dwords).
std::unordered_set<ir::Value> live_quad_sources(const ir::Program& program);

// Whether killed lanes go on with their quad (off inside without_live_quads).
bool live_quads_on();
bool live_quads_swap(bool on);
// `f` with a pixel program's killed lanes leaving at the kill on their own bit.
template <class F>
auto without_live_quads(F&& f) {
    struct Restore {
        bool before;
        ~Restore() { live_quads_swap(before); }
    } restore{live_quads_swap(false)};
    return f();
}

// Builds the per-lane form of `program`.
Result<Structured> structure(const ir::Program& program);
// structure, with the branches that close the blocks of `wide` kept as the
// console has them: one decision for the whole wave.
Result<Structured> structure_wide(const ir::Program& program, const std::unordered_set<std::size_t>& wide);

} // namespace larp::shader::structure
