// Control-flow structurisation (see structure.hpp).
#include "larp/shader/structure.hpp"

#include <algorithm>
#include <format>

#include "larp/tracy/tracy.hpp"

namespace larp::shader::structure {

using gfx10::Operand;
using ir::Exit;
using ir::Inst;
using ir::Program;
using ir::Reg;
using ir::Value;
namespace f = gfx10::fields;

namespace {

constexpr std::size_t MAX_NODES = std::size_t{1} << 21;
// Case splits Bools::meet makes before it gives up.
constexpr std::size_t MAX_MEET = std::size_t{1} << 16;
// Conditions Meets keeps; past that, they are searched anew.
constexpr std::size_t MAX_MEETS = std::size_t{1} << 18;
constexpr std::size_t MAX_ROUNDS = 256;

const ShaderError TOO_LARGE = ShaderError::isa(0, "lane conditions too large");

thread_local bool LIVE_QUADS = true;

bool is_null_scalar(const Operand& op) { return op.kind == Operand::Kind::Scalar && op.code == gfx10::NULL_CODE; }

} // namespace

// ---- Bool, Atom, Meets ----

std::string Bool::debug() const { return std::format("Bool({})", id); }

std::vector<Value> Atom::values() const {
    switch (kind) {
    case Kind::Opaque:
        if (b != a) return {a, b};
        return {a};
    case Kind::Constant: return {};
    default: return {a};
    }
}

std::string Atom::debug() const {
    switch (kind) {
    case Kind::Lane: return std::format("Lane({})", a.debug());
    case Kind::Uniform: return std::format("Uniform({})", a.debug());
    case Kind::Phi: return std::format("Phi({})", a.debug());
    case Kind::Quad: return std::format("Quad({})", a.debug());
    case Kind::QuadLive: return std::format("QuadLive({})", a.debug());
    case Kind::Opaque: return std::format("Opaque({}, {})", a.debug(), b.debug());
    case Kind::Constant: return std::format("Constant({})", constant);
    }
    return {};
}

std::size_t Meets::Hash::operator()(std::span<const std::uint32_t> s) const noexcept {
    std::uint64_t h = s.size();
    for (std::uint32_t x : s) h = (std::rotl(h, 5) ^ x) * 0x517cc1b727220a95ULL;
    return static_cast<std::size_t>(h);
}

bool Meets::contains(std::span<const std::uint32_t> c) const { return none_.find(c) != none_.end(); }

void Meets::insert(std::span<const std::uint32_t> c) { none_.emplace(c.begin(), c.end()); }

// ---- Bools ----

Bools::Bools() { nodes_ = {{TERMINAL, 0, 0}, {TERMINAL, 1, 1}}; }

Bools Bools::reversed() const {
    Bools b;
    b.atoms_.assign(atoms_.rbegin(), atoms_.rend());
    b.born_.assign(born_.rbegin(), born_.rend());
    for (std::size_t v = 0; v < b.atoms_.size(); ++v) b.ids_.insert_or_assign(b.atoms_[v], static_cast<std::uint32_t>(v));
    return b;
}

Bools Bools::same_nodes() const {
    Bools b = *this;
    b.memo_ = {};
    return b;
}

Bool Bools::import(const Bools& other, Bool x, Memo& memo) {
    if (x == Bool::TRUE || x == Bool::FALSE) return x;
    if (const Bool* r = memo.find(x)) return *r;
    Triple n = other.nodes_[x.id];
    Bool lo = import(other, Bool{n.b}, memo);
    Bool hi = import(other, Bool{n.c}, memo);
    std::uint32_t var = *ids_.find(other.atoms_[n.a]);
    Bool v = mk(var, Bool::FALSE, Bool::TRUE);
    Bool r = ite(v, hi, lo);
    memo.insert_or_assign(x, r);
    return r;
}

std::optional<Bools::Node> Bools::node(Bool b) const {
    Triple n = nodes_[b.id];
    if (n.a == TERMINAL) return std::nullopt;
    return Node{atoms_[n.a], Bool{n.b}, Bool{n.c}};
}

std::vector<Atom> Bools::support(Bool b) const {
    auto vs = vars(b);
    std::sort(vs.begin(), vs.end());
    std::vector<Atom> out;
    out.reserve(vs.size());
    for (std::uint32_t v : vs) out.push_back(atoms_[v]);
    return out;
}

std::vector<std::uint32_t> Bools::vars(Bool b) const {
    std::vector<Bool> seen;
    std::vector<std::uint32_t> vs;
    std::vector<Bool> stack{b};
    while (!stack.empty()) {
        Bool x = stack.back();
        stack.pop_back();
        Triple n = nodes_[x.id];
        if (n.a == TERMINAL || std::find(seen.begin(), seen.end(), x) != seen.end()) continue;
        seen.push_back(x);
        if (std::find(vs.begin(), vs.end(), n.a) == vs.end()) vs.push_back(n.a);
        stack.push_back(Bool{n.b});
        stack.push_back(Bool{n.c});
    }
    return vs;
}

Bool Bools::atom(const Atom& a, std::size_t born) {
    auto [at, fresh] = ids_.try_emplace(a, static_cast<std::uint32_t>(atoms_.size()));
    if (fresh) {
        atoms_.push_back(a);
        born_.push_back(born);
    }
    return mk(*at, Bool::FALSE, Bool::TRUE);
}

Bool Bools::mk(std::uint32_t v, Bool lo, Bool hi) {
    if (lo == hi) return lo;
    Triple key{v, lo.id, hi.id};
    if (const Bool* b = unique_.find(key)) return *b;
    if (nodes_.size() >= MAX_NODES) {
        // The caller fails once it sees `overflow`.
        overflow_ = true;
        return Bool::FALSE;
    }
    Bool b{static_cast<std::uint32_t>(nodes_.size())};
    nodes_.push_back(key);
    unique_.insert_or_assign(key, b);
    return b;
}

std::pair<Bool, Bool> Bools::split(Bool b, std::uint32_t v) const {
    Triple n = nodes_[b.id];
    if (n.a == v) return {Bool{n.b}, Bool{n.c}};
    return {b, b};
}

Bool Bools::ite(Bool f, Bool g, Bool h) {
    if (f == Bool::TRUE || g == h) return g;
    if (f == Bool::FALSE) return h;
    if (g == Bool::TRUE && h == Bool::FALSE) return f;
    Triple key{f.id, g.id, h.id};
    if (const Bool* r = memo_.find(key)) return *r;
    std::uint32_t v = std::min({nodes_[f.id].a, nodes_[g.id].a, nodes_[h.id].a});
    auto [f0, f1] = split(f, v);
    auto [g0, g1] = split(g, v);
    auto [h0, h1] = split(h, v);
    Bool lo = ite(f0, g0, h0);
    Bool hi = ite(f1, g1, h1);
    Bool r = mk(v, lo, hi);
    memo_.insert_or_assign(key, r);
    return r;
}

Bool Bools::and_(Bool a, Bool b) { return ite(a, b, Bool::FALSE); }
Bool Bools::or_(Bool a, Bool b) { return ite(a, Bool::TRUE, b); }
Bool Bools::not_(Bool a) { return ite(a, Bool::FALSE, Bool::TRUE); }
Bool Bools::xor_(Bool a, Bool b) {
    Bool nb = not_(b);
    return ite(a, nb, b);
}

bool Bools::meet(std::span<const std::pair<Bool, bool>> all) const {
    Meets seen;
    return meet_seen(all, seen);
}

bool Bools::meet_seen(std::span<const std::pair<Bool, bool>> all, Meets& seen) const {
    return meet_within(all, MAX_MEET, seen);
}

bool Bools::meet_within(std::span<const std::pair<Bool, bool>> all, std::size_t budget, Meets& seen) const {
    std::vector<std::uint32_t> work;
    work.reserve(all.size() * 4);
    for (const auto& [b, holds] : all) work.push_back(b.id << 1 | (holds ? 1u : 0u));
    return meet_in(0, work, budget, seen);
}

bool Bools::meet_in(std::size_t at, std::vector<std::uint32_t>& work, std::size_t& budget, Meets& seen) const {
    // Constants either fail or say nothing.
    std::size_t kept = at;
    for (std::size_t i = at; i < work.size(); ++i) {
        std::uint32_t b = work[i] >> 1;
        bool holds = (work[i] & 1) != 0;
        if (b > Bool::TRUE.id) {
            work[kept++] = work[i];
        } else if ((b == Bool::TRUE.id) != holds) {
            work.resize(at);
            return false;
        }
    }
    work.resize(kept);
    if (kept == at || budget == 0) {
        work.resize(at);
        return true;
    }
    // As a set: neither order nor repeats change the search.
    std::sort(work.begin() + static_cast<std::ptrdiff_t>(at), work.end());
    std::size_t end = at + 1;
    for (std::size_t i = at + 1; i < kept; ++i) {
        if (work[i] != work[end - 1]) work[end++] = work[i];
    }
    work.resize(end);
    if (seen.contains(std::span<const std::uint32_t>(work.data() + at, end - at))) {
        work.resize(at);
        return false;
    }
    budget -= 1;
    std::uint32_t v = TERMINAL;
    for (std::size_t i = at; i < end; ++i) v = std::min(v, nodes_[work[i] >> 1].a);
    bool found = false;
    for (bool value : {false, true}) {
        for (std::size_t i = at; i < end; ++i) {
            auto [lo, hi] = split(Bool{work[i] >> 1}, v);
            std::uint32_t code = (value ? hi : lo).id << 1 | (work[i] & 1);
            work.push_back(code);
        }
        if (meet_in(end, work, budget, seen)) {
            found = true;
            break;
        }
    }
    if (!found && seen.size() < MAX_MEETS) seen.insert(std::span<const std::uint32_t>(work.data() + at, end - at));
    work.resize(at);
    return found;
}

bool Bools::implies(Bool a, Bool b) {
    Bool nb = not_(b);
    return and_(a, nb) == Bool::FALSE;
}

Bool Bools::forget(Bool b, std::size_t from, Memo& memo) {
    Triple n = nodes_[b.id];
    if (n.a == TERMINAL) return b;
    if (const Bool* r = memo.find(b)) return *r;
    Bool lo = forget(Bool{n.b}, from, memo);
    Bool hi = forget(Bool{n.c}, from, memo);
    Bool r = born_[n.a] >= from ? or_(lo, hi) : mk(n.a, lo, hi);
    memo.insert_or_assign(b, r);
    return r;
}

Bool Bools::restrict(Bool b, std::uint32_t v, bool value, Memo& memo) {
    Triple n = nodes_[b.id];
    if (n.a == TERMINAL || n.a > v) return b;
    if (n.a == v) return value ? Bool{n.c} : Bool{n.b};
    if (const Bool* r = memo.find(b)) return *r;
    Bool l = restrict(Bool{n.b}, v, value, memo);
    Bool h = restrict(Bool{n.c}, v, value, memo);
    Bool r = mk(n.a, l, h);
    memo.insert_or_assign(b, r);
    return r;
}

std::optional<Bool> Bools::var(const Atom& a) {
    const std::uint32_t* v = ids_.find(a);
    if (!v) return std::nullopt;
    return mk(*v, Bool::FALSE, Bool::TRUE);
}

Bool Bools::compose(Bool b, Bool var, Bool f) {
    std::uint32_t v = nodes_[var.id].a;
    if (v == TERMINAL) return b;
    Memo m1, m2;
    Bool hi = restrict(b, v, true, m1);
    Bool lo = restrict(b, v, false, m2);
    return ite(f, hi, lo);
}

Bool Bools::given(Bool b, Bool known) {
    for (std::uint32_t v : vars(b)) {
        Bool x = mk(v, Bool::FALSE, Bool::TRUE);
        Bool nx = not_(x);
        if (implies(known, x)) {
            Memo m;
            b = restrict(b, v, true, m);
        } else if (implies(known, nx)) {
            Memo m;
            b = restrict(b, v, false, m);
        }
    }
    return b;
}

// ---- Reordered ----

Reordered::Reordered(const Bools& of) : b_(of.reversed()) {}

std::optional<Bool> Reordered::import(const Bools& of, Bool x) {
    Bool r = b_.import(of, x, from_);
    if (b_.overflowed()) return std::nullopt;
    return r;
}

// ---- LaneExit, Structured ----

std::string LaneExit::debug() const {
    switch (kind) {
    case Kind::Jump: return std::format("Jump({})", taken);
    case Kind::Branch:
        return std::format("Branch {{ when: {}, taken: {}, not_taken: {} }}", when.debug(), taken, not_taken);
    case Kind::End: return "End";
    case Kind::Indirect: return "Indirect";
    }
    return {};
}

std::optional<Bool> Structured::mask_bits(Value low, std::optional<Value> high) const {
    if (high) {
        auto it = paired_masks.find({low, *high});
        if (it == paired_masks.end()) return std::nullopt;
        return it->second;
    }
    auto it = masks.find(low);
    if (it == masks.end()) return std::nullopt;
    return it->second;
}

std::unordered_set<Value> live_quad_sources(const Program& program) {
    std::unordered_set<Value> sources;
    for (const auto& b : program.blocks) {
        for (const auto& inst : b.insts) {
            if (inst.name().starts_with("s_wqm_b")) {
                for (const auto& r : inst.reads) {
                    if (r.first.is_s()) sources.insert(r.second);
                }
            }
        }
    }
    return sources;
}

bool live_quads_on() { return LIVE_QUADS; }
bool live_quads_swap(bool on) {
    bool was = LIVE_QUADS;
    LIVE_QUADS = on;
    return was;
}

// ---- Lanes ----

using KeyMap = std::unordered_map<Key, Bool, PairHash>;
using Site = std::pair<std::size_t, std::size_t>;

namespace {

// A mask join taken as `value` in every lane that reaches `block`.
struct Join {
    std::size_t block;
    Value id;
    bool value;
    bool derived;
    std::vector<Key> args;
};

// A mask join represented as Atom::Phi.
struct PhiJoin {
    std::size_t block;
    Value id;
    bool derived;
    std::vector<Key> args;
};

struct SopMasks {
    std::optional<std::pair<Key, Bool>> dst;
    std::optional<std::pair<Key, Bool>> exec;
    bool derived = false;
    std::optional<Bool> scc;
};

struct ValueHash {
    std::size_t operator()(Value v) const noexcept { return v.id; }
};

template <class T>
const T* find_in(const std::unordered_map<Key, T, PairHash>& m, const Key& k) {
    auto it = m.find(k);
    return it == m.end() ? nullptr : &it->second;
}

} // namespace

class Lanes {
public:
    explicit Lanes(const Program& p) : p(p) {}
    Result<void> init();

