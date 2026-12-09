// Resource tracking (see resource.hpp).
#include "larp/shader/resource.hpp"

#include <algorithm>
#include <bit>
#include <expected>
#include <format>
#include <map>
#include <tuple>

#include "larp/shader/bvh.hpp"
#include "larp/tracy/tracy.hpp"

namespace larp::shader::resource {

using gfx10::Operand;
using ir::Exit;
using ir::Inst;
using ir::Program;
using ir::Reg;
using ir::Value;
using structure::Bool;
using structure::LaneExit;
using structure::Structured;
namespace f = gfx10::fields;

namespace {

constexpr std::uint8_t NULL_CODE = gfx10::NULL_CODE;

// The reasons an address traces to no root parameter for which the address is
// then taken as it stands (MEMORY).
constexpr std::string_view RAW[] = {
    "an address not from a root parameter",
    "an address from a root parameter that is no address",
    "an address in an SGPR that is no root parameter",
    "an address loaded from memory",
    "an address from a phi",
};

constexpr std::size_t MAX_ROUNDS = 64;
constexpr std::size_t MAX_JOINS = 8;
// VGPR values followed for one dword of a descriptor kept per lane.
constexpr std::size_t MAX_COPIES = 64;

template <class T>
using Why = std::expected<T, std::string_view>;

// A dword after copy propagation.
struct Term {
    bool is_const = false;
    std::uint32_t c = 0;
    Value v;
    static Term constant(std::uint32_t c) { return {true, c, {}}; }
    static Term value(Value v) { return {false, 0, v}; }
    friend bool operator==(const Term& a, const Term& b) {
        return a.is_const == b.is_const && (a.is_const ? a.c == b.c : a.v == b.v);
    }
};

// A 32-bit sum: optional root parameter (as its first dword), constant,
// optional computed term.
struct Sum {
    std::optional<Value> base;
    std::uint32_t offset = 0;
    std::optional<Value> dynamic;
};

struct Moved {
    bool is_const = false;
    std::uint32_t c = 0;
    Value v;
    static Moved constant(std::uint32_t c) { return {true, c, {}}; }
    static Moved value(Value v) { return {false, 0, v}; }
    friend bool operator==(const Moved& a, const Moved& b) {
        return a.is_const == b.is_const && (a.is_const ? a.c == b.c : a.v == b.v);
    }
};

using Known = std::vector<std::pair<Bool, bool>>;

bool scalar_op(const Operand& op) { return op.kind == Operand::Kind::Scalar; }
bool vector_op(const Operand& op) { return op.kind == Operand::Kind::Vector; }

std::optional<std::uint32_t> lane_of(const Operand& op) {
    if (op.kind == Operand::Kind::Const) return inline_constant(op.code);
    if (op.kind == Operand::Kind::Literal) return op.value;
    return std::nullopt;
}

bool plain(const gfx10::Valu& f) { return f.abs == 0 && f.neg == 0 && !f.sdwa && !f.dpp; }

// What dword `k` of a move's result copies.
std::optional<Moved> copy_source(const Inst& inst, std::size_t k) {
    const auto* sp = std::get_if<f::Sop>(&inst.fields);
    if (!sp) return std::nullopt;
    std::string_view name = inst.name();
    if (name == "s_movk_i32") {
        if (!sp->imm) return std::nullopt;
        return Moved::constant(static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(*sp->imm))));
    }
    if (sp->src.empty()) return std::nullopt;
    const Operand& src = sp->src[0];
    bool mov = name == "s_mov_b32" || name == "s_mov_b64";
    if (mov && scalar_op(src) && src.code != NULL_CODE) {
        auto v = inst.read(Reg::s(static_cast<std::uint8_t>(src.code + k)));
        if (!v) return std::nullopt;
        return Moved::value(*v);
    }
    if (mov && scalar_op(src)) return Moved::constant(0);
    if (name == "s_mov_b32" && src.kind == Operand::Kind::Literal) return Moved::constant(src.value);
    if (name == "s_mov_b32" && src.kind == Operand::Kind::Const) {
        auto x = inline_constant(src.code);
        if (!x) return std::nullopt;
        return Moved::constant(*x);
    }
    if (name == "s_brev_b32" && src.kind == Operand::Kind::Const) {
        auto x = inline_constant(src.code);
        if (!x) return std::nullopt;
        std::uint32_t r = 0;
        for (int i = 0; i < 32; ++i) r |= ((*x >> i) & 1u) << (31 - i);
        return Moved::constant(r);
    }
    if (name == "s_not_b32" && src.kind == Operand::Kind::Const) {
        auto x = inline_constant(src.code);
        if (!x) return std::nullopt;
        return Moved::constant(~*x);
    }
    // 64-bit inline integers are sign-extended.
    if (name == "s_mov_b64" && src.kind == Operand::Kind::Const && src.code >= 128 && src.code <= 208) {
        auto low = inline_constant(src.code);
        if (!low) return std::nullopt;
        return Moved::constant(k == 0 ? *low : static_cast<std::uint32_t>(static_cast<std::int32_t>(*low) >> 31));
    }
    return std::nullopt;
}

std::string site_debug(Site s) { return std::format("({}, {})", s.first, s.second); }

std::string opt_value(const std::optional<Value>& v) { return v ? std::format("Some({})", v->debug()) : "None"; }

template <class T, class F>
std::string list(const std::vector<T>& xs, F&& f) {
    std::string out = "[";
    for (std::size_t i = 0; i < xs.size(); ++i) {
        if (i) out += ", ";
        out += f(xs[i]);
    }
    return out + "]";
}

} // namespace

std::optional<std::uint32_t> inline_constant(std::uint8_t code) {
    auto fl = [](float x) { return std::bit_cast<std::uint32_t>(x); };
    if (code >= 128 && code <= 192) return std::uint32_t{code} - 128;
    if (code >= 193 && code <= 208) return static_cast<std::uint32_t>(192 - std::int32_t{code});
    switch (code) {
    case 240: return fl(0.5f);
    case 241: return fl(-0.5f);
    case 242: return fl(1.0f);
    case 243: return fl(-1.0f);
    case 244: return fl(2.0f);
    case 245: return fl(-2.0f);
    case 246: return fl(4.0f);
    case 247: return fl(-4.0f);
    case 248: return 0x3E22F983u;
    default: return std::nullopt;
    }
}

// ---- debug ----

std::string Address::debug() const {
    return std::format("Address {{ param: {}, offset: {}, dynamic: {} }}", param, offset, opt_value(dynamic));
}

std::vector<const Source*> Source::leaves() const {
    std::vector<const Source*> out;
    switch (kind) {
    case Kind::Phi:
    case Kind::Select:
    case Kind::Lanes:
        for (const auto& a : args) {
            auto l = a.leaves();
            out.insert(out.end(), l.begin(), l.end());
        }
        return out;
    case Kind::LanePhi:
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (!present[i]) continue;
            auto l = args[i].leaves();
            out.insert(out.end(), l.begin(), l.end());
        }
        return out;
    default: return {this};
    }
}

std::string Source::debug() const {
    auto sources = [](const std::vector<Source>& xs) { return list(xs, [](const Source& s) { return s.debug(); }); };
    switch (kind) {
    case Kind::Loaded: return std::format("Loaded {{ load: {}, first: {} }}", site_debug(load), first);
    case Kind::Built:
        return std::format("Built {{ address: {}, bits: {}, words: [{}, {}] }}", address.debug(), bits, words[0],
                           words[1]);
    case Kind::Constant:
        return std::format("Constant({})", list(constant, [](std::uint32_t x) { return std::to_string(x); }));
    case Kind::Phi: return std::format("Phi {{ block: {}, args: {} }}", block, sources(args));
    case Kind::Select: return std::format("Select {{ scc: {}, args: {} }}", value.debug(), sources(args));
    case Kind::Fetched: return std::format("Fetched {{ load: {}, first: {} }}", site_debug(load), first);
    case Kind::Lanes: return std::format("Lanes {{ mask: {}, args: {} }}", value.debug(), sources(args));
    case Kind::LanePhi: {
        std::string out = std::format("LanePhi {{ block: {}, args: [", block);
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (i) out += ", ";
            out += present[i] ? std::format("Some({})", args[i].debug()) : std::string("None");
        }
        return out + "] }";
    }
    }
    return {};
}

std::string_view debug(Role r) { return r == Role::Resource ? "Resource" : "Sampler"; }

std::string Descriptor::debug() const {
    return std::format("Descriptor {{ site: {}, role: {}, source: {} }}", site_debug(site), resource::debug(role),
                       source.debug());
}

std::string RootIndexedView::debug() const {
    return std::format(
        "RootIndexedView {{ table_slot: {}, constant_slot: {}, constant_dword: {}, byte_offset: {}, shift: {} }}",
        table_slot, constant_slot, constant_dword, byte_offset, shift);
}

std::string BvhNodes::debug() const {
    if (kind == Kind::Resource) return "Resource";
    return std::format("Memory {{ word1: {}, word3: {} }}", word1, word3);
}

std::string Waterfall::debug() const {
    return std::format("Waterfall {{ compares: {}, reads: {}, loads: {} }}", list(compares, site_debug),
                       list(reads, [](Value v) { return v.debug(); }), list(loads, site_debug));
}

std::string Resources::debug() const {
    return std::format(
        "Resources {{ scalar: {}, descriptors: {}, root_indexed_views: {}, params: {}, lane_copied: {}, waterfall: {}, "
        "bvh: {} }}",
        list(scalar, [](const auto& e) { return std::format("({}, {})", site_debug(e.first), e.second.debug()); }),
        list(descriptors, [](const Descriptor& d) { return d.debug(); }),
        list(root_indexed_views, [](const RootIndexedView& r) { return r.debug(); }),
        list(params,
             [](const auto& e) {
                 return std::format("({}, {}, {})", std::get<0>(e).debug(), std::get<1>(e), std::get<2>(e));
             }),
        list(lane_copied, site_debug), waterfall.debug(),
        list(bvh, [](const auto& e) { return std::format("({}, {})", site_debug(e.first), e.second.debug()); }));
}

// ---- Tracer ----

namespace {

class Tracer {
public:
    Tracer(const Program& p, std::span<const RootParam> layout, HwStage stage, const Structured* lanes)
        : p(p), layout(layout), stage(stage), lanes(lanes) {}

    Result<void> init();

