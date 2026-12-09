// Lower: LDS (thread-group shared memory), ds_swizzle and ds_bpermute.
#include <string>

#include "emit/lower.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

namespace {

std::uint32_t ds_width(std::string_view n) {
    auto last = n.substr(n.rfind('_') == std::string_view::npos ? 0 : n.rfind('_') + 1);
    if (last == "b64") return 2;
    if (last == "b96") return 3;
    if (last == "b128") return 4;
    return 1;
}

std::string_view trim_end(std::string_view s, std::string_view suffix) {
    while (s.ends_with(suffix)) s.remove_suffix(suffix.size());
    return s;
}

}  // namespace

R<void> Lower::ds(const Inst& inst, std::size_t b, std::size_t i) {
    const auto& f = std::get<gfx10::fields::Ds>(inst.fields);
    if (f.gds) return fail("GDS");
    const std::string_view name = inst.name();
    LTRY(guard_v, guard(b, i));
    const std::optional<V> g = guard_v;
    const std::size_t c = cur;
    const std::uint32_t offset = std::uint32_t{f.offset0} | std::uint32_t{f.offset1} << 8;
    std::optional<std::uint8_t> dst_reg;
    if (f.dst && f.dst->kind == Operand::Kind::Vector) dst_reg = f.dst->code;

    if (name == "ds_swizzle_b32") {
        const bool quad = quad_swizzle(offset);
        const bool mesh_quad = s.mesh.has_value() && quad;
        if (!mesh_quad) LTRY_DO(cross_lane(quad));
        if (!f.addr) return fail("a swizzle source");
        LTRY(xs, vgprs(inst, *f.addr, 1));
        V xv = xs[0];
        if (g && rules.swizzle_exec) {
            V z = s.m.i32(0);
            xv = s.m.select(c, *g, xv, z);
        }
        if (s.pixel && quad) {
            std::array<std::uint32_t, 4> pick{};
            for (std::uint32_t p = 0; p < 4; ++p) {
                if (offset & 0x8000) {
                    pick[p] = (offset >> (2 * p)) & 3;
                } else {
                    std::uint32_t a = offset & 3, o = (offset >> 5) & 3, xr = (offset >> 10) & 3;
                    pick[p] = ((p & a) | o) ^ xr;
                }
            }
            V r = quad_read(xv, pick);
            if (!dst_reg) return fail("a swizzle result");
            write(inst, Reg::v(*dst_reg), r, g);
            return {};
        }
        V lane = lane_index();
        V srcv;
        if (offset & 0x8000) {
            V three = s.m.i32(3);
            V one = s.m.i32(1);
            V sel = s.m.bin(c, Bin::And, lane, three);
            V sh = s.m.bin(c, Bin::Shl, sel, one);
            V pattern = s.m.i32(offset & 0xFF);
            V pk = s.m.bin(c, Bin::LShr, pattern, sh);
            pk = s.m.bin(c, Bin::And, pk, three);
            V not3 = s.m.i32(~3u);
            V base = s.m.bin(c, Bin::And, lane, not3);
            srcv = s.m.bin(c, Bin::Or, base, pk);
        } else {
            V a = s.m.i32((offset & 0x1F) | ~0x1Fu);
            V o = s.m.i32((offset >> 5) & 0x1F);
            V xr = s.m.i32((offset >> 10) & 0x1F);
            V t = s.m.bin(c, Bin::And, lane, a);
            t = s.m.bin(c, Bin::Or, t, o);
            srcv = s.m.bin(c, Bin::Xor, t, xr);
        }
        V r = mesh_quad ? quad_pick(xv, srcv) : read_lane(xv, srcv);
        if (!dst_reg) return fail("a swizzle result");
        write(inst, Reg::v(*dst_reg), r, g);
        return {};
    }
    if (name == "ds_bpermute_b32") {
        LTRY_DO(cross_lane(false));
        if (!f.addr) return fail("a permute address");
        LTRY(ats, vgprs(inst, *f.addr, 1));
        if (f.data.empty()) return fail("a permute source");
        LTRY(xs, vgprs(inst, f.data[0], 1));
        V at = ats[0];
        V xv = xs[0];
        V o = s.m.i32(offset);
        at = s.m.bin(c, Bin::Add, at, o);
        V two = s.m.i32(2);
        V srcv = s.m.bin(c, Bin::LShr, at, two);
        V k31 = s.m.i32(31);
        srcv = s.m.bin(c, Bin::And, srcv, k31);
        if (wave_lanes() == 64) {
            V lane = lane_index();
            V k32 = s.m.i32(32);
            V half = s.m.bin(c, Bin::And, lane, k32);
            srcv = s.m.bin(c, Bin::Or, srcv, half);
        }
        if (g) {
            V z = s.m.i32(0);
            xv = s.m.select(c, *g, xv, z);
        }
        V r = read_lane(xv, srcv);
        if (!dst_reg) return fail("a permute result");
        write(inst, Reg::v(*dst_reg), r, g);
        return {};
    }
    if (s.lds_dwords == 0) return fail("LDS the program does not allocate");
    if (!f.addr) return fail("an LDS address");
    LTRY(as, vgprs(inst, *f.addr, 1));
    const V a = as[0];
    std::optional<V> idle;
    if (g && mode_on(Mode::IdleLdsReads) && name.starts_with("ds_read")) idle = g;
    auto dword = [&](std::uint32_t bytes) -> V {
        std::size_t cc = cur;
        V o = s.m.i32(bytes);
        V at = s.m.bin(cc, Bin::Add, a, o);
        V two = s.m.i32(2);
        V index = s.m.bin(cc, Bin::LShr, at, two);
        if (idle) {
            V z = s.m.i32(0);
            index = s.m.select(cc, *idle, index, z);
        }
        V lds = s.lds();
        return s.m.element(cc, lds, index);
    };
    auto pair_of = [&](std::string_view n) -> std::vector<std::pair<std::uint32_t, std::uint32_t>> {
        std::uint32_t w = ds_width(n);
        std::uint32_t scale = 4 * w * (n.find("st64") != std::string_view::npos ? 64 : 1);
        return {{std::uint32_t{f.offset0} * scale, w}, {std::uint32_t{f.offset1} * scale, w}};
    };
    const std::string_view base = trim_end(trim_end(name, "_hi"), "_d16");
    std::optional<std::uint32_t> sub;
    if (base == "ds_read_u8" || base == "ds_read_i8" || base == "ds_write_b8") sub = 8;
    else if (base == "ds_read_u16" || base == "ds_read_i16" || base == "ds_write_b16") sub = 16;
    if (sub && !(base == name || (name.ends_with("_d16") && base.starts_with("ds_read")) || name.ends_with("_d16_hi"))) sub.reset();
    if (sub) {
        const std::uint32_t bits = *sub;
        V p = dword(offset);
        V o = s.m.i32(offset);
        V at = s.m.bin(c, Bin::Add, a, o);
        V three = s.m.i32(3);
        V byte = s.m.bin(c, Bin::And, at, three);
        V sh = s.m.bin(c, Bin::Shl, byte, three);
        V mask = s.m.i32((1u << bits) - 1);
        if (name.starts_with("ds_read")) {
            if (!dst_reg) return fail("an LDS read result");
            const std::uint8_t reg = *dst_reg;
            V w = s.m.load(c, p);
            V xv = s.m.bin(c, Bin::LShr, w, sh);
            if (base.find("_i") != std::string_view::npos) {
                V k = s.m.i32(32 - bits);
                xv = s.m.bin(c, Bin::Shl, xv, k);
                xv = s.m.bin(c, Bin::AShr, xv, k);
            } else {
                xv = s.m.bin(c, Bin::And, xv, mask);
            }
            if (base != name) {
                V old;
                if (auto v = inst.read(Reg::v(reg))) {
                    LTRY(ov, i32_of(*v));
                    old = ov;
                } else {
                    old = s.m.i32(0);
                }
                V half = s.m.i32(0xFFFF);
                xv = s.m.bin(c, Bin::And, xv, half);
                V keep;
                if (name.ends_with("_hi")) {
                    V k16 = s.m.i32(16);
                    xv = s.m.bin(c, Bin::Shl, xv, k16);
                    keep = half;
                } else {
                    keep = s.m.i32(0xFFFF0000u);
                }
                old = s.m.bin(c, Bin::And, old, keep);
                xv = s.m.bin(c, Bin::Or, old, xv);
            }
            write(inst, Reg::v(reg), xv, g);
        } else {
            if (f.data.empty()) return fail("an LDS write");
            LTRY(xs, vgprs(inst, f.data[0], 1));
            V xv = xs[0];
            if (name != base) {
                V k16 = s.m.i32(16);
                xv = s.m.bin(c, Bin::LShr, xv, k16);
            }
            xv = s.m.bin(c, Bin::And, xv, mask);
            xv = s.m.bin(c, Bin::Shl, xv, sh);
            V m = s.m.bin(c, Bin::Shl, mask, sh);
            V ones = s.m.i32(UINT32_MAX);
            V keep = s.m.bin(c, Bin::Xor, m, ones);
            auto atg = begin_guarded(g);
            s.m.atomic(cur, Rmw::And, p, keep);
            s.m.atomic(cur, Rmw::Or, p, xv);
            end_guarded(atg, {});
        }
        return {};
    }
    auto whole = [](std::string_view rest) { return rest == "_b32" || rest == "_b64" || rest == "_b96" || rest == "_b128"; };
    if (name.starts_with("ds_read")) {
        std::string_view rest = name.substr(7);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> elements;
        if (rest.starts_with('2')) elements = pair_of(name);
        else if (whole(rest)) elements = {{offset, ds_width(name)}};
        else return fail("an LDS read of bytes or halves");
        if (!dst_reg) return fail("an LDS read result");
        const std::uint8_t reg = *dst_reg;
        std::uint8_t n = 0;
        for (auto [off, w] : elements) {
            for (std::uint32_t k = 0; k < w; ++k) {
                V p = dword(off + 4 * k);
                V xv = s.m.load(cur, p);
                write(inst, Reg::v(static_cast<std::uint8_t>(reg + n)), xv, g);
                ++n;
            }
        }
        return {};
    }
    if (name.starts_with("ds_write")) {
        std::string_view rest = name.substr(8);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> elements;
        if (rest.starts_with('2')) elements = pair_of(name);
        else if (whole(rest)) elements = {{offset, ds_width(name)}};
        else return fail("an LDS write of bytes or halves");
        if (auto init = first_thread_init(b, i, f.addr ? &*f.addr : nullptr, f.data, elements)) {
            auto atg = begin_guarded(init->first);
            for (auto [bytes, k] : init->second) {
                V index = s.m.i32(bytes / 4);
                V xv = s.m.i32(k);
                V lds = s.lds();
                V ptr = s.m.element(cur, lds, index);
                s.m.store(cur, ptr, xv);
            }
            end_guarded(atg, {});
            return {};
        }
        std::vector<std::pair<std::uint32_t, V>> stores;
        for (std::size_t e = 0; e < elements.size(); ++e) {
            auto [off, w] = elements[e];
            if (e >= f.data.size()) return fail("an LDS write");
            LTRY(vs, vgprs(inst, f.data[e], static_cast<std::uint8_t>(w)));
            for (std::size_t k = 0; k < vs.size(); ++k) stores.push_back({off + 4 * static_cast<std::uint32_t>(k), vs[k]});
        }
        auto atg = begin_guarded(g);
        for (auto [off, xv] : stores) {
            V p = dword(off);
            s.m.store(cur, p, xv);
        }
        end_guarded(atg, {});
        return {};
    }
    if (!name.starts_with("ds_")) return fail("an LDS operation");
    std::string op{name.substr(3)};
    if (auto pos = op.find("_rtn"); pos != std::string::npos) op.erase(pos, 4);
    std::optional<Rmw> rmw;
    if (op == "add_u32") rmw = Rmw::Add;
    else if (op == "sub_u32") rmw = Rmw::Sub;
    else if (op == "and_b32") rmw = Rmw::And;
    else if (op == "or_b32") rmw = Rmw::Or;
    else if (op == "xor_b32") rmw = Rmw::Xor;
    else if (op == "min_i32") rmw = Rmw::Min;
    else if (op == "max_i32") rmw = Rmw::Max;
    else if (op == "min_u32") rmw = Rmw::UMin;
    else if (op == "max_u32") rmw = Rmw::UMax;
    else if (op == "wrxchg_b32") rmw = Rmw::Xchg;
    else if (op == "cmpst_b32" || op == "max_f32" || op == "min_f32") rmw.reset();
    else return fail("an LDS operation");
    if (f.data.empty()) return fail("an LDS atomic");
    LTRY(v0s, vgprs(inst, f.data[0], 1));
    const V v0 = v0s[0];
    std::optional<V> v1;
    if (f.data.size() > 1) {
        LTRY(v1s, vgprs(inst, f.data[1], 1));
        v1 = v1s[0];
    }
    std::optional<Value> old_v;
    if (dst_reg) old_v = inst.read(Reg::v(*dst_reg));
    V outside;
    if (old_v) {
        auto r = i32_of(*old_v);
        V z = s.m.i32(0);
        outside = r ? *r : z;
    } else {
        outside = s.m.i32(0);
    }
    V p = dword(offset);
    if (op == "max_f32" || op == "min_f32") {
        auto atg = begin_guarded(g);
        V r = lds_float_min_max(p, v0, op == "max_f32");
        std::array<std::pair<V, V>, 1> vals1{std::pair{r, outside}};
        r = end_guarded(atg, vals1)[0];
        if (dst_reg) write(inst, Reg::v(*dst_reg), r, std::nullopt);
        return {};
    }
    auto atg = begin_guarded(g);
    V r;
    if (rmw && *rmw == Rmw::Add && by_hash::current_lowering().exchanged_adds) {
        r = lds_exchanged_add(p, v0);
    } else if (rmw) {
        r = s.m.atomic(cur, *rmw, p, v0);
    } else {
        if (!v1) return fail("an LDS compare");
        r = s.m.cmpxchg(cur, p, v0, *v1);
    }
    std::array<std::pair<V, V>, 1> vals1{std::pair{r, outside}};
    r = end_guarded(atg, vals1)[0];
    if (dst_reg) write(inst, Reg::v(*dst_reg), r, std::nullopt);
    return {};
}

