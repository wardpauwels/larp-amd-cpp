// Lane pairs (the Rust `emit::bitcode::pairs`): a module written for waves of
// 64 lanes, rewritten so that every thread carries two of those lanes, for a
// host whose waves have 32. See the Rust module for the form and its limits.
#include <algorithm>
#include <format>
#include <unordered_map>
#include <unordered_set>

#include "emit/bitcode.hpp"

namespace larp::shader::emit::bitcode {

namespace {

using Op = Module::Op;
using OK = Module::Op::Kind;
using TypeDef = Module::TypeDef;

constexpr std::int64_t BARRIER = 80;
constexpr std::int64_t THREAD_ID = 93;
constexpr std::int64_t THREAD_ID_IN_GROUP = 95;
constexpr std::int64_t FLAT_THREAD_ID = 96;
constexpr std::int64_t WAVE_IS_FIRST_LANE = 110;
constexpr std::int64_t WAVE_LANE_INDEX = 111;
constexpr std::int64_t WAVE_LANE_COUNT = 112;
constexpr std::int64_t WAVE_ANY = 113;
constexpr std::int64_t WAVE_ALL = 114;
constexpr std::int64_t WAVE_ALL_EQUAL = 115;
constexpr std::int64_t WAVE_BALLOT = 116;
constexpr std::int64_t WAVE_READ_AT = 117;
constexpr std::int64_t WAVE_READ_FIRST = 118;
constexpr std::int64_t WAVE_ACTIVE_OP = 119;
constexpr std::int64_t WAVE_ACTIVE_BIT = 120;
constexpr std::int64_t WAVE_PREFIX_OP = 121;
constexpr std::int64_t QUAD_READ_AT = 122;
constexpr std::int64_t QUAD_OP = 123;
constexpr std::int64_t WAVE_ALL_BIT_COUNT = 135;
constexpr std::int64_t WAVE_PREFIX_BIT_COUNT = 136;

constexpr Why NOT_KNOWN = "lane pairs: a wave or thread operation the pairing does not know";
constexpr Why IN_REGION = "lane pairs: a wave operation inside a per-lane branch";
constexpr Why LEAVES = "lane pairs: a lane leaving the program inside a per-lane branch";
constexpr Why ENTERED = "lane pairs: a per-lane branch entered from elsewhere";
constexpr Why JOINED = "lane pairs: a per-lane branch joining other paths";
constexpr Why LOOPS = "lane pairs: a per-lane loop";
constexpr Why MEMORY = "lane pairs: thread-group memory";
constexpr Why BALLOT_USE = "lane pairs: a ballot read other than by its dwords";
constexpr Why REDUCTION = "lane pairs: a wave reduction the pairing does not combine";
constexpr Why MALFORMED = "lane pairs: the paired module is not well formed";

using Fail = std::unexpected<Why>;
using Done = std::expected<void, Why>;

// Immediate dominators of the graph `succ` from `root`.
std::vector<std::size_t> idoms(const std::vector<std::vector<std::size_t>>& succ, std::size_t root) {
    std::size_t n = succ.size();
    std::vector<bool> seen(n, false);
    std::vector<std::size_t> post;
    std::vector<std::pair<std::size_t, std::size_t>> stack{{root, 0}};
    seen[root] = true;
    while (!stack.empty()) {
        auto& top = stack.back();
        std::size_t b = top.first, k = top.second;
        top.second += 1;
        if (k < succ[b].size()) {
            std::size_t s = succ[b][k];
            if (!seen[s]) {
                seen[s] = true;
                stack.emplace_back(s, 0);
            }
        } else {
            post.push_back(b);
            stack.pop_back();
        }
    }
    std::reverse(post.begin(), post.end());
    const auto& rpo = post;
    std::vector<std::size_t> order(n, SIZE_MAX);
    for (std::size_t i = 0; i < rpo.size(); ++i) order[rpo[i]] = i;
    std::vector<std::vector<std::size_t>> preds(n);
    for (std::size_t b : rpo) {
        for (std::size_t s : succ[b]) preds[s].push_back(b);
    }
    std::vector<std::size_t> idom(n, SIZE_MAX);
    idom[root] = root;
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t k = 1; k < rpo.size(); ++k) {
            std::size_t b = rpo[k];
            std::size_t fresh = SIZE_MAX;
            for (std::size_t p : preds[b]) {
                if (idom[p] == SIZE_MAX) continue;
                if (fresh == SIZE_MAX) {
                    fresh = p;
                } else {
                    std::size_t x = p, y = fresh;
                    while (x != y) {
                        while (order[x] > order[y]) x = idom[x];
                        while (order[y] > order[x]) y = idom[y];
                    }
                    fresh = x;
                }
            }
            if (fresh != idom[b]) {
                idom[b] = fresh;
                changed = true;
            }
        }
    }
    return idom;
}