    // (the Rust methods, in its order)
    Result<std::vector<Term>> propagate_copies(std::size_t n) const;
    bool meet(const Structured& l, std::span<const std::pair<Bool, bool>> conditions) const {
        return l.bools.meet_seen(conditions, meets);
    }
    const Inst& inst(Site s) const { return p.blocks[s.first].insts[s.second]; }
    const Inst* def(Value v) const {
        const auto& d = defs[v.id];
        return d ? &inst(*d) : nullptr;
    }
    Term origin(Value v) const { return origin_[v.id]; }
    std::optional<Term> term(const Inst& in, const Operand& op) const;
    std::optional<std::pair<std::size_t, std::uint32_t>> param_of(Reg reg) const;
    std::optional<std::pair<const Inst*, std::array<Term, 2>>> sop2(Value v,
                                                                    std::initializer_list<std::string_view> names) const;
    std::optional<RootIndexedView> root_indexed_view(const Descriptor& d,
                                                     const std::vector<std::pair<Site, Address>>& scalar) const;
    Sum sum(Term t) const;
    std::optional<Value> code_join(Value v) const;
    bool code_high(Term t) const { return code_high_in(t, 4); }
    bool code_high_in(Term t, std::uint32_t depth) const;
    std::optional<Value> code_base(Value v, std::uint32_t depth) const;
    bool is_high(Term t, Value high) const;
    std::optional<Value> first_lane(Value v) const;
    const Inst* getpc(Value lo) const;
    std::optional<std::array<Term, 2>> vadd(Value v) const;
    std::optional<Term> vterm(const Inst& in, const Operand& op) const;
    Term vorigin(Value v) const;
    Why<Address> by_address(std::string_view why) const;
    Why<Address> flat_address(const Inst& in, const std::optional<Operand>& addr, const std::optional<Operand>& saddr,
                              std::int16_t offset) const;
    Why<Address> address(Term lo, Term hi, Sum extra) const;
    bool high_half(Term hi, std::optional<Value> high) const;
    bool carried(Term hi, Value high) const;
    std::string_view why_no_base(std::optional<Value> dynamic) const;
    void leaves(Value v, std::vector<Value>& out) const;
    Why<Address> smem_address(const Inst& in, const Operand& base, std::int32_t offset, const Operand& soffset) const;
    Why<Source> descriptor(const Inst& in, const Operand& op, Site site) const;
    Why<Source> classify(const std::vector<Term>& words, std::vector<std::size_t>& joins, Known& known) const;
    std::optional<std::size_t> only_edge(std::size_t block, Known& known) const;
    bool anywhere(const Source& s) const;
    Term live(Term t) const;
    Why<std::optional<Source>> phi(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                   Known& known) const;
    std::optional<std::size_t> only_edge_in_exec(std::size_t block, Known& known) const;
    Why<std::optional<Source>> select(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                      Known& known) const;
    std::optional<std::tuple<Value, Term, Term>> picked(Value v) const;
    std::optional<std::pair<Term, std::uint32_t>> set_bits(Value v) const;
    std::optional<Value> first_lane_source(Value v) const;
    std::optional<Value> first_lane_offset(Site load) const;
    bool kept_per_lane(const Inst& in, const Operand& op) const;
    std::optional<std::vector<Value>> first_lane_words(const Inst& in, const Operand& op) const;
    Term lane_term(Term t) const;
    bool varies(Term t) const;
    Why<Term> lane_value(Term t, const Known& known) const;
    Term vstep(Value v) const;
    std::optional<Term> raw(const Inst& in, const Operand& op) const;
    Why<void> runs(Site site, const Known& known) const;
    Why<Source> per_lane(const std::vector<Term>& words, std::vector<std::size_t>& joins, Known& known) const;
    Why<std::optional<Source>> fetched(const std::vector<Term>& words, const Known& known) const;
    Why<std::optional<Source>> lane_select(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                           Known& known) const;
    std::optional<std::tuple<Value, Term, Term>> lane_picked(Value v) const;
    Why<std::optional<Source>> lane_phi(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                        Known& known) const;
    bool reaches(std::size_t from, std::size_t to) const;
    Why<Waterfall> waterfall(std::size_t b, const std::vector<std::size_t>& accesses,
                             const std::vector<Value>& reads) const;
    std::optional<Source> loaded(const std::vector<Term>& words) const;
    std::optional<Source> lane_copies(const std::vector<Term>& words) const;
    bool scalar_copies(Value v, std::vector<Term>& out) const;
    bool base_from_entry(Site site) const;
    std::optional<Moved> restored(const Inst& in) const;
    // Ok(nullopt) for a phi being resolved; unexpected if not a spilled SGPR.
    std::expected<std::optional<Moved>, bool> spilled(Value v, std::uint32_t lane, std::vector<Value>& seen) const;

    const Program& p;
    std::span<const RootParam> layout;
    HwStage stage;
    std::vector<std::optional<Site>> defs;
    std::vector<std::optional<Site>> phis;
    std::vector<std::optional<Reg>> inputs;
    std::vector<Term> origin_;
    mutable std::vector<Site> lane_copied;
    const Structured* lanes;
    mutable bool read_first_lane = false;
    mutable structure::Meets meets;
    std::vector<std::size_t> rpo;
    mutable std::optional<std::size_t> at;
    mutable std::optional<Bool> exec;
};

Result<void> Tracer::init() {
    std::size_t n = 0;
    auto bump = [&](Value v) { n = std::max(n, std::size_t{v.id} + 1); };
    for (const auto& i : p.inputs) bump(i.second);
    for (const auto& b : p.blocks) {
        for (const auto& phi : b.phis) bump(phi.value);
        for (const auto& in : b.insts) {
            for (const auto& w : in.writes) bump(w.second);
        }
    }
    defs.assign(n, std::nullopt);
    phis.assign(n, std::nullopt);
    inputs.assign(n, std::nullopt);
    for (const auto& [reg, v] : p.inputs) inputs[v.id] = reg;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (std::size_t i = 0; i < block.phis.size(); ++i) phis[block.phis[i].value.id] = Site{b, i};
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            for (const auto& w : block.insts[i].writes) defs[w.second.id] = Site{b, i};
        }
    }
    rpo.assign(p.blocks.size(), SIZE_MAX);
    auto order = ir::reverse_postorder(p.blocks);
    for (std::size_t k = 0; k < order.size(); ++k) rpo[order[k]] = k;
    auto o = propagate_copies(n);
    if (!o) return std::unexpected(o.error());
    origin_ = std::move(*o);
    return {};
}

Result<std::vector<Term>> Tracer::propagate_copies(std::size_t n) const {
    std::vector<std::optional<Term>> o(n);
    for (const auto& i : p.inputs) o[i.second.id] = Term::value(i.second);
    auto order = ir::reverse_postorder(p.blocks);
    for (std::size_t round = 0; round < MAX_ROUNDS; ++round) {
        bool changed = false;
        for (std::size_t b : order) {
            const auto& block = p.blocks[b];
            for (const auto& phi : block.phis) {
                Term own = Term::value(phi.value);
                std::optional<Term> firstt;
                bool all = true;
                for (Value a : phi.args) {
                    const auto& t = o[a.id];
                    if (!t || *t == own) continue;
                    if (!firstt) {
                        firstt = *t;
                    } else if (!(*t == *firstt)) {
                        all = false;
                    }
                }
                std::optional<Term> nw;
                if (firstt) nw = all ? *firstt : own;
                if (nw && nw != o[phi.value.id]) {
                    o[phi.value.id] = nw;
                    changed = true;
                }
            }
            for (const auto& in : block.insts) {
                for (std::size_t k = 0; k < in.writes.size(); ++k) {
                    Value v = in.writes[k].second;
                    auto m = copy_source(in, k);
                    if (!m) m = restored(in);
                    std::optional<Term> nw;
                    if (!m) {
                        nw = Term::value(v);
                    } else if (m->is_const) {
                        nw = Term::constant(m->c);
                    } else {
                        nw = o[m->v.id];
                    }
                    if (nw && nw != o[v.id]) {
                        o[v.id] = nw;
                        changed = true;
                    }
                }
            }
        }
        if (!changed) {
            std::vector<Term> out;
            out.reserve(n);
            for (std::size_t v = 0; v < n; ++v) out.push_back(o[v].value_or(Term::value(Value{static_cast<std::uint32_t>(v)})));
            return out;
        }
    }
    return std::unexpected(ShaderError::unsupported(0, "copies that do not settle"));
}

std::optional<Term> Tracer::term(const Inst& in, const Operand& op) const {
    switch (op.kind) {
    case Operand::Kind::Scalar: {
        if (op.code == NULL_CODE) return Term::constant(0);
        auto v = in.read(Reg::s(op.code));
        if (!v) return std::nullopt;
        return origin(*v);
    }
    case Operand::Kind::Const: {
        auto c = inline_constant(op.code);
        if (!c) return std::nullopt;
        return Term::constant(*c);
    }
    case Operand::Kind::Literal: return Term::constant(op.value);
    default: return std::nullopt;
    }
}

std::optional<std::pair<std::size_t, std::uint32_t>> Tracer::param_of(Reg reg) const {
    if (!reg.is_s()) return std::nullopt;
    for (std::size_t i = 0; i < layout.size(); ++i) {
        std::uint32_t first = user_sgpr(stage, layout[i].user_data);
        if (std::uint32_t{reg.n} < first) continue;
        std::uint32_t dword = reg.n - first;
        if (dword < layout[i].sgprs) return std::pair{i, dword};
    }
    return std::nullopt;
}

std::optional<std::pair<const Inst*, std::array<Term, 2>>> Tracer::sop2(
    Value v, std::initializer_list<std::string_view> names) const {
    const Inst* in = def(v);
    if (!in) return std::nullopt;
    if (std::find(names.begin(), names.end(), in->name()) == names.end()) return std::nullopt;
    if (in->writes.empty() || in->writes[0].second != v) return std::nullopt;
    const auto* sp = std::get_if<f::Sop>(&in->fields);
    if (!sp || sp->src.empty()) return std::nullopt;
    auto a = term(*in, sp->src[0]);
    if (!a || sp->src.size() < 2) return std::nullopt;
    auto b = term(*in, sp->src[1]);
    if (!b) return std::nullopt;
    return std::pair{in, std::array<Term, 2>{*a, *b}};
}