    std::vector<std::vector<std::optional<Bool>>> masks_in_order();
    Bool edge(Bool c, std::size_t q, bool taken);
    std::pair<std::vector<Value>, std::vector<Value>> check_joins(const std::vector<Bool>& cond);
    Result<Structured> finish(const std::vector<std::vector<std::optional<Bool>>>& execs,
                              const std::vector<Bool>& cond);
    template <class F>
    std::optional<Key> key(F&& value, std::uint8_t code) const {
        auto lo = value(Reg::s(code));
        if (!lo) return std::nullopt;
        Value hi = *lo;
        if (p.wave64) {
            auto h = value(Reg::s(static_cast<std::uint8_t>(code + 1)));
            if (!h) return std::nullopt;
            hi = *h;
        }
        return Key{*lo, hi};
    }
    std::optional<Key> read_key(const Inst& inst, std::uint8_t code) const {
        return key([&](Reg r) { return inst.read(r); }, code);
    }
    std::optional<Key> write_key(const Inst& inst, std::uint8_t code) const {
        return key([&](Reg r) { return inst.write(r); }, code);
    }
    std::size_t born(Value v) const;
    Bool exec(const Inst& inst);
    std::pair<Bool, bool> mask(Key k);
    std::optional<std::pair<Bool, bool>> join(Key k);
    std::optional<std::pair<Bool, bool>> operand(const Inst& inst, const Operand& op);
    std::optional<SopMasks> sop(const Inst& inst);
    bool clear_after_loop(Value scc) const;
    std::optional<Bool> combine(std::string_view f, Bool a, Bool c);
    void step(const Inst& inst, std::optional<Bool> exec);
    std::optional<bool> wave_kind(const Inst& inst) const;
    Bool branch(const Inst& inst);
    Result<std::vector<Bool>> paths();
    void reset();