Op call_op(std::uint32_t f, std::vector<V> args) {
    Op op;
    op.kind = OK::Call;
    op.n = f;
    op.args = std::move(args);
    return op;
}

Op bin_op(Bin b, V x, V y) {
    Op op;
    op.kind = OK::Bin;
    op.code = static_cast<std::uint8_t>(b);
    op.a = x;
    op.b = y;
    return op;
}

}  // namespace

std::optional<std::int64_t> Module::dx_code(std::uint32_t i) const {
    const Op& op = insts[i].op;
    if (op.kind != OK::Call || !funcs[op.n].name.starts_with("dx.op.")) return std::nullopt;
    if (op.args.empty()) return std::nullopt;
    return int_value(op.args[0]);
}

struct Pairing {
    Module* m = nullptr;
    std::vector<bool> var;
    std::vector<std::optional<std::size_t>> head;
    std::unordered_map<std::size_t, std::size_t> join;
    std::unordered_set<std::size_t> joins;
    std::unordered_map<std::uint32_t, std::array<V, 2>> map;
    std::unordered_map<std::uint32_t, std::array<V, 2>> ballots;
    std::vector<std::pair<std::uint32_t, std::size_t>> later;
    std::array<V, 2> lane;
    std::array<V, 2> flat;

    // ---- Module helpers of the pairing ----

    static std::uint32_t dx_func(Module& m, std::string_view name, Attr attr, Ty ret, const std::vector<Ty>& params) {
        Ty i32t = m.int_ty(32);
        std::vector<Ty> all{i32t};
        all.insert(all.end(), params.begin(), params.end());
        Ty fty = m.func_ty(ret, all);
        m.ptr(fty);
        return m.function(std::format("dx.op.{}", name), fty, attr, false).i;
    }

    static V make(Module& m, std::vector<std::uint32_t>& out, Ty ty, Op op) {
        auto i = static_cast<std::uint32_t>(m.insts.size());
        m.insts.push_back(Module::Inst{ty, std::move(op)});
        out.push_back(i);
        return V::inst(i);
    }

    static bool writes(const Module& m, std::uint32_t i) {
        const Op& op = m.insts[i].op;
        switch (op.kind) {
        case OK::Store:
        case OK::AtomicRmw:
        case OK::CmpXchg: return true;
        case OK::Call: return effect(m.funcs[op.n]) == Effect::Writes;
        default: return false;
        }
    }

    static Done well_formed(const Module& m) {
        Module::Analysis a = m.analyze();
        std::vector<std::optional<std::pair<std::size_t, std::size_t>>> place(m.insts.size());
        for (std::size_t b : a.rpo) {
            const auto& blk = m.blocks[b];
            std::size_t k = 0;
            auto put = [&](std::uint32_t i) {
                bool had = place[i].has_value();
                place[i] = std::pair{b, k++};
                return !had;
            };
            for (std::uint32_t i : blk.phis) {
                if (!put(i)) return Fail(MALFORMED);
            }
            for (std::uint32_t i : blk.body) {
                if (!put(i)) return Fail(MALFORMED);
            }
        }
        const auto& idom = a.idom;
        auto dominates = [&](std::size_t x, std::size_t b) {
            for (;;) {
                if (x == b) return true;
                if (b == 0 || idom[b] == SIZE_MAX) return false;
                b = idom[b];
            }
        };
        auto at_end = [&](V v, std::size_t b) {
            if (!v.is_inst()) return true;
            return place[v.i].has_value() && dominates(place[v.i]->first, b);
        };
        for (std::size_t b : a.rpo) {
            const auto& blk = m.blocks[b];
            std::vector<std::uint32_t> all = blk.phis;
            all.insert(all.end(), blk.body.begin(), blk.body.end());
            for (std::size_t k = 0; k < all.size(); ++k) {
                const auto& inst = m.insts[all[k]];
                if (inst.op.kind == OK::Phi) {
                    if (k >= blk.phis.size()) return Fail(MALFORMED);
                    std::vector<std::size_t> from;
                    for (const auto& x : inst.op.inc) from.push_back(x.second);
                    std::vector<std::size_t> want = a.preds[b];
                    std::sort(from.begin(), from.end());
                    std::sort(want.begin(), want.end());
                    want.erase(std::unique(want.begin(), want.end()), want.end());
                    bool ok = from == want && std::all_of(inst.op.inc.begin(), inst.op.inc.end(), [&](const auto& x) {
                                  return at_end(x.first, x.second) && m.type_of(x.first) == inst.ty;
                              });
                    if (!ok) return Fail(MALFORMED);
                    continue;
                }
                bool ok = k >= blk.phis.size();
                for_each_operand(inst.op, [&](V v) {
                    if (!v.is_inst()) return;
                    const auto& pl = place[v.i];
                    if (!pl) {
                        ok = false;
                    } else if (pl->first == b) {
                        ok = ok && pl->second < k;
                    } else {
                        ok = ok && dominates(pl->first, b);
                    }
                });
                if (!ok) return Fail(MALFORMED);
            }
            if (!blk.term) return Fail(MALFORMED);
            if (blk.term->is_cond() && !at_end(blk.term->c, b)) return Fail(MALFORMED);
        }
        return {};
    }

