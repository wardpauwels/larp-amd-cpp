// First-lane reads of values made of scalars (see made.hpp and the Rust `emit::made`).
#include "emit/made.hpp"

#include <algorithm>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <tuple>
#include <unordered_map>

#include "emit/regions.hpp"

namespace larp::shader::emit {

namespace {

using gfx10::Operand;
using ir::EXEC;
using ir::Reg;
using ir::Value;
using structure::Atom;
using structure::Bool;
using structure::LaneExit;
using structure::Meets;

using Fact = std::pair<Bool, bool>;
using Def = std::unordered_map<Value, std::pair<std::size_t, std::optional<std::size_t>>>;
using Dominates = std::function<bool(std::size_t, std::size_t)>;

// Under what a lane holds what the scalars make.
struct Tag {
    bool every = true;
    Bool when;
    static Tag all() { return {true, {}}; }
    static Tag on(Bool b) { return {false, b}; }
    friend bool operator==(const Tag& a, const Tag& b) { return a.every == b.every && (a.every || a.when == b.when); }
};

struct Kind {
    enum class K { Plain, Compare, Select } k;
    Value a;
    Value b;
};

std::optional<Kind> kind(const ir::Inst& inst) {
    const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
    if (!v) return std::nullopt;
    std::string_view name = inst.name();
    if (v->dpp || v->sdwa) return std::nullopt;
    for (const Operand& o : v->src) {
        if ((o.kind == Operand::Kind::Scalar && (o.code == EXEC || o.code == EXEC + 1)) || o == Operand::constant(252)) {
            return std::nullopt;
        }
    }
    if (name.starts_with("v_cmp_")) {
        if (!v->dst || v->dst->kind != Operand::Kind::Scalar) return std::nullopt;
        auto m = inst.write(Reg::s(v->dst->code));
        if (!m) return std::nullopt;
        return Kind{Kind::K::Compare, *m, {}};
    }
    if (name.starts_with("v_cmp") || name.starts_with("v_mbcnt") || name.find("lane") != std::string_view::npos ||
        name.find("_co_") != std::string_view::npos || name.find("_ci_") != std::string_view::npos ||
        !(v->dst && v->dst->kind == Operand::Kind::Vector)) {
        return std::nullopt;
    }
    if (inst.writes.size() != 1 || !inst.writes[0].first.is_v()) return std::nullopt;
    Value w = inst.writes[0].second;
    if (partial(name)) return std::nullopt;
    if (name == "v_cndmask_b32") {
        if (v->src.size() < 3 || v->src[2].kind != Operand::Kind::Scalar) return std::nullopt;
        auto m = inst.read(Reg::s(v->src[2].code));
        if (!m) return std::nullopt;
        return Kind{Kind::K::Select, w, *m};
    }
    return Kind{Kind::K::Plain, w, {}};
}

std::optional<std::uint8_t> select_mask(const ir::Inst& inst) {
    const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
    if (!v || inst.name() != "v_cndmask_b32") return std::nullopt;
    if (v->src.size() > 2 && v->src[2].kind == Operand::Kind::Scalar) return v->src[2].code;
    return std::nullopt;
}

constexpr std::size_t DEPTH = 6;
constexpr std::size_t STEPS = 256;

struct Copied {
    std::size_t head;
    std::vector<std::pair<Bool, std::size_t>> outside;
    bool handed_round;
};

bool is_bare_phi(const structure::Structured& st, Bool e, Value& z) {
    auto node = st.bools.node(e);
    if (!node || node->atom.kind != Atom::Kind::Phi || node->lo != Bool::FALSE || node->hi != Bool::TRUE) return false;
    z = node->atom.a;
    return true;
}

std::optional<Copied> copied_from(const ir::Program& p, const structure::Structured& st, const Def& def,
                                  const Dominates& dominates, Value x) {
    auto join = [&](Bool e) -> std::optional<std::pair<Value, std::size_t>> {
        Value z;
        if (!is_bare_phi(st, e, z)) return std::nullopt;
        auto m = st.masks.find(z);
        if (m == st.masks.end() || m->second != e) return std::nullopt;
        auto d = def.find(z);
        if (d == def.end() || d->second.second) return std::nullopt;
        return std::pair{z, d->second.first};
    };
    auto xm = st.masks.find(x);
    if (xm == st.masks.end()) return std::nullopt;
    auto j = join(xm->second);
    if (!j) return std::nullopt;
    std::size_t head = j->second;
    std::vector<Value> inside{x}, work{x};
    std::vector<std::pair<Bool, std::size_t>> outside;
    bool handed_round = false;
    while (!work.empty()) {
        Value y = work.back();
        work.pop_back();
        auto edges = st.phi_masks.find(y);
        if (edges == st.phi_masks.end()) return std::nullopt;
        auto d = def.find(y);
        if (d == def.end()) return std::nullopt;
        const auto& preds = p.blocks[d->second.first].preds;
        if (edges->second.size() != preds.size()) return std::nullopt;
        for (std::size_t k = 0; k < preds.size(); ++k) {
            Bool e = edges->second[k];
            std::size_t q = preds[k];
            auto zj = join(e);
            if (zj && st.phi_masks.contains(zj->first) && dominates(head, zj->second) && dominates(zj->second, q)) {
                handed_round = true;
                if (std::find(inside.begin(), inside.end(), zj->first) == inside.end()) {
                    inside.push_back(zj->first);
                    work.push_back(zj->first);
                }
            } else {
                outside.emplace_back(e, q);
            }
        }
    }
    if (outside.empty()) return std::nullopt;
    return Copied{head, std::move(outside), handed_round};
}

struct Ctx {
    const ir::Program& p;
    const structure::Structured& st;
    const Def& def;
    const Dominates& dominates;
    Meets& seen;
};

bool implied(Ctx& c, std::size_t& steps, const std::vector<Fact>& facts, std::size_t at,
             const std::vector<std::size_t>& through, Bool t, std::size_t depth) {
    if (steps == 0) return false;
    --steps;
    std::vector<Fact> all = facts;
    all.emplace_back(t, false);
    if (!c.st.bools.meet_seen(all, c.seen)) return true;
    if (depth == 0) return false;
    auto stale = [&](Bool e, const std::vector<std::size_t>& blocks) {
        for (const Atom& a : c.st.bools.support(e)) {
            for (Value v : a.values()) {
                auto d = c.def.find(v);
                if (d == c.def.end()) continue;
                for (std::size_t jb : blocks) {
                    if (c.dominates(jb, d->second.first)) return true;
                }
            }
        }
        return false;
    };
    {
        Value x;
        if (is_bare_phi(c.st, t, x)) {
            auto m = c.st.masks.find(x);
            if (m != c.st.masks.end() && m->second == t) {
                if (auto cf = copied_from(c.p, c.st, c.def, c.dominates, x); cf && c.dominates(cf->head, at)) {
                    std::vector<std::size_t> th = through;
                    th.push_back(cf->head);
                    bool ok = std::all_of(cf->outside.begin(), cf->outside.end(), [&](const auto& eq) {
                        return !stale(eq.first, th) && implied(c, steps, facts, at, th, eq.first, depth - 1);
                    });
                    if (ok) return true;
                }
            }
        }
    }
    std::vector<Value> joins;
    for (const Fact& f : facts) {
        for (const Atom& a : c.st.bools.support(f.first)) {
            if (a.kind == Atom::Kind::Phi) joins.push_back(a.a);
        }
    }
    for (Value x : joins) {
        auto bm = c.st.masks.find(x);
        if (bm == c.st.masks.end()) continue;
        Bool bit = bm->second;
        auto cf = copied_from(c.p, c.st, c.def, c.dominates, x);
        if (!cf) continue;
        if (!c.dominates(cf->head, at)) continue;
        std::vector<std::size_t> th = through;
        th.push_back(cf->head);
        bool any_stale = std::any_of(cf->outside.begin(), cf->outside.end(), [&](const auto& eq) { return stale(eq.first, th); });
        if (any_stale || (cf->handed_round && stale(t, th))) continue;
        auto with = [&](std::initializer_list<Fact> more, std::size_t at2) {
            std::vector<Fact> f = facts;
            f.insert(f.end(), more.begin(), more.end());
            return implied(c, steps, f, at2, th, t, depth - 1);
        };
        if (with({{bit, false}}, at) && std::all_of(cf->outside.begin(), cf->outside.end(), [&](const auto& eq) {
                return with({{bit, true}, {eq.first, true}}, eq.second);
            })) {
            return true;
        }
    }
    return false;
}

std::expected<std::pair<std::unordered_set<Value>, structure::SiteSet>, std::size_t> alike(
    const ir::Program& p, const Def& def, const std::vector<Region>& regions, Value w, std::size_t at) {
    auto apart = [&](std::size_t d, std::size_t u) {
        return std::any_of(regions.begin(), regions.end(), [&](const Region& r) { return r.second[d] && !r.second[u]; });
    };
    auto chosen = [&](std::size_t b) {
        return std::any_of(regions.begin(), regions.end(), [&](const Region& r) {
            if (r.second[b]) return false;
            const auto& preds = p.blocks[b].preds;
            return std::any_of(preds.begin(), preds.end(), [&](std::size_t q) { return q == r.first || r.second[q]; });
        });
    };
    auto vectors = [&](std::size_t b, std::size_t i) {
        const ir::Inst& inst = p.blocks[b].insts[i];
        std::vector<Value> out;
        for (Reg r : operands(p, inst)) {
            if (!r.is_v()) continue;
            if (auto v = inst.read(r)) out.push_back(*v);
        }
        return out;
    };
    std::unordered_set<Value> needed;
    structure::SiteSet compares;
    std::unordered_set<std::pair<Value, std::size_t>, PairHash> seen;
    std::vector<std::pair<Value, std::size_t>> work{{w, at}};
    while (!work.empty()) {
        auto [v, u] = work.back();
        work.pop_back();
        if (!seen.insert({v, u}).second) continue;
        needed.insert(v);
        auto d = def.find(v);
        if (d == def.end()) continue;
        auto [b, i] = d->second;
        if (apart(b, u)) return std::unexpected(p.blocks[u].offset);
        if (!i) {
            if (chosen(b)) return std::unexpected(p.blocks[b].offset);
            for (const auto& phi : p.blocks[b].phis) {
                if (phi.value == v) {
                    for (Value a : phi.args) work.emplace_back(a, b);
                    break;
                }
            }
        } else {
            for (Value a : vectors(b, *i)) work.emplace_back(a, b);
            auto k = kind(p.blocks[b].insts[*i]);
            if (k && k->k == Kind::K::Select) {
                auto cd = def.find(k->b);
                if (cd != def.end() && cd->second.second) {
                    std::size_t cb = cd->second.first, ci = *cd->second.second;
                    if (apart(cb, b)) return std::unexpected(p.blocks[b].offset);
                    compares.insert({cb, ci});
                    for (Value a : vectors(cb, ci)) work.emplace_back(a, cb);
                }
            }
        }
    }
    return std::pair{std::move(needed), std::move(compares)};
}

}  // namespace

bool partial(std::string_view name) {
    if (name.starts_with("v_pk_") || name.starts_with("v_cvt_pk")) return false;
    if (name.find("mixlo") != std::string_view::npos || name.find("mixhi") != std::string_view::npos) return true;
    std::size_t at = 0;
    while (at <= name.size()) {
        std::size_t end = name.find('_', at);
        if (end == std::string_view::npos) end = name.size();
        std::string_view t = name.substr(at, end - at);
        bool digits = t.size() > 1 && std::all_of(t.begin() + 1, t.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
        if (digits && (t[0] == 'f' || t[0] == 'i' || t[0] == 'u' || t[0] == 'b')) {
            return t.ends_with("16") || t.ends_with('8');
        }
        at = end + 1;
    }
    return false;
}

std::vector<Reg> operands(const ir::Program& p, const ir::Inst& inst) {
    std::vector<Reg> regs = ir::operand_reads(p, inst);
    std::string_view name = inst.name();
    bool accumulates = name.find("mac_") != std::string_view::npos ||
                       (name.starts_with("v_dot") && name.find("c_") != std::string_view::npos);
    if (accumulates) {
        if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields); v && v->dst && v->dst->kind == Operand::Kind::Vector) {
            regs.push_back(Reg::v(v->dst->code));
        }
    }
    return regs;
}

