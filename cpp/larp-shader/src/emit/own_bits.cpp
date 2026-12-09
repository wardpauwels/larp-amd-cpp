// Wave ORs that only steer a loop over each lane's own bits (see own_bits.hpp).
#include "emit/own_bits.hpp"

#include <algorithm>
#include <expected>
#include <optional>
#include <unordered_map>
#include <vector>

#include "emit/regions.hpp"
#include "emit/wave.hpp"
#include "larp/shader/resource.hpp"

namespace larp::shader::emit {

namespace {

using gfx10::NULL_CODE;
using gfx10::Operand;
using ir::EXEC;
using ir::Reg;
using ir::Value;
using structure::Atom;
using structure::Bool;
using structure::LaneExit;
using Why = const char*;
using Site = std::pair<std::size_t, std::size_t>;

constexpr Why USED = "a wave OR used as data";
constexpr Why NO_LOOP = "a wave OR that steers no loop over its bits";
constexpr Why SHAPE = "a loop over a wave OR's bits of another shape";
constexpr Why TEST = "a loop over a wave OR's bits whose lanes do not test their own bit";
constexpr Why LEAVES = "a value of a round over a wave OR's bits that outlives the round";
constexpr Why EFFECT = "an effect in a loop over a wave OR's bits outside the lanes' own bits";
constexpr Why CROSS = "a cross-lane step in a loop over a wave OR's bits outside the lanes' own bits";
constexpr Why EXIT = "a loop over a wave OR's bits left another way";
constexpr Why STALE = "a lane's own-bit test used outside its round";
constexpr Why MASK = "a wave OR over a mask a running lane may be outside";

using Fail = std::unexpected<std::pair<std::size_t, Why>>;

struct User {
    bool phi = false;
    std::size_t b = 0;
    std::size_t i = 0;
};

struct Arg {
    enum class Kind : std::uint8_t { Val, K, Other } kind = Kind::Other;
    Value v{};
    std::uint32_t k = 0;
    static Arg val(Value v) { return {Kind::Val, v, 0}; }
    static Arg konst(std::uint32_t k) { return {Kind::K, {}, k}; }
    static Arg other() { return {}; }
    friend bool operator==(const Arg&, const Arg&) = default;
};

std::vector<Value> used(const ir::Program& p, const structure::Structured& st, std::size_t b, std::size_t i) {
    const ir::Inst& inst = p.blocks[b].insts[i];
    auto ops = ir::operand_reads(p, inst);
    bool guarded = st.guards[b][i].has_value();
    std::vector<Value> out;
    for (const auto& [r, v] : inst.reads) {
        bool keep = true;
        if (r.is_s()) {
            keep = !(r.n == EXEC || r.n == EXEC + 1);
        } else if (r.is_v()) {
            keep = std::find(ops.begin(), ops.end(), r) != ops.end() || guarded;
        }
        if (keep) out.push_back(v);
    }
    return out;
}

std::optional<Value> value(const ir::Inst& inst, const Operand& op) {
    if (op.kind == Operand::Kind::Scalar && op.code != NULL_CODE) return inst.read(Reg::s(op.code));
    if (op.kind == Operand::Kind::Vector) return inst.read(Reg::v(op.code));
    return std::nullopt;
}

std::vector<Arg> args(const ir::Inst& inst) {
    const std::vector<Operand>* src = nullptr;
    if (const auto* sop = std::get_if<gfx10::fields::Sop>(&inst.fields)) {
        src = &sop->src;
    } else if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
               v && !v->dpp && !v->sdwa && v->abs == 0 && v->neg == 0 && !v->clamp && v->omod == 0) {
        src = &v->src;
    }
    std::vector<Arg> out;
    if (!src) return out;
    for (const Operand& o : *src) {
        if (auto x = value(inst, o)) {
            out.push_back(Arg::val(*x));
        } else if (o.kind == Operand::Kind::Const) {
            auto k = resource::inline_constant(o.code);
            out.push_back(k ? Arg::konst(*k) : Arg::other());
        } else if (o.kind == Operand::Kind::Literal) {
            out.push_back(Arg::konst(o.value));
        } else {
            out.push_back(Arg::other());
        }
    }
    return out;
}

std::optional<Arg> other(const ir::Inst& inst, Value a) {
    auto xs = args(inst);
    if (xs.size() != 2) return std::nullopt;
    if (xs[0].kind == Arg::Kind::Val && xs[0].v == a) return xs[1];
    if (xs[1].kind == Arg::Kind::Val && xs[1].v == a) return xs[0];
    return std::nullopt;
}

std::optional<Value> result(const ir::Inst& inst) {
    std::optional<Value> one;
    for (const auto& [r, v] : inst.writes) {
        if (r == Reg::scc()) continue;
        if (one) return std::nullopt;
        one = v;
    }
    return one;
}

bool effect(const ir::Inst& inst) {
    std::string_view name = inst.name();
    bool ds = std::holds_alternative<gfx10::fields::Ds>(inst.fields);
    return std::holds_alternative<gfx10::fields::Exp>(inst.fields) ||
           (std::holds_alternative<gfx10::fields::Flat>(inst.fields) && !name.starts_with("global_load_")) ||
           name.find("store") != std::string_view::npos || name.find("atomic") != std::string_view::npos ||
           (ds && !(name.starts_with("ds_read") || name.starts_with("ds_swizzle") ||
                    name.find("permute") != std::string_view::npos)) ||
           name == "s_barrier" || name == "s_sendmsg" || name == "s_sendmsghalt";
}

bool is_scmp32(std::string_view name) {
    return name == "s_cmp_eq_u32" || name == "s_cmp_lg_u32" || name == "s_cmp_eq_i32" || name == "s_cmp_lg_i32";
}

struct Ctx {
    const ir::Program& p;
    const structure::Structured& st;
    std::unordered_map<Value, std::vector<User>> users;
    std::unordered_map<Value, Site> def;
    std::unordered_set<Value> live;
    std::vector<std::size_t> idom;
    std::vector<std::unordered_map<std::size_t, wave::Section>> sections;