V Lower::lds_exchanged_add(V p, V data) {
    std::size_t pre = cur;
    V init = s.m.load(pre, p);
    std::size_t lp = s.m.new_block();
    std::size_t ex = s.m.new_block();
    s.m.terminate(pre, Term::br(lp));
    Ty i32t = s.t.i32;
    V old = s.m.phi(lp, i32t);
    V fresh = s.m.bin(lp, Bin::Add, old, data);
    V prev = s.m.cmpxchg(lp, p, old, fresh);
    V done = s.m.cmp(lp, pred::EQ, prev, old);
    s.m.set_phi(old, {{init, pre}, {prev, lp}});
    s.m.terminate(lp, Term::cond_br(done, ex, lp));
    cur = ex;
    return old;
}

V Lower::lds_float_min_max(V p, V data, bool max) {
    std::size_t pre = cur;
    V init = s.m.load(pre, p);
    std::size_t lp = s.m.new_block();
    std::size_t ex = s.m.new_block();
    s.m.terminate(pre, Term::br(lp));
    Ty i32t = s.t.i32;
    V old = s.m.phi(lp, i32t);
    cur = lp;
    V fresh = lds_float_pick(old, data, max);
    V prev = s.m.cmpxchg(lp, p, old, fresh);
    V done = s.m.cmp(lp, pred::EQ, prev, old);
    s.m.set_phi(old, {{init, pre}, {prev, lp}});
    s.m.terminate(lp, Term::cond_br(done, ex, lp));
    cur = ex;
    return old;
}

