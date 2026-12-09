// What every lane of a console wave holds alike (see alike.hpp and the Rust `emit::alike`).
#include "emit/alike.hpp"

#include <algorithm>
#include <functional>
#include <map>

#include "emit/regions.hpp"
#include "emit/wave.hpp"

namespace larp::shader::emit {

namespace {

using gfx10::Operand;
using ir::EXEC;
using ir::Reg;
using ir::Value;
using structure::Atom;
using structure::Bool;
using structure::LaneExit;

bool is_exec(Reg r) { return r.is_s() && (r.n == EXEC || r.n == EXEC + 1); }

using BoolAlike = std::function<bool(const Alike&, Bool, std::size_t)>;

std::pair<bool, bool> rule(const ir::Program& p, const structure::Structured& st, const Alike& a, std::size_t b,
                           std::size_t i, const ir::Inst& inst, const std::vector<Value>& own_reads,
                           const BoolAlike& bool_alike) {
    std::string_view name = inst.name();
    auto is_mask = [&](Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    auto lo_of = [&](Value v) {
        auto it = st.highs.find(v);
        return it == st.highs.end() ? v : it->second;
    };
    auto mask_alike = [&](Value v) {
        auto it = st.masks.find(lo_of(v));
        return it != st.masks.end() && bool_alike(a, it->second, b);
    };
    auto operands = [&] {
        auto regs = ir::operand_reads(p, inst);
        for (const auto& [reg, x] : inst.reads) {
            if (std::find(regs.begin(), regs.end(), reg) == regs.end() || is_exec(reg)) continue;
            bool ok = (reg.is_s() && is_mask(x)) ? mask_alike(x) : a.holds(x, b);
            if (!ok) return false;
        }
        return true;
    };
    auto guard = [&] {
        const auto& g = st.guards[b][i];
        if (!g) return true;
        if (!bool_alike(a, *g, b)) return false;
        for (const auto& w : inst.writes) {
            if (!w.first.is_v()) continue;
            auto old = inst.read(w.first);
            if (old && !a.holds(*old, b)) return false;
        }
        return true;
    };
    auto all_reads_hold = [&] {
        return std::all_of(inst.reads.begin(), inst.reads.end(), [&](const auto& r) { return a.holds(r.second, b); });
    };
    if (std::holds_alternative<gfx10::fields::Sop>(inst.fields)) {
        bool masky = std::any_of(inst.writes.begin(), inst.writes.end(),
                                 [&](const auto& w) { return w.first.is_s() && (is_mask(w.second) || is_exec(w.first)); });
        if (masky) return {a.all[b], false};
        if (reads_mask_as_data(st, inst)) {
            bool ok = std::all_of(inst.reads.begin(), inst.reads.end(), [&](const auto& r) {
                if (is_exec(r.first) || is_mask(r.second)) {
                    auto d = a.def.find(lo_of(r.second));
                    return d == a.def.end() || a.all[d->second];
                }
                return a.holds(r.second, b);
            });
            return {ok, false};
        }
        return {all_reads_hold(), false};
    }
    if (std::holds_alternative<gfx10::fields::Smem>(inst.fields)) return {all_reads_hold(), false};
    if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
        if (name == "v_readfirstlane_b32") {
            for (const auto& w : inst.writes) {
                if (std::find(own_reads.begin(), own_reads.end(), w.second) != own_reads.end()) return {false, false};
            }
            std::optional<Value> src;
            if (!v->src.empty() && v->src[0].kind == Operand::Kind::Vector) src = inst.read(Reg::v(v->src[0].code));
            return {(src && a.holds(*src, b)) || a.all[b], false};
        }
        if (name == "v_readlane_b32") return {a.all[b], false};
        if (v->dpp || v->sdwa || name.starts_with("v_mbcnt") || name.starts_with("v_cmpx") ||
            name.find("lane") != std::string_view::npos) {
            return {false, false};
        }
        for (const Operand& o : v->src) {
            if (o.kind == Operand::Kind::Scalar && (o.code == EXEC || o.code == EXEC + 1)) return {false, false};
        }
        bool ops = operands();
        return {ops && guard(), ops};
    }
    if (std::holds_alternative<gfx10::fields::Buffer>(inst.fields) && name.starts_with("buffer_load_")) {
        return {operands() && guard(), false};
    }
    if (std::holds_alternative<gfx10::fields::Image>(inst.fields) &&
        (name.starts_with("image_load") || name.starts_with("image_sample") || name.starts_with("image_gather"))) {
        return {operands() && guard(), false};
    }
    return {false, false};
}

}  // namespace

bool Alike::holds(Value v, std::size_t at) const { return same.contains(v) && one_round(v, at); }

bool Alike::one_round(Value v, std::size_t at) const {
    auto it = def.find(v);
    if (it == def.end()) return true;
    for (std::size_t l : inside[it->second]) {
        if (!(loops[l].blocks[at] || left_together[l])) return false;
    }
    return true;
}

std::optional<std::vector<std::size_t>> Alike::branches_around(const structure::Structured& st,
                                                               const std::vector<std::size_t>& needs) const {
    std::vector<std::size_t> out;
    for (const auto& [d, region] : regions) {
        if (together[d]) continue;
        bool hit = std::any_of(needs.begin(), needs.end(), [&](std::size_t b) { return b < region.size() && region[b]; });
        if (hit && d < st.wave_any.size() && st.wave_any[d].has_value()) out.push_back(d);
    }
    return out;
}

std::optional<Alike> find_alike(const ir::Program& p, const structure::Structured& st, const std::vector<Value>& own_reads) {
    std::size_t n = p.blocks.size();
    auto regions = branch_regions(st, true);
    if (!regions) return std::nullopt;
    auto order = ir::reverse_postorder(p.blocks);
    std::vector<std::size_t> index(n, SIZE_MAX);
    for (std::size_t k = 0; k < order.size(); ++k) index[order[k]] = k;
    auto idom = ir::idoms(p.blocks, order, index);
    auto dominates = [&](std::size_t a, std::size_t b) {
        for (;;) {
            if (a == b) return true;
            std::size_t d = b < idom.size() ? idom[b] : SIZE_MAX;
            if (d == b || d == SIZE_MAX) return false;
            b = d;
        }
    };
    auto succ = [&](std::size_t b) -> std::vector<std::size_t> {
        const LaneExit& e = st.exits[b];
        if (e.kind == LaneExit::Kind::Jump) return {e.taken};
        if (e.kind == LaneExit::Kind::Branch) return {e.taken, e.not_taken};
        return {};
    };
    auto reached = [&](std::size_t b) { return index[b] != SIZE_MAX; };
    std::vector<Alike::Loop> loops;
    for (std::size_t h : order) {
        std::vector<std::size_t> work;
        for (std::size_t q : p.blocks[h].preds) {
            if (reached(q) && dominates(h, q)) work.push_back(q);
        }
        if (work.empty()) continue;
        std::vector<bool> blocks(n, false);
        blocks[h] = true;
        while (!work.empty()) {
            std::size_t b = work.back();
            work.pop_back();
            if (!blocks[b]) {
                blocks[b] = true;
                for (std::size_t q : p.blocks[b].preds) {
                    if (reached(q)) work.push_back(q);
                }
            }
        }
        std::vector<std::size_t> exits;
        for (std::size_t b = 0; b < n; ++b) {
            if (!blocks[b] || st.exits[b].kind != LaneExit::Kind::Branch) continue;
            auto s = succ(b);
            if (std::any_of(s.begin(), s.end(), [&](std::size_t t) { return !blocks[t]; })) exits.push_back(b);
        }
        loops.push_back(Alike::Loop{h, std::move(blocks), std::move(exits)});
    }
    std::vector<std::vector<std::size_t>> inside(n);
    for (std::size_t b = 0; b < n; ++b) {
        for (std::size_t l = 0; l < loops.size(); ++l) {
            if (loops[l].blocks[b]) inside[b].push_back(l);
        }
    }
    auto between = [&](std::size_t b) -> std::vector<std::size_t> {
        std::size_t d = idom[b];
        if (d == SIZE_MAX || d == b) return {};
        std::vector<bool> fwd(n, false);
        std::vector<std::size_t> work{d};
        while (!work.empty()) {
            std::size_t x = work.back();
            work.pop_back();
            if (fwd[x] || x == b) continue;
            fwd[x] = true;
            auto s = succ(x);
            work.insert(work.end(), s.begin(), s.end());
        }
        std::vector<bool> back(n, false);
        work = p.blocks[b].preds;
        while (!work.empty()) {
            std::size_t x = work.back();
            work.pop_back();
            if (back[x] || !reached(x)) continue;
            back[x] = true;
            if (x != d) work.insert(work.end(), p.blocks[x].preds.begin(), p.blocks[x].preds.end());
        }
        std::vector<std::size_t> out;
        for (std::size_t x = 0; x < n; ++x) {
            if (fwd[x] && back[x]) out.push_back(x);
        }
        return out;
    };
    std::unordered_map<std::size_t, std::vector<std::size_t>> joins;
    for (std::size_t b = 0; b < n; ++b) {
        if (reached(b) && !p.blocks[b].phis.empty()) joins.emplace(b, between(b));
    }
    auto is_mask = [&](Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    Alike a;
    for (const auto& [reg, v] : p.inputs) {
        if (reg.is_s() && !is_exec(reg)) a.same.insert(v);
    }
    std::vector<std::unordered_map<std::size_t, wave::Section>> sections;
    for (std::size_t b = 0; b < n; ++b) sections.push_back(wave::sections(p, b));
    for (std::size_t b = 0; b < n; ++b) {
        const auto& block = p.blocks[b];
        for (const auto& phi : block.phis) {
            a.def.insert_or_assign(phi.value, b);
            if (reached(b) && !is_exec(phi.reg) && !is_mask(phi.value)) a.same.insert(phi.value);
        }
        for (const auto& inst : block.insts) {
            for (const auto& [reg, w] : inst.writes) {
                a.def.insert_or_assign(w, b);
                bool compare = std::holds_alternative<gfx10::Valu>(inst.fields) && reg.is_s() && is_mask(w);
                if (reached(b) && (compare || !is_mask(w)) && !is_exec(reg)) a.same.insert(w);
            }
        }
    }
    a.left_together.assign(loops.size(), true);
    a.loops = std::move(loops);
    a.inside = std::move(inside);
    a.together.assign(n, true);
    a.regions = std::move(*regions);
    a.all.assign(n, true);
    BoolAlike bool_alike = [&](const Alike& al, Bool bb, std::size_t at) {
        for (const Atom& atom : st.bools.support(bb)) {
            if (atom.kind == Atom::Kind::Uniform || atom.kind == Atom::Kind::Lane) {
                if (!al.holds(atom.a, at)) return false;
            } else {
                return false;
            }
        }
        return true;
    };
    for (;;) {
        std::vector<bool> together(n);
        for (std::size_t b = 0; b < n; ++b) {
            const LaneExit& e = st.exits[b];
            together[b] = e.kind != LaneExit::Kind::Branch || st.wide.contains(b) || bool_alike(a, e.when, b);
        }
        a.together = std::move(together);
        for (std::size_t l = 0; l < a.loops.size(); ++l) {
            const auto& ex = a.loops[l].exits;
            a.left_together[l] = std::all_of(ex.begin(), ex.end(), [&](std::size_t e) { return a.together[e]; });
        }
        std::vector<bool> all(n, true);
        for (const auto& [d, region] : a.regions) {
            if (!a.together[d]) {
                for (std::size_t b = 0; b < n; ++b) {
                    if (region[b]) all[b] = false;
                }
            }
        }
        a.all = std::move(all);
        std::vector<Value> struck;
        for (std::size_t b : order) {
            const auto& block = p.blocks[b];
            if (!block.phis.empty()) {
                std::optional<std::size_t> lp;
                for (std::size_t l = 0; l < a.loops.size(); ++l) {
                    if (a.loops[l].header == b) {
                        lp = l;
                        break;
                    }
                }
                std::size_t latches = 0, reached_preds = 0;
                for (std::size_t q : block.preds) {
                    if (reached(q)) {
                        ++reached_preds;
                        if (dominates(b, q)) ++latches;
                    }
                }
                const auto& jb = joins.at(b);
                bool arrive = false;
                if (lp) {
                    const auto& lo = a.loops[*lp];
                    std::size_t entries = reached_preds - latches;
                    bool inner = latches <= 1;
                    if (!inner) {
                        inner = true;
                        for (std::size_t x = 0; x < n; ++x) {
                            if (lo.blocks[x] && !a.together[x]) {
                                inner = false;
                                break;
                            }
                        }
                    }
                    bool outer = entries <= 1 ||
                                 std::all_of(jb.begin(), jb.end(), [&](std::size_t x) { return lo.blocks[x] || a.together[x]; });
                    arrive = inner && outer;
                } else {
                    arrive = std::all_of(jb.begin(), jb.end(), [&](std::size_t x) { return a.together[x]; });
                }
                for (const auto& phi : block.phis) {
                    if (!a.same.contains(phi.value)) continue;
                    bool ok = arrive;
                    if (ok) {
                        std::size_t m = std::min(block.preds.size(), phi.args.size());
                        for (std::size_t z = 0; z < m; ++z) {
                            if (reached(block.preds[z]) && !a.holds(phi.args[z], block.preds[z])) {
                                ok = false;
                                break;
                            }
                        }
                    }
                    if (!ok) struck.push_back(phi.value);
                }
            }
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                const auto& inst = block.insts[i];
                if (!std::any_of(inst.writes.begin(), inst.writes.end(), [&](const auto& w) { return a.same.contains(w.second); })) {
                    continue;
                }
                const wave::Section* sec = nullptr;
                for (const auto& [s, sc] : sections[b]) {
                    if (i > s && i < sc.end) {
                        sec = &sc;
                        break;
                    }
                }
                if (sec) {
                    for (const auto& w : inst.writes) {
                        bool ok = false;
                        auto it = sec->shapes.find(w.second);
                        if (it != sec->shapes.end()) {
                            switch (it->second.kind) {
                            case wave::Shape::Kind::K: ok = true; break;
                            case wave::Shape::Kind::Value: ok = a.holds(it->second.a, b); break;
                            case wave::Shape::Kind::Active:
                            case wave::Shape::Kind::ActiveF64: ok = a.all[b]; break;
                            default: ok = false; break;
                            }
                        }
                        if (!ok && a.same.contains(w.second)) struck.push_back(w.second);
                    }
                    continue;
                }
                auto [numbers, bits] = rule(p, st, a, b, i, inst, own_reads, bool_alike);
                for (const auto& [reg, w] : inst.writes) {
                    bool compare = std::holds_alternative<gfx10::Valu>(inst.fields) && reg.is_s() && is_mask(w);
                    bool ok = compare ? bits : numbers;
                    if (!ok && a.same.contains(w)) struck.push_back(w);
                }
            }
        }
        if (struck.empty()) return a;
        for (Value v : struck) a.same.erase(v);
    }
}

}  // namespace larp::shader::emit