    const Program& p;
    std::vector<std::size_t> order;
    std::vector<std::size_t> index;
    std::vector<std::vector<std::pair<std::size_t, bool>>> incoming;
    FlatMap<Value, Site, ValueHash> defs;
    FlatMap<Value, Site, ValueHash> phis;
    std::unordered_set<Value> unresolved;
    std::unordered_set<Value> derived_phis;
    Bools b;
    KeyMap masks;
    KeyMap other;
    std::vector<Key> seen;
    std::unordered_map<Value, Bool> scc_lane;
    std::vector<Join> joins;
    std::vector<PhiJoin> phi_joins;
    std::unordered_set<Value> phi_join_ids;
    std::vector<Bool> first;
    std::vector<std::optional<Bool>> when;
    std::unordered_set<Value> active;
    std::unordered_set<std::size_t> wide;
    std::unordered_set<Value> scc_every;
    std::vector<std::optional<bool>> wave_any;
    std::vector<std::optional<Bool>> left;
    std::unordered_set<Value> quad_sources;
    std::unordered_map<Value, Bool> scc_quad;
};

namespace {

// `ir::build` splits irreducible loops; checked again because everything here
// assumes a reducible graph.
Result<void> check_reducible(const Program& p, const std::vector<std::size_t>& order,
                             const std::vector<std::size_t>& index) {
    if (auto e = ir::irreducible_edge(p.blocks, order, index)) {
        return std::unexpected(ShaderError::unsupported(p.blocks[e->first].offset, "irreducible control flow"));
    }
    return {};
}

} // namespace

Result<void> Lanes::init() {
    const auto& blocks = p.blocks;
    order = ir::reverse_postorder(blocks);
    index.assign(blocks.size(), SIZE_MAX);
    for (std::size_t i = 0; i < order.size(); ++i) index[order[i]] = i;
    if (auto r = check_reducible(p, order, index); !r) return r;
    incoming.assign(blocks.size(), {});
    for (std::size_t bi = 0; bi < blocks.size(); ++bi) {
        const auto& block = blocks[bi];
        auto succs = block.exit.successors();
        for (std::size_t k = 0; k < succs.size(); ++k) incoming[succs[k]].emplace_back(bi, k == 0);
        for (std::size_t i = 0; i < block.phis.size(); ++i) phis.insert_or_assign(block.phis[i].value, {bi, i});
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            for (const auto& w : block.insts[i].writes) defs.insert_or_assign(w.second, {bi, i});
        }
    }
    first.assign(blocks.size(), Bool::FALSE);
    when.assign(blocks.size(), std::nullopt);
    wave_any.assign(blocks.size(), std::nullopt);
    left.assign(blocks.size(), std::nullopt);
    if (LIVE_QUADS) quad_sources = live_quad_sources(p);
    return {};
}