    // ---- the rewrite ----

    V at(V v, std::size_t which) const {
        if (!v.is_inst()) return v;
        auto it = map.find(v.i);
        return it == map.end() ? v : it->second[which];
    }

    Done block(std::size_t b, std::vector<std::uint32_t> out) {
        if (!joins.contains(b)) {
            std::vector<std::uint32_t> phis;
            std::vector<std::uint32_t> old = std::move(m->blocks[b].phis);
            m->blocks[b].phis.clear();
            for (std::uint32_t i : old) {
                phis.push_back(i);
                later.emplace_back(i, 0);
                if (var[i]) {
                    Module::Inst inst = m->insts[i];
                    V second = make(*m, phis, inst.ty, inst.op);
                    later.emplace_back(second.i, 1);
                    map[i] = {V::inst(i), second};
                }
            }
            m->blocks[b].phis = std::move(phis);
        }
        std::vector<std::uint32_t> body = std::move(m->blocks[b].body);
        m->blocks[b].body.clear();
        for (std::uint32_t i : body) {
            if (auto r = inst(i, out); !r) return r;
        }
        m->blocks[b].body = std::move(out);
        if (auto tm = m->blocks[b].term; tm && tm->is_cond()) {
            auto it = join.find(b);
            if (it != join.end()) {
                region(b, it->second, tm->c, tm->t, tm->f);
            } else {
                m->blocks[b].term = Term::cond_br(at(tm->c, 0), tm->t, tm->f);
            }
        }
        return {};
    }

