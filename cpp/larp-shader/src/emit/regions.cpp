// Per-lane branch regions (see regions.hpp and the Rust `emit::lower`).
#include "emit/regions.hpp"

#include <algorithm>
#include <cstdint>

#include "emit/state.hpp"

namespace larp::shader::emit {

namespace {

using structure::Atom;
using structure::Bool;
using structure::LaneExit;
using Succ = std::vector<std::vector<std::size_t>>;

std::optional<Succ> successors(const structure::Structured& st) {
    std::size_t n = st.exits.size();
    Succ succ(n);
    for (std::size_t b = 0; b < n; ++b) {
        const LaneExit& e = st.exits[b];
        switch (e.kind) {
        case LaneExit::Kind::Jump: succ[b].push_back(e.taken); break;
        case LaneExit::Kind::Branch:
            succ[b].push_back(e.taken);
            succ[b].push_back(e.not_taken);
            break;
        case LaneExit::Kind::End: break;
        case LaneExit::Kind::Indirect: return std::nullopt;
        }
    }
    return succ;
}

// Post-dominators as bitsets, a virtual exit after every End.
std::vector<std::vector<std::uint64_t>> post_dominators(const Succ& succ) {
    std::size_t n = succ.size();
    std::size_t words = (n + 63) / 64;
    std::vector<std::uint64_t> full(words, ~std::uint64_t{0});
    std::vector<std::vector<std::uint64_t>> pdom(n);
    for (std::size_t b = 0; b < n; ++b) {
        if (succ[b].empty()) {
            pdom[b].assign(words, 0);
        } else {
            pdom[b] = full;
        }
        pdom[b][b / 64] |= std::uint64_t{1} << (b % 64);
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t b = n; b-- > 0;) {
            if (succ[b].empty()) continue;
            std::vector<std::uint64_t> v = full;
            for (std::size_t t : succ[b]) {
                for (std::size_t w = 0; w < words; ++w) v[w] &= pdom[t][w];
            }
            v[b / 64] |= std::uint64_t{1} << (b % 64);
            if (v != pdom[b]) {
                pdom[b] = std::move(v);
                changed = true;
            }
        }
    }
    return pdom;
}

bool bit(const std::vector<std::uint64_t>& set, std::size_t b) { return (set[b / 64] >> (b % 64) & 1) == 1; }

bool all_uniform(const structure::Structured& st, Bool when) {
    auto s = st.bools.support(when);
    return std::all_of(s.begin(), s.end(), [](const Atom& a) { return a.kind == Atom::Kind::Uniform; });
}

}  // namespace

std::optional<std::vector<Region>> branch_regions(const structure::Structured& st, bool every) {
    auto succ_o = successors(st);
    if (!succ_o) return std::nullopt;
    const Succ& succ = *succ_o;
    std::size_t n = st.exits.size();
    auto pdom = post_dominators(succ);
    std::vector<Region> regions;
    for (std::size_t d = 0; d < n; ++d) {
        const LaneExit& e = st.exits[d];
        if (e.kind != LaneExit::Kind::Branch) continue;
        if (!every && (st.wide.contains(d) || all_uniform(st, e.when))) continue;
        bool own = mode_on(Mode::ConsoleBranches);
        std::vector<bool> seen(n, false);
        std::vector<std::size_t> stack = succ[d];
        while (!stack.empty()) {
            std::size_t b = stack.back();
            stack.pop_back();
            if (seen[b] || (!(own && b == d) && bit(pdom[d], b))) continue;
            seen[b] = true;
            stack.insert(stack.end(), succ[b].begin(), succ[b].end());
        }
        if (own && seen[d]) {
            seen[d] = true;
            auto reach = [&](std::size_t from, const std::vector<bool>* inside, bool back) {
                std::vector<bool> r(n, false);
                std::vector<std::size_t> st2{from};
                while (!st2.empty()) {
                    std::size_t b = st2.back();
                    st2.pop_back();
                    bool was = r[b];
                    r[b] = true;
                    if (was || (inside && !(*inside)[b])) continue;
                    if (back) {
                        for (std::size_t q = 0; q < n; ++q) {
                            if (std::find(succ[q].begin(), succ[q].end(), b) != succ[q].end()) st2.push_back(q);
                        }
                    } else {
                        st2.insert(st2.end(), succ[b].begin(), succ[b].end());
                    }
                }
                return r;
            };
            std::vector<std::size_t> sides;
            std::optional<bool> any = d < st.wave_any.size() ? st.wave_any[d] : std::nullopt;
            if (any == std::optional<bool>(true)) {
                sides = {e.taken};
            } else if (any == std::optional<bool>(false)) {
                sides = {e.not_taken};
            } else {
                sides = {e.taken, e.not_taken};
            }
            auto before = reach(d, nullptr, true);
            for (std::size_t side : sides) {
                if (seen[side] && reach(side, &seen, false)[d]) continue;
                auto after = reach(side, nullptr, false);
                for (std::size_t b = 0; b < n; ++b) seen[b] = seen[b] || (after[b] && before[b]);
            }
        }
        regions.emplace_back(d, std::move(seen));
    }
    return regions;
}