std::optional<RootIndexedView> Tracer::root_indexed_view(const Descriptor& d,
                                                         const std::vector<std::pair<Site, Address>>& scalar) const {
    if (d.role != Role::Resource || d.source.kind != Source::Kind::Loaded) return std::nullopt;
    Site load = d.source.load;
    auto it = std::lower_bound(scalar.begin(), scalar.end(), load,
                               [](const auto& e, const Site& s) { return e.first < s; });
    if (it == scalar.end() || it->first != load) return std::nullopt;
    Address address = it->second;
    if (address.param >= layout.size()) return std::nullopt;
    const RootParam& base = layout[address.param];
    if (base.root.kind != RootType::Kind::Table) return std::nullopt;
    if (!address.dynamic) return std::nullopt;
    Value dynamic = *address.dynamic;
    Value input = dynamic;
    std::uint8_t shift = 0;
    if (auto s = sop2(dynamic, {"s_lshl_b32"}); s && !s->second[0].is_const && s->second[1].is_const) {
        input = s->second[0].v;
        shift = static_cast<std::uint8_t>(s->second[1].c & 31);
    }
    if (!inputs[input.id]) return std::nullopt;
    auto pc = param_of(*inputs[input.id]);
    if (!pc || pc->first >= layout.size()) return std::nullopt;
    const RootParam& constant = layout[pc->first];
    if (constant.root.kind != RootType::Kind::Constants) return std::nullopt;
    return RootIndexedView{base.slot, constant.slot, pc->second, address.offset + std::uint32_t{d.source.first} * 4,
                           shift};
}

Sum Tracer::sum(Term t) const {
    if (t.is_const) return Sum{std::nullopt, t.c, std::nullopt};
    Value v = t.v;
    Sum dynamic{std::nullopt, 0, v};
    if (inputs[v.id]) {
        auto pr = param_of(*inputs[v.id]);
        if (pr && pr->second == 0) return Sum{v, 0, std::nullopt};
        return dynamic;
    }
    if (getpc(v)) return Sum{v, 0, std::nullopt};
    // Paths that each add an index to a table in the code and meet before one
    // load: the join itself is the computed term.
    if (auto pc = code_join(v)) return Sum{*pc, 0, v};
    // An address computed in VGPRs and taken from the first lane: the sum of
    // what the lanes hold.
    if (auto lane = first_lane(v)) {
        Sum per_lane = sum(vorigin(*lane));
        return (per_lane.base || !read_first_lane) ? per_lane : dynamic;
    }
    std::optional<std::array<Term, 2>> terms;
    if (auto s = sop2(v, {"s_add_u32", "s_add_i32"})) {
        terms = s->second;
    } else {
        terms = vadd(v);
    }
    if (!terms) return dynamic;
    Sum x = sum((*terms)[0]);
    Sum y = sum((*terms)[1]);
    if ((x.base && y.base) || (x.dynamic && y.dynamic)) return dynamic;
    return Sum{x.base ? x.base : y.base, x.offset + y.offset, x.dynamic ? x.dynamic : y.dynamic};
}

std::optional<Value> Tracer::code_join(Value v) const {
    if (!phis[v.id]) return std::nullopt;
    auto [b, i] = *phis[v.id];
    std::optional<Value> base;
    for (Value a : p.blocks[b].phis[i].args) {
        Term t = vorigin(a);
        if (t.is_const) return std::nullopt;
        Value x = t.v;
        if (x == v) continue;
        auto pc = code_base(x, 4);
        if (!pc) return std::nullopt;
        if (!base) base = *pc;
    }
    return base;
}

bool Tracer::code_high_in(Term t, std::uint32_t depth) const {
    if (t.is_const) return false;
    Value x = t.v;
    if (const Inst* in = def(x); in && in->name() == "s_getpc_b64" && in->writes.size() > 1 && in->writes[1].second == x) {
        return true;
    }
    if (depth == 0) return false;
    auto s = sop2(x, {"s_addc_u32"});
    return s && (code_high_in(s->second[0], depth - 1) || code_high_in(s->second[1], depth - 1));
}

std::optional<Value> Tracer::code_base(Value v, std::uint32_t depth) const {
    if (getpc(v)) return v;
    // Computed in VGPRs and taken from the first lane.
    if (auto lane = first_lane(v)) {
        Term t = vorigin(*lane);
        if (t.is_const) return std::nullopt;
        return code_base(t.v, depth);
    }
    if (depth == 0 || phis[v.id]) return std::nullopt;
    std::optional<std::array<Term, 2>> terms;
    if (auto s = sop2(v, {"s_add_u32", "s_add_i32"})) {
        terms = s->second;
    } else {
        terms = vadd(v);
    }
    if (!terms) return std::nullopt;
    for (const Term& t : *terms) {
        if (t.is_const) continue;
        if (auto r = code_base(t.v, depth - 1)) return r;
    }
    return std::nullopt;
}

bool Tracer::is_high(Term t, Value high) const {
    if (t.is_const) return false;
    if (t.v == high) return true;
    auto s = sop2(t.v, {"s_addc_u32"});
    return s && (s->second[0] == Term::value(high) || s->second[1] == Term::value(high));
}

std::optional<Value> Tracer::first_lane(Value v) const {
    const Inst* in = def(v);
    if (!in || in->name() != "v_readfirstlane_b32" || in->writes.empty() || in->writes[0].second != v) {
        return std::nullopt;
    }
    const auto* fv = std::get_if<gfx10::Valu>(&in->fields);
    if (!fv || !plain(*fv) || fv->src.empty()) return std::nullopt;
    if (!vector_op(fv->src[0])) return std::nullopt;
    return in->read(Reg::v(fv->src[0].code));
}

const Inst* Tracer::getpc(Value lo) const {
    const Inst* in = def(lo);
    if (!in) return nullptr;
    if (in->name() == "s_getpc_b64" && !in->writes.empty() && in->writes[0].second == lo) return in;
    return nullptr;
}

std::optional<std::array<Term, 2>> Tracer::vadd(Value v) const {
    const Inst* in = def(v);
    if (!in) return std::nullopt;
    const auto* fv = std::get_if<gfx10::Valu>(&in->fields);
    if (!fv) return std::nullopt;
    std::string_view name = in->name();
    if (name != "v_add_co_u32" && name != "v_add_nc_u32") return std::nullopt;
    if (!fv->dst || !vector_op(*fv->dst)) return std::nullopt;
    if (in->write(Reg::v(fv->dst->code)) != v || !plain(*fv)) return std::nullopt;
    if (fv->src.empty()) return std::nullopt;
    auto a = vterm(*in, fv->src[0]);
    if (!a || fv->src.size() < 2) return std::nullopt;
    auto b = vterm(*in, fv->src[1]);
    if (!b) return std::nullopt;
    return std::array<Term, 2>{*a, *b};
}

std::optional<Term> Tracer::vterm(const Inst& in, const Operand& op) const {
    if (vector_op(op)) {
        auto v = in.read(Reg::v(op.code));
        if (!v) return std::nullopt;
        return vorigin(*v);
    }
    return term(in, op);
}

Term Tracer::vorigin(Value v) const {
    if (const Inst* in = def(v); in && in->name() == "v_mov_b32") {
        if (const auto* fv = std::get_if<gfx10::Valu>(&in->fields); fv && plain(*fv) && !fv->src.empty()) {
            if (auto t = vterm(*in, fv->src[0])) return *t;
        }
    }
    return origin(v);
}

Why<Address> Tracer::by_address(std::string_view why) const {
    if (stage == HwStage::Cs && std::find(std::begin(RAW), std::end(RAW), why) != std::end(RAW)) {
        return Address{MEMORY, 0, std::nullopt};
    }
    return std::unexpected(why);
}

Why<Address> Tracer::flat_address(const Inst& in, const std::optional<Operand>& addr,
                                  const std::optional<Operand>& saddr, std::int16_t offset) const {
    if (!addr || !vector_op(*addr)) return std::unexpected("a global address not in VGPRs");
    std::uint8_t reg = addr->code;
    std::uint32_t off = static_cast<std::uint32_t>(static_cast<std::int32_t>(offset));
    if (saddr && scalar_op(*saddr) && saddr->code != NULL_CODE) {
        std::uint8_t code = saddr->code;
        auto word = [&](std::uint8_t k) -> std::optional<Term> {
            auto v = in.read(Reg::s(static_cast<std::uint8_t>(code + k)));
            if (!v) return std::nullopt;
            return origin(*v);
        };
        auto lo = word(0);
        auto hi = word(1);
        if (!lo || !hi) return std::unexpected("an address not in SGPRs");
        auto v = in.read(Reg::v(reg));
        if (!v) return std::unexpected("a global address");
        Sum extra = sum(vorigin(*v));
        if (extra.base) return std::unexpected("an offset from a root parameter");
        extra.offset += off;
        return address(*lo, *hi, extra);
    }
    auto word = [&](std::uint8_t k) -> std::optional<Term> {
        auto v = in.read(Reg::v(static_cast<std::uint8_t>(reg + k)));
        if (!v) return std::nullopt;
        return vorigin(*v);
    };
    auto lo = word(0);
    auto hi = word(1);
    if (!lo || !hi) return std::unexpected("a global address");
    return address(*lo, *hi, Sum{std::nullopt, off, std::nullopt});
}

Why<Address> Tracer::address(Term lo, Term hi, Sum extra) const {
    // The high half as the lanes that read through the address hold it.
    {
        Term l = live(hi);
        if (l.is_const) {
            hi = l;
        } else if (inputs[l.v.id]) {
            hi = l;
        }
    }
    Sum s = sum(lo);
    if (s.dynamic && extra.dynamic) return std::unexpected("an address with two computed terms");
    if (!s.base) return std::unexpected(why_no_base(s.dynamic));
    Value base = *s.base;
    if (const Inst* pc = getpc(base)) {
        // A table in the code: the base is the next instruction's offset.
        std::optional<Value> high;
        if (pc->writes.size() > 1) high = pc->writes[1].second;
        if (!high_half(hi, high) && !(high && carried(hi, *high))) {
            return std::unexpected("an address with an untracked high half");
        }
        bool joined = s.dynamic && code_join(*s.dynamic).has_value();
        std::uint32_t first = joined ? 0 : static_cast<std::uint32_t>(pc->machine.offset) + 4;
        return Address{CODE, first + s.offset + extra.offset, s.dynamic ? s.dynamic : extra.dynamic};
    }
    if (!inputs[base.id]) return std::unexpected("an address not from a root parameter");
    auto pr = param_of(*inputs[base.id]);
    if (!pr) return std::unexpected("an address not from a root parameter");
    std::size_t param = pr->first;
    std::optional<Value> high;
    switch (layout[param].root.kind) {
    case RootType::Kind::Table:
    case RootType::Kind::ResourceHeap:
    case RootType::Kind::SamplerHeap: break;
    case RootType::Kind::Descriptor: {
        Reg h = Reg::s(static_cast<std::uint8_t>(user_sgpr(stage, layout[param].user_data) + 1));
        auto it = std::find_if(p.inputs.begin(), p.inputs.end(), [&](const auto& i) { return i.first == h; });
        if (it == p.inputs.end()) return std::unexpected("a root descriptor without its high half");
        high = it->second;
        break;
    }
    default: return std::unexpected("an address from a root parameter that is no address");
    }
    std::optional<Value> dynamic = s.dynamic ? s.dynamic : extra.dynamic;
    if (!high_half(hi, high) && !(dynamic && high && carried(hi, *high))) {
        return std::unexpected("an address with an untracked high half");
    }
    return Address{param, s.offset + extra.offset, dynamic};
}