void Lanes::reset() {
    b = Bools();
    masks.clear();
    other.clear();
    seen.clear();
    scc_lane.clear();
    scc_quad.clear();
    scc_every.clear();
    std::fill(wave_any.begin(), wave_any.end(), std::nullopt);
    joins.clear();
    phi_joins.clear();
    phi_join_ids.clear();
    std::fill(first.begin(), first.end(), Bool::FALSE);
    std::fill(when.begin(), when.end(), std::nullopt);
    std::fill(left.begin(), left.end(), std::nullopt);
    active.clear();
}

std::vector<std::vector<std::optional<Bool>>> Lanes::masks_in_order() {
    auto input = [&](Reg reg) -> std::optional<Value> {
        for (const auto& i : p.inputs) {
            if (i.first == reg) return i.second;
        }
        return std::nullopt;
    };
    if (auto lo = input(Reg::s(ir::EXEC))) {
        Value hi = *lo;
        if (p.wave64) hi = input(Reg::s(ir::EXEC + 1)).value_or(*lo);
        masks.insert_or_assign({*lo, hi}, Bool::TRUE);
        active.insert(*lo);
    }
    std::vector<std::vector<std::optional<Bool>>> execs;
    execs.reserve(p.blocks.size());
    for (const auto& bl : p.blocks) execs.emplace_back(bl.insts.size());
    for (std::size_t n = 0; n < order.size(); ++n) {
        std::size_t bi = order[n];
        Bool c = n == 0 ? Bool::TRUE : Bool::FALSE;
        for (std::size_t k = 0; k < incoming[bi].size(); ++k) {
            auto [q, taken] = incoming[bi][k];
            if (index[q] < n) {
                Bool e = edge(first[q], q, taken);
                c = b.or_(c, e);
            }
        }
        first[bi] = c;
        const auto& block = p.blocks[bi];
        // EXEC joined at the block's entry holds the lanes that arrive.
        for (const auto& phi : block.phis) {
            if (phi.reg == Reg::s(ir::EXEC)) active.insert(phi.value);
        }
        // EXEC where known in this block (read or written so far).
        std::optional<Bool> now;
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const Inst& inst = block.insts[i];
            if (inst.read(Reg::s(ir::EXEC))) {
                Bool e = exec(inst);
                execs[bi][i] = e;
                now = e;
            }
            step(inst, now);
            if (auto k = write_key(inst, ir::EXEC)) {
                if (const Bool* m = find_in(masks, *k)) {
                    now = *m;
                } else if (const Bool* o = find_in(other, *k)) {
                    now = *o;
                } else {
                    now = std::nullopt;
                }
            }
        }
        if (block.exit.kind == Exit::Kind::Branch && !block.insts.empty()) {
            const Inst& last = block.insts.back();
            when[bi] = branch(last);
            wave_any[bi] = wave_kind(last);
        }
        // A branch a stripped form left out: the block only goes on, and the
        // lane's condition for it is kept beside the path conditions.
        if (block.exit.kind == Exit::Kind::Jump && !block.insts.empty() &&
            block.insts.back().name() == "s_cbranch_execz") {
            left[bi] = branch(block.insts.back());
        }
    }
    return execs;
}

Bool Lanes::edge(Bool c, std::size_t q, bool taken) {
    if (wide.contains(q)) {
        // the wave's decision: it says nothing about this lane's own bit
        return c;
    }
    if (!when[q]) return c;
    Bool w = *when[q];
    if (taken) return b.and_(c, w);
    Bool nw = b.not_(w);
    return b.and_(c, nw);
}

std::pair<std::vector<Value>, std::vector<Value>> Lanes::check_joins(const std::vector<Bool>& cond) {
    std::vector<Value> wrong;
    std::vector<Value> new_derived;
    std::unordered_set<Value> seen_derived;
    std::size_t j = 0;
    std::size_t pj = 0;
    // Checking an argument can resolve another join; it is checked too.
    while (j < joins.size() || pj < phi_joins.size()) {
        while (j < joins.size()) {
            std::size_t block = joins[j].block;
            Value id = joins[j].id;
            bool value = joins[j].value;
            bool was_derived = joins[j].derived;
            bool failed = false;
            auto args = joins[j].args;
            for (std::size_t n = 0; n < args.size(); ++n) {
                auto [q, taken] = incoming[block][n];
                Bool e = edge(cond[q], q, taken);
                auto [m, d] = mask(args[n]);
                if (!was_derived && d && !derived_phis.contains(id) && seen_derived.insert(id).second) {
                    new_derived.push_back(id);
                }
                if (!value) m = b.not_(m);
                if (!failed && !b.implies(e, m)) {
                    wrong.push_back(id);
                    failed = true;
                }
            }
            ++j;
        }
        while (pj < phi_joins.size()) {
            Value id = phi_joins[pj].id;
            bool was_derived = phi_joins[pj].derived;
            auto args = phi_joins[pj].args;
            for (const Key& a : args) {
                auto d = mask(a).second;
                if (!was_derived && d && !derived_phis.contains(id) && seen_derived.insert(id).second) {
                    new_derived.push_back(id);
                }
            }
            ++pj;
        }
    }
    return {wrong, new_derived};
}

