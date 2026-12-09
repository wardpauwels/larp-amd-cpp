// Lower: block exits, loop counts and the filling of joins.
#include <algorithm>

#include "emit/by_hash.hpp"
#include "emit/lower.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

namespace {
Stop retry(Value v, Why why) {
    Stop s;
    s.kind = Stop::Kind::Retry;
    s.value = v;
    s.why = why;
    return s;
}
}  // namespace

RS<void> Lower::exit(std::size_t b) {
    const auto& blk = x->p->blocks[b];
    const std::size_t offset = blk.insts.empty() ? blk.offset : blk.insts.back().machine.offset;
    const LaneExit& le = x->st->exits[b];
    std::optional<Term> term;
    auto back = [&](std::size_t to) { return counters.contains(to) && rpo[to] <= rpo[b]; };
    switch (le.kind) {
    case LaneExit::Kind::Jump: {
        const std::size_t t = le.taken;
        if (counters.contains(t) && rpo[t] <= rpo[b]) {
            V ok = count_iteration(t, pred::IULT);
            const std::size_t abort_at = abort_block();
            term = Term::cond_br(ok, *block[t], abort_at);
        } else {
            enter_loop(b, t, cur);
            term = Term::br(*block[t]);
        }
        break;
    }
    case LaneExit::Kind::Branch: {
        const Bool when = le.when;
        std::size_t taken = le.taken, not_taken = le.not_taken;
        V cond;
        const auto node = x->st->bools.node(when);
        if (x->st->wide.contains(b)) {
            auto c = wave_wide(b, when);
            if (!c) return std::unexpected(unsupported(offset, c.error()));
            cond = *c;
        } else if (node && node->lo == Bool::TRUE && node->hi == Bool::FALSE) {
            auto a = atom(node->atom, cur);
            if (!a) return std::unexpected(unsupported(offset, a.error()));
            cond = *a;
            std::swap(taken, not_taken);
        } else {
            auto c = boolean(when, cur);
            if (!c) return std::unexpected(unsupported(offset, c.error()));
            cond = *c;
        }
        const std::optional<ir::Way> way = b < ways.size() ? ways[b] : std::nullopt;
        std::optional<std::size_t> site;
        if (way) {
            for (std::size_t k = 0; k < left.size(); ++k) {
                if (!(left[k].region[b] && left[k].region[way->header])) continue;
                if (rpo[left[k].block] == SIZE_MAX) continue;
                if (!site || rpo[left[k].block] >= rpo[left[*site].block]) site = k;
            }
        }
        std::optional<Gone> g;
        if (site) {
            auto gs = gone_site(*site);
            if (!gs) return std::unexpected(unsupported(offset, gs.error()));
            g = *gs;
        }
        if (g && !(!g->ended || (site && alone(*site)))) g.reset();
        if (way && site && g) {
            const std::size_t k = *site;
            const bool is_alone = alone(k);
            if (way->against && !(is_alone && left[k].ends)) {
                return std::unexpected(unsupported(offset, "a loop a lane outside its masks cannot leave by them"));
            }
            V out = is_alone ? g->leaves : g->gone;
            if (node && node->atom.kind == Atom::Kind::Uniform &&
                ((node->lo == Bool::FALSE && node->hi == Bool::TRUE) || (node->lo == Bool::TRUE && node->hi == Bool::FALSE))) {
                const Value scc = node->atom.a;
                auto db = def_block.find(scc);
                auto vv = vals.find(scc);
                if (db != def_block.end() && db->second == b && !phi_at.contains(scc) && vv != vals.end() &&
                    vv->second.kind == Val::Kind::Bit) {
                    const bool set = (node->hi == Bool::TRUE) == (way->to == le.taken);
                    V forced = s.m.boolean(set);
                    V v = s.m.select(cur, out, forced, vv->second.v);
                    vals.insert_or_assign(scc, Val::bit(v));
                }
            }
            if (way->to == taken) {
                cond = s.m.bin(cur, Bin::Or, cond, out);
            } else {
                V t = s.m.boolean(true);
                V stay = s.m.bin(cur, Bin::Xor, out, t);
                cond = s.m.bin(cur, Bin::And, cond, stay);
            }
        }
        if (back(taken)) {
            V ok = count_iteration(taken, pred::IULT);
            cond = s.m.bin(cur, Bin::And, cond, ok);
        } else if (back(not_taken)) {
            V stop = count_iteration(not_taken, pred::IUGE);
            cond = s.m.bin(cur, Bin::Or, cond, stop);
        }
        const std::size_t t = edge(b, taken);
        const std::size_t f = edge(b, not_taken);
        for (auto [to, via] : {std::pair{taken, t}, std::pair{not_taken, f}}) {
            if (!back(to)) {
                const std::size_t from = block[to] == via ? cur : via;
                enter_loop(b, to, from);
            }
        }
        term = Term::cond_br(cond, t, f);
        break;
    }
    case LaneExit::Kind::End:
        if (s.pixel && !exported[b] && !has_done_export(b)) {
            V t = s.m.boolean(true);
            s.op(cur, "discard", Attr::NoUnwind, s.t.void_, 82, std::array{t});
        }
        term = Term::ret();
        break;
    case LaneExit::Kind::Indirect: return std::unexpected(unsupported(offset, "an indirect jump"));
    }
    if (loop_report()) tail[b] = cur;
    s.m.terminate(cur, *term);
    return {};
}