bool Tracer::high_half(Term hi, std::optional<Value> high) const {
    Term want = high ? Term::value(*high) : Term::constant(0);
    if (hi == want) return true;
    if (hi.is_const) return false;
    auto s = sop2(hi.v, {"s_addc_u32"});
    if (!s) return false;
    const auto& [a, b] = s->second;
    return (a == want && b == Term::constant(0)) || (b == want && a == Term::constant(0));
}

bool Tracer::carried(Term hi, Value high) const {
    if (hi.is_const) return false;
    Value v = hi.v;
    if (v == high) return true;
    auto vadd_ci = [&](const Inst* in, auto&& test) {
        const auto* fv = std::get_if<gfx10::Valu>(&in->fields);
        if (!fv || in->name() != "v_add_co_ci_u32") return false;
        std::size_t n = std::min<std::size_t>(2, fv->src.size());
        for (std::size_t k = 0; k < n; ++k) {
            auto t = vterm(*in, fv->src[k]);
            if (t && test(*t)) return true;
        }
        return false;
    };
    // A join (code_join): every path carries into the table's high half.
    if (phis[v.id]) {
        auto [b, i] = *phis[v.id];
        auto high_of = [&](Term t) { return is_high(t, high) || code_high(t); };
        for (Value a : p.blocks[b].phis[i].args) {
            Term t = vorigin(a);
            if (t == Term::value(v) || high_of(t)) continue;
            if (t.is_const) return false;
            Value x = t.v;
            // Computed in VGPRs and taken from the first lane.
            if (auto lane = first_lane(x)) {
                Term lt = vorigin(*lane);
                if (lt.is_const) return false;
                x = lt.v;
            }
            const Inst* in = def(x);
            if (!in) return false;
            if (!vadd_ci(in, high_of)) return false;
        }
        return true;
    }
    if (auto lane = first_lane(v)) return carried(vorigin(*lane), high);
    if (auto s = sop2(v, {"s_addc_u32"})) return carried(s->second[0], high) || carried(s->second[1], high);
    const Inst* in = def(v);
    if (!in) return false;
    return vadd_ci(in, [&](Term t) { return carried(t, high); });
}

std::string_view Tracer::why_no_base(std::optional<Value> dynamic) const {
    if (!dynamic) return "a constant address";
    Value v = *dynamic;
    if (inputs[v.id]) return "an address in an SGPR that is no root parameter";
    std::vector<Value> ls;
    leaves(v, ls);
    for (Value l : ls) {
        if (const Inst* in = def(l); in && in->name() == "s_getpc_b64") {
            return "an address relative to the program counter";
        }
    }
    const Inst* in = def(v);
    if (!in) return "an address from a phi";
    if (in->name().starts_with("s_load_")) return "an address loaded from memory";
    return "an address not from a root parameter";
}

void Tracer::leaves(Value v, std::vector<Value>& out) const {
    if (auto s = sop2(v, {"s_add_u32", "s_add_i32"})) {
        for (const Term& t : s->second) {
            if (!t.is_const) leaves(t.v, out);
        }
        return;
    }
    out.push_back(v);
}

Why<Address> Tracer::smem_address(const Inst& in, const Operand& base, std::int32_t offset,
                                  const Operand& soffset) const {
    if (!scalar_op(base)) return std::unexpected("an address not in SGPRs");
    std::uint8_t code = base.code;
    auto word = [&](std::uint8_t k) -> std::optional<Term> {
        auto v = in.read(Reg::s(static_cast<std::uint8_t>(code + k)));
        if (!v) return std::nullopt;
        return origin(*v);
    };
    auto lo = word(0);
    auto hi = word(1);
    if (!lo || !hi) return std::unexpected("an address not in SGPRs");
    auto t = term(in, soffset);
    if (!t) return std::unexpected("an unknown offset operand");
    Sum extra = sum(*t);
    if (extra.base) return std::unexpected("an offset from a root parameter");
    extra.offset += static_cast<std::uint32_t>(offset);
    return address(*lo, *hi, extra);
}

Why<Source> Tracer::descriptor(const Inst& in, const Operand& op, Site site) const {
    if (!scalar_op(op)) return std::unexpected("a descriptor not in SGPRs");
    std::vector<Term> words;
    for (std::uint8_t k = 0; k < op.dwords; ++k) {
        auto v = in.read(Reg::s(static_cast<std::uint8_t>(op.code + k)));
        if (!v) return std::unexpected("a descriptor not in SGPRs");
        words.push_back(origin(*v));
    }
    // Only the lanes that reach the access read the descriptor,
    auto [atb, i] = site;
    Known known;
    if (lanes) known.push_back({lanes->reach[atb], true});
    // and of those only the lanes in EXEC there.
    exec.reset();
    if (lanes && atb < lanes->guards.size() && i < lanes->guards[atb].size()) exec = lanes->guards[atb][i];
    std::vector<std::size_t> joins;
    auto source = classify(words, joins, known);
    exec.reset();
    return source;
}

Why<Source> Tracer::classify(const std::vector<Term>& words, std::vector<std::size_t>& joins, Known& known) const {
    {
        auto s = phi(words, joins, known);
        if (!s) return std::unexpected(s.error());
        if (*s) return std::move(**s);
    }
    {
        auto s = select(words, joins, known);
        if (!s) return std::unexpected(s.error());
        if (*s) return std::move(**s);
    }
    auto read = [&](const Term& w) -> std::optional<Value> {
        if (w.is_const) return std::nullopt;
        return first_lane_source(w.v);
    };
    std::vector<Value> sources;
    bool all = true;
    bool any = false;
    for (const Term& w : words) {
        auto r = read(w);
        if (r) {
            sources.push_back(*r);
            any = true;
        } else {
            all = false;
        }
    }
    if (all) {
        // One descriptor the code keeps per lane: the lanes agree.
        if (auto s = lane_copies(words)) return std::move(*s);
        // Read from the first active lane, as a waterfall loop does.
        std::vector<Term> ls;
        for (Value v : sources) ls.push_back(Term::value(v));
        return per_lane(ls, joins, known);
    }
    if (any) return std::unexpected("a descriptor partly read from the first lane");
    if (std::all_of(words.begin(), words.end(), [](const Term& w) { return w.is_const; })) {
        Source s;
        s.kind = Source::Kind::Constant;
        for (const Term& w : words) s.constant.push_back(w.c);
        return s;
    }
    if (auto s = loaded(words)) return std::move(*s);
    if (words.size() == 4 && words[2].is_const && words[3].is_const) {
        Term lo = words[0];
        Term hi = words[1];
        std::uint32_t bits = 0;
        while (!hi.is_const) {
            auto sb = set_bits(hi.v);
            if (!sb) break;
            hi = sb->first;
            bits |= sb->second;
        }
        auto address = this->address(lo, hi, Sum{});
        if (!address) return std::unexpected(address.error());
        Source s;
        s.kind = Source::Kind::Built;
        s.address = *address;
        s.bits = bits;
        s.words = {words[2].c, words[3].c};
        return s;
    }
    bool from_load = std::any_of(words.begin(), words.end(), [&](const Term& w) {
        if (w.is_const) return false;
        const Inst* in = def(w.v);
        return in && in->name().starts_with("s_load_");
    });
    return std::unexpected(from_load ? "a descriptor changed after loading" : "a descriptor neither loaded nor built");
}

std::optional<std::size_t> Tracer::only_edge(std::size_t block, Known& known) const {
    if (!lanes) return std::nullopt;
    const auto& preds = p.blocks[block].preds;
    if (preds.size() < 2) return std::nullopt;
    for (std::size_t q : preds) {
        if (rpo[q] >= rpo[block]) return std::nullopt;
    }
    std::optional<std::size_t> only;
    for (std::size_t j = 0; j < preds.size(); ++j) {
        std::size_t q = preds[j];
        std::size_t n = known.size();
        known.push_back({lanes->reach[q], true});
        const LaneExit& e = lanes->exits[q];
        if (e.kind == LaneExit::Kind::Branch && e.taken != e.not_taken) known.push_back({e.when, e.taken == block});
        bool possible = meet(*lanes, known);
        known.resize(n);
        if (possible) {
            if (only) return std::nullopt;
            only = j;
        }
    }
    return only;
}

bool Tracer::anywhere(const Source& s) const {
    switch (s.kind) {
    case Source::Kind::Constant: return true;
    case Source::Kind::Built: return !s.address.dynamic;
    case Source::Kind::Loaded: {
        const Inst& in = inst(s.load);
        const auto* sm = std::get_if<f::Smem>(&in.fields);
        if (!sm) return false;
        auto a = smem_address(in, sm->base, sm->offset, sm->soffset);
        return a && !a->dynamic;
    }
    default: return false;
    }
}

Term Tracer::live(Term t) const {
    if (!at || !lanes) return t;
    Known known{{lanes->reach[*at], true}};
    for (std::size_t k = 0; k < MAX_JOINS; ++k) {
        if (t.is_const) break;
        if (!phis[t.v.id]) break;
        auto [block, i] = *phis[t.v.id];
        auto j = only_edge(block, known);
        if (!j) break;
        t = origin(p.blocks[block].phis[i].args[*j]);
    }
    return t;
}

Why<std::optional<Source>> Tracer::phi(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                       Known& known) const {
    auto phi_of = [&](const Term& w) -> std::optional<Site> {
        if (w.is_const) return std::nullopt;
        return phis[w.v.id];
    };
    std::optional<std::size_t> found;
    for (const Term& w : words) {
        if (auto s = phi_of(w)) {
            found = s->first;
            break;
        }
    }
    if (!found) return std::optional<Source>{};
    std::size_t block = *found;
    for (const Term& w : words) {
        if (auto s = phi_of(w); s && s->first != block) return std::unexpected("a descriptor joined in several blocks");
    }
    if (std::find(joins.begin(), joins.end(), block) != joins.end()) {
        return std::unexpected("a descriptor that changes in a loop");
    }
    // Each level multiplies the sources by the predecessor count.
    if (joins.size() >= MAX_JOINS) return std::unexpected("a descriptor joined too often");
    joins.push_back(block);
    const auto& bphis = p.blocks[block].phis;
    auto edge = [&](std::size_t j) {
        std::vector<Term> out;
        for (const Term& w : words) {
            auto s = phi_of(w);
            out.push_back(s ? origin(bphis[s->second].args[j]) : w);
        }
        return out;
    };
    std::vector<Source> args;
    std::optional<std::string_view> err;
    for (std::size_t j = 0; j < p.blocks[block].preds.size(); ++j) {
        auto a = classify(edge(j), joins, known);
        if (!a) {
            err = a.error();
            break;
        }
        args.push_back(std::move(*a));
    }
    Why<Source> source = [&]() -> Why<Source> {
        if (!err) {
            Source s;
            s.kind = Source::Kind::Phi;
            s.block = block;
            s.args = std::move(args);
            return s;
        }
        // An edge holds no descriptor. With only one edge the lanes that read
        // the descriptor can have come by, it is what the registers hold on that one.
        auto only = only_edge(block, known);
        if (!only) only = only_edge_in_exec(block, known);
        if (!only) return std::unexpected(*err);
        auto s = classify(edge(*only), joins, known);
        if (s && anywhere(*s)) return s;
        return std::unexpected(*err);
    }();
    joins.pop_back();
    if (!source) return std::unexpected(source.error());
    return std::optional<Source>(std::move(*source));
}