Result<Structured> Lanes::finish(const std::vector<std::vector<std::optional<Bool>>>& execs,
                                 const std::vector<Bool>& cond) {
    auto pjs = std::move(phi_joins);
    phi_joins.clear();
    std::unordered_map<Value, std::vector<Bool>> phi_masks;
    phi_masks.reserve(pjs.size());
    // (per joined mask: its block, and what each edge brings where the edge is
    // taken; only where a stripped form left a branch out)
    auto sites = ir::left(p);
    struct Joined {
        Value id;
        std::size_t block;
        std::vector<Bool> brought;
    };
    std::vector<Joined> joined;
    for (auto& pj : pjs) {
        std::vector<Bool> brought;
        std::vector<Bool> in;
        for (std::size_t n = 0; n < pj.args.size(); ++n) {
            auto [q, taken] = incoming[pj.block][n];
            Bool e = edge(cond[q], q, taken);
            Bool m = mask(pj.args[n]).first;
            if (!sites.empty()) brought.push_back(b.and_(m, e));
            in.push_back(b.given(m, e));
        }
        if (!sites.empty()) joined.push_back({pj.id, pj.block, std::move(brought)});
        phi_masks[pj.id] = std::move(in);
    }
    const auto& blocks = p.blocks;
    std::vector<std::vector<std::optional<Bool>>> guards;
    guards.reserve(blocks.size());
    for (std::size_t n = 0; n < blocks.size(); ++n) {
        const auto& block = blocks[n];
        std::vector<std::optional<Bool>> g;
        g.reserve(block.insts.size());
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const auto& inst = block.insts[i];
            const auto& ex = execs[n][i];
            bool scalar = std::holds_alternative<f::Sop>(inst.fields) || std::holds_alternative<f::Sopp>(inst.fields) ||
                          std::holds_alternative<f::Smem>(inst.fields);
            if (!ex || scalar) {
                g.push_back(std::nullopt);
            } else if (b.implies(cond[n], *ex)) {
                g.push_back(std::nullopt);
            } else {
                g.push_back(b.given(*ex, cond[n]));
            }
        }
        guards.push_back(std::move(g));
    }
    std::vector<LaneExit> exits;
    exits.reserve(blocks.size());
    for (std::size_t n = 0; n < blocks.size(); ++n) {
        const Exit& e = blocks[n].exit;
        LaneExit x;
        switch (e.kind) {
        case Exit::Kind::Jump:
            x.kind = LaneExit::Kind::Jump;
            x.taken = e.taken;
            break;
        case Exit::Kind::End: x.kind = LaneExit::Kind::End; break;
        case Exit::Kind::Indirect: x.kind = LaneExit::Kind::Indirect; break;
        case Exit::Kind::Branch:
            x.kind = LaneExit::Kind::Branch;
            x.when = b.given(when[n].value_or(Bool::FALSE), cond[n]);
            x.taken = e.taken;
            x.not_taken = e.not_taken;
            break;
        }
        exits.push_back(x);
    }
    if (b.overflow_) return std::unexpected(TOO_LARGE);
    // Exports go by low dword. A low dword read with two high dwords names no
    // one mask: it is left out.
    std::unordered_map<Value, Value> high;
    std::unordered_set<Value> split;
    auto note = [&](const Key& k) {
        auto [it, fresh] = high.try_emplace(k.first, k.second);
        if (it->second != k.second) split.insert(k.first);
    };
    for (const auto& e : masks) note(e.first);
    for (const auto& e : other) note(e.first);
    for (const auto& k : seen) note(k);
    std::erase_if(masks, [&](const auto& e) { return split.contains(e.first.first); });
    std::erase_if(active, [&](Value lo) { return split.contains(lo); });
    std::unordered_map<std::size_t, Bool> left_out;
    SiteSet revived;
    std::unordered_set<std::size_t> leaks;
    for (const auto& site : sites) {
        if (!left[site.block]) continue;
        Bool gone = *left[site.block];
        Bool stayed = b.not_(gone);
        // Masks joined inside the region hold only lanes that stayed if every
        // edge brings only such lanes, taking the same of the other joins.
        std::vector<std::size_t> tame;
        for (std::size_t jx = 0; jx < joined.size(); ++jx) {
            if (site.region[joined[jx].block]) tame.push_back(jx);
        }
        Bool known;
        for (;;) {
            known = Bool::TRUE;
            for (std::size_t jx : tame) {
                std::size_t bn = index[joined[jx].block];
                Bool phi = b.atom(Atom::phi(joined[jx].id), bn);
                Bool nt = b.not_(phi);
                Bool within = b.or_(nt, stayed);
                known = b.and_(known, within);
            }
            std::size_t before = tame.size();
            std::erase_if(tame, [&](std::size_t jx) {
                for (Bool m : joined[jx].brought) {
                    Bool mm = b.and_(m, known);
                    if (!b.implies(mm, stayed)) return true;
                }
                return false;
            });
            if (tame.size() == before) break;
        }
        for (std::size_t x = 0; x < blocks.size(); ++x) {
            if (!site.region[x]) continue;
            for (std::size_t i = 0; i < execs[x].size(); ++i) {
                if (!execs[x][i]) continue;
                Bool e = b.and_(*execs[x][i], cond[x]);
                e = b.and_(e, known);
                if (!b.implies(e, stayed)) revived.insert({x, i});
            }
        }
        // EXEC as the region leaves it.
        bool wave64 = p.wave64;
        std::vector<std::pair<Key, Bool>> handed;
        for (std::size_t t = 0; t < blocks.size(); ++t) {
            if (site.region[t]) continue;
            const auto& block = blocks[t];
            auto arg = [&](Reg reg, std::size_t n) -> std::optional<Value> {
                for (const auto& f : block.phis) {
                    if (f.reg == reg) return f.args[n];
                }
                return std::nullopt;
            };
            for (std::size_t n = 0; n < incoming[t].size(); ++n) {
                auto [q, taken] = incoming[t][n];
                if (!site.region[q]) continue;
                auto lo = arg(Reg::s(ir::EXEC), n);
                if (!lo) continue;
                Value hi = wave64 ? arg(Reg::s(ir::EXEC + 1), n).value_or(*lo) : *lo;
                Bool e = edge(cond[q], q, taken);
                handed.push_back({{*lo, hi}, e});
            }
            for (const auto& inst : block.insts) {
                auto k = read_key(inst, ir::EXEC);
                if (!k) continue;
                std::optional<std::size_t> made;
                if (const Site* d = defs.find(k->first)) {
                    made = d->first;
                } else if (const Site* ph = phis.find(k->first)) {
                    made = ph->first;
                }
                if (made && site.region[*made]) handed.push_back({*k, Bool::TRUE});
            }
        }
        for (const auto& [k, e] : handed) {
            const Bool* mp = find_in(masks, k);
            if (!mp) mp = find_in(other, k);
            if (!mp) continue;
            Bool m = b.and_(*mp, e);
            m = b.and_(m, known);
            if (!b.implies(m, stayed)) leaks.insert(site.block);
        }
        left_out.insert_or_assign(site.block, b.given(gone, cond[site.block]));
    }
    if (!sites.empty() && b.overflow_) return std::unexpected(TOO_LARGE);
    Structured s;
    for (const auto& [k, m] : masks) s.masks.insert_or_assign(k.first, m);
    for (const auto& [k, m] : masks) {
        if (k.first != k.second) s.highs.insert_or_assign(k.second, k.first);
    }
    if (p.wave64) s.paired_masks = masks;
    s.active = std::move(active);
    s.wide = std::move(wide);
    s.wave_any = std::move(wave_any);
    for (const auto& [scc, m] : scc_lane) {
        if (!scc_every.contains(scc)) s.scc_some.insert_or_assign(scc, m);
    }
    s.phi_masks = std::move(phi_masks);
    s.left = std::move(left_out);
    s.revived = std::move(revived);
    s.leaks = std::move(leaks);
    s.bools = std::move(b);
    s.exits = std::move(exits);
    s.guards = std::move(guards);
    s.reach = cond;
    return s;
}