void Lower::enter_loop([[maybe_unused]] std::size_t from, std::size_t to, std::size_t via) {
    auto it = counters.find(to);
    if (it != counters.end()) {
        V z = s.m.i32(0);
        it->second.second.emplace_back(z, via);
    }
}

V Lower::count_iteration(std::size_t to, std::uint8_t p) {
    const std::size_t c = cur;
    V phi = counters.at(to).first;
    V one = s.m.i32(1);
    V next = s.m.bin(c, Bin::Add, phi, one);
    std::uint32_t limit = loop_limit();
    if (limit == LOOP_LIMIT) {
        if (s.pixel) limit = 1u << 7;
        else if (s.mesh || !s.threads) limit = 1u << 8;
        else limit = 1u << 12;
    }
    V lim = s.m.i32(limit);
    V over = s.m.cmp(c, p, next, lim);
    if (loop_report()) {
        V stop = p == pred::IUGE ? over : s.m.cmp(c, pred::IUGE, next, lim);
        auto at = begin_guarded(stop);
        const std::uint32_t off = static_cast<std::uint32_t>(x->p->blocks[to].offset);
        s.report_loop(cur, by_hash::current_hash(), off);
        end_guarded(at, {});
    }
    counters.at(to).second.emplace_back(next, cur);
    return over;
}

std::size_t Lower::abort_block() {
    if (abort) return *abort;
    const std::size_t a = s.m.new_block();
    if (s.pixel) {
        V t = s.m.boolean(true);
        s.op(a, "discard", Attr::NoUnwind, s.t.void_, 82, std::array{t});
    }
    s.m.terminate(a, Term::ret());
    abort = a;
    return a;
}

std::size_t Lower::edge(std::size_t from, std::size_t to) {
    const std::size_t target = *block[to];
    const auto& preds = x->p->blocks[to].preds;
    const std::size_t n = static_cast<std::size_t>(std::ranges::count_if(preds, [&](std::size_t q) { return block[q].has_value(); }));
    if (n < 2 || rpo[to] <= rpo[from]) return target;
    const std::size_t e = s.m.new_block();
    s.m.terminate(e, Term::br(target));
    edges[{from, to}] = e;
    return e;
}

Set<std::pair<Value, std::size_t>> Lower::live_edges() const {
    constexpr std::size_t MAX_KNOWN = 4;
    const Program& p = *x->p;
    const auto& st = *x->st;
    using Known = std::vector<std::pair<Bool, bool>>;
    std::vector<std::pair<Value, Known>> work;
    for (Value v : read_phis) work.emplace_back(v, Known{});
    Set<std::pair<Value, std::size_t>> live;
    Map<Value, std::vector<Known>> seen;
    while (!work.empty()) {
        auto [v, known] = std::move(work.back());
        work.pop_back();
        auto pa = phi_at.find(v);
        if (pa == phi_at.end()) continue;
        const auto [b, i] = pa->second;
        auto& done = seen[v];
        const bool covered = std::ranges::any_of(done, [&](const Known& d) {
            return std::ranges::all_of(d, [&](const auto& c) { return std::ranges::find(known, c) != known.end(); });
        });
        if (covered) continue;
        done.push_back(known);
        const auto& preds = p.blocks[b].preds;
        for (std::size_t n = 0; n < preds.size(); ++n) {
            const std::size_t q = preds[n];
            if (!tail[q]) continue;
            const std::size_t join = p.blocks[b].offset, from = p.blocks[q].offset;
            const Reg reg = p.blocks[b].phis[i].reg;
            if (std::ranges::any_of(rules.unread, [&](const by_hash::Unread& u) {
                    return u.join == join && u.from == from && std::ranges::find(u.regs, reg) != u.regs.end();
                })) {
                continue;
            }
            Known k;
            const bool way = q < ways.size() && ways[q] && ways[q]->to == b;
            const LaneExit& ex = st.exits[q];
            if (ex.kind == LaneExit::Kind::Branch && ex.taken != ex.not_taken && rpo[ex.taken] > rpo[q] &&
                rpo[ex.not_taken] > rpo[q] && !st.wide.contains(q) && !way) {
                k = known;
                k.emplace_back(ex.when, ex.taken == b);
                if (k.size() > MAX_KNOWN) k.erase(k.begin(), k.end() - MAX_KNOWN);
                if (!st.bools.meet(k)) continue;
            } else if (rpo[q] < rpo[b]) {
                k = known;
            }
            live.insert({v, n});
            const Value arg = p.blocks[b].phis[i].args[n];
            if (phi_at.contains(arg)) work.emplace_back(arg, std::move(k));
        }
    }
    return live;
}