    void region(std::size_t h, std::size_t j, V c, std::size_t t, std::size_t f) {
        std::vector<std::size_t> reg;
        for (std::size_t x = 0; x < head.size(); ++x) {
            if (head[x] == h) reg.push_back(x);
        }
        auto own = [&](std::uint32_t i) {
            auto code = m->dx_code(i);
            return code == WAVE_LANE_INDEX || code == FLAT_THREAD_ID;
        };
        std::size_t first_join = m->new_block();
        std::unordered_map<std::size_t, std::size_t> copy;
        for (std::size_t x : reg) copy.emplace(x, m->new_block());
        std::unordered_map<std::uint32_t, V> local;
        for (std::size_t x : reg) {
            std::size_t cx = copy[x];
            for (std::uint32_t i : std::vector<std::uint32_t>(m->blocks[x].phis)) {
                Module::Inst inst = m->insts[i];
                std::vector<std::uint32_t> phis = std::move(m->blocks[cx].phis);
                local[i] = make(*m, phis, inst.ty, inst.op);
                m->blocks[cx].phis = std::move(phis);
            }
            for (std::uint32_t i : std::vector<std::uint32_t>(m->blocks[x].body)) {
                if (own(i)) continue;
                Module::Inst inst = m->insts[i];
                std::vector<std::uint32_t> body = std::move(m->blocks[cx].body);
                local[i] = make(*m, body, inst.ty, inst.op);
                m->blocks[cx].body = std::move(body);
            }
        }
        auto second = [&](V v) {
            if (!v.is_inst()) return v;
            auto it = local.find(v.i);
            return it != local.end() ? it->second : at(v, 1);
        };
        auto to_copy = [&](std::size_t x) {
            auto it = copy.find(x);
            return it != copy.end() ? it->second : x;
        };
        for (std::size_t x : reg) {
            std::size_t cx = copy[x];
            std::vector<std::uint32_t> all = m->blocks[cx].phis;
            all.insert(all.end(), m->blocks[cx].body.begin(), m->blocks[cx].body.end());
            for (std::uint32_t i : all) {
                Op op = m->insts[i].op;
                map_operands(op, second);
                if (op.kind == OK::Phi) {
                    for (auto& e : op.inc) e.second = e.second == h ? first_join : to_copy(e.second);
                }
                m->insts[i].op = std::move(op);
            }
            auto tm = m->blocks[x].term;
            if (tm && tm->is_br()) {
                tm = Term::br(to_copy(tm->t));
            } else if (tm && tm->is_cond()) {
                tm = Term::cond_br(second(tm->c), to_copy(tm->t), to_copy(tm->f));
            }
            m->blocks[cx].term = tm;
        }
        auto to_first = [&](std::size_t x) { return x == j ? first_join : x; };
        for (std::size_t x : reg) {
            std::vector<std::uint32_t> body;
            for (std::uint32_t i : m->blocks[x].body) {
                if (!own(i)) body.push_back(i);
            }
            std::vector<std::uint32_t> all = m->blocks[x].phis;
            all.insert(all.end(), body.begin(), body.end());
            for (std::uint32_t i : all) {
                Op op = m->insts[i].op;
                map_operands(op, [&](V v) { return at(v, 0); });
                m->insts[i].op = std::move(op);
            }
            m->blocks[x].body = std::move(body);
            auto tm = m->blocks[x].term;
            if (tm && tm->is_br()) {
                tm = Term::br(to_first(tm->t));
            } else if (tm && tm->is_cond()) {
                tm = Term::cond_br(at(tm->c, 0), to_first(tm->t), to_first(tm->f));
            }
            m->blocks[x].term = tm;
        }
        m->blocks[h].term = Term::cond_br(at(c, 0), to_first(t), to_first(f));
        m->blocks[first_join].term = Term::cond_br(at(c, 1), to_copy(t), to_copy(f));
        for (std::uint32_t i : std::vector<std::uint32_t>(m->blocks[j].phis)) {
            Module::Inst inst = m->insts[i];
            std::vector<std::pair<V, std::size_t>> a, b;
            for (const auto& [v, q] : inst.op.inc) {
                a.emplace_back(at(v, 0), q);
                b.emplace_back(second(v), q == h ? first_join : to_copy(q));
            }
            std::vector<std::uint32_t> phis = std::move(m->blocks[first_join].phis);
            Op pa;
            pa.kind = OK::Phi;
            pa.inc = std::move(a);
            V first = make(*m, phis, inst.ty, std::move(pa));
            m->blocks[first_join].phis = std::move(phis);
            Op pb;
            pb.kind = OK::Phi;
            pb.inc = std::move(b);
            m->insts[i].op = std::move(pb);
            map[i] = {first, V::inst(i)};
        }
    }

    Done inst(std::uint32_t i, std::vector<std::uint32_t>& out) {
        Module::Inst in = m->insts[i];
        auto code = m->dx_code(i);
        if (code == WAVE_LANE_INDEX || code == FLAT_THREAD_ID) return {};
        if (in.op.kind == OK::Extract && in.op.a.is_inst()) {
            auto it = ballots.find(in.op.a.i);
            if (it != ballots.end()) {
                Op op;
                op.kind = OK::Extract;
                op.a = it->second[in.op.n];
                op.n = 0;
                m->insts[i].op = std::move(op);
                out.push_back(i);
                return {};
            }
        }
        if (code && *code >= WAVE_IS_FIRST_LANE && *code <= WAVE_PREFIX_OP && in.op.kind == OK::Call) {
            return wave_op(i, *code, in.op.n, in.op.args, in.ty, out);
        }
        Op a = in.op, b = in.op;
        map_operands(a, [&](V v) { return at(v, 0); });
        map_operands(b, [&](V v) { return at(v, 1); });
        bool twice = writes(*m, i);
        if (!twice) {
            std::vector<V> sa, sb;
            for_each_operand(a, [&](V v) { sa.push_back(v); });
            for_each_operand(b, [&](V v) { sb.push_back(v); });
            twice = sa != sb;
        }
        m->insts[i].op = std::move(a);
        out.push_back(i);
        if (twice) {
            V second = make(*m, out, in.ty, std::move(b));
            map[i] = {V::inst(i), second};
        }
        return {};
    }