std::size_t Lanes::born(Value v) const {
    if (const Site* d = defs.find(v)) return index[d->first];
    if (const Site* ph = phis.find(v)) return index[ph->first];
    return 0;
}

Bool Lanes::exec(const Inst& inst) {
    auto k = read_key(inst, ir::EXEC);
    if (!k) return Bool::TRUE;
    return mask(*k).first;
}

std::pair<Bool, bool> Lanes::mask(Key k) {
    if (const Bool* m = find_in(masks, k)) return {*m, true};
    if (const Bool* m = find_in(other, k)) return {*m, false};
    Bool m;
    bool derived;
    if (auto j = join(k)) {
        m = j->first;
        derived = j->second;
    } else {
        const Site* lo = defs.find(k.first);
        const Site* hi = defs.find(k.second);
        auto def = [&](const Site* d) -> const Inst* { return d ? &p.blocks[d->first].insts[d->second] : nullptr; };
        std::optional<Bool> found;
        if (lo && hi && *lo == *hi) {
            if (auto r = sop(*def(lo)); r && r->dst) found = r->dst->second;
        }
        // What an EXEC write the pass does not follow leaves there.
        auto exec_write = [&](const Site* d, Value v) {
            const Inst* i = def(d);
            return i && (i->write(Reg::s(ir::EXEC)) == v || i->write(Reg::s(ir::EXEC + 1)) == v);
        };
        derived = exec_write(lo, k.first) || exec_write(hi, k.second);
        // The atom holds both dwords as read here.
        if (found) {
            m = *found;
        } else {
            std::size_t bn = std::max(born(k.first), born(k.second));
            m = b.atom(Atom::opaque(k.first, k.second), bn);
        }
    }
    (derived ? masks : other).insert_or_assign(k, m);
    return {m, derived};
}

std::optional<std::pair<Bool, bool>> Lanes::join(Key k) {
    const Site* lo_p = phis.find(k.first);
    const Site* hi_p = phis.find(k.second);
    std::optional<Site> lo = lo_p ? std::optional<Site>(*lo_p) : std::nullopt;
    std::optional<Site> hi = hi_p ? std::optional<Site>(*hi_p) : std::nullopt;
    std::size_t block;
    if (lo && hi && lo->first != hi->first) return std::nullopt;
    if (lo) {
        block = lo->first;
    } else if (hi) {
        block = hi->first;
    } else {
        return std::nullopt;
    }
    const auto& target = p.blocks[block];
    auto arg = [&](const std::optional<Site>& phi, Value own, std::size_t n) {
        return phi ? target.phis[phi->second].args[n] : own;
    };
    std::vector<Key> args;
    args.reserve(target.preds.size());
    for (std::size_t n = 0; n < target.preds.size(); ++n) args.push_back({arg(lo, k.first, n), arg(hi, k.second, n)});
    Value id = lo ? k.first : k.second;
    bool derived = derived_phis.contains(id);
    // (edge condition, mask) per forward edge; back edges come later.
    std::vector<std::pair<Bool, Bool>> forward;
    for (std::size_t n = 0; n < args.size(); ++n) {
        auto [q, taken] = incoming[block][n];
        if (index[q] < index[block]) {
            auto [m, d] = mask(args[n]);
            derived |= d;
            Bool e = edge(first[q], q, taken);
            forward.push_back({e, m});
        } else {
            seen.push_back(args[n]);
        }
    }
    if (forward.size() == args.size() && !forward.empty() &&
        std::all_of(forward.begin(), forward.end(), [&](const auto& x) { return x.second == forward[0].second; })) {
        return std::pair{forward[0].second, derived};
    }
    if (!unresolved.contains(id)) {
        for (bool value : {true, false}) {
            bool holds = true;
            for (const auto& [e, m0] : forward) {
                Bool m = value ? m0 : b.not_(m0);
                if (!b.implies(e, m)) {
                    holds = false;
                    break;
                }
            }
            if (holds) {
                joins.push_back({block, id, value, derived, args});
                return std::pair{value ? Bool::TRUE : Bool::FALSE, derived};
            }
        }
    }
    if (phi_join_ids.insert(id).second) phi_joins.push_back({block, id, derived, args});
    std::size_t bn = index[block];
    return std::pair{b.atom(Atom::phi(id), bn), derived};
}

std::optional<std::pair<Bool, bool>> Lanes::operand(const Inst& inst, const Operand& op) {
    bool wave64 = p.wave64;
    auto constant = [&](std::uint64_t v) {
        if (!wave64) v &= 0xFFFFFFFFull;
        if (v == 0) return Bool::FALSE;
        if (v == (wave64 ? ~0ull : 0xFFFFFFFFull)) return Bool::TRUE;
        return b.atom(Atom::constant_mask(v), 0);
    };
    if (op.kind == Operand::Kind::Scalar && op.code != gfx10::NULL_CODE) {
        auto k = read_key(inst, op.code);
        if (!k) return std::nullopt;
        return mask(*k);
    }
    if (op.kind == Operand::Kind::Const && op.code >= 128 && op.code <= 208) {
        std::int64_t v = op.code <= 192 ? std::int64_t{op.code} - 128 : 192 - std::int64_t{op.code};
        return std::pair{constant(static_cast<std::uint64_t>(v)), false};
    }
    if (op.kind == Operand::Kind::Literal) return std::pair{constant(op.value), false};
    return std::nullopt;
}