RS<void> Lower::fill_phis() {
    std::vector<std::tuple<Value, std::size_t, Why>> zeroed;
    std::optional<std::size_t> marked;
    for (;;) {
        auto r = fill_round(zeroed, marked);
        if (!r) return r;
        if (pending_masks.empty() && made_phis.empty() && data_phis.empty() && free_phis.empty()) break;
    }
    if (marked && *marked != read_phis.size()) {
        auto live = live_edges();
        for (const auto& [v, n, why] : zeroed) {
            if (live.contains({v, n})) return std::unexpected(retry(v, why));
        }
    }
    auto taken = std::move(counters);
    counters.clear();
    for (auto& [_, pi] : taken) s.m.set_phi(pi.first, std::move(pi.second));
    return {};
}

RS<void> Lower::fill_round(std::vector<std::tuple<Value, std::size_t, Why>>& zeroed, std::optional<std::size_t>& marked) {
    const Program& p = *x->p;
    const auto& st = *x->st;
    auto edge_block = [&](std::size_t q, std::size_t b) {
        auto e = edges.find({q, b});
        return e != edges.end() ? e->second : *tail[q];
    };
    while (!pending_masks.empty()) {
        const auto [v, b, i] = pending_masks.back();
        pending_masks.pop_back();
        const ir::Phi& phi = p.blocks[b].phis[i];
        const std::size_t offset = p.blocks[b].offset;
        auto am = st.phi_masks.find(phi.value);
        if (am == st.phi_masks.end()) return std::unexpected(unsupported(offset, "a lane-mask join of an untracked mask"));
        const auto& args = am->second;
        std::vector<std::pair<V, std::size_t>> incoming;
        const auto& preds = p.blocks[b].preds;
        for (std::size_t n = 0; n < preds.size(); ++n) {
            const std::size_t q = preds[n];
            if (!tail[q]) continue;
            const std::size_t qb = edge_block(q, b);
            auto xr = boolean(args[n], qb);
            if (!xr) return std::unexpected(unsupported(offset, xr.error()));
            V xv = *xr;
            if (!phi.reg.is_v() && phi.reg.kind == Reg::Kind::S && (phi.reg.n == ir::EXEC || phi.reg.n == ir::EXEC + 1) &&
                inner[q] && !left[*inner[q]].region[b]) {
                auto gr = gone(q);
                if (!gr) return std::unexpected(unsupported(offset, gr.error()));
                if (*gr) xv = s.m.bin(qb, Bin::And, xv, (*gr)->stays);
            }
            incoming.emplace_back(xv, qb);
        }
        s.m.set_phi(v, std::move(incoming));
    }
    for (const auto& [m, b, i] : std::exchange(made_phis, {})) {
        const ir::Phi& phi = p.blocks[b].phis[i];
        std::vector<std::pair<V, std::size_t>> incoming;
        const auto& preds = p.blocks[b].preds;
        for (std::size_t n = 0; n < preds.size(); ++n) {
            const std::size_t q = preds[n];
            if (!tail[q]) continue;
            const std::size_t qb = edge_block(q, b);
            auto mv = made.find(phi.args[n]);
            if (mv == made.end()) {
                return std::unexpected(unsupported(p.blocks[b].offset, "a join of values made of scalars without a number"));
            }
            incoming.emplace_back(mv->second, qb);
        }
        s.m.set_phi(m, std::move(incoming));
    }
    const auto live = live_edges();
    if (!marked) marked = read_phis.size();
    for (const auto& [v, b, i] : std::exchange(data_phis, {})) {
        const ir::Phi& phi = p.blocks[b].phis[i];
        const bool bit = phi.reg.kind == Reg::Kind::Scc;
        const bool numbers = !bit && !st.masks.contains(phi.value) && !st.highs.contains(phi.value) &&
                             std::ranges::any_of(phi.args, [&](Value a) {
                                 auto f = vals.find(a);
                                 return f != vals.end() && f->second.kind == Val::Kind::I32;
                             });
        std::vector<std::pair<V, std::size_t>> incoming;
        const auto& preds = p.blocks[b].preds;
        for (std::size_t n = 0; n < preds.size(); ++n) {
            const std::size_t q = preds[n];
            if (!tail[q]) continue;
            const std::size_t qb = edge_block(q, b);
            const Value arg = phi.args[n];
            const bool read = live.contains({phi.value, n});
            if (read && !vals.contains(arg)) {
                (void)lazy_barycentric(arg);
                if (!vals.contains(arg)) {
                    auto pr = params.find(arg);
                    if (pr != params.end()) {
                        Val val = user(pr->second.first, pr->second.second);
                        vals.insert_or_assign(arg, val);
                    }
                }
            }
            std::optional<Val> val;
            if (auto f = vals.find(arg); f != vals.end()) val = f->second;
            const bool missing = !val || val->kind == Val::Kind::Missing;
            V xv;
            if (val && ((val->kind == Val::Kind::I32 && !bit) || (val->kind == Val::Kind::Bit && bit))) {
                xv = val->v;
            } else if (missing && !bit && numbers && [&] {
                           std::vector<Value> seen;
                           return dead(arg, seen);
                       }()) {
                xv = s.m.i32(0);
            } else if (missing && !bit && read && mask_data == MaskData::Console &&
                       (st.masks.contains(arg) || st.highs.contains(arg))) {
                auto md = mask_dword(arg);
                if (!md) return std::unexpected(retry(phi.value, md.error()));
                xv = *md;
            } else if (missing && bit && read && mask_data == MaskData::Console && st.scc_some.contains(arg)) {
                const LaneExit& ex = st.exits[q];
                bool per_lane = false;
                if (!st.wide.contains(q) && ex.kind == LaneExit::Kind::Branch) {
                    const auto sup = st.bools.support(ex.when);
                    per_lane = !std::ranges::all_of(sup, [](const Atom& a) { return a.kind == Atom::Kind::Uniform; });
                }
                if (per_lane) {
                    for (std::size_t other : preds) {
                        if (other != q) need(other);
                    }
                    return std::unexpected(retry(phi.value, LANE_MASK));
                }
                auto ss = scc_some(arg);
                if (!ss) return std::unexpected(retry(phi.value, ss.error()));
                xv = *ss;
            } else if (val && val->kind == Val::Kind::Bit && !bit && read) {
                return std::unexpected(retry(phi.value, "an SCC joined with SGPR values"));
            } else if (val && val->kind == Val::Kind::Missing && read) {
                return std::unexpected(retry(phi.value, val->why));
            } else if (read) {
                return std::unexpected(retry(phi.value, "a join of mismatched values"));
            } else {
                Why why = "a join of mismatched values";
                if (val && val->kind == Val::Kind::Missing) why = val->why;
                else if (val && val->kind == Val::Kind::Bit && !bit) why = "an SCC joined with SGPR values";
                zeroed.emplace_back(phi.value, n, why);
                xv = bit ? s.m.boolean(false) : s.m.i32(0);
            }
            incoming.emplace_back(xv, qb);
        }
        s.m.set_phi(v, std::move(incoming));
    }
    for (const auto& [v, b, i] : std::exchange(free_phis, {})) {
        const ir::Phi& phi = p.blocks[b].phis[i];
        std::vector<std::pair<V, std::size_t>> incoming;
        const auto& preds = p.blocks[b].preds;
        for (std::size_t n = 0; n < preds.size(); ++n) {
            const std::size_t q = preds[n];
            if (!tail[q]) continue;
            const std::size_t qb = edge_block(q, b);
            auto fv = free.find(phi.args[n]);
            if (fv == free.end()) {
                return std::unexpected(unsupported(p.blocks[b].offset, "a join of values made of scalars that did not lower"));
            }
            incoming.emplace_back(fv->second, qb);
        }
        s.m.set_phi(v, std::move(incoming));
    }
    return {};
}

}  // namespace larp::shader::emit::lower