    Done wave_op(std::uint32_t i, std::int64_t code, std::uint32_t f, const std::vector<V>& args, Ty ty,
                 std::vector<std::uint32_t>& out) {
        if (args.size() < 2) return Fail(NOT_KNOWN);
        V x = args[1];
        V xa = at(x, 0), xb = at(x, 1);
        auto with = [&](V v) {
            std::vector<V> all = args;
            all[1] = v;
            return call_op(f, std::move(all));
        };
        switch (code) {
        case WAVE_BALLOT: {
            m->insts[i].op = with(xa);
            out.push_back(i);
            V second = xa == xb ? V::inst(i) : make(*m, out, ty, with(xb));
            ballots[i] = {V::inst(i), second};
            break;
        }
        case WAVE_ANY:
        case WAVE_ALL: {
            V both = xa;
            if (xa != xb) {
                Ty i1t = m->int_ty(1);
                both = make(*m, out, i1t, bin_op(code == WAVE_ANY ? Bin::Or : Bin::And, xa, xb));
            }
            m->insts[i].op = with(both);
            out.push_back(i);
            break;
        }
        case WAVE_READ_FIRST:
            m->insts[i].op = with(xa);
            out.push_back(i);
            break;
        case WAVE_READ_AT: {
            if (args.size() < 3) return Fail(NOT_KNOWN);
            V ln = args[2];
            if (xa == xb) {
                map[i] = {xa, xa};
                return {};
            }
            Ty i1t = m->int_ty(1), i32t = m->int_ty(32);
            V k31 = m->i32(31), k32 = m->i32(32);
            auto read = [&](V l) {
                V within = make(*m, out, i32t, bin_op(Bin::And, l, k31));
                V a = make(*m, out, ty, call_op(f, {args[0], xa, within}));
                V b = make(*m, out, ty, call_op(f, {args[0], xb, within}));
                Op c;
                c.kind = OK::Cmp;
                c.code = pred::IULT;
                c.a = l;
                c.b = k32;
                V low = make(*m, out, i1t, std::move(c));
                Op s;
                s.kind = OK::Select;
                s.a = low;
                s.b = a;
                s.c = b;
                return make(*m, out, ty, std::move(s));
            };
            V la = at(ln, 0), lb = at(ln, 1);
            V a = read(la);
            V b = la == lb ? a : read(lb);
            map[i] = {a, b};
            break;
        }
        case WAVE_ACTIVE_OP:
        case WAVE_ACTIVE_BIT: {
            m->insts[i].op = with(xa);
            out.push_back(i);
            V a = V::inst(i);
            V b = xa == xb ? a : make(*m, out, ty, with(xb));
            std::optional<std::int64_t> op;
            if (args.size() > 2) op = m->int_value(args[2]);
            if (!op) return Fail(REDUCTION);
            V both;
            if (code == WAVE_ACTIVE_OP && *op == 0) {
                both = make(*m, out, ty, bin_op(Bin::Add, a, b));
            } else if (code == WAVE_ACTIVE_OP && (*op == 2 || *op == 3)) {
                bool is_float = m->types[ty.id].kind == TypeDef::Kind::Float;
                bool unsign = args.size() > 3 && m->int_value(args[3]) == 1;
                std::uint32_t binary = 0;
                bool max = *op == 3;
                if (is_float) {
                    binary = max ? 35 : 36;
                } else if (!unsign) {
                    binary = max ? 37 : 38;
                } else {
                    binary = max ? 39 : 40;
                }
                std::uint32_t g = dx_func(*m, is_float ? "binary.f32" : "binary.i32", Attr::ReadNone, ty, {ty, ty});
                V k = m->i32(binary);
                both = make(*m, out, ty, call_op(g, {k, a, b}));
            } else if (code == WAVE_ACTIVE_BIT && *op == 0) {
                both = make(*m, out, ty, bin_op(Bin::And, a, b));
            } else if (code == WAVE_ACTIVE_BIT && *op == 1) {
                both = make(*m, out, ty, bin_op(Bin::Or, a, b));
            } else if (code == WAVE_ACTIVE_BIT && *op == 2) {
                both = make(*m, out, ty, bin_op(Bin::Xor, a, b));
            } else {
                return Fail(REDUCTION);
            }
            map[i] = {both, both};
            break;
        }
        case WAVE_PREFIX_OP: {
            m->insts[i].op = with(xa);
            out.push_back(i);
            const TypeDef& d = m->types[ty.id];
            std::string_view sfx;
            if (d.kind == TypeDef::Kind::Int && d.n == 32) {
                sfx = "i32";
            } else if (d.kind == TypeDef::Kind::Float) {
                sfx = "f32";
            } else if (d.kind == TypeDef::Kind::Double) {
                sfx = "f64";
            } else {
                return Fail(REDUCTION);
            }
            Ty i8t = m->int_ty(8);
            std::uint32_t g = dx_func(*m, std::format("waveActiveOp.{}", sfx), Attr::NoUnwind, ty, {ty, i8t, i8t});
            V k = m->i32(static_cast<std::uint32_t>(WAVE_ACTIVE_OP));
            V sum = m->i8(0);
            if (args.size() < 4) return Fail(NOT_KNOWN);
            V sign = args[3];
            V total = make(*m, out, ty, call_op(g, {k, xa, sum, sign}));
            V below = make(*m, out, ty, with(xb));
            V second = make(*m, out, ty, bin_op(Bin::Add, total, below));
            map[i] = {V::inst(i), second};
            break;
        }
        default: return Fail(NOT_KNOWN);
        }
        return {};
    }
};