std::optional<SopMasks> Lanes::sop(const Inst& inst) {
    const auto* sp = std::get_if<f::Sop>(&inst.fields);
    if (!sp) return std::nullopt;
    std::string_view width = p.wave64 ? "_b64" : "_b32";
    std::string_view op = inst.name();
    if (!op.starts_with("s_") || !op.ends_with(width) || op.size() < 2 + width.size()) return std::nullopt;
    op = op.substr(2, op.size() - 2 - width.size());
    std::optional<Key> dst;
    if (sp->dst && sp->dst->kind == Operand::Kind::Scalar && sp->dst->code != gfx10::NULL_CODE) {
        dst = write_key(inst, sp->dst->code);
    }
    auto exec_out = write_key(inst, ir::EXEC);
    std::optional<bool> save;
    std::string_view fn = op;
    if (op.ends_with("_saveexec")) {
        save = true;
        fn = op.substr(0, op.size() - 9);
    } else if (op.ends_with("_wrexec")) {
        save = false;
        fn = op.substr(0, op.size() - 7);
    }
    bool derived = exec_out.has_value() || save.has_value();
    auto arg = [&](std::size_t n) -> std::optional<Bool> {
        if (n >= sp->src.size()) return std::nullopt;
        auto r = operand(inst, sp->src[n]);
        if (!r) return std::nullopt;
        derived |= r->second;
        return r->first;
    };
    auto with = [](const std::optional<Key>& k, Bool m) -> std::optional<std::pair<Key, Bool>> {
        if (!k) return std::nullopt;
        return std::pair{*k, m};
    };
    if (save) {
        auto s = arg(0);
        if (!s) return std::nullopt;
        Bool ex = exec(inst);
        auto nw = combine(fn, *s, ex);
        if (!nw) return std::nullopt;
        Bool saved = *save ? ex : *nw;
        return SopMasks{with(dst, saved), with(exec_out, *nw), derived, *nw};
    }
    Bool result;
    std::optional<Bool> scc;
    if (op == "mov") {
        auto a = arg(0);
        if (!a) return std::nullopt;
        result = *a;
    } else if (op == "not") {
        auto a = arg(0);
        if (!a) return std::nullopt;
        result = b.not_(*a);
        scc = result;
    } else if (op == "wqm") {
        auto a = arg(0);
        if (!a) return std::nullopt;
        std::optional<Key> d = dst ? dst : exec_out;
        if (!d) return std::nullopt;
        Value lo = d->first;
        std::size_t bn = born(lo);
        Bool q = b.atom(Atom::quad(lo), bn);
        result = b.or_(*a, q);
        scc = result;
    } else if (op == "cselect") {
        auto a = arg(0);
        if (!a) return std::nullopt;
        auto c = arg(1);
        if (!c) return std::nullopt;
        auto sc = inst.read(Reg::scc());
        if (!sc) return std::nullopt;
        if (clear_after_loop(*sc)) {
            result = *c;
        } else {
            std::size_t bn = born(*sc);
            Bool u = b.atom(Atom::uniform(*sc), bn);
            result = b.ite(u, *a, *c);
        }
    } else {
        auto a = arg(0);
        if (!a) return std::nullopt;
        auto c = arg(1);
        if (!c) return std::nullopt;
        auto r = combine(op, *a, *c);
        if (!r) return std::nullopt;
        result = *r;
        scc = result;
    }
    return SopMasks{with(dst, result), with(exec_out, result), derived, scc};
}

bool Lanes::clear_after_loop(Value scc) const {
    const Site* d = defs.find(scc);
    if (!d) return false;
    const auto& block = p.blocks[d->first];
    std::size_t i = d->second;
    if (i >= block.insts.size() || block.insts.empty()) return false;
    const Inst& writer = block.insts[i];
    const Inst& last = block.insts.back();
    auto ex = writer.write(Reg::s(ir::EXEC));
    bool back = block.exit.kind == Exit::Kind::Branch && index[block.exit.taken] <= index[d->first];
    return back && i + 2 == block.insts.size() && ex.has_value() && last.name() == "s_cbranch_execnz" &&
           last.read(Reg::s(ir::EXEC)) == ex &&
           (!p.wave64 || last.read(Reg::s(ir::EXEC + 1)) == writer.write(Reg::s(ir::EXEC + 1)));
}

std::optional<Bool> Lanes::combine(std::string_view fn, Bool a, Bool c) {
    if (fn == "and") return b.and_(a, c);
    if (fn == "or") return b.or_(a, c);
    if (fn == "xor") return b.xor_(a, c);
    if (fn == "andn2") {
        Bool nc = b.not_(c);
        return b.and_(a, nc);
    }
    if (fn == "orn2") {
        Bool nc = b.not_(c);
        return b.or_(a, nc);
    }
    if (fn == "andn1") {
        Bool na = b.not_(a);
        return b.and_(na, c);
    }
    if (fn == "orn1") {
        Bool na = b.not_(a);
        return b.or_(na, c);
    }
    if (fn == "nand") {
        Bool r = b.and_(a, c);
        return b.not_(r);
    }
    if (fn == "nor") {
        Bool r = b.or_(a, c);
        return b.not_(r);
    }
    if (fn == "xnor") {
        Bool r = b.xor_(a, c);
        return b.not_(r);
    }
    return std::nullopt;
}

