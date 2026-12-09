// Lower: one instruction, values made of scalars, meetings and the uniform test.
#include <algorithm>

#include "emit/lower.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"
#include "larp/shader/spill.hpp"

namespace larp::shader::emit::lower {

using gfx10::NULL_CODE;

RS<void> Lower::inst(std::size_t b, std::size_t i) {
    const Inst& in = x->p->blocks[b].insts[i];
    const std::size_t offset = in.machine.offset;
    cur_inst = i;
    const std::string_view name = in.name();
    cur_site = {b, i};
    local_ok = name.starts_with("s_bcnt1_i32_") || name.starts_with("s_ff1_i32_") || name.starts_with("v_mbcnt_");
    switch (mask_data) {
    case MaskData::Console: mask_ok = true; break;
    case MaskData::Host:
        mask_ok = name.starts_with("s_bcnt1_i32_") || name.starts_with("s_ff1_i32_") || name.starts_with("v_mbcnt_") ||
                  name == "s_cmp_eq_u32" || name == "s_cmp_lg_u32" || name == "s_cmp_eq_u64" || name == "s_cmp_lg_u64";
        break;
    case MaskData::None: mask_ok = uniform_test(in); break;
    }
    const bool is_exp = std::holds_alternative<gfx10::fields::Exp>(in.fields);
    const bool is_flat = std::holds_alternative<gfx10::fields::Flat>(in.fields);
    const bool is_ds = std::holds_alternative<gfx10::fields::Ds>(in.fields);
    const bool is_smem = std::holds_alternative<gfx10::fields::Smem>(in.fields);
    const bool is_buffer = std::holds_alternative<gfx10::fields::Buffer>(in.fields);
    const bool is_image = std::holds_alternative<gfx10::fields::Image>(in.fields);
    const bool effect = is_exp || (is_flat && !name.starts_with("global_load_")) || name.find("store") != std::string_view::npos ||
                        name.find("atomic") != std::string_view::npos || name == "s_barrier" ||
                        (is_ds && !(name.starts_with("ds_read") || name.starts_with("ds_swizzle") ||
                                    name.find("permute") != std::string_view::npos));
    bool load = false;
    if (!left.empty() && !effect) {
        if (is_smem || is_buffer || is_image) load = true;
        else if (is_flat) load = name.starts_with("global_load_");
        else if (is_ds) load = name.starts_with("ds_read");
    }
    std::optional<V> live;
    if (load) {
        auto gn = gone(b);
        if (!gn) return std::unexpected(unsupported(offset, gn.error()));
        if (*gn && !(*gn)->ended) live = (*gn)->live;
    }
    bool lds_barrier = split_lds && is_ds && !(name.starts_with("ds_swizzle") || name.find("permute") != std::string_view::npos) &&
                       (!lds_meet || lds_meet->first[b]);
    if (lds_barrier) {
        const bool l = lds_left.reads.contains(std::pair{b, i});
        lds_counts[l ? 1 : 0] += 1;
        lds_barrier = !l;
    }
    if (!live || lds_barrier) close_span();
    if (lds_barrier) {
        meets.push_back(b);
        V mode = s.m.i32(MEETING_MODE);
        Ty void_t = s.t.void_;
        s.op(cur, "barrier", Attr::NoDuplicate, void_t, 80, std::array{mode});
    }
    const bool atomic_fence =
        (name.starts_with("buffer_atomic") || name.starts_with("global_atomic"));
    if (live) {
        if (atomic_fence && spill::is_spilled(*x->native) && bvh_fences_enabled()) memory_fence();
        R<void> r;
        if (is_image && name.starts_with("image_bvh")) {
            auto rb = spanned(in, *live, [&]() { return bvh(in, b, i); });
            if (!rb) return std::unexpected(unsupported(offset, rb.error()));
            return {};
        } else if (is_smem) {
            r = spanned(in, *live, [&]() { return smem(in, Site{b, i}); });
        } else if (is_image) {
            r = spanned(in, *live, [&]() { return image(in, b, i); });
        } else if (is_buffer) {
            r = spanned(in, *live, [&]() { return buffer(in, b, i); });
        } else if (is_ds) {
            r = spanned(in, *live, [&]() { return ds(in, b, i); });
        } else {
            r = spanned(in, *live, [&]() { return flat(in, b, i); });
        }
        if (!r) {
            for (const auto& [reg, v] : in.writes) {
                vals[v] = Val::missing(r.error());
                floats.erase(v);
            }
        }
        return {};
    }
    if (auto syn = sites::Synthetic::of(in.machine)) {
        auto r = synthetic(in, b, i, *syn);
        if (!r) return std::unexpected(unsupported(offset, r.error()));
        return {};
    }
    if (atomic_fence && spill::is_spilled(*x->native) && bvh_fences_enabled()) memory_fence();
    bool counts_here = false;
    if (name == "s_barrier" && mesh_counts && mesh_counts->first == b) {
        const auto& insts = x->p->blocks[b].insts;
        auto it = std::ranges::find_if(insts, [](const Inst& q) { return q.name() == "s_barrier"; });
        counts_here = it != insts.end() && static_cast<std::size_t>(it - insts.begin()) == i;
    }
    R<void> r;
    if (made_of.evals.contains(std::pair{b, i})) {
        r = make(in, b, i);
    } else if (std::holds_alternative<gfx10::fields::Sop>(in.fields)) {
        r = sop(in);
    } else if (const auto* sp = std::get_if<gfx10::fields::Sopp>(&in.fields)) {
        if (name == "s_sendmsg" && (sp->imm & 0xF) == GS_ALLOC_REQ) {
            r = mesh_request(in);
        } else if (name == "s_barrier" && no_barrier.contains(b)) {
            r = {};
        } else if (name == "s_barrier") {
            std::uint32_t mode = writes_uavs ? (1 | 2 | 8) : (1 | 8);
            meets.push_back(b);
            V mv = s.m.i32(mode);
            Ty void_t = s.t.void_;
            s.op(cur, "barrier", Attr::NoDuplicate, void_t, 80, std::array{mv});
            r = {};
        } else {
            r = {};
        }
    } else if (is_smem) {
        r = smem(in, Site{b, i});
    } else if (std::holds_alternative<gfx10::Valu>(in.fields)) {
        r = name.starts_with("v_interp_") ? interp(in, Site{b, i}) : valu(in, b, i);
    } else if (std::holds_alternative<gfx10::fields::Vintrp>(in.fields)) {
        r = interp(in, Site{b, i});
    } else if (is_image && name.starts_with("image_bvh")) {
        auto rb = bvh(in, b, i);
        if (!rb) return std::unexpected(unsupported(offset, rb.error()));
        return {};
    } else if (is_image) {
        r = image(in, b, i);
    } else if (is_buffer) {
        r = buffer(in, b, i);
    } else if (is_exp) {
        r = export_(b, i);
    } else if (is_ds) {
        r = ds(in, b, i);
    } else if (is_flat && name.starts_with("global_")) {
        r = flat(in, b, i);
    } else {
        r = fail("flat memory");
    }
    if (counts_here && r) {
        V mode = s.m.i32(1 | 8);
        Ty void_t = s.t.void_;
        s.op(cur, "barrier", Attr::NoDuplicate, void_t, 80, std::array{mode});
        mesh_counts_now();
    }
    if (r) return {};
    if (effect) return std::unexpected(unsupported(offset, r.error()));
    for (const auto& [reg, v] : in.writes) {
        vals[v] = Val::missing(r.error());
        floats.erase(v);
    }
    return {};
}

R<void> Lower::make(const Inst& in, std::size_t b, std::size_t i) {
    LTRY(g, guard(b, i));
    std::vector<std::uint8_t> operands;
    if (const auto* v = std::get_if<gfx10::Valu>(&in.fields)) {
        for (const Operand& op : v->src) {
            if (op.kind == Operand::Kind::Vector) operands.push_back(op.code);
        }
    } else if (const auto* bf = std::get_if<gfx10::fields::Buffer>(&in.fields)) {
        if (bf->addr.kind == Operand::Kind::Vector && (bf->offen || bf->idxen)) {
            for (std::uint32_t r = bf->addr.code; r < std::uint32_t{bf->addr.code} + bf->addr.dwords; ++r) {
                operands.push_back(static_cast<std::uint8_t>(r));
            }
        }
    } else if (const auto* im = std::get_if<gfx10::fields::Image>(&in.fields)) {
        for (const Operand& op : im->addr) {
            if (op.kind == Operand::Kind::Vector) {
                for (std::uint32_t r = op.code; r < std::uint32_t{op.code} + op.dwords; ++r) {
                    operands.push_back(static_cast<std::uint8_t>(r));
                }
            }
        }
    }
    std::vector<std::tuple<Value, std::optional<Val>, std::optional<V>>> own;
    for (std::uint8_t reg : operands) {
        auto y = in.read(Reg::v(reg));
        if (!y) continue;
        auto m = made.find(*y);
        if (m == made.end()) continue;
        if (std::ranges::any_of(own, [&](const auto& o) { return std::get<0>(o) == *y; })) continue;
        std::optional<Val> prev_val;
        if (auto it = vals.find(*y); it != vals.end()) prev_val = it->second;
        vals[*y] = Val::i32(m->second);
        std::optional<V> prev_float;
        if (auto it = floats.find(*y); it != floats.end()) {
            prev_float = it->second;
            floats.erase(it);
        }
        own.push_back({*y, prev_val, prev_float});
    }
    unguarded = true;
    R<void> r;
    if (std::holds_alternative<gfx10::Valu>(in.fields)) r = valu(in, b, i);
    else if (std::holds_alternative<gfx10::fields::Image>(in.fields)) r = image(in, b, i);
    else r = buffer(in, b, i);
    unguarded = false;
    for (const auto& [y, val, fl] : own) {
        if (val) vals[y] = *val;
        else vals.erase(y);
        if (fl) floats[y] = *fl;
        else floats.erase(y);
    }
    if (!r) return r;
    for (const auto& [reg, w] : in.writes) {
        auto it = vals.find(w);
        if (it == vals.end() || it->second.kind != Val::Kind::I32) return fail("a value made of scalars without a number");
        V xv = it->second.v;
        made[w] = xv;
        if (g) {
            auto o = in.read(reg);
            const bool read = o && read_phis.contains(*o);
            std::optional<V> got;
            if (o) {
                auto rr = i32_of(*o);
                if (rr) got = *rr;
            }
            V old = got ? *got : s.m.i32(0);
            if (o && !read) read_phis.erase(*o);
            V v = s.m.select(cur, *g, xv, old);
            vals[w] = Val::i32(v);
            floats.erase(w);
        }
    }
    return {};
}

void Lower::lds_meeting() {
    meets.push_back(cur_ir);
    V mode = s.m.i32(MEETING_MODE);
    Ty void_t = s.t.void_;
    s.op(cur, "barrier", Attr::NoDuplicate, void_t, 80, std::array{mode});
}

void Lower::memory_fence() {
    V mode = s.m.i32(2);
    Ty void_t = s.t.void_;
    s.op(cur, "barrier", Attr::NoDuplicate, void_t, 80, std::array{mode});
}

bool Lower::dead(Value v, std::vector<Value>& seen) const {
    if (stale.contains(v)) return true;
    const auto& st = *x->st;
    if (mask_data != MaskData::Console && (st.masks.contains(v) || st.highs.contains(v))) return true;
    auto pa = phi_at.find(v);
    if (pa == phi_at.end()) return false;
    if (std::ranges::find(seen, v) != seen.end()) return true;
    seen.push_back(v);
    auto [b, i] = pa->second;
    for (Value a : x->p->blocks[b].phis[i].args) {
        if (!dead(a, seen)) return false;
    }
    return true;
}

bool Lower::uniform_test(const Inst& in) const {
    const Program& p = *x->p;
    auto writer = [&](Value v) -> const Inst* {
        auto d = def_block.find(v);
        if (d == def_block.end()) return nullptr;
        for (const Inst& q : p.blocks[d->second].insts) {
            if (std::ranges::any_of(q.writes, [&](const auto& w) { return w.second == v; })) return &q;
        }
        return nullptr;
    };
    auto scalar = [](const Inst& q, const Operand& op) -> std::optional<Value> {
        if (op.kind == Operand::Kind::Scalar && op.code != NULL_CODE && op.code != EXEC) return q.read(Reg::s(op.code));
        return std::nullopt;
    };
    if (!in.name().starts_with("s_bcnt1_i32_")) return false;
    const auto* sp = std::get_if<gfx10::fields::Sop>(&in.fields);
    if (!sp || sp->src.empty()) return false;
    auto xv = scalar(in, sp->src[0]);
    if (!xv) return false;
    const Inst* xr = writer(*xv);
    if (!xr) return false;
    const auto* xs = std::get_if<gfx10::fields::Sop>(&xr->fields);
    if (!xs) return false;
    if (!(xr->name() == "s_xor_b64" || xr->name() == "s_xor_b32") ||
        !std::ranges::any_of(xs->src, [](const Operand& o) { return o.kind == Operand::Kind::Scalar && o.code == EXEC; })) {
        return false;
    }
    const Inst* cmp = nullptr;
    for (const Operand& o : xs->src) {
        if (auto v = scalar(*xr, o)) {
            cmp = writer(*v);
            break;
        }
    }
    if (!cmp) return false;
    const auto* f = std::get_if<gfx10::Valu>(&cmp->fields);
    if (!f) return false;
    if (!(cmp->name() == "v_cmp_eq_u32" || cmp->name() == "v_cmp_eq_i32") || f->sdwa || f->dpp) return false;
    std::optional<Value> lanes;
    for (const Operand& o : f->src) {
        if (o.kind == Operand::Kind::Vector) {
            lanes = cmp->read(Reg::v(o.code));
            break;
        }
    }
    const Inst* first = nullptr;
    for (const Operand& o : f->src) {
        if (auto v = scalar(*cmp, o)) {
            first = writer(*v);
            break;
        }
    }
    if (!lanes || !first || first->name() != "v_readfirstlane_b32") return false;
    const auto* gv = std::get_if<gfx10::Valu>(&first->fields);
    if (!gv || gv->src.empty() || gv->src[0].kind != Operand::Kind::Vector) return false;
    return first->read(Reg::v(gv->src[0].code)) == lanes;
}

bool Lower::is_mask(std::optional<Value> v) const { return v && x->st->masks.contains(*v); }

}  // namespace larp::shader::emit::lower