std::optional<std::size_t> Tracer::only_edge_in_exec(std::size_t block, Known& known) const {
    if (!exec) return std::nullopt;
    std::size_t n = known.size();
    known.push_back({*exec, true});
    auto only = only_edge(block, known);
    known.resize(n);
    return only;
}

Why<std::optional<Source>> Tracer::select(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                          Known& known) const {
    std::vector<std::optional<std::tuple<Value, Term, Term>>> picks;
    for (const Term& w : words) picks.push_back(w.is_const ? std::nullopt : picked(w.v));
    std::optional<Value> scc;
    for (const auto& pk : picks) {
        if (pk) {
            scc = std::get<0>(*pk);
            break;
        }
    }
    if (!scc) return std::optional<Source>{};
    for (const auto& pk : picks) {
        if (pk && std::get<0>(*pk) != *scc) return std::unexpected("a descriptor chosen by several conditions");
    }
    if (joins.size() >= MAX_JOINS) return std::unexpected("a descriptor joined too often");
    joins.push_back(SIZE_MAX);
    auto side = [&](bool set) {
        std::vector<Term> out;
        for (std::size_t k = 0; k < words.size(); ++k) {
            const auto& pk = picks[k];
            out.push_back(pk ? (set ? std::get<1>(*pk) : std::get<2>(*pk)) : words[k]);
        }
        return out;
    };
    std::vector<Source> args;
    std::optional<std::string_view> err;
    for (bool set : {true, false}) {
        auto a = classify(side(set), joins, known);
        if (!a) {
            err = a.error();
            break;
        }
        args.push_back(std::move(*a));
    }
    joins.pop_back();
    if (err) return std::unexpected(*err);
    Source s;
    s.kind = Source::Kind::Select;
    s.value = *scc;
    s.args = std::move(args);
    return std::optional<Source>(std::move(s));
}

std::optional<std::tuple<Value, Term, Term>> Tracer::picked(Value v) const {
    const Inst* in = def(v);
    if (!in) return std::nullopt;
    const auto* sp = std::get_if<f::Sop>(&in->fields);
    if (!sp) return std::nullopt;
    auto pos = std::find_if(in->writes.begin(), in->writes.end(), [&](const auto& w) { return w.second == v; });
    if (pos == in->writes.end()) return std::nullopt;
    std::uint8_t k = static_cast<std::uint8_t>(pos - in->writes.begin());
    std::string_view name = in->name();
    bool wide;
    if (name == "s_cselect_b32" || name == "s_cmov_b32") {
        wide = false;
    } else if (name == "s_cselect_b64" || name == "s_cmov_b64") {
        wide = true;
    } else {
        return std::nullopt;
    }
    // A dword of a 32- or 64-bit operand: 64-bit inline integers are
    // sign-extended; 64-bit literals and float constants are not followed.
    auto dword = [&](const Operand& op) -> std::optional<Term> {
        if (scalar_op(op)) {
            if (op.code == NULL_CODE) return Term::constant(0);
            auto r = in->read(Reg::s(static_cast<std::uint8_t>(op.code + k)));
            if (!r) return std::nullopt;
            return origin(*r);
        }
        if (op.kind == Operand::Kind::Const && !wide) {
            auto c = inline_constant(op.code);
            if (!c) return std::nullopt;
            return Term::constant(*c);
        }
        if (op.kind == Operand::Kind::Const && op.code >= 128 && op.code <= 208) {
            auto low = inline_constant(op.code);
            if (!low) return std::nullopt;
            return Term::constant(k == 0 ? *low : static_cast<std::uint32_t>(static_cast<std::int32_t>(*low) >> 31));
        }
        if (op.kind == Operand::Kind::Literal && !wide) return Term::constant(op.value);
        return std::nullopt;
    };
    if (sp->src.empty()) return std::nullopt;
    auto set = dword(sp->src[0]);
    if (!set) return std::nullopt;
    std::optional<Term> clear;
    if (name.starts_with("s_cmov")) {
        if (!sp->dst) return std::nullopt;
        clear = dword(*sp->dst);
    } else {
        if (sp->src.size() < 2) return std::nullopt;
        clear = dword(sp->src[1]);
    }
    if (!clear) return std::nullopt;
    auto scc = in->read(Reg::scc());
    if (!scc) return std::nullopt;
    return std::tuple{*scc, *set, *clear};
}

std::optional<std::pair<Term, std::uint32_t>> Tracer::set_bits(Value v) const {
    if (auto s = sop2(v, {"s_or_b32"})) {
        const auto& [a, b] = s->second;
        if (b.is_const) return std::pair{a, b.c};
        if (a.is_const) return std::pair{b, a.c};
    }
    const Inst* in = def(v);
    if (!in) return std::nullopt;
    const auto* sp = std::get_if<f::Sop>(&in->fields);
    if (!sp || !sp->dst || !scalar_op(*sp->dst) || sp->src.empty()) return std::nullopt;
    std::uint8_t code = sp->dst->code;
    auto t = term(*in, sp->src[0]);
    if (!t) return std::nullopt;
    if (in->name() == "s_bitset1_b32" && t->is_const) {
        auto r = in->read(Reg::s(code));
        if (!r) return std::nullopt;
        return std::pair{origin(*r), std::uint32_t{1} << (t->c & 31)};
    }
    return std::nullopt;
}

std::optional<Value> Tracer::first_lane_source(Value v) const {
    const Inst* in = def(v);
    if (!in) return std::nullopt;
    const auto* fv = std::get_if<gfx10::Valu>(&in->fields);
    if (!fv) return std::nullopt;
    if (in->name() != "v_readfirstlane_b32" || fv->sdwa || fv->dpp) return std::nullopt;
    if (fv->src.empty() || !vector_op(fv->src[0])) return std::nullopt;
    return in->read(Reg::v(fv->src[0].code));
}

std::optional<Value> Tracer::first_lane_offset(Site load) const {
    const Inst& in = inst(load);
    const auto* sm = std::get_if<f::Smem>(&in.fields);
    if (!sm) return std::nullopt;
    read_first_lane = true;
    auto address = smem_address(in, sm->base, sm->offset, sm->soffset);
    read_first_lane = false;
    if (!address || !address->dynamic) return std::nullopt;
    Term t = origin(*address->dynamic);
    if (!t.is_const && first_lane_source(t.v)) return t.v;
    return std::nullopt;
}

bool Tracer::kept_per_lane(const Inst& in, const Operand& op) const {
    if (!scalar_op(op)) return false;
    std::vector<Term> words;
    for (std::uint8_t k = 0; k < op.dwords; ++k) {
        auto v = in.read(Reg::s(static_cast<std::uint8_t>(op.code + k)));
        if (!v) return false;
        words.push_back(origin(*v));
    }
    return lane_copies(words).has_value();
}

std::optional<std::vector<Value>> Tracer::first_lane_words(const Inst& in, const Operand& op) const {
    if (!scalar_op(op)) return std::nullopt;
    std::vector<Value> out;
    for (std::uint8_t k = 0; k < op.dwords; ++k) {
        auto v = in.read(Reg::s(static_cast<std::uint8_t>(op.code + k)));
        if (!v) return std::nullopt;
        Term t = origin(*v);
        if (t.is_const || !first_lane_source(t.v)) return std::nullopt;
        out.push_back(t.v);
    }
    return out;
}

Term Tracer::lane_term(Term t) const {
    for (std::size_t k = 0; k < MAX_JOINS * 2; ++k) {
        if (t.is_const) break;
        Term next = vorigin(t.v);
        if (next == t) break;
        t = next;
    }
    return t;
}

bool Tracer::varies(Term t) const {
    if (t.is_const) return false;
    Value v = t.v;
    std::optional<Reg> reg;
    if (inputs[v.id]) {
        reg = inputs[v.id];
    } else if (phis[v.id]) {
        reg = p.blocks[phis[v.id]->first].phis[phis[v.id]->second].reg;
    } else if (const Inst* in = def(v)) {
        for (const auto& w : in->writes) {
            if (w.second == v) {
                reg = w.first;
                break;
            }
        }
    }
    return reg && reg->is_v();
}

Why<Term> Tracer::lane_value(Term t, const Known& known) const {
    for (std::size_t k = 0; k < MAX_JOINS * 2; ++k) {
        if (t.is_const) break;
        Value v = t.v;
        Term next = vstep(v);
        if (next == t) break;
        if (varies(t) && defs[v.id]) {
            if (auto r = runs(*defs[v.id], known); !r) return std::unexpected(r.error());
        }
        t = next;
    }
    return t;
}

Term Tracer::vstep(Value v) const {
    if (const Inst* in = def(v); in && in->name() == "v_mov_b32") {
        if (const auto* fv = std::get_if<gfx10::Valu>(&in->fields); fv && plain(*fv) && !fv->src.empty()) {
            if (auto t = raw(*in, fv->src[0])) return *t;
        }
    }
    return origin(v);
}

std::optional<Term> Tracer::raw(const Inst& in, const Operand& op) const {
    if (vector_op(op)) {
        auto v = in.read(Reg::v(op.code));
        if (!v) return std::nullopt;
        return Term::value(*v);
    }
    return term(in, op);
}

Why<void> Tracer::runs(Site site, const Known& known) const {
    if (!lanes) return {};
    if (site.first >= lanes->guards.size() || site.second >= lanes->guards[site.first].size()) return {};
    const auto& g = lanes->guards[site.first][site.second];
    if (!g) return {};
    Known skips = known;
    skips.push_back({lanes->reach[site.first], true});
    skips.push_back({*g, false});
    if (meet(*lanes, skips)) return std::unexpected("a per-lane descriptor written where some lanes may keep the old one");
    return {};
}

