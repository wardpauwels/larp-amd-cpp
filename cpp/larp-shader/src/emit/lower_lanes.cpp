// Lower: lane booleans, console lanes, the halves' exchange and gone waves.
#include <algorithm>

#include "emit/lower.hpp"
#include "emit/slots.hpp"

namespace larp::shader::emit::lower {

R<V> Lower::boolean(Bool b, std::size_t at) {
    if (auto r = reordered.import(x->st->bools, b)) return lowered(*r, true, at);
    return lowered(b, false, at);
}

R<V> Lower::lowered(Bool b, bool from_reordered, std::size_t at) {
    if (b == Bool::TRUE || b == Bool::FALSE) return s.m.boolean(b == Bool::TRUE);
    if (auto it = bools.find(std::tuple{at, from_reordered, b}); it != bools.end()) return it->second;
    auto node = from_reordered ? reordered.node(b) : x->st->bools.node(b);
    auto [a_atom, lo, hi] = *node;
    LTRY(a, atom(a_atom, at));
    V v;
    if (lo == Bool::FALSE && hi == Bool::TRUE) {
        v = a;
    } else if (lo == Bool::TRUE && hi == Bool::FALSE) {
        V t = s.m.boolean(true);
        v = s.m.bin(at, Bin::Xor, a, t);
    } else if (lo == Bool::FALSE) {
        LTRY(h, lowered(hi, from_reordered, at));
        v = s.m.bin(at, Bin::And, a, h);
    } else if (hi == Bool::TRUE) {
        LTRY(l, lowered(lo, from_reordered, at));
        v = s.m.bin(at, Bin::Or, a, l);
    } else {
        LTRY(l, lowered(lo, from_reordered, at));
        LTRY(h, lowered(hi, from_reordered, at));
        v = s.m.select(at, a, h, l);
    }
    bools[std::tuple{at, from_reordered, b}] = v;
    return v;
}

R<V> Lower::atom(const Atom& a, std::size_t at) {
    switch (a.kind) {
    case Atom::Kind::Lane: {
        if (auto it = lane_bits.find(a.a); it != lane_bits.end()) return it->second;
        if (auto f = lane_fail.find(a.a); f != lane_fail.end()) return fail(f->second);
        return fail("a lane mask from a carry");
    }
    case Atom::Kind::Uniform: {
        LTRY(val, get(a.a));
        switch (val.kind) {
        case Val::Kind::Bit: return val.v;
        case Val::Kind::I32: {
            V z = s.m.i32(0);
            return s.m.cmp(at, pred::NE, val.v, z);
        }
        default: return fail(val.why);
        }
    }
    case Atom::Kind::Phi: {
        if (auto it = mask_phis.find(a.a); it != mask_phis.end()) return it->second;
        auto pa = phi_at.find(a.a);
        if (pa == phi_at.end()) return fail("a lane-mask join without a phi");
        auto [b, i] = pa->second;
        if (!block[b]) return fail("an unreachable join");
        V v = s.m.phi(*block[b], s.t.i1);
        mask_phis[a.a] = v;
        pending_masks.push_back({v, b, i});
        return v;
    }
    case Atom::Kind::Quad: return s.m.boolean(true);
    case Atom::Kind::QuadLive: return quad_live(a.a);
    case Atom::Kind::Opaque: {
        if (!console_lanes) return fail("an opaque lane mask");
        auto word = [&](Value v) -> R<V> {
            LTRY(val, get(v));
            if (val.kind == Val::Kind::I32) return val.v;
            return fail("an opaque lane mask");
        };
        LTRY(lo, word(a.a));
        std::optional<V> hi;
        if (x->native->wave64) {
            LTRY(h, word(a.b));
            hi = h;
        }
        return lane_bit(at, lo, hi);
    }
    case Atom::Kind::Constant: {
        if (!console_lanes) return fail("a constant lane mask");
        V lo = s.m.i32(static_cast<std::uint32_t>(a.constant));
        V hi = s.m.i32(static_cast<std::uint32_t>(a.constant >> 32));
        return lane_bit(at, lo, hi);
    }
    }
    return fail("an opaque lane mask");
}

std::optional<V> Lower::wave_base() {
    if (!halves) return std::nullopt;
    std::uint32_t slot = *halves;
    if (wave_base_) return wave_base_;
    std::size_t e = s.entry;
    Ty i32t = s.t.i32;
    V lds = s.lds();
    V k = s.m.i32(slot);
    V ptr = s.m.element(e, lds, k);
    V zero = s.m.i32(0);
    s.m.store(e, ptr, zero);
    group_sync(e);
    V lane = s.op(e, "waveGetLaneIndex", Attr::ReadOnly, i32t, 111, std::span<const V>{});
    V first = s.m.cmp(e, pred::EQ, lane, zero);
    V k32 = s.m.i32(32);
    V add = s.m.select(e, first, k32, zero);
    V ptr2 = s.m.element(e, lds, k);
    V old = s.m.atomic(e, Rmw::Add, ptr2, add);
    V base = s.op(e, "waveReadLaneFirst.i32", Attr::NoUnwind, i32t, 118, std::array{old});
    s.flags |= flags::WAVE_OPS;
    wave_base_ = base;
    return base;
}

V Lower::console_thread() {
    std::size_t e = s.entry;
    Ty i32t = s.t.i32;
    V lane = s.op(e, "waveGetLaneIndex", Attr::ReadOnly, i32t, 111, std::span<const V>{});
    if (auto base = wave_base()) return s.m.bin(e, Bin::Add, *base, lane);
    V flat_id = s.op(e, "flattenedThreadIdInGroup.i32", Attr::ReadNone, i32t, 96, std::span<const V>{});
    V first = s.op(e, "waveReadLaneFirst.i32", Attr::NoUnwind, i32t, 118, std::array{flat_id});
    std::uint32_t w = s.wave_size.value_or(32);
    V mask = s.m.i32(~(w - 1));
    V base = s.m.bin(e, Bin::And, first, mask);
    return s.m.bin(e, Bin::Add, base, lane);
}

V Lower::console_lane() {
    if (!exchange) return lane_index();
    if (clane) return *clane;
    std::size_t e = s.entry;
    V f = console_thread();
    V k63 = s.m.i32(63);
    V cl = s.m.bin(e, Bin::And, f, k63);
    s.flags |= flags::WAVE_OPS;
    clane = cl;
    return cl;
}

void Lower::group_sync(std::size_t blk) {
    meets.push_back(ir_block(blk));
    V mode = s.m.i32(MEETING_MODE);
    Ty void_t = s.t.void_;
    s.op(blk, "barrier", Attr::NoDuplicate, void_t, 80, std::array{mode});
}

std::size_t Lower::ir_block(std::size_t blk) const {
    if (blk == cur) return cur_ir;
    for (std::size_t b = 0; b < tail.size(); ++b) {
        if (tail[b] == blk || block[b] == blk) return b;
    }
    return cur_ir;
}

std::pair<V, V> Lower::exchange_halves(std::size_t at, V mine) {
    if (!exchange) {
        V z = s.m.i32(0);
        return {mine, z};
    }
    std::uint32_t slot = std::get<0>(*exchange);
    bool small = std::get<1>(*exchange);
    if (small) {
        V z = s.m.i32(0);
        return {mine, z};
    }
    if (local) {
        V cl = console_lane();
        V k32 = s.m.i32(32);
        V z = s.m.i32(0);
        V upper = s.m.cmp(at, pred::IUGE, cl, k32);
        V lo = s.m.select(at, upper, z, mine);
        V hi = s.m.select(at, upper, mine, z);
        return {lo, hi};
    }
    V pr = exchange_pair(slot);
    V cl = console_lane();
    V five = s.m.i32(5);
    V half = s.m.bin(at, Bin::LShr, cl, five);
    V index = s.m.bin(at, Bin::Add, pr, half);
    V lds = s.lds();
    V ptr = s.m.element(at, lds, index);
    s.m.store(at, ptr, mine);
    group_sync(at);
    V one = s.m.i32(1);
    V k1 = s.m.bin(at, Bin::Add, pr, one);
    V p0 = s.m.element(at, lds, pr);
    V p1 = s.m.element(at, lds, k1);
    V lo = s.m.load(at, p0);
    V hi = s.m.load(at, p1);
    group_sync(at);
    return {lo, hi};
}

V Lower::exchange_pair(std::uint32_t slot) {
    if (pair) return *pair;
    std::size_t e = s.entry;
    V thread = console_thread();
    V six = s.m.i32(6);
    V w = s.m.bin(e, Bin::LShr, thread, six);
    V one = s.m.i32(1);
    V twice = s.m.bin(e, Bin::Shl, w, one);
    V base = s.m.i32(slot);
    V v = s.m.bin(e, Bin::Add, base, twice);
    pair = v;
    return v;
}

R<V> Lower::scc_some(Value scc) {
    auto mi = x->st->scc_some.find(scc);
    if (mi == x->st->scc_some.end()) return fail(LANE_MASK);
    Bool m = mi->second;
    if (!console_lanes || local || (!exchange && halves)) return fail(LANE_MASK);
    std::optional<std::size_t> made_at;
    if (auto d = def_block.find(scc); d != def_block.end()) made_at = d->second;
    std::size_t at;
    if (!made_at) {
        at = s.entry;
    } else if (*made_at == cur_ir) {
        at = cur;
    } else if (tail[*made_at]) {
        at = *tail[*made_at];
    } else {
        return fail("a lane mask written after its use");
    }
    LTRY(bit, boolean(m, at));
    Ty i1t = s.t.i1, i32t = s.t.i32;
    V some = s.op(at, "waveAnyTrue", Attr::NoUnwind, i1t, 113, std::array{bit});
    s.flags |= flags::WAVE_OPS;
    if (!(exchange && !std::get<1>(*exchange))) return some;
    if (made_at && !all_lanes(*made_at)) {
        need(made_at.value_or(0));
        return fail("a lane mask exchanged where not every lane runs");
    }
    some = s.m.cast(at, Cast::ZExt, some, i32t);
    auto [lo, hi] = exchange_halves(at, some);
    V both = s.m.bin(at, Bin::Or, lo, hi);
    V z = s.m.i32(0);
    return s.m.cmp(at, pred::NE, both, z);
}

R<V> Lower::wave_wide(std::size_t b, Bool when) {
    constexpr Why WHY = "a wave-wide branch where not every lane runs";
    if (b >= x->st->wave_any.size() || !x->st->wave_any[b]) return fail("a wave-wide branch on a scalar condition");
    const bool any = *x->st->wave_any[b];
    if (!exchange && !halves && console_lanes && mask_data == MaskData::Console) {
        std::size_t c = cur;
        LTRY(mine, boolean(when, c));
        Ty i1t = s.t.i1;
        s.flags |= flags::WAVE_OPS;
        return s.op(c, any ? "waveAnyTrue" : "waveAllTrue", Attr::NoUnwind, i1t, any ? 113 : 114, std::array{mine});
    }
    if (local || !(exchange && !std::get<1>(*exchange))) return fail(WHY);
    if (!all_lanes(b)) {
        need(b);
        return fail(WHY);
    }
    std::size_t c = cur;
    LTRY(mine, boolean(when, c));
    V set_v;
    if (any) {
        set_v = mine;
    } else {
        V t = s.m.boolean(true);
        set_v = s.m.bin(c, Bin::Xor, mine, t);
    }
    Ty i1t = s.t.i1, i32t = s.t.i32;
    V some = s.op(c, "waveAnyTrue", Attr::NoUnwind, i1t, 113, std::array{set_v});
    s.flags |= flags::WAVE_OPS;
    some = s.m.cast(c, Cast::ZExt, some, i32t);
    auto [lo, hi] = exchange_halves(c, some);
    std::size_t c2 = cur;
    V both = s.m.bin(c2, Bin::Or, lo, hi);
    V z = s.m.i32(0);
    return s.m.cmp(c2, any ? pred::NE : pred::EQ, both, z);
}

bool Lower::all_lanes(std::size_t b) const {
    if (!exchange) return true;
    const auto& all = std::get<2>(*exchange);
    return b < all.size() && all[b];
}

V Lower::lane_bit(std::size_t at, V lo, std::optional<V> hi) {
    s.flags |= flags::WAVE_OPS;
    V lane;
    if (exchange) {
        lane = console_lane();
    } else if (halves) {
        V f = console_thread();
        V k63 = s.m.i32(63);
        lane = s.m.bin(s.entry, Bin::And, f, k63);
    } else {
        lane = s.op(at, "waveGetLaneIndex", Attr::ReadOnly, s.t.i32, 111, std::span<const V>{});
    }
    V k31 = s.m.i32(31);
    V k32 = s.m.i32(32);
    V one = s.m.i32(1);
    V z = s.m.i32(0);
    V word = lo;
    if (hi) {
        V low = s.m.cmp(at, pred::IULT, lane, k32);
        word = s.m.select(at, low, lo, *hi);
    }
    V sh = s.m.bin(at, Bin::And, lane, k31);
    V t = s.m.bin(at, Bin::LShr, word, sh);
    t = s.m.bin(at, Bin::And, t, one);
    return s.m.cmp(at, pred::NE, t, z);
}

R<std::optional<V>> Lower::guard(std::size_t b, std::size_t i) {
    if (unguarded) return std::optional<V>{};
    std::optional<V> g;
    if (auto gb = x->st->guards[b][i]) {
        LTRY(gv, boolean(*gb, cur));
        g = gv;
    }
    LTRY(gn, gone(b));
    if (!gn) return g;
    V stays = gn->stays;
    if (!g) return std::optional<V>{stays};
    if (auto it = live_guards.find(std::pair{cur, *g}); it != live_guards.end()) return std::optional<V>{it->second};
    V both = s.m.bin(cur, Bin::And, *g, stays);
    live_guards[std::pair{cur, *g}] = both;
    return std::optional<V>{both};
}

R<std::optional<Gone>> Lower::gone(std::size_t b) {
    if (b >= inner.size() || !inner[b]) return std::optional<Gone>{};
    return gone_site(*inner[b]);
}

R<std::optional<Gone>> Lower::gone_site(std::size_t k) {
    if (auto it = gone_.find(k); it != gone_.end()) return std::optional<Gone>{it->second};
    const std::size_t site = left[k].block;
    LTRY(around, gone(site));
    if (!tail[site]) return fail("a branch left out that is lowered after its region");
    const std::size_t at = *tail[site];
    auto lm = x->st->left.find(site);
    if (lm == x->st->left.end()) return fail("a branch left out without its lane mask");
    LTRY(leaves0, boolean(lm->second, at));
    V leaves = leaves0;
    if (around) leaves = s.m.bin(at, Bin::Or, leaves, around->leaves);
    V t = s.m.boolean(true);
    V stays = s.m.bin(at, Bin::Xor, leaves, t);
    Ty i1t = s.t.i1;
    V some = s.op(at, "waveAnyTrue", Attr::NoUnwind, i1t, 113, std::array{stays});
    s.flags |= flags::WAVE_OPS;
    const bool whole = every && (*every)[site];
    auto term_at = s.m.term(at);
    const bool ends = left[k].ends && whole && !s.pixel && term_at && term_at->is_br();
    if (ask->contains(site) && gone_slot) {
        const std::uint32_t slot = *gone_slot;
        if (!whole) {
            need(site);
            return fail("a branch left out before a meeting where not every lane runs");
        }
        std::uint32_t group = s.threads ? (*s.threads)[0] * (*s.threads)[1] * (*s.threads)[2] : 0;
        const bool console = group > 64 && group % 64 == 0 && (ends || wavewise->contains(site));
        V own;
        if (gone_own) {
            own = *gone_own;
        } else {
            std::size_t e = s.entry;
            V thread = console_thread();
            V five = s.m.i32(5);
            V w = s.m.bin(e, Bin::LShr, thread, five);
            V base = s.m.i32(slot);
            own = s.m.bin(e, Bin::Add, base, w);
            gone_own = own;
        }
        Ty i32t = s.t.i32;
        V lds = s.lds();
        V mine = s.m.cast(at, Cast::ZExt, some, i32t);
        V ptr = s.m.element(at, lds, own);
        s.m.store(at, ptr, mine);
        group_sync(at);
        V all = s.m.i32(0);
        if (console) {
            V base = s.m.i32(slot);
            V w = s.m.bin(at, Bin::Sub, own, base);
            V one = s.m.i32(1);
            V other = s.m.bin(at, Bin::Xor, w, one);
            other = s.m.bin(at, Bin::Add, base, other);
            for (V kk : {own, other}) {
                V p2 = s.m.element(at, lds, kk);
                V xv = s.m.load(at, p2);
                all = s.m.bin(at, Bin::Or, all, xv);
            }
        } else {
            for (std::uint32_t w = 0; w < (group + 31) / 32; ++w) {
                V kk = s.m.i32(slot + w);
                V p2 = s.m.element(at, lds, kk);
                V xv = s.m.load(at, p2);
                all = s.m.bin(at, Bin::Or, all, xv);
            }
        }
        group_sync(at);
        V z = s.m.i32(0);
        some = s.m.cmp(at, pred::NE, all, z);
    }
    V gone_v = s.m.bin(at, Bin::Xor, some, t);
    if (around && !around->ended) gone_v = s.m.bin(at, Bin::Or, gone_v, around->gone);
    V live = s.m.bin(at, Bin::Xor, gone_v, t);
    if (ends) {
        auto term2 = s.m.term(at);
        if (term2 && term2->is_br()) {
            std::size_t next = term2->t;
            std::size_t end = s.m.new_block();
            s.m.terminate(end, Term::ret());
            s.m.terminate(at, Term::cond_br(gone_v, end, next));
            V f = s.m.boolean(false);
            Gone r{f, t, leaves, stays, true};
            gone_[k] = r;
            return std::optional<Gone>{r};
        }
    }
    Gone r{gone_v, live, leaves, stays, false};
    gone_[k] = r;
    return std::optional<Gone>{r};
}

void Lower::open_span(V live) {
    if (span) return;
    std::size_t then = s.m.new_block();
    std::size_t join = s.m.new_block();
    s.m.terminate(cur, Term::cond_br(live, then, join));
    span = Span{cur, join, {}};
    cur = then;
}

void Lower::close_span() {
    if (!span) return;
    Span sp = std::move(*span);
    span.reset();
    std::size_t tl = cur;
    s.m.terminate(tl, Term::br(sp.join));
    cur = sp.join;
    for (const auto& [v, other] : sp.written) {
        auto it = vals.find(v);
        if (it == vals.end() || it->second.kind == Val::Kind::Missing) continue;
        V inside = it->second.v;
        Ty ty = s.m.type_of(inside);
        V phi = s.m.phi(sp.join, ty);
        s.m.set_phi(phi, {{inside, tl}, {other, sp.head}});
        Val val = it->second.kind == Val::Kind::Bit ? Val::bit(phi) : Val::i32(phi);
        vals[v] = val;
        floats.erase(v);
    }
}

R<void> Lower::spanned(const Inst& inst, V live, const std::function<R<void>()>& lower_fn) {
    open_span(live);
    std::vector<std::tuple<Value, Reg, std::optional<V>>> others;
    for (const auto& [reg, fresh] : inst.writes) {
        std::optional<Value> old;
        if (reg.is_v()) old = inst.read(reg);
        std::optional<V> kept_v;
        if (old) {
            for (const auto& w : span->written) {
                if (w.first == *old) {
                    kept_v = w.second;
                    break;
                }
            }
            if (!kept_v) {
                if (auto it = vals.find(*old); it != vals.end() && it->second.kind == Val::Kind::I32) kept_v = it->second.v;
            }
        }
        others.push_back({fresh, reg, kept_v});
    }
    const std::size_t n_meets = meets.size();
    R<void> r = lower_fn();
    if (meets.size() != n_meets) return fail("a meeting inside a load that a wave with no lane left skips");
    for (const auto& [fresh, reg, kept_v] : others) {
        auto it = vals.find(fresh);
        if (it == vals.end()) continue;
        V other;
        if (it->second.kind == Val::Kind::Bit) {
            other = s.m.boolean(false);
        } else if (it->second.kind == Val::Kind::I32) {
            other = kept_v ? *kept_v : s.m.i32(0);
        } else {
            continue;
        }
        if (span) span->written.push_back({fresh, other});
    }
    return r;
}

RS<void> Lower::settle_left() {
    if (left.empty()) return {};
    const Program& p = *x->p;
    auto offset = [&](std::size_t b) { return p.blocks[b].insts.empty() ? p.blocks[b].offset : p.blocks[b].insts.back().machine.offset; };
    for (const auto& site : left) {
        bool woken = false;
        for (const auto& [xb, i] : x->st->revived) {
            if (!site.region[xb]) continue;
            bool in_section = false;
            if (auto sb = sections.find(xb); sb != sections.end()) {
                for (const auto& [start, sec] : sb->second) {
                    if (i >= start && i < sec.end) {
                        in_section = true;
                        break;
                    }
                }
            }
            if (!in_section) {
                woken = true;
                break;
            }
        }
        if (woken || x->st->leaks.contains(site.block)) {
            return std::unexpected(unsupported(offset(site.block), "a branch left out whose region wakes lanes it had masked"));
        }
    }
    std::vector<std::size_t> more;
    for (;;) {
        std::size_t before = more.size();
        for (std::size_t k = 0; k < left.size(); ++k) {
            const auto& site = left[k];
            if (!gone_.contains(k) || ask->contains(site.block) || std::ranges::find(more, site.block) != more.end()) continue;
            bool m = std::ranges::any_of(meets, [&](std::size_t mm) { return site.region[mm]; }) ||
                     std::ranges::any_of(more, [&](std::size_t mm) { return site.region[mm]; });
            if (m) more.push_back(site.block);
        }
        if (more.size() == before) break;
    }
    std::vector<std::size_t> held;
    for (std::size_t k = 0; k < left.size(); ++k) {
        if (gone_.contains(k) && alone(k) && !steady(k, more)) held.push_back(left[k].block);
    }
    if (!more.empty() || !held.empty()) {
        Stop st;
        st.kind = Stop::Kind::Ask;
        st.sites = std::move(more);
        st.held = std::move(held);
        return std::unexpected(std::move(st));
    }
    std::uint32_t group = s.threads ? (*s.threads)[0] * (*s.threads)[1] * (*s.threads)[2] : 0;
    std::vector<std::size_t> own;
    for (std::size_t k = 0; k < left.size(); ++k) {
        std::size_t site = left[k].block;
        if (group > 64 && group % 64 == 0 && gone_.contains(k) && ask->contains(site) && !wavewise->contains(site) &&
            steady(k, {})) {
            own.push_back(site);
        }
    }
    if (own.empty()) return {};
    Stop st;
    st.kind = Stop::Kind::Ask;
    st.own = std::move(own);
    return std::unexpected(std::move(st));
}

bool Lower::alone(std::size_t k) const { return !console_lanes && !together->contains(left[k].block); }

bool Lower::steady(std::size_t k, std::span<const std::size_t> more) const {
    const Program& p = *x->p;
    const std::size_t n = p.blocks.size();
    const auto& site = left[k];
    const auto& ex = p.blocks[site.block].exit;
    if (ex.kind != ir::Exit::Kind::Jump) return false;
    const std::size_t first = ex.taken;
    std::vector<std::size_t> ms;
    for (std::size_t m : meets) {
        if (site.region[m]) ms.push_back(m);
    }
    for (std::size_t m : more) {
        if (site.region[m]) ms.push_back(m);
    }
    for (std::size_t m : ms) {
        {
            std::vector<bool> seen(n, false);
            std::vector<std::size_t> stack;
            for (std::size_t sx : p.blocks[m].exit.successors()) stack.push_back(sx);
            while (!stack.empty()) {
                std::size_t xb = stack.back();
                stack.pop_back();
                if (xb == m) return false;
                if (seen[xb] || !site.region[xb]) continue;
                seen[xb] = true;
                for (std::size_t sx : p.blocks[xb].exit.successors()) stack.push_back(sx);
            }
        }
        std::vector<bool> seen(n, false);
        std::vector<std::size_t> stack{first};
        while (!stack.empty()) {
            std::size_t xb = stack.back();
            stack.pop_back();
            if (xb == m || seen[xb]) continue;
            if (!site.region[xb] || p.blocks[xb].exit.successors().empty()) return false;
            seen[xb] = true;
            for (std::size_t sx : p.blocks[xb].exit.successors()) stack.push_back(sx);
        }
    }
    return true;
}

}  // namespace larp::shader::emit::lower