void Lanes::step(const Inst& inst, std::optional<Bool> ex) {
    std::string_view name = inst.name();
    if (const auto* sp = std::get_if<f::Sop>(&inst.fields)) {
        const auto& src = sp->src;
        bool takes_mask = false;
        for (const Operand& s : src) {
            if (s.kind == Operand::Kind::Scalar && s.code != gfx10::NULL_CODE) {
                if (auto k = read_key(inst, s.code)) {
                    bool phi = phis.contains(k->first) || phis.contains(k->second);
                    takes_mask |= masks.contains(*k) || (phi && mask(*k).second);
                }
            }
        }
        bool touches_exec = inst.write(Reg::s(ir::EXEC)).has_value() || inst.read(Reg::s(ir::EXEC)).has_value();
        if (takes_mask || touches_exec) {
            auto r = sop(inst);
            if (r && r->derived) {
                std::vector<std::pair<Key, Bool>> list;
                if (r->dst) list.push_back(*r->dst);
                if (r->exec) list.push_back(*r->exec);
                for (const auto& [k, m] : list) {
                    masks.insert_or_assign(k, m);
                    // EXEC itself holds the lanes that run here.
                    if ((r->exec && r->exec->first == k) || (ex && b.implies(m, *ex))) active.insert(k.first);
                }
                auto scc = inst.write(Reg::scc());
                if (scc && r->scc) {
                    scc_lane.insert_or_assign(*scc, *r->scc);
                    // A kill: SCC is "the result is not zero", and `s_wqm` widens
                    // the result into EXEC past the branch on it.
                    if (r->dst && !r->exec && r->dst->second == *r->scc && quad_sources.contains(r->dst->first.first)) {
                        Value k0 = r->dst->first.first;
                        std::size_t bn = born(k0);
                        Bool q = b.atom(Atom::quad_live(k0), bn);
                        scc_quad.insert_or_assign(*scc, q);
                    }
                }
            }
        }
        // `s_cmp_eq/lg` of a mask: "no lane differs" per lane.
        std::string_view width = p.wave64 ? "64" : "32";
        if (takes_mask && name.starts_with("s_cmp_")) {
            auto scc = inst.write(Reg::scc());
            std::string_view rest = name.substr(6);
            if (scc && rest.ends_with(width)) {
                std::string_view r = rest.substr(0, rest.size() - width.size());
                if ((r == "eq_u" || r == "lg_u") && src.size() == 2) {
                    // (both operands are looked at, as the Rust tuple does)
                    auto a = operand(inst, src[0]);
                    auto c = operand(inst, src[1]);
                    if (a && c) {
                        Bool ne = b.xor_(a->first, c->first);
                        Bool m = rest.starts_with("eq") ? b.not_(ne) : ne;
                        scc_lane.insert_or_assign(*scc, m);
                        if (rest.starts_with("eq")) scc_every.insert(*scc);
                    }
                }
            }
        }
        // `s_bcnt1` of a mask every running lane sees alike: its SCC is each
        // lane's own bit.
        if (takes_mask && name.starts_with("s_bcnt1_i32_b")) {
            auto scc = inst.write(Reg::scc());
            if (scc && src.size() == 1) {
                auto o = operand(inst, src[0]);
                if (o && o->second) {
                    Bool m = o->first;
                    Bool e = ex.value_or(Bool::TRUE);
                    Bool own = b.given(m, e);
                    if (b.implies(m, e)) {
                        auto sup = b.support(own);
                        if (std::all_of(sup.begin(), sup.end(),
                                        [](const Atom& a) { return a.kind == Atom::Kind::Uniform; })) {
                            scc_lane.insert_or_assign(*scc, own);
                        }
                    }
                }
            }
        }
    } else if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
        Bool e = exec(inst);
        auto lane = [&](Key k) {
            std::size_t bn = born(k.first);
            Bool a = b.atom(Atom::lane(k.first), bn);
            Bool m = b.and_(e, a);
            masks.insert_or_assign(k, m);
            active.insert(k.first);
        };
        // A select reads a mask nothing else may: a join of compare results is
        // resolved here, as for EXEC. A carry-in is only recorded for `finish`.
        if ((name == "v_cndmask_b32" || name.find("_co_ci_") != std::string_view::npos) && v->src.size() > 2 &&
            v->src[2].kind == Operand::Kind::Scalar && v->src[2].code != gfx10::NULL_CODE) {
            if (auto k = read_key(inst, v->src[2].code)) {
                if (name == "v_cndmask_b32") {
                    mask(*k);
                } else {
                    seen.push_back(*k);
                }
            }
        }
        if (name == "v_div_fmas_f32" || name == "v_div_fmas_f64") {
            if (auto k = read_key(inst, ir::VCC)) mask(*k);
        }
        if (name.starts_with("v_cmpx")) {
            if (auto k = write_key(inst, ir::EXEC)) lane(*k);
        } else {
            std::vector<Operand> ops;
            if (v->dst && name.starts_with("v_cmp")) ops.push_back(*v->dst);
            if (v->carry) ops.push_back(*v->carry);
            for (const Operand& op : ops) {
                if (op.kind == Operand::Kind::Scalar) {
                    if (auto k = write_key(inst, op.code)) lane(*k);
                }
            }
        }
    }
}

std::optional<bool> Lanes::wave_kind(const Inst& inst) const {
    std::string_view n = inst.name();
    if (n == "s_cbranch_execnz" || n == "s_cbranch_vccnz") return true;
    if (n == "s_cbranch_execz" || n == "s_cbranch_vccz") return false;
    if (n == "s_cbranch_scc0" || n == "s_cbranch_scc1") {
        auto scc = inst.read(Reg::scc());
        if (!scc || !scc_lane.contains(*scc)) return std::nullopt;
        bool every = scc_every.contains(*scc);
        return (n == "s_cbranch_scc1") != every;
    }
    return std::nullopt;
}

Bool Lanes::branch(const Inst& inst) {
    Bool e = exec(inst);
    std::string_view n = inst.name();
    if (n == "s_cbranch_execz") return b.not_(e);
    if (n == "s_cbranch_execnz") return e;
    if (n == "s_cbranch_vccz" || n == "s_cbranch_vccnz") {
        Bool vcc = Bool::FALSE;
        if (auto k = read_key(inst, ir::VCC)) vcc = mask(*k).first;
        Bool any = b.and_(vcc, e);
        return n.ends_with("nz") ? any : b.not_(any);
    }
    auto scc = inst.read(Reg::scc());
    if (!scc) return Bool::FALSE;
    Bool set;
    if (auto it = scc_quad.find(*scc); it != scc_quad.end()) {
        set = it->second;
    } else if (auto it2 = scc_lane.find(*scc); it2 != scc_lane.end()) {
        set = it2->second;
    } else {
        std::size_t bn = born(*scc);
        set = b.atom(Atom::uniform(*scc), bn);
    }
    return n == "s_cbranch_scc1" ? set : b.not_(set);
}

Result<std::vector<Bool>> Lanes::paths() {
    std::size_t n = p.blocks.size();
    std::vector<Bool> cond(n, Bool::FALSE);
    if (!order.empty()) cond[order[0]] = Bool::TRUE;
    for (std::size_t round = 0; round < MAX_ROUNDS; ++round) {
        bool changed = false;
        for (std::size_t i = 1; i < order.size(); ++i) {
            std::size_t s = order[i];
            Bool c = Bool::FALSE;
            for (std::size_t k = 0; k < incoming[s].size(); ++k) {
                auto [q, taken] = incoming[s][k];
                Bool e = edge(cond[q], q, taken);
                if (i <= index[q]) {
                    Bools::Memo memo;
                    e = b.forget(e, i, memo);
                }
                c = b.or_(c, e);
            }
            if (c != cond[s]) {
                cond[s] = c;
                changed = true;
            }
        }
        if (b.overflow_) return std::unexpected(TOO_LARGE);
        if (!changed) return cond;
    }
    return std::unexpected(ShaderError::isa(0, "lane conditions do not settle"));
}

Result<Structured> structure(const Program& program) { return structure_wide(program, {}); }

Result<Structured> structure_wide(const Program& program, const std::unordered_set<std::size_t>& wide) {
    tracy::Zone zone = LARP_TRACY_ZONE("shader: structurise");
    Lanes l(program);
    if (auto r = l.init(); !r) return std::unexpected(r.error());
    l.wide = wide;
    for (;;) {
        auto execs = l.masks_in_order();
        auto cond = l.paths();
        if (!cond) return std::unexpected(cond.error());
        auto [wrong, new_derived] = l.check_joins(*cond);
        if (l.b.overflowed()) return std::unexpected(TOO_LARGE);
        if (wrong.empty() && new_derived.empty()) return l.finish(execs, *cond);
        l.unresolved.insert(wrong.begin(), wrong.end());
        l.derived_phis.insert(new_derived.begin(), new_derived.end());
        l.reset();
    }
}

} // namespace larp::shader::structure