Why<Source> Tracer::per_lane(const std::vector<Term>& in_words, std::vector<std::size_t>& joins, Known& known) const {
    std::vector<Term> words;
    for (const Term& w : in_words) {
        auto v = lane_value(w, known);
        if (!v) return std::unexpected(v.error());
        words.push_back(*v);
    }
    auto lane = std::find_if(words.begin(), words.end(), [&](const Term& w) { return varies(w); });
    if (lane == words.end()) return classify(words, joins, known);
    Term lane_t = *lane;
    {
        auto s = fetched(words, known);
        if (!s) return std::unexpected(s.error());
        if (*s) return std::move(**s);
    }
    {
        auto s = lane_select(words, joins, known);
        if (!s) return std::unexpected(s.error());
        if (*s) return std::move(**s);
    }
    {
        auto s = lane_phi(words, joins, known);
        if (!s) return std::unexpected(s.error());
        if (*s) return std::move(**s);
    }
    Value v = lane_t.v;
    if (inputs[v.id]) return std::unexpected("a descriptor read from the first lane of an input VGPR");
    const Inst* in = def(v);
    if (!in) return std::unexpected("a descriptor read from the first lane of a phi");
    std::string_view n = in->name();
    if (n.starts_with("ds_read")) return std::unexpected("a descriptor read from the first lane of an LDS read");
    if (n.starts_with("buffer_load")) return std::unexpected("a descriptor read from the first lane of a buffer load");
    if (n.starts_with("global_load") || n.starts_with("flat_load")) {
        return std::unexpected("a descriptor read from the first lane of a partial or mixed load");
    }
    return std::unexpected("a descriptor read from the first lane of computed VGPRs");
}

Why<std::optional<Source>> Tracer::fetched(const std::vector<Term>& words, const Known& known) const {
    auto at_of = [&](const Term& w) -> std::optional<std::pair<Site, std::size_t>> {
        if (w.is_const || !defs[w.v.id]) return std::nullopt;
        Site site = *defs[w.v.id];
        const Inst& in = inst(site);
        if (!in.name().starts_with("global_load_dword")) return std::nullopt;
        std::size_t k = 0;
        for (const auto& wr : in.writes) {
            if (!wr.first.is_v()) continue;
            if (wr.second == w.v) return std::pair{site, k};
            ++k;
        }
        return std::nullopt;
    };
    std::vector<std::pair<Site, std::size_t>> sites;
    for (const Term& w : words) {
        auto a = at_of(w);
        if (!a) return std::optional<Source>{};
        sites.push_back(*a);
    }
    auto address = [&](Site site) -> Why<Address> {
        const Inst& in = inst(site);
        const auto* fl = std::get_if<f::Flat>(&in.fields);
        if (!fl) return std::unexpected("a global load");
        return flat_address(in, fl->addr, fl->saddr, fl->offset);
    };
    auto [load, first] = sites[0];
    auto a0 = address(load);
    if (!a0) return std::unexpected(a0.error());
    for (std::size_t k = 0; k < sites.size(); ++k) {
        auto [site, dword] = sites[k];
        if (auto r = runs(site, known); !r) return std::unexpected(r.error());
        auto a = address(site);
        if (!a) return std::unexpected(a.error());
        std::uint32_t want = a0->offset + static_cast<std::uint32_t>(4 * (first + k));
        if (a->param != a0->param || a->dynamic != a0->dynamic || a->offset + static_cast<std::uint32_t>(4 * dword) != want) {
            return std::unexpected("a descriptor read from the first lane of loads that do not line up");
        }
    }
    return std::optional<Source>(Source::fetched(load, static_cast<std::uint8_t>(first)));
}

Why<std::optional<Source>> Tracer::lane_select(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                               Known& known) const {
    std::vector<std::optional<std::tuple<Value, Term, Term>>> picks;
    for (const Term& w : words) picks.push_back(w.is_const ? std::nullopt : lane_picked(w.v));
    std::optional<Value> mask;
    for (const auto& pk : picks) {
        if (pk) {
            mask = std::get<0>(*pk);
            break;
        }
    }
    if (!mask) return std::optional<Source>{};
    for (const auto& pk : picks) {
        if (pk && std::get<0>(*pk) != *mask) return std::unexpected("a descriptor chosen per lane by several masks");
    }
    for (std::size_t k = 0; k < words.size(); ++k) {
        if (!words[k].is_const && picks[k] && defs[words[k].v.id]) {
            if (auto r = runs(*defs[words[k].v.id], known); !r) return std::unexpected(r.error());
        }
    }
    if (joins.size() >= MAX_JOINS) return std::unexpected("a descriptor joined too often");
    joins.push_back(SIZE_MAX);
    // Each side holds where the lane's bit of the mask is set, or clear.
    std::optional<Bool> bit;
    if (lanes) {
        if (auto it = lanes->masks.find(*mask); it != lanes->masks.end()) bit = it->second;
    }
    auto side = [&](bool set) {
        std::vector<Term> out;
        for (std::size_t k = 0; k < words.size(); ++k) {
            const auto& pk = picks[k];
            out.push_back(pk ? (set ? std::get<1>(*pk) : std::get<2>(*pk)) : words[k]);
        }
        return out;
    };
    std::vector<Source> args;
    std::optional<std::string_view> err;
    for (bool set : {true, false}) {
        std::size_t n = known.size();
        if (bit) known.push_back({*bit, set});
        auto a = per_lane(side(set), joins, known);
        known.resize(n);
        if (!a) {
            err = a.error();
            break;
        }
        args.push_back(std::move(*a));
    }
    joins.pop_back();
    if (err) return std::unexpected(*err);
    Source s;
    s.kind = Source::Kind::Lanes;
    s.value = *mask;
    s.args = std::move(args);
    return std::optional<Source>(std::move(s));
}

std::optional<std::tuple<Value, Term, Term>> Tracer::lane_picked(Value v) const {
    const Inst* in = def(v);
    if (!in) return std::nullopt;
    const auto* fv = std::get_if<gfx10::Valu>(&in->fields);
    if (!fv || !fv->dst || !vector_op(*fv->dst)) return std::nullopt;
    if (in->name() != "v_cndmask_b32" || in->write(Reg::v(fv->dst->code)) != v || !plain(*fv) || fv->clamp ||
        fv->omod != 0) {
        return std::nullopt;
    }
    if (fv->src.size() != 3 || !scalar_op(fv->src[2])) return std::nullopt;
    const Operand& clear = fv->src[0];
    const Operand& set = fv->src[1];
    auto mask = in->read(Reg::s(fv->src[2].code));
    if (!mask) return std::nullopt;
    auto s = raw(*in, set);
    if (!s) return std::nullopt;
    auto c = raw(*in, clear);
    if (!c) return std::nullopt;
    return std::tuple{*mask, *s, *c};
}

Why<std::optional<Source>> Tracer::lane_phi(const std::vector<Term>& words, std::vector<std::size_t>& joins,
                                            Known& known) const {
    auto phi_of = [&](const Term& w) -> std::optional<Site> {
        if (w.is_const) return std::nullopt;
        return phis[w.v.id];
    };
    std::optional<std::size_t> found;
    for (const Term& w : words) {
        if (auto s = phi_of(w)) {
            found = s->first;
            break;
        }
    }
    if (!found) return std::optional<Source>{};
    std::size_t block = *found;
    for (const Term& w : words) {
        if (auto s = phi_of(w); s && s->first != block) return std::unexpected("a descriptor joined in several blocks");
    }
    if (std::find(joins.begin(), joins.end(), block) != joins.end()) {
        return std::unexpected("a descriptor that changes in a loop");
    }
    const auto& preds = p.blocks[block].preds;
    for (std::size_t q : preds) {
        // shortcut: what a lane holds after some passes is not traced.
        if (rpo[q] >= rpo[block]) return std::unexpected("a descriptor read from the first lane of a phi at a loop header");
    }
    if (!lanes) return std::unexpected("a descriptor read from the first lane of a phi, without the lanes' paths");
    // The other words must be there before the join.
    for (const Term& w : words) {
        if (!w.is_const && !phi_of(w) && defs[w.v.id]) {
            std::size_t d = defs[w.v.id]->first;
            if (d == block || reaches(block, d)) return std::unexpected("a descriptor partly joined by control flow");
        }
    }
    if (joins.size() >= MAX_JOINS) return std::unexpected("a descriptor joined too often");
    joins.push_back(block);
    const auto& bphis = p.blocks[block].phis;
    Source s;
    s.kind = Source::Kind::LanePhi;
    s.block = block;
    for (std::size_t j = 0; j < preds.size(); ++j) {
        std::size_t q = preds[j];
        std::size_t n = known.size();
        known.push_back({lanes->reach[q], true});
        const LaneExit& e = lanes->exits[q];
        if (e.kind == LaneExit::Kind::Branch && e.taken != e.not_taken) known.push_back({e.when, e.taken == block});
        Why<std::optional<Source>> arg = std::optional<Source>{};
        if (meet(*lanes, known)) {
            std::vector<Term> edge;
            for (const Term& w : words) {
                auto ph = phi_of(w);
                edge.push_back(ph ? Term::value(bphis[ph->second].args[j]) : w);
            }
            auto r = per_lane(edge, joins, known);
            if (r) {
                arg = std::optional<Source>(std::move(*r));
            } else {
                arg = std::unexpected(r.error());
            }
        }
        known.resize(n);
        if (!arg) {
            joins.pop_back();
            return std::unexpected(arg.error());
        }
        if (*arg) {
            s.args.push_back(std::move(**arg));
            s.present.push_back(true);
        } else {
            s.args.emplace_back();
            s.present.push_back(false);
        }
    }
    joins.pop_back();
    return std::optional<Source>(std::move(s));
}

bool Tracer::reaches(std::size_t from, std::size_t to) const {
    std::vector<bool> seen(p.blocks.size(), false);
    auto succ = p.blocks[from].exit.successors();
    std::vector<std::size_t> stack(succ.begin(), succ.end());
    while (!stack.empty()) {
        std::size_t x = stack.back();
        stack.pop_back();
        if (x == to) return true;
        if (seen[x]) continue;
        seen[x] = true;
        auto s = p.blocks[x].exit.successors();
        stack.insert(stack.end(), s.begin(), s.end());
    }
    return false;
}