V Lower::lds_float_pick(V mem, V data, bool max) {
    const std::size_t c = cur;
    V abs_mask = s.m.i32(0x7FFFFFFF);
    V inf = s.m.i32(0x7F800000);
    V quiet = s.m.i32(0x400000);
    V zero = s.m.i32(0);
    auto nan = [&](V xv) {
        V m = s.m.bin(c, Bin::And, xv, abs_mask);
        return s.m.cmp(c, pred::IUGT, m, inf);
    };
    auto snan = [&](V xv) {
        V n = nan(xv);
        V q = s.m.bin(c, Bin::And, xv, quiet);
        V sig = s.m.cmp(c, pred::EQ, q, zero);
        return s.m.bin(c, Bin::And, n, sig);
    };
    auto key = [&](V xv) {
        V k31 = s.m.i32(31);
        V sign = s.m.bin(c, Bin::AShr, xv, k31);
        V flip = s.m.bin(c, Bin::And, sign, abs_mask);
        return s.m.bin(c, Bin::Xor, xv, flip);
    };
    V dk = key(data);
    V mk = key(mem);
    V take = s.m.cmp(c, max ? pred::SGT : pred::SLT, dk, mk);
    V r = s.m.select(c, take, data, mem);
    V dn = nan(data);
    V mn = nan(mem);
    r = s.m.select(c, mn, data, r);
    V both = s.m.bin(c, Bin::And, dn, mn);
    V t = s.m.boolean(true);
    V not_both = s.m.bin(c, Bin::Xor, both, t);
    V only_data = s.m.bin(c, Bin::And, dn, not_both);
    r = s.m.select(c, only_data, mem, r);
    V qm = s.m.bin(c, Bin::Or, mem, quiet);
    V sm = snan(mem);
    r = s.m.select(c, sm, qm, r);
    V qd = s.m.bin(c, Bin::Or, data, quiet);
    V sd = snan(data);
    return s.m.select(c, sd, qd, r);
}

}  // namespace larp::shader::emit::lower