Made find_made(const ir::Program& p, const structure::Structured& st, const std::vector<bool>& all) {
    auto order = ir::reverse_postorder(p.blocks);
    std::vector<std::size_t> index(p.blocks.size(), SIZE_MAX);
    for (std::size_t n = 0; n < order.size(); ++n) index[order[n]] = n;
    auto idom = ir::idoms(p.blocks, order, index);
    Dominates dominates = [&](std::size_t a, std::size_t b) {
        for (;;) {
            if (a == b) return true;
            std::size_t d = b < idom.size() ? idom[b] : SIZE_MAX;
            if (d == b || d == SIZE_MAX) return false;
            b = d;
        }
    };
    auto is_mask = [&](Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    Def def;
    std::unordered_map<Value, Tag> tags, answers;
    for (std::size_t b : order) {
        const auto& block = p.blocks[b];
        for (const auto& phi : block.phis) {
            def.insert_or_assign(phi.value, std::pair{b, std::optional<std::size_t>{}});
            if (phi.reg.is_v()) tags.insert_or_assign(phi.value, Tag::all());
        }
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const auto& inst = block.insts[i];
            for (const auto& wr : inst.writes) def.insert_or_assign(wr.second, std::pair{b, std::optional<std::size_t>{i}});
            const auto& g = st.guards[b][i];
            Tag tag = g ? Tag::on(*g) : Tag::all();
            if (auto k = kind(inst)) {
                if (k->k == Kind::K::Compare) {
                    answers.insert_or_assign(k->a, tag);
                } else {
                    tags.insert_or_assign(k->a, tag);
                }
            }
        }
    }
    Meets seen;
    Ctx ctx{p, st, def, dominates, seen};
    auto settled = [&](Bool t, std::size_t b) {
        for (const Atom& a : st.bools.support(t)) {
            for (Value v : a.values()) {
                auto d = def.find(v);
                if (d != def.end() && !(d->second.first != b && dominates(d->second.first, b))) return false;
            }
        }
        return true;
    };
    std::map<std::tuple<std::vector<Fact>, std::size_t, Bool>, bool> asked;
    auto implies = [&](const std::vector<Fact>& facts, std::size_t at, Bool t) {
        auto key = std::tuple{facts, at, t};
        if (auto it = asked.find(key); it != asked.end()) return it->second;
        std::size_t steps = STEPS;
        bool r = implied(ctx, steps, facts, at, {}, t, DEPTH);
        asked.emplace(std::move(key), r);
        return r;
    };
    auto held = [&](const std::vector<Fact>& facts, std::size_t at, std::optional<Tag> tag) {
        if (!tag) return false;
        if (tag->every) return true;
        return implies(facts, at, tag->when);
    };
    auto tag_of = [](const std::unordered_map<Value, Tag>& m, Value v) -> std::optional<Tag> {
        auto it = m.find(v);
        if (it == m.end()) return std::nullopt;
        return it->second;
    };
    for (;;) {
        bool changed = false;
        for (std::size_t b : order) {
            const auto& block = p.blocks[b];
            for (const auto& phi : block.phis) {
                auto old = tag_of(tags, phi.value);
                if (!old) continue;
                std::optional<std::vector<std::pair<Tag, std::size_t>>> args{std::in_place};
                for (std::size_t k = 0; k < phi.args.size(); ++k) {
                    auto t = tag_of(tags, phi.args[k]);
                    if (!t || k >= block.preds.size()) {
                        args.reset();
                        break;
                    }
                    args->emplace_back(*t, block.preds[k]);
                }
                std::optional<Tag> tag;
                if (args) {
                    auto over = [&](const std::function<std::optional<Bool>(std::size_t)>& cond) {
                        for (std::size_t k = 0; k < args->size(); ++k) {
                            auto [t, q] = (*args)[k];
                            std::vector<Fact> facts{{st.reach[q], true}};
                            if (auto cc = cond(k)) facts.emplace_back(*cc, true);
                            if (!held(facts, q, t)) return false;
                        }
                        return true;
                    };
                    if (over([](std::size_t) { return std::optional<Bool>{}; })) {
                        tag = Tag::all();
                    } else {
                        for (const auto& [t, q] : *args) {
                            if (!t.every && settled(t.when, b) &&
                                over([c = t.when](std::size_t) { return std::optional<Bool>{c}; })) {
                                tag = Tag::on(t.when);
                                break;
                            }
                        }
                        if (!tag) {
                            auto ex = std::find_if(block.phis.begin(), block.phis.end(),
                                                   [](const ir::Phi& x) { return x.reg == Reg::s(EXEC); });
                            if (ex != block.phis.end()) {
                                Value exec = ex->value;
                                auto bm = st.masks.find(exec);
                                auto em = st.phi_masks.find(exec);
                                if (bm != st.masks.end() && em != st.phi_masks.end()) {
                                    Bool bit = bm->second;
                                    const auto& edges = em->second;
                                    Value z;
                                    if (is_bare_phi(st, bit, z) && z == exec && edges.size() == args->size() &&
                                        over([&](std::size_t k) { return std::optional<Bool>{edges[k]}; })) {
                                        tag = Tag::on(bit);
                                    }
                                }
                            }
                        }
                    }
                }
                if (tag != old) {
                    changed = true;
                    if (tag) {
                        tags.insert_or_assign(phi.value, *tag);
                    } else {
                        tags.erase(phi.value);
                    }
                }
            }
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                const auto& inst = block.insts[i];
                auto k = kind(inst);
                if (!k) continue;
                bool there = k->k == Kind::K::Compare ? answers.contains(k->a) : tags.contains(k->a);
                if (!there) continue;
                std::vector<Fact> facts{{st.reach[b], true}};
                if (const auto& g = st.guards[b][i]) facts.emplace_back(*g, true);
                auto mask = select_mask(inst);
                bool ok = true;
                for (Reg reg : operands(p, inst)) {
                    bool good = false;
                    if (reg.is_s()) {
                        std::uint8_t c = reg.n;
                        if (c == EXEC || c == EXEC + 1) {
                            good = true;
                        } else if (mask && (c == *mask || c == *mask + 1)) {
                            good = true;
                        } else {
                            auto x = inst.read(reg);
                            good = !x || !is_mask(*x);
                        }
                    } else if (reg.is_v()) {
                        auto x = inst.read(reg);
                        good = held(facts, b, x ? tag_of(tags, *x) : std::nullopt);
                    }
                    if (!good) {
                        ok = false;
                        break;
                    }
                }
                if (k->k == Kind::K::Select) ok = ok && held(facts, b, tag_of(answers, k->b));
                if (!ok) {
                    if (k->k == Kind::K::Compare) {
                        answers.erase(k->a);
                    } else {
                        tags.erase(k->a);
                    }
                    changed = true;
                }
            }
        }
        if (!changed) break;
    }
    Made made;
    auto regions = lane_regions(st);
    if (!regions) return made;
    for (std::size_t b : order) {
        for (std::size_t i = 0; i < p.blocks[b].insts.size(); ++i) {
            const auto& inst = p.blocks[b].insts[i];
            if (inst.name() != "v_readfirstlane_b32") continue;
            const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
            if (!v || v->src.empty() || v->src[0].kind != Operand::Kind::Vector) continue;
            auto w = inst.read(Reg::v(v->src[0].code));
            if (!w) continue;
            const auto& guard = st.guards[b][i];
            std::vector<Fact> facts{{st.reach[b], true}};
            if (guard) facts.emplace_back(*guard, true);
            if (!held(facts, b, tag_of(tags, *w))) continue;
            if (guard) {
                bool some_lane = b < all.size() && all[b] && std::any_of(st.wide.begin(), st.wide.end(), [&](std::size_t q) {
                    const LaneExit& e = st.exits[q];
                    if (e.kind != LaneExit::Kind::Branch) return false;
                    std::optional<bool> any = q < st.wave_any.size() ? st.wave_any[q] : std::nullopt;
                    if (!any) return false;
                    std::size_t s = *any ? e.taken : e.not_taken;
                    const auto& sp = p.blocks[s].preds;
                    return e.taken != e.not_taken && sp.size() == 1 && sp[0] == q && dominates(s, b) &&
                           implies({{e.when, *any}, {st.reach[b], true}}, b, *guard);
                });
                if (!some_lane) continue;
            }
            if (auto r = alike(p, def, *regions, *w, b)) {
                made.reads.insert({b, i});
                made.needed.insert(r->first.begin(), r->first.end());
                made.compares.insert(r->second.begin(), r->second.end());
            }
        }
    }
    return made;
}

}  // namespace larp::shader::emit