Why<Waterfall> Tracer::waterfall(std::size_t b, const std::vector<std::size_t>& accesses,
                                 const std::vector<Value>& reads) const {
    constexpr std::string_view LOOP = "a descriptor read from the first lane outside a waterfall loop";
    constexpr std::string_view SPLIT = "a waterfall loop nested in another or split over blocks";
    constexpr std::string_view SELECT = "a waterfall loop whose compares do not select the access's lanes";
    constexpr std::string_view RETRY = "a waterfall loop whose retry does not keep the lanes still waiting";
    std::size_t access = accesses[0];
    const auto& block = p.blocks[b];
    if (!lanes) return std::unexpected(LOOP);
    const Structured& l = *lanes;
    if (block.insts.empty()) return std::unexpected(LOOP);
    const Inst& exit = block.insts.back();
    if (!(block.exit.kind == Exit::Kind::Branch && block.exit.taken == b && block.exit.not_taken != b) ||
        exit.name() != "s_cbranch_execnz") {
        return std::unexpected(LOOP);
    }
    auto mask = [&](std::optional<Value> low, std::optional<Value> high) -> std::optional<Bool> {
        std::optional<Value> h;
        if (p.wave64) {
            if (!high) return std::nullopt;
            h = high;
        }
        if (!low) return std::nullopt;
        return l.mask_bits(*low, h);
    };
    auto exec_of = [&](const Inst& in) { return mask(in.read(Reg::s(ir::EXEC)), in.read(Reg::s(ir::EXEC + 1))); };
    // The reads belong to this loop's own block.
    for (Value v : reads) {
        if (!defs[v.id] || defs[v.id]->first != b) return std::unexpected(SPLIT);
    }
    auto selected = exec_of(block.insts[access]);
    if (!selected) return std::unexpected(SELECT);
    for (std::size_t i : accesses) {
        if (exec_of(block.insts[i]) != selected) return std::unexpected(SELECT);
    }
    auto retry = exec_of(exit);
    if (!retry) return std::unexpected(RETRY);
    if (!defs[reads[0].id]) return std::unexpected(LOOP);
    Site first = *defs[reads[0].id];
    auto remaining = exec_of(inst(first));
    if (!remaining) return std::unexpected(SELECT);
    for (Value v : reads) {
        if (!defs[v.id] || defs[v.id]->second >= access || exec_of(inst(*defs[v.id])) != remaining) {
            return std::unexpected(SELECT);
        }
    }
    std::pair<Bool, bool> reach{l.reach[b], true};
    auto met = [&](std::initializer_list<std::pair<Bool, bool>> c) {
        return meet(l, std::span<const std::pair<Bool, bool>>(c.begin(), c.size()));
    };
    Waterfall out;
    Known required{{*remaining, true}};
    for (std::size_t i = 0; i < access; ++i) {
        const Inst& in = block.insts[i];
        const auto* fv = std::get_if<gfx10::Valu>(&in.fields);
        if (!fv) continue;
        std::string_view name = in.name();
        std::string_view ty;
        if (name.starts_with("v_cmp_eq_")) {
            ty = name.substr(9);
        } else if (name.starts_with("v_cmpx_eq_")) {
            ty = name.substr(10);
        } else {
            continue;
        }
        std::uint8_t dwords;
        if (ty == "u32" || ty == "i32") {
            dwords = 1;
        } else if (ty == "u64" || ty == "i64") {
            dwords = 2;
        } else {
            continue;
        }
        if (!plain(*fv)) continue;
        // The first lane's dwords on one side, the lane's own on the other.
        auto pair = [&](const Operand& fst, const Operand& own) -> std::optional<std::vector<Value>> {
            if (!scalar_op(fst) || !vector_op(own)) return std::nullopt;
            std::vector<Value> xs;
            for (std::uint8_t k = 0; k < dwords; ++k) {
                auto sv = in.read(Reg::s(static_cast<std::uint8_t>(fst.code + k)));
                if (!sv) return std::nullopt;
                Term t = origin(*sv);
                if (t.is_const) return std::nullopt;
                Value x = t.v;
                auto lane = in.read(Reg::v(static_cast<std::uint8_t>(own.code + k)));
                if (!lane) return std::nullopt;
                if (!defs[x.id]) return std::nullopt;
                std::size_t read = defs[x.id]->second;
                if (!(std::find(reads.begin(), reads.end(), x) != reads.end() && read < i)) return std::nullopt;
                auto src = first_lane_source(x);
                if (!src) return std::nullopt;
                if (!(lane_term(Term::value(*src)) == lane_term(Term::value(*lane)))) return std::nullopt;
                xs.push_back(x);
            }
            return xs;
        };
        if (fv->src.size() < 2) continue;
        const Operand& a = fv->src[0];
        const Operand& c = fv->src[1];
        auto xs = pair(a, c);
        if (!xs) xs = pair(c, a);
        if (!xs) continue;
        std::uint8_t code;
        if (name.starts_with("v_cmpx_")) {
            code = ir::EXEC;
        } else if (fv->dst && scalar_op(*fv->dst)) {
            code = fv->dst->code;
        } else {
            continue;
        }
        auto matched = mask(in.write(Reg::s(code)), in.write(Reg::s(static_cast<std::uint8_t>(code + 1))));
        if (!matched) continue;
        if (met({reach, {*selected, true}, {*matched, false}})) continue;
        required.push_back({*matched, true});
        out.compares.push_back({b, i});
        for (Value x : *xs) {
            if (std::find(out.reads.begin(), out.reads.end(), x) == out.reads.end()) out.reads.push_back(x);
        }
    }
    bool missing = std::any_of(reads.begin(), reads.end(), [&](Value v) {
        return std::find(out.reads.begin(), out.reads.end(), v) == out.reads.end();
    });
    if (missing || met({reach, {*selected, true}, {*remaining, false}})) return std::unexpected(SELECT);
    // The access must take every match.
    required.push_back(reach);
    required.push_back({*selected, false});
    if (meet(l, required)) return std::unexpected(SELECT);
    // The retry must keep exactly the lanes that were eligible but did not
    // perform the access.
    if (met({reach, {*retry, true}, {*remaining, false}}) || met({reach, {*retry, true}, {*selected, true}}) ||
        met({reach, {*remaining, true}, {*selected, false}, {*retry, false}})) {
        return std::unexpected(RETRY);
    }
    return out;
}

std::optional<Source> Tracer::loaded(const std::vector<Term>& words) const {
    if (words.empty() || words[0].is_const) return std::nullopt;
    Value v0 = words[0].v;
    if (!defs[v0.id]) return std::nullopt;
    Site load = *defs[v0.id];
    const Inst& in = inst(load);
    if (!in.name().starts_with("s_load_")) return std::nullopt;
    auto pos = std::find_if(in.writes.begin(), in.writes.end(), [&](const auto& w) { return w.second == v0; });
    if (pos == in.writes.end()) return std::nullopt;
    std::size_t first = static_cast<std::size_t>(pos - in.writes.begin());
    for (std::size_t k = 0; k < words.size(); ++k) {
        if (first + k >= in.writes.size() || !(words[k] == Term::value(in.writes[first + k].second))) {
            return std::nullopt;
        }
    }
    return Source::loaded(load, static_cast<std::uint8_t>(first));
}

std::optional<Source> Tracer::lane_copies(const std::vector<Term>& words) const {
    std::vector<Site> loads;
    std::optional<std::size_t> first;
    for (std::size_t k = 0; k < words.size(); ++k) {
        const Term& w = words[k];
        if (w.is_const) return std::nullopt;
        std::vector<Term> copies;
        auto fl = first_lane(w.v);
        if (!fl) return std::nullopt;
        if (!scalar_copies(*fl, copies)) return std::nullopt;
        bool found = false;
        for (const Term& c : copies) {
            if (c.is_const) continue;
            if (!defs[c.v.id]) continue;
            Site site = *defs[c.v.id];
            const Inst& load = inst(site);
            if (!load.name().starts_with("s_load_")) continue;
            // Dword k of the operand is dword `first + k` of each load.
            auto pos = std::find_if(load.writes.begin(), load.writes.end(), [&](const auto& x) { return x.second == c.v; });
            if (pos == load.writes.end()) return std::nullopt;
            std::size_t dword = static_cast<std::size_t>(pos - load.writes.begin());
            if (dword < k) return std::nullopt;
            std::size_t fo = dword - k;
            if (!first) first = fo;
            if (*first != fo) return std::nullopt;
            if (std::find(loads.begin(), loads.end(), site) == loads.end()) loads.push_back(site);
            found = true;
        }
        if (!found) return std::nullopt;
    }
    auto address = [&](Site site) -> std::optional<Address> {
        const Inst& in = inst(site);
        const auto* sm = std::get_if<f::Smem>(&in.fields);
        if (!sm) return std::nullopt;
        auto a = smem_address(in, sm->base, sm->offset, sm->soffset);
        if (!a) return std::nullopt;
        return *a;
    };
    if (loads.empty()) return std::nullopt;
    auto a = address(loads[0]);
    if (!a) return std::nullopt;
    if (a->dynamic) return std::nullopt;
    for (Site l : loads) {
        if (address(l) != a) return std::nullopt;
    }
    // The handle is made where the descriptor is used, from the load's
    // operands: take a load whose base is the root parameter's own SGPR.
    std::sort(loads.begin(), loads.end());
    auto it = std::find_if(loads.begin(), loads.end(), [&](Site l) { return base_from_entry(l); });
    if (it == loads.end()) return std::nullopt;
    Site load = *it;
    lane_copied.insert(lane_copied.end(), loads.begin(), loads.end());
    if (!first) return std::nullopt;
    return Source::loaded(load, static_cast<std::uint8_t>(*first));
}

bool Tracer::scalar_copies(Value v0, std::vector<Term>& out) const {
    std::vector<Value> seen;
    std::vector<Value> work{v0};
    while (!work.empty()) {
        Value v = work.back();
        work.pop_back();
        if (std::find(seen.begin(), seen.end(), v) != seen.end()) continue;
        if (seen.size() == MAX_COPIES) return false;
        seen.push_back(v);
        if (phis[v.id]) {
            const auto& args = p.blocks[phis[v.id]->first].phis[phis[v.id]->second].args;
            work.insert(work.end(), args.begin(), args.end());
            continue;
        }
        // An entry value, or a number some instruction computed.
        const Inst* in = def(v);
        if (!in) continue;
        if (in->name().starts_with("global_load_")) return false;
        const auto* fv = std::get_if<gfx10::Valu>(&in->fields);
        if (!fv) continue;
        std::size_t sources;
        if (in->name() == "v_mov_b32") {
            sources = 1;
        } else if (in->name() == "v_cndmask_b32") {
            sources = 2;
        } else {
            continue;
        }
        if (!plain(*fv)) continue;
        for (std::size_t k = 0; k < std::min(sources, fv->src.size()); ++k) {
            const Operand& op = fv->src[k];
            if (vector_op(op)) {
                if (auto r = in->read(Reg::v(op.code))) work.push_back(*r);
            } else if (scalar_op(op) && op.code != NULL_CODE) {
                if (auto r = in->read(Reg::s(op.code))) out.push_back(origin(*r));
            }
        }
        // Lanes outside EXEC keep the old value.
        if (fv->dst && vector_op(*fv->dst)) {
            if (auto r = in->read(Reg::v(fv->dst->code))) work.push_back(*r);
        }
    }
    return true;
}