    Ctx(const ir::Program& p_, const structure::Structured& st_) : p(p_), st(st_) {
        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
            const auto& block = p.blocks[b];
            for (std::size_t k = 0; k < block.phis.size(); ++k) {
                for (Value a : block.phis[k].args) users[a].push_back(User{true, b, k});
            }
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                for (Value v : used(p, st, b, i)) {
                    users[v].push_back(User{false, b, i});
                    live.insert(v);
                }
                for (const auto& w : block.insts[i].writes) def.insert_or_assign(w.second, Site{b, i});
            }
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& block : p.blocks) {
                for (const auto& phi : block.phis) {
                    if (live.contains(phi.value)) {
                        for (Value a : phi.args) changed |= live.insert(a).second;
                    }
                }
            }
        }
        auto order = ir::reverse_postorder(p.blocks);
        std::vector<std::size_t> index(p.blocks.size(), SIZE_MAX);
        for (std::size_t n = 0; n < order.size(); ++n) index[order[n]] = n;
        idom = ir::idoms(p.blocks, order, index);
        for (std::size_t b = 0; b < p.blocks.size(); ++b) sections.push_back(wave::sections(p, b));
    }

    const ir::Inst& inst(Site u) const { return p.blocks[u.first].insts[u.second]; }
    std::size_t at(Site u) const { return inst(u).machine.offset; }

    bool dominates(std::size_t a, std::size_t b) const {
        for (;;) {
            if (a == b) return true;
            std::size_t d = b < idom.size() ? idom[b] : SIZE_MAX;
            if (d == b || d == SIZE_MAX) return false;
            b = d;
        }
    }

    const std::vector<User>* users_of(Value v) const {
        auto it = users.find(v);
        return it == users.end() ? nullptr : &it->second;
    }

    std::vector<Site> readers(Value v) const {
        std::vector<Site> out;
        if (auto us = users_of(v)) {
            for (const User& u : *us) {
                if (!u.phi) out.emplace_back(u.b, u.i);
            }
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    std::vector<Site> joins(Value v) const {
        std::vector<Site> out;
        if (auto us = users_of(v)) {
            for (const User& u : *us) {
                if (u.phi && live.contains(p.blocks[u.b].phis[u.i].value)) out.emplace_back(u.b, u.i);
            }
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    std::vector<bool> natural_loop(std::size_t h) const {
        std::vector<bool> inside(p.blocks.size(), false);
        std::vector<std::size_t> work;
        for (std::size_t q : p.blocks[h].preds) {
            if (dominates(h, q)) work.push_back(q);
        }
        if (work.empty()) return inside;
        inside[h] = true;
        while (!work.empty()) {
            std::size_t b = work.back();
            work.pop_back();
            if (inside[b]) continue;
            inside[b] = true;
            work.insert(work.end(), p.blocks[b].preds.begin(), p.blocks[b].preds.end());
        }
        return inside;
    }

    bool implied(Bool b, const Atom& a, std::unordered_map<Bool, bool, structure::BoolHash>& memo) const {
        if (b == Bool::FALSE) return true;
        if (auto it = memo.find(b); it != memo.end()) return it->second;
        bool r = false;
        auto node = st.bools.node(b);
        if (!node) {
            r = false;
        } else if (node->atom == a) {
            r = node->lo == Bool::FALSE;
        } else {
            r = implied(node->lo, a, memo) && implied(node->hi, a, memo);
        }
        memo.insert_or_assign(b, r);
        return r;
    }

    struct Branch {
        Site u;
        std::size_t set, clear;
    };
    std::optional<Branch> branch(Value scc) const {
        auto rs = readers(scc);
        if (rs.size() != 1) return std::nullopt;
        Site u = rs[0];
        const auto& blk = p.blocks[u.first];
        if (blk.exit.kind != ir::Exit::Kind::Branch) return std::nullopt;
        if (u.second + 1 != blk.insts.size()) return std::nullopt;
        std::string_view name = inst(u).name();
        if (name == "s_cbranch_scc1") return Branch{u, blk.exit.taken, blk.exit.not_taken};
        if (name == "s_cbranch_scc0") return Branch{u, blk.exit.not_taken, blk.exit.taken};
        return std::nullopt;
    }

    std::expected<std::vector<Value>, std::pair<std::size_t, Why>> site(std::size_t sb, Value t, Value x, Value mask) const;
};

std::expected<std::vector<Value>, std::pair<std::size_t, Why>> Ctx::site(std::size_t sb, Value t, Value x, Value mask) const {
    std::size_t n = p.blocks.size();
    std::size_t here = p.blocks[sb].offset;
    auto is_mask = [&](Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    auto mbi = st.masks.find(mask);
    if (mbi == st.masks.end()) return Fail({here, MASK});
    {
        std::pair<Bool, bool> q[2] = {{st.reach[sb], true}, {mbi->second, false}};
        if (st.bools.meet(q)) return Fail({here, MASK});
    }
    std::unordered_set<Value> rem{t};
    std::unordered_set<Site, PairHash> pattern;
    std::vector<Value> alike;
    auto copy = [&](Site u) -> std::optional<Value> {
        const ir::Inst& i = inst(u);
        if ((i.name() == "v_mov_b32" || i.name() == "s_mov_b32") && args(i).size() == 1 &&
            !st.guards[u.first][u.second].has_value()) {
            return result(i);
        }
        return std::nullopt;
    };
    std::vector<Value> init{t};
    std::optional<std::pair<Value, bool>> zero;
    for (Site u : readers(t)) {
        const ir::Inst& i = inst(u);
        std::string_view name = i.name();
        std::optional<Value> scc;
        if (is_scmp32(name) && other(i, t) == Arg::konst(0) && !zero && (scc = i.write(Reg::scc()))) {
            zero = std::pair{*scc, name.find("_eq_") != std::string_view::npos};
            rem.insert(*scc);
        } else if (auto w = copy(u)) {
            init.push_back(*w);
            rem.insert(*w);
            if (i.writes[0].first.is_v()) alike.push_back(*w);
        } else {
            return Fail({at(u), USED});
        }
        pattern.insert(u);
    }
    std::optional<Site> join;
    for (Value v : init) {
        if (v != t) {
            auto rs = readers(v);
            if (!rs.empty()) return Fail({at(rs.front()), USED});
        }
        for (Site j : joins(v)) {
            if (join && *join != j) return Fail({p.blocks[j.first].offset, USED});
            join = j;
        }
    }
    if (!join) return Fail({here, NO_LOOP});
    auto [h, k] = *join;
    const ir::Phi& phi = p.blocks[h].phis[k];
    Value r = phi.value;
    rem.insert(r);
    std::size_t head = p.blocks[h].offset;
    auto lp = natural_loop(h);
    if (!lp[h] || lp[sb]) return Fail({head, NO_LOOP});
    Value cur = r;
    if (phi.reg.is_v()) {
        alike.push_back(r);
        auto rs = readers(r);
        if (rs.size() != 1) return Fail({head, USED});
        Site u = rs[0];
        const ir::Inst& i = inst(u);
        if (i.name() != "v_readfirstlane_b32" || args(i).size() != 1 || !lp[u.first]) return Fail({at(u), USED});
        pattern.insert(u);
        auto c = result(i);
        if (!c) return Fail({at(u), SHAPE});
        if (!joins(r).empty()) return Fail({head, USED});
        cur = *c;
    }
    rem.insert(cur);
    std::optional<Value> idx;
    std::optional<std::pair<Value, Value>> next;
    std::vector<std::pair<Value, bool>> more;
    std::vector<Value> bits;
    for (Site u : readers(cur)) {
        const ir::Inst& i = inst(u);
        std::string_view name = i.name();
        if (!lp[u.first]) return Fail({at(u), USED});
        auto a = args(i);
        bool done = false;
        if (name == "s_ff1_i32_b32" && a.size() == 1 && a[0].kind == Arg::Kind::Val && !idx) {
            idx = result(i);
            done = true;
        } else if ((name == "s_xor_b32" ||
                    (name == "s_andn2_b32" && a.size() == 2 && a[0].kind == Arg::Kind::Val && a[1].kind == Arg::Kind::Val)) &&
                   !next) {
            Value bit;
            if (name == "s_andn2_b32" && a[0].v == cur && a[1].v != cur) {
                bit = a[1].v;
            } else if (name == "s_xor_b32") {
                auto o = other(i, cur);
                if (!(o && o->kind == Arg::Kind::Val && o->v != cur)) return Fail({at(u), USED});
                bit = o->v;
            } else {
                return Fail({at(u), USED});
            }
            auto w = result(i);
            if (!w) return Fail({at(u), SHAPE});
            next = std::pair{*w, bit};
            bits.push_back(bit);
            if (auto scc = i.write(Reg::scc())) {
                more.emplace_back(*scc, true);
                rem.insert(*scc);
            }
            done = true;
        } else if (is_scmp32(name)) {
            auto o = other(i, cur);
            auto scc = i.write(Reg::scc());
            if (!(o && o->kind == Arg::Kind::Val && scc)) return Fail({at(u), USED});
            bits.push_back(o->v);
            more.emplace_back(*scc, name.find("_lg_") != std::string_view::npos);
            rem.insert(*scc);
            done = true;
        }
        if (!done) return Fail({at(u), USED});
        pattern.insert(u);
    }
    if (cur != r && !joins(cur).empty()) return Fail({head, USED});
    if (!idx || !next) return Fail({head, SHAPE});
    auto [nx, bit] = *next;
    if (std::any_of(bits.begin(), bits.end(), [&](Value b) { return b != bit; })) return Fail({head, SHAPE});
    auto made = [&](Value v) -> std::optional<std::pair<Site, const ir::Inst*>> {
        auto it = def.find(v);
        if (it == def.end()) return std::nullopt;
        return std::pair{it->second, &inst(it->second)};
    };
    std::optional<Value> shifted;
    if (auto m = made(bit); m && m->second->name() == "s_lshl_b32" && lp[m->first.first]) {
        auto a = args(*m->second);
        if (a.size() == 2 && a[0] == Arg::konst(1) && a[1].kind == Arg::Kind::Val) shifted = a[1].v;
    }
    bool by_idx = false;
    if (shifted) {
        if (*shifted == *idx) {
            by_idx = true;
        } else if (auto m = made(*shifted); m && m->second->name() == "s_and_b32" && other(*m->second, *idx) == Arg::konst(31)) {
            by_idx = true;
        }
    }
    if (!by_idx) return Fail({head, SHAPE});
    rem.insert(nx);
    std::vector<Value> nexts{nx};
    for (Site u : readers(nx)) {
        const ir::Inst& i = inst(u);
        std::string_view name = i.name();
        std::optional<Value> scc;
        if (is_scmp32(name) && other(i, nx) == Arg::konst(0) && (scc = i.write(Reg::scc()))) {
            more.emplace_back(*scc, name.find("_lg_") != std::string_view::npos);
            rem.insert(*scc);
        } else if (auto w = copy(u)) {
            nexts.push_back(*w);
            rem.insert(*w);
            if (i.writes[0].first.is_v()) alike.push_back(*w);
        } else {
            return Fail({at(u), USED});
        }
        pattern.insert(u);
    }
    for (Value v : nexts) {
        if (v != nx) {
            auto rs = readers(v);
            if (!rs.empty()) return Fail({at(rs.front()), USED});
        }
        auto js = joins(v);
        if (std::any_of(js.begin(), js.end(), [&](Site j) { return j != Site{h, k}; })) return Fail({head, USED});
    }
    {
        const auto& preds = p.blocks[h].preds;
        for (std::size_t z = 0; z < std::min(preds.size(), phi.args.size()); ++z) {
            Value a = phi.args[z];
            const auto& pool = lp[preds[z]] ? nexts : init;
            if (std::find(pool.begin(), pool.end(), a) == pool.end()) return Fail({head, SHAPE});
        }
    }
    std::unordered_set<std::size_t> leaves;
    for (auto [scc, set_while_more] : more) {
        if (!joins(scc).empty()) return Fail({head, USED});
        if (readers(scc).empty()) continue;
        auto br = branch(scc);
        if (!br) return Fail({head, USED});
        std::size_t on = set_while_more ? br->set : br->clear;
        std::size_t out = set_while_more ? br->clear : br->set;
        if (!lp[br->u.first] || !lp[on] || lp[out]) return Fail({at(br->u), SHAPE});
        leaves.insert(br->u.first);
        pattern.insert(br->u);
    }
    if (leaves.empty()) return Fail({head, SHAPE});
    std::vector<bool> pre(n, false);
    if (zero) {
        auto [scc, set_when_empty] = *zero;
        if (!joins(scc).empty()) return Fail({here, USED});
        if (!readers(scc).empty()) {
            auto br = branch(scc);
            if (!br) return Fail({here, USED});
            std::size_t none = set_when_empty ? br->set : br->clear;
            std::size_t some = set_when_empty ? br->clear : br->set;
            if (none == some || lp[br->u.first]) return Fail({at(br->u), SHAPE});
            if (some != h) {
                const auto& sp = p.blocks[some].preds;
                if (!(sp.size() == 1 && sp[0] == br->u.first) || !dominates(some, h)) return Fail({at(br->u), SHAPE});
                for (std::size_t b = 0; b < n; ++b) pre[b] = dominates(some, b) && !dominates(h, b);
                for (std::size_t b = 0; b < n; ++b) {
                    if (!pre[b]) continue;
                    const ir::Exit& e = p.blocks[b].exit;
                    bool inside = false;
                    if (e.kind != ir::Exit::Kind::End && e.kind != ir::Exit::Kind::Indirect) {
                        auto ss = e.successors();
                        inside = std::all_of(ss.begin(), ss.end(), [&](std::size_t s) { return pre[s] || s == h; });
                    }
                    if (!inside) return Fail({p.blocks[b].offset, SHAPE});
                }
            }
            pattern.insert(br->u);
        }
    }
    struct Test {
        Atom a;
        std::size_t b, i;
    };
    std::vector<Test> tests;
    for (Site u : readers(bit)) {
        const ir::Inst& i = inst(u);
        if (i.name() != "v_and_b32" || other(i, bit) != Arg::val(x) || st.guards[u.first][u.second].has_value()) continue;
        auto y = result(i);
        if (!y) continue;
        for (Site c : readers(*y)) {
            const ir::Inst& ci = inst(c);
            std::string_view cn = ci.name();
            bool ne = cn == "v_cmp_ne_u32" || cn == "v_cmpx_ne_u32" || cn == "v_cmp_lg_u32" || cn == "v_cmpx_lg_u32" ||
                      cn == "v_cmp_ne_i32" || cn == "v_cmpx_ne_i32" || cn == "v_cmp_lg_i32" || cn == "v_cmpx_lg_i32";
            if (ne && other(ci, *y) == Arg::konst(0) && lp[c.first]) {
                for (const auto& w : ci.writes) tests.push_back(Test{Atom::lane(w.second), c.first, c.second});
            }
        }
    }
    if (tests.empty()) return Fail({head, TEST});
    std::vector<std::unordered_map<Bool, bool, structure::BoolHash>> memo(tests.size());
    std::vector<bool> body_block(n, false);
    for (std::size_t b = 0; b < n; ++b) {
        if (!lp[b]) continue;
        for (std::size_t j = 0; j < tests.size(); ++j) {
            if (b != tests[j].b && dominates(tests[j].b, b) && implied(st.reach[b], tests[j].a, memo[j])) {
                body_block[b] = true;
                break;
            }
        }
    }
    auto body_inst = [&](std::size_t b, std::size_t i) {
        if (body_block[b]) return true;
        if (!lp[b]) return false;
        const auto& g = st.guards[b][i];
        if (!g) return false;
        for (std::size_t j = 0; j < tests.size(); ++j) {
            const Test& tt = tests[j];
            if (((b == tt.b && i > tt.i) || (b != tt.b && dominates(tt.b, b))) && implied(*g, tt.a, memo[j])) return true;
        }
        return false;
    };
    for (std::size_t b = 0; b < n; ++b) {
        if (!(lp[b] || pre[b])) continue;
        const auto& blk = p.blocks[b];
        for (std::size_t i = 0; i < blk.insts.size(); ++i) {
            const ir::Inst& in = blk.insts[i];
            if (lp[b] && body_inst(b, i)) continue;
            Site u{b, i};
            for (const auto& [reg, w] : in.writes) {
                if (rem.contains(w) || is_mask(w) || (reg.is_s() && (reg.n == EXEC || reg.n == EXEC + 1))) continue;
                if (auto us = users_of(w)) {
                    for (const User& user : *us) {
                        bool stays = user.phi ? (body_block[user.b] || !live.contains(p.blocks[user.b].phis[user.i].value))
                                              : (lp[user.b] || pre[user.b]);
                        if (!stays) return Fail({at(u), LEAVES});
                    }
                }
            }
            if (pattern.contains(u)) continue;
            if (effect(in)) return Fail({at(u), EFFECT});
            std::string_view name = in.name();
            const auto* vv = std::get_if<gfx10::Valu>(&in.fields);
            bool in_section = std::any_of(sections[b].begin(), sections[b].end(),
                                          [&](const auto& kv) { return i >= kv.first && i <= kv.second.end; });
            bool cross = name.starts_with("ds_swizzle") || name.find("permute") != std::string_view::npos ||
                         name.starts_with("v_mbcnt") || name.find("lane") != std::string_view::npos ||
                         (vv && vv->dpp.has_value()) || reads_mask_as_data(st, in) || in_section;
            if (cross) return Fail({at(u), CROSS});
            auto us2 = used(p, st, b, i);
            if (std::any_of(us2.begin(), us2.end(), [&](Value v) { return rem.contains(v); })) return Fail({at(u), USED});
        }
        if (lp[b] && !body_block[b]) {
            const ir::Exit& e = blk.exit;
            bool ok = false;
            if (e.kind != ir::Exit::Kind::End && e.kind != ir::Exit::Kind::Indirect) {
                auto ss = e.successors();
                ok = leaves.contains(b) || std::all_of(ss.begin(), ss.end(), [&](std::size_t s) { return lp[s]; });
            }
            if (!ok) return Fail({blk.offset, EXIT});
        }
    }
    std::unordered_set<Atom, structure::AtomHash> dep;
    for (const Test& tt : tests) dep.insert(tt.a);
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto& [id, edges] : st.phi_masks) {
            if (dep.contains(Atom::phi(id))) continue;
            bool any = std::any_of(edges.begin(), edges.end(), [&](Bool e) {
                auto s = st.bools.support(e);
                return std::any_of(s.begin(), s.end(), [&](const Atom& a) { return dep.contains(a); });
            });
            if (any) {
                dep.insert(Atom::phi(id));
                changed = true;
            }
        }
    }
    std::unordered_map<Bool, bool, structure::BoolHash> seen;
    auto tainted = [&](Bool b) {
        if (auto it = seen.find(b); it != seen.end()) return it->second;
        auto s = st.bools.support(b);
        bool r = std::any_of(s.begin(), s.end(), [&](const Atom& a) { return dep.contains(a); });
        seen.emplace(b, r);
        return r;
    };
    for (std::size_t b = 0; b < n; ++b) {
        if (lp[b] && std::any_of(tests.begin(), tests.end(), [&](const Test& tt) { return dominates(tt.b, b); })) continue;
        bool stale = false;
        for (const auto& g : st.guards[b]) {
            if (g && tainted(*g)) {
                stale = true;
                break;
            }
        }
        if (!stale && st.exits[b].kind == LaneExit::Kind::Branch && tainted(st.exits[b].when)) stale = true;
        if (stale) return Fail({p.blocks[b].offset, STALE});
    }
    for (const auto& [v, m] : st.masks) {
        if (!tainted(m)) continue;
        if (auto us = users_of(v)) {
            for (const User& user : *us) {
                bool outside = user.phi ? (!lp[user.b] && live.contains(p.blocks[user.b].phis[user.i].value)) : !lp[user.b];
                if (outside) return Fail({head, STALE});
            }
        }
    }
    return alike;
}

}  // namespace

OwnBits find_own_bits(const ir::Program& p, const structure::Structured& st) {
    OwnBits out;
    std::optional<Ctx> ctx;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        auto secs = wave::sections(p, b);
        std::vector<std::size_t> starts;
        for (const auto& kv : secs) starts.push_back(kv.first);
        std::sort(starts.begin(), starts.end());
        for (std::size_t s : starts) {
            const wave::Section& sec = secs.at(s);
            std::vector<std::pair<Value, wave::Shape>> left(sec.shapes.begin(), sec.shapes.end());
            std::sort(left.begin(), left.end(), [](const auto& a, const auto& c) { return a.first.id < c.first.id; });
            for (const auto& [t, shape] : left) {
                if (shape.kind != wave::Shape::Kind::Active || shape.op != wave::Op::Or || shape.k != 0) continue;
                if (!ctx) ctx.emplace(p, st);
                auto us = ctx->users_of(t);
                bool only_inside = !us || std::all_of(us->begin(), us->end(), [&](const User& u) {
                    return !u.phi && u.b == b && u.i > s && u.i < sec.end;
                });
                if (only_inside) continue;
                if (auto alike = ctx->site(b, t, shape.a, shape.b)) {
                    out.totals.insert(t);
                    out.alike.insert(alike->begin(), alike->end());
                }
            }
        }
    }
    return out;
}

}  // namespace larp::shader::emit