std::optional<std::vector<Region>> lane_regions(const structure::Structured& st) { return branch_regions(st, false); }

namespace {
std::optional<std::vector<bool>> outside_all(const structure::Structured& st, bool every) {
    std::size_t n = st.exits.size();
    auto regions = branch_regions(st, every);
    if (!regions) return std::nullopt;
    std::vector<bool> all(n, true);
    for (const auto& [_, region] : *regions) {
        for (std::size_t b = 0; b < n; ++b) {
            if (region[b]) all[b] = false;
        }
    }
    return all;
}
}  // namespace

std::optional<std::vector<bool>> all_lane_blocks(const structure::Structured& st) { return outside_all(st, false); }
std::optional<std::vector<bool>> every_thread_blocks(const structure::Structured& st) { return outside_all(st, true); }

std::optional<std::vector<bool>> once_per_thread(const structure::Structured& st) {
    auto succ_o = successors(st);
    if (!succ_o) return std::nullopt;
    const Succ& succ = *succ_o;
    std::size_t n = st.exits.size();
    auto reach = [&](std::size_t from, std::optional<std::size_t> cut) {
        std::vector<bool> seen(n, false);
        std::vector<std::size_t> stack = succ[from];
        while (!stack.empty()) {
            std::size_t b = stack.back();
            stack.pop_back();
            if (b >= n || seen[b] || (cut && *cut == b)) continue;
            seen[b] = true;
            stack.insert(stack.end(), succ[b].begin(), succ[b].end());
        }
        return seen;
    };
    std::vector<std::size_t> ends;
    for (std::size_t b = 0; b < n; ++b) {
        if (st.exits[b].kind == LaneExit::Kind::End) ends.push_back(b);
    }
    std::vector<bool> out(n);
    for (std::size_t b = 0; b < n; ++b) {
        bool on_cycle = reach(b, std::nullopt)[b];
        bool post_dominates = b == 0;
        if (!post_dominates) {
            auto without = reach(0, b);
            post_dominates = !std::any_of(ends.begin(), ends.end(),
                                          [&](std::size_t e) { return e != b && (e == 0 || without[e]); });
        }
        out[b] = !on_cycle && post_dominates;
    }
    return out;
}

std::optional<std::vector<bool>> own_loop_tests(const structure::Structured& st) {
    std::size_t n = st.exits.size();
    auto succ = [&](std::size_t b) -> std::vector<std::size_t> {
        const LaneExit& e = st.exits[b];
        if (e.kind == LaneExit::Kind::Jump) return {e.taken};
        if (e.kind == LaneExit::Kind::Branch) return {e.taken, e.not_taken};
        return {};
    };
    auto regions = lane_regions(st);
    if (!regions) return std::nullopt;
    std::vector<bool> tests(n, false);
    for (const auto& [d, region] : *regions) {
        std::vector<std::size_t> next;
        for (std::size_t b = 0; b < n; ++b) {
            if (b == d || region[b]) {
                auto s = succ(b);
                next.insert(next.end(), s.begin(), s.end());
            }
        }
        bool again = region[d] || std::find(next.begin(), next.end(), d) != next.end();
        bool rejoin = std::any_of(next.begin(), next.end(), [&](std::size_t b) { return b != d && !region[b]; });
        tests[d] = again && rejoin;
    }
    return tests;
}