bool Tracer::base_from_entry(Site site) const {
    const Inst& in = inst(site);
    const auto* sm = std::get_if<f::Smem>(&in.fields);
    if (!sm || !scalar_op(sm->base) || !(scalar_op(sm->soffset) && sm->soffset.code == NULL_CODE)) return false;
    auto v = in.read(Reg::s(sm->base.code));
    if (!v) return false;
    for (;;) {
        if (inputs[v->id]) return true;
        const Inst* d = def(*v);
        if (!d) return false;
        auto pos = std::find_if(d->writes.begin(), d->writes.end(), [&](const auto& w) { return w.second == *v; });
        if (pos == d->writes.end()) return false;
        auto m = copy_source(*d, static_cast<std::size_t>(pos - d->writes.begin()));
        if (!m || m->is_const) return false;
        v = m->v;
    }
}

std::optional<Moved> Tracer::restored(const Inst& in) const {
    const auto* fv = std::get_if<gfx10::Valu>(&in.fields);
    if (!fv || in.name() != "v_readlane_b32") return std::nullopt;
    if (fv->src.size() != 2 || !vector_op(fv->src[0])) return std::nullopt;
    auto v = in.read(Reg::v(fv->src[0].code));
    if (!v) return std::nullopt;
    auto lane = lane_of(fv->src[1]);
    if (!lane) return std::nullopt;
    std::vector<Value> seen;
    auto r = spilled(*v, *lane, seen);
    if (!r) return std::nullopt;
    return *r;
}

std::expected<std::optional<Moved>, bool> Tracer::spilled(Value v, std::uint32_t lane, std::vector<Value>& seen) const {
    if (v.id < phis.size() && phis[v.id]) {
        if (std::find(seen.begin(), seen.end(), v) != seen.end()) return std::optional<Moved>{};
        seen.push_back(v);
        std::optional<Moved> found;
        for (Value a : p.blocks[phis[v.id]->first].phis[phis[v.id]->second].args) {
            auto m = spilled(a, lane, seen);
            if (!m) return m;
            if (*m) {
                if (found && !(*found == **m)) return std::unexpected(false);
                found = **m;
            }
        }
        return found;
    }
    const Inst* in = v.id < defs.size() ? def(v) : nullptr;
    if (!in) return std::unexpected(false);
    const auto* w = std::get_if<gfx10::Valu>(&in->fields);
    if (!w || !w->dst || !vector_op(*w->dst) || w->src.size() != 2) return std::unexpected(false);
    if (in->name() != "v_writelane_b32") return std::unexpected(false);
    const Operand& value = w->src[0];
    auto which = lane_of(w->src[1]);
    if (!which) return std::unexpected(false);
    if (*which != lane) {
        auto prev = in->read(Reg::v(w->dst->code));
        if (!prev) return std::unexpected(false);
        return spilled(*prev, lane, seen);
    }
    if (scalar_op(value) && value.code != NULL_CODE) {
        auto r = in->read(Reg::s(value.code));
        if (!r) return std::unexpected(false);
        return std::optional<Moved>(Moved::value(*r));
    }
    if (value.kind == Operand::Kind::Literal) return std::optional<Moved>(Moved::constant(value.value));
    if (value.kind == Operand::Kind::Const) {
        auto c = inline_constant(value.code);
        if (!c) return std::unexpected(false);
        return std::optional<Moved>(Moved::constant(*c));
    }
    return std::unexpected(false);
}

} // namespace

Result<Resources> track(const Program& p, std::span<const RootParam> layout, HwStage stage, const Structured* lanes) {
    tracy::Zone zone = LARP_TRACY_ZONE("shader: resource tracking");
    Tracer t(p, layout, stage, lanes);
    if (auto r = t.init(); !r) return std::unexpected(r.error());
    Resources out;
    for (const auto& [reg, v] : p.inputs) {
        if (auto pd = t.param_of(reg)) out.params.emplace_back(v, pd->first, pd->second);
    }
    // Group accesses in the same loop so a shared mask can select several
    // descriptors together.
    std::map<std::size_t, std::pair<std::vector<std::size_t>, std::vector<Value>>> first_lane_at;
    // The console compiler's waterfall reads the first lane's table offset and
    // loads that entry: accesses, offset reads and loads by block.
    std::map<std::size_t, std::tuple<std::vector<std::size_t>, std::vector<Value>, std::vector<Site>>> offset_at;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        t.at = b;
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const Inst& inst = block.insts[i];
            Site site{b, i};
            auto fail = [&](std::string_view what) { return ShaderError::unsupported(inst.machine.offset, what); };
            std::vector<Value> first_lane;
            std::vector<std::pair<Value, Site>> offset;
            auto descriptor = [&](const Operand& op, Role role) -> Result<void> {
                auto source = t.descriptor(inst, op, site);
                if (!source) return std::unexpected(fail(source.error()));
                // A descriptor the code keeps per lane is the same in every
                // lane: its loop is lowered as it stands and needs no proof.
                if (!t.kept_per_lane(inst, op)) {
                    if (auto w = t.first_lane_words(inst, op)) first_lane.insert(first_lane.end(), w->begin(), w->end());
                }
                if (source->kind == Source::Kind::Loaded) {
                    Site load = source->load;
                    bool scalar = std::any_of(out.scalar.begin(), out.scalar.end(),
                                              [&](const auto& s) { return s.first == load; });
                    if (scalar) {
                        if (auto v = t.first_lane_offset(load)) offset.emplace_back(*v, load);
                    }
                }
                out.descriptors.push_back(Descriptor{site, role, std::move(*source)});
                return {};
            };
            std::string_view name = inst.name();
            if (const auto* im = std::get_if<f::Image>(&inst.fields)) {
                if (name.starts_with("image_bvh")) {
                    // The ray and node test names no texture.
                    auto word = [&](std::uint8_t k) -> std::optional<Term> {
                        if (!scalar_op(im->rsrc) || k >= im->rsrc.dwords) return std::nullopt;
                        auto v = inst.read(Reg::s(static_cast<std::uint8_t>(im->rsrc.code + k)));
                        if (!v) return std::nullopt;
                        return t.origin(*v);
                    };
                    auto w1 = word(1);
                    auto w3 = word(3);
                    if (w1 && w3 && w1->is_const && w3->is_const && (w3->c >> 28) == bvh::DESCRIPTOR_TYPE) {
                        out.bvh.push_back({site, BvhNodes{BvhNodes::Kind::Memory, w1->c, w3->c}});
                    } else {
                        if (auto r = descriptor(im->rsrc, Role::Resource); !r) return std::unexpected(r.error());
                        out.bvh.push_back({site, BvhNodes{}});
                    }
                } else {
                    if (auto r = descriptor(im->rsrc, Role::Resource); !r) return std::unexpected(r.error());
                    if (im->sampler) {
                        if (auto r = descriptor(*im->sampler, Role::Sampler); !r) return std::unexpected(r.error());
                    }
                }
            } else if (const auto* bu = std::get_if<f::Buffer>(&inst.fields)) {
                // Cache invalidations name a buffer's address space but do not
                // read its descriptor.
                if (!name.ends_with("_inv")) {
                    if (auto r = descriptor(bu->rsrc, Role::Resource); !r) return std::unexpected(r.error());
                }
            } else if (const auto* sm = std::get_if<f::Smem>(&inst.fields)) {
                if (name.starts_with("s_buffer_")) {
                    if (auto r = descriptor(sm->base, Role::Resource); !r) return std::unexpected(r.error());
                } else if (name.find("_load_") != std::string_view::npos ||
                           name.find("_store_") != std::string_view::npos) {
                    auto address = t.smem_address(inst, sm->base, sm->offset, sm->soffset);
                    if (!address) address = t.by_address(address.error());
                    if (!address) return std::unexpected(fail(address.error()));
                    out.scalar.push_back({site, *address});
                }
            } else if (const auto* fl = std::get_if<f::Flat>(&inst.fields)) {
                if (name.starts_with("global_")) {
                    auto address = t.flat_address(inst, fl->addr, fl->saddr, fl->offset);
                    if (!address) address = t.by_address(address.error());
                    if (!address) return std::unexpected(fail(address.error()));
                    out.scalar.push_back({site, *address});
                }
            }
            if (!first_lane.empty()) {
                auto& [accesses, reads] = first_lane_at[b];
                accesses.push_back(i);
                reads.insert(reads.end(), first_lane.begin(), first_lane.end());
            }
            if (!offset.empty()) {
                auto& [accesses, reads, loads] = offset_at[b];
                accesses.push_back(i);
                for (const auto& [v, load] : offset) {
                    reads.push_back(v);
                    loads.push_back(load);
                }
            }
        }
    }
    // What follows traces no access of one block.
    t.at.reset();
    // The proof needs the per-lane form.
    if (!t.lanes) return out;
    for (auto& [block, e] : first_lane_at) {
        auto& [accesses, reads] = e;
        std::sort(reads.begin(), reads.end());
        reads.erase(std::unique(reads.begin(), reads.end()), reads.end());
        auto proof = t.waterfall(block, accesses, reads);
        if (!proof) {
            return std::unexpected(
                ShaderError::unsupported(t.inst(Site{block, accesses[0]}).machine.offset, proof.error()));
        }
        out.waterfall.compares.insert(out.waterfall.compares.end(), proof->compares.begin(), proof->compares.end());
        out.waterfall.reads.insert(out.waterfall.reads.end(), proof->reads.begin(), proof->reads.end());
    }
    // Unproven, an offset read stays the first lane's.
    for (auto& [block, e] : offset_at) {
        auto& [accesses, reads, loads] = e;
        std::sort(reads.begin(), reads.end());
        reads.erase(std::unique(reads.begin(), reads.end()), reads.end());
        if (auto proof = t.waterfall(block, accesses, reads)) {
            out.waterfall.compares.insert(out.waterfall.compares.end(), proof->compares.begin(), proof->compares.end());
            out.waterfall.reads.insert(out.waterfall.reads.end(), proof->reads.begin(), proof->reads.end());
            out.waterfall.loads.insert(out.waterfall.loads.end(), loads.begin(), loads.end());
        }
    }
    out.lane_copied = std::move(t.lane_copied);
    std::sort(out.lane_copied.begin(), out.lane_copied.end());
    out.lane_copied.erase(std::unique(out.lane_copied.begin(), out.lane_copied.end()), out.lane_copied.end());
    for (const auto& d : out.descriptors) {
        if (auto r = t.root_indexed_view(d, out.scalar)) out.root_indexed_views.push_back(*r);
    }
    return out;
}

} // namespace larp::shader::resource