std::expected<void, Why> Module::pair_lanes(std::optional<std::tuple<V, std::uint32_t, std::uint32_t>> counter) {
    for (const Global& g : globals) {
        if (!g.init && g.space != 3) return Fail(MEMORY);
    }
    auto group_memory = [&](V p) {
        const TypeDef& d = types[type_of(p).id];
        return d.kind == TypeDef::Kind::Ptr && d.n == 3;
    };
    Analysis a = analyze();
    const auto& rpo = a.rpo;
    const auto& preds = a.preds;
    std::size_t n = blocks.size();
    std::size_t count = insts.size();
    std::vector<std::vector<std::size_t>> back(n + 1);
    for (std::size_t b : rpo) {
        Succs s = successors(blocks[b].term);
        if (s.empty()) back[n].push_back(b);
        for (std::size_t t : s) back[t].push_back(b);
    }
    std::vector<std::size_t> ipdom = idoms(back, n);

    std::vector<bool> var(count, false);
    std::vector<std::optional<std::size_t>> head(n);
    std::unordered_map<std::size_t, std::size_t> join;
    auto is_var = [&](V v) { return v.is_inst() && v.i < var.size() && var[v.i]; };
    for (;;) {
        bool changed = false;
        for (;;) {
            bool more = false;
            std::unordered_set<std::size_t> js;
            for (const auto& [h, j] : join) js.insert(j);
            for (std::size_t b : rpo) {
                bool regional = head[b].has_value();
                bool joined = js.contains(b);
                std::vector<std::uint32_t> all = blocks[b].phis;
                all.insert(all.end(), blocks[b].body.begin(), blocks[b].body.end());
                for (std::size_t k = 0; k < all.size(); ++k) {
                    std::uint32_t i = all[k];
                    if (var[i]) continue;
                    const Inst& inst = insts[i];
                    bool v = regional || (joined && k < blocks[b].phis.size());
                    if (!v) {
                        auto code = dx_code(i);
                        if (code == WAVE_LANE_INDEX || code == FLAT_THREAD_ID || code == WAVE_PREFIX_OP) {
                            v = true;
                        } else if (code == WAVE_ANY || code == WAVE_ALL || code == WAVE_BALLOT || code == WAVE_READ_FIRST ||
                                   code == WAVE_ACTIVE_OP || code == WAVE_ACTIVE_BIT) {
                            v = false;
                        } else if (code == WAVE_READ_AT && inst.op.kind == OK::Call) {
                            v = inst.op.args.size() > 2 && is_var(inst.op.args[2]);
                        } else {
                            bool any = Pairing::writes(*this, i);
                            for_each_operand(inst.op, [&](V x) { any = any || is_var(x); });
                            v = any;
                        }
                    }
                    if (v) {
                        var[i] = true;
                        more = true;
                    }
                }
            }
            changed = changed || more;
            if (!more) break;
        }
        auto was = join;
        std::fill(head.begin(), head.end(), std::nullopt);
        join.clear();
        for (std::size_t h : rpo) {
            if (head[h]) continue;
            const auto& tm = blocks[h].term;
            if (!tm || !tm->is_cond()) continue;
            if (tm->t == tm->f || !is_var(tm->c)) continue;
            std::size_t j = ipdom[h];
            if (j >= n) return Fail(LEAVES);
            std::vector<std::size_t> region;
            std::vector<std::size_t> stack{tm->t, tm->f};
            while (!stack.empty()) {
                std::size_t x = stack.back();
                stack.pop_back();
                if (x == j || head[x] == h) continue;
                if (x == h) return Fail(LOOPS);
                if (head[x]) return Fail(ENTERED);
                head[x] = h;
                region.push_back(x);
                for (std::size_t s : successors(blocks[x].term)) stack.push_back(s);
            }
            auto inside = [&](std::size_t p) { return p == h || head[p] == h; };
            for (std::size_t x : region) {
                if (!std::all_of(preds[x].begin(), preds[x].end(), inside)) return Fail(ENTERED);
            }
            if (!std::all_of(preds[j].begin(), preds[j].end(), inside)) return Fail(JOINED);
            join[h] = j;
        }
        if (!changed && was == join) break;
    }

    std::unordered_set<std::uint32_t> ballot_set;
    for (std::size_t b : rpo) {
        std::vector<std::uint32_t> all = blocks[b].phis;
        all.insert(all.end(), blocks[b].body.begin(), blocks[b].body.end());
        for (std::uint32_t i : all) {
            const Inst& inst = insts[i];
            if ((inst.op.kind == OK::Store || inst.op.kind == OK::AtomicRmw || inst.op.kind == OK::CmpXchg) &&
                !group_memory(inst.op.a)) {
                return Fail(MEMORY);
            }
            auto code = dx_code(i);
            if (!code) continue;
            std::int64_t c = *code;
            if (inst.op.kind == OK::Call && effect(funcs[inst.op.n]) == Effect::Lanes &&
                !(c == WAVE_LANE_INDEX || c == WAVE_ANY || c == WAVE_ALL || (c >= WAVE_BALLOT && c <= WAVE_PREFIX_OP))) {
                return Fail(NOT_KNOWN);
            }
            bool wave = c == WAVE_ANY || c == WAVE_ALL || c == WAVE_BALLOT || c == WAVE_READ_AT || c == WAVE_READ_FIRST ||
                        c == WAVE_ACTIVE_OP || c == WAVE_ACTIVE_BIT || c == WAVE_PREFIX_OP;
            if (c == BARRIER) {
                if (head[b]) return Fail(IN_REGION);
            } else if (c == THREAD_ID || c == THREAD_ID_IN_GROUP || c == WAVE_IS_FIRST_LANE || c == WAVE_LANE_COUNT ||
                       c == WAVE_ALL_EQUAL || c == QUAD_READ_AT || c == QUAD_OP || c == WAVE_ALL_BIT_COUNT ||
                       c == WAVE_PREFIX_BIT_COUNT) {
                return Fail(NOT_KNOWN);
            } else if (wave && head[b]) {
                return Fail(IN_REGION);
            } else if (c == WAVE_BALLOT) {
                ballot_set.insert(i);
            } else if (c == WAVE_ACTIVE_OP || c == WAVE_PREFIX_OP) {
                std::optional<std::int64_t> op;
                if (inst.op.args.size() > 2) op = int_value(inst.op.args[2]);
                const TypeDef& d = types[inst.ty.id];
                bool plain = (d.kind == TypeDef::Kind::Int && d.n == 32) || d.kind == TypeDef::Kind::Float ||
                             d.kind == TypeDef::Kind::Double;
                bool dbl = d.kind == TypeDef::Kind::Double;
                bool ok = false;
                if (op == 0) {
                    ok = plain;
                } else if (c == WAVE_ACTIVE_OP && (op == 2 || op == 3)) {
                    ok = plain && !dbl;
                }
                if (!ok) return Fail(REDUCTION);
            } else if (c == WAVE_ACTIVE_BIT) {
                std::optional<std::int64_t> op;
                if (inst.op.args.size() > 2) op = int_value(inst.op.args[2]);
                if (!op || *op < 0 || *op > 2) return Fail(REDUCTION);
            }
        }
    }
    for (std::size_t b : rpo) {
        std::vector<std::uint32_t> all = blocks[b].phis;
        all.insert(all.end(), blocks[b].body.begin(), blocks[b].body.end());
        for (std::uint32_t i : all) {
            const Inst& inst = insts[i];
            bool extract01 = inst.op.kind == OK::Extract && (inst.op.n == 0 || inst.op.n == 1);
            bool bad = false;
            for_each_operand(inst.op, [&](V v) { bad = bad || (v.is_inst() && ballot_set.contains(v.i) && !extract01); });
            if (bad) return Fail(BALLOT_USE);
        }
    }

    Ty i32t = int_ty(32);
    std::vector<std::uint32_t> pro;
    V lane_a;
    {
        std::uint32_t f = Pairing::dx_func(*this, "waveGetLaneIndex", Attr::ReadOnly, i32t, {});
        V code = i32(static_cast<std::uint32_t>(WAVE_LANE_INDEX));
        lane_a = Pairing::make(*this, pro, i32t, call_op(f, {code}));
    }
    V k32 = i32(32);
    V lane_b = Pairing::make(*this, pro, i32t, bin_op(Bin::Add, lane_a, k32));
    V base;
    if (!counter) {
        base = i32(0);
    } else {
        auto [lds, slot, mode] = *counter;
        const TypeDef pd = types[type_of(lds).id];
        if (pd.kind != TypeDef::Kind::Ptr) return Fail(MEMORY);
        const TypeDef ad = types[pd.t.id];
        if (ad.kind != TypeDef::Kind::Array) return Fail(MEMORY);
        Ty arr = pd.t;
        Ty pty = ptr_in(ad.t, pd.n);
        V zero = i32(0);
        V s = i32(slot);
        Ty v = void_ty();
        Op g1;
        g1.kind = OK::Gep;
        g1.ty = arr;
        g1.a = lds;
        g1.args = {zero, s};
        V p1 = Pairing::make(*this, pro, pty, g1);
        Op st;
        st.kind = OK::Store;
        st.a = p1;
        st.b = zero;
        Pairing::make(*this, pro, v, std::move(st));
        std::uint32_t f = Pairing::dx_func(*this, "barrier", Attr::NoDuplicate, v, {i32t});
        V code = i32(static_cast<std::uint32_t>(BARRIER));
        V md = i32(mode);
        Pairing::make(*this, pro, v, call_op(f, {code, md}));
        Ty i1t = int_ty(1);
        Op cmp;
        cmp.kind = OK::Cmp;
        cmp.code = pred::EQ;
        cmp.a = lane_a;
        cmp.b = zero;
        V first = Pairing::make(*this, pro, i1t, std::move(cmp));
        V k64 = i32(64);
        Op sel;
        sel.kind = OK::Select;
        sel.a = first;
        sel.b = k64;
        sel.c = zero;
        V add = Pairing::make(*this, pro, i32t, std::move(sel));
        V p2 = Pairing::make(*this, pro, pty, g1);
        Op rmw;
        rmw.kind = OK::AtomicRmw;
        rmw.code = static_cast<std::uint8_t>(Rmw::Add);
        rmw.a = p2;
        rmw.b = add;
        V old = Pairing::make(*this, pro, i32t, std::move(rmw));
        std::uint32_t rf = Pairing::dx_func(*this, "waveReadLaneFirst.i32", Attr::NoUnwind, i32t, {i32t});
        V rcode = i32(static_cast<std::uint32_t>(WAVE_READ_FIRST));
        base = Pairing::make(*this, pro, i32t, call_op(rf, {rcode, old}));
    }
    V flat_a = Pairing::make(*this, pro, i32t, bin_op(Bin::Add, base, lane_a));
    V flat_b = Pairing::make(*this, pro, i32t, bin_op(Bin::Add, flat_a, k32));

    Pairing p;
    p.m = this;
    p.var = std::move(var);
    p.head = std::move(head);
    for (const auto& [h, j] : join) p.joins.insert(j);
    p.join = std::move(join);
    p.lane = {lane_a, lane_b};
    p.flat = {flat_a, flat_b};
    for (std::size_t b : rpo) {
        for (std::uint32_t i : blocks[b].body) {
            auto code = dx_code(i);
            if (code == WAVE_LANE_INDEX) {
                p.map[i] = p.lane;
            } else if (code == FLAT_THREAD_ID) {
                p.map[i] = p.flat;
            }
        }
    }
    for (std::size_t b : rpo) {
        if (p.head[b]) continue;
        std::vector<std::uint32_t> out;
        if (b == 0) out = std::move(pro);
        if (auto r = p.block(b, std::move(out)); !r) return r;
    }
    auto later = std::move(p.later);
    for (auto [i, which] : later) {
        Op op = insts[i].op;
        map_operands(op, [&](V v) { return p.at(v, which); });
        insts[i].op = std::move(op);
    }
    return Pairing::well_formed(*this);
}

}  // namespace larp::shader::emit::bitcode