std::optional<std::vector<bool>> quad_blocks(const structure::Structured& st) {
    std::size_t n = st.exits.size();
    auto by_quad = [&](std::size_t d, Bool when) {
        if (st.wide.contains(d)) return true;
        auto s = st.bools.support(when);
        return std::all_of(s.begin(), s.end(), [](const Atom& a) {
            return a.kind == Atom::Kind::Uniform || a.kind == Atom::Kind::Quad || a.kind == Atom::Kind::QuadLive;
        });
    };
    auto kill = [&](Bool when) {
        auto s = st.bools.support(when);
        return std::any_of(s.begin(), s.end(), [](const Atom& a) { return a.kind == Atom::Kind::QuadLive; });
    };
    Succ succ(n);
    for (std::size_t b = 0; b < n; ++b) {
        const LaneExit& e = st.exits[b];
        switch (e.kind) {
        case LaneExit::Kind::Jump: succ[b].push_back(e.taken); break;
        case LaneExit::Kind::Branch:
            if (by_quad(b, e.when) && kill(e.when)) {
                auto leaves = [&](std::size_t t) { return st.exits[t].kind == LaneExit::Kind::End; };
                bool lt = leaves(e.taken), ln = leaves(e.not_taken);
                if (lt && !ln) {
                    succ[b].push_back(e.not_taken);
                } else if (!lt && ln) {
                    succ[b].push_back(e.taken);
                } else {
                    succ[b].push_back(e.taken);
                    succ[b].push_back(e.not_taken);
                }
            } else {
                succ[b].push_back(e.taken);
                succ[b].push_back(e.not_taken);
            }
            break;
        case LaneExit::Kind::End: break;
        case LaneExit::Kind::Indirect: return std::nullopt;
        }
    }
    auto pdom = post_dominators(succ);
    std::vector<bool> whole(n, true);
    for (std::size_t d = 0; d < n; ++d) {
        const LaneExit& e = st.exits[d];
        if (e.kind != LaneExit::Kind::Branch || by_quad(d, e.when)) continue;
        std::vector<bool> seen(n, false);
        std::vector<std::size_t> stack = succ[d];
        while (!stack.empty()) {
            std::size_t b = stack.back();
            stack.pop_back();
            if (seen[b] || bit(pdom[d], b)) continue;
            seen[b] = true;
            stack.insert(stack.end(), succ[b].begin(), succ[b].end());
        }
        for (std::size_t b = 0; b < n; ++b) {
            if (seen[b]) whole[b] = false;
        }
    }
    return whole;
}

bool reads_mask_as_data(const structure::Structured& st, const ir::Inst& i) {
    auto is_mask = [&](ir::Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    const std::vector<gfx10::Operand>* ops = nullptr;
    if (const auto* sop = std::get_if<gfx10::fields::Sop>(&i.fields)) {
        for (const auto& [r, w] : i.writes) {
            if (r.is_s() && is_mask(w)) return false;
        }
        ops = &sop->src;
    } else if (const auto* v = std::get_if<gfx10::Valu>(&i.fields);
               v && i.name() != "v_cndmask_b32" && i.name().find("_co_ci_") == std::string_view::npos) {
        ops = &v->src;
    } else {
        return false;
    }
    for (const auto& op : *ops) {
        if (op.kind == gfx10::Operand::Kind::Scalar && op.code != gfx10::NULL_CODE) {
            auto x = i.read(ir::Reg::s(op.code));
            if (x && is_mask(*x)) return true;
        }
    }
    return false;
}

}  // namespace larp::shader::emit
