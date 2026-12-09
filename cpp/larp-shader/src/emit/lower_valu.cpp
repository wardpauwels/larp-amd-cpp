// Lower: vector ALU.
#include <algorithm>
#include <bit>

#include "emit/lower.hpp"
#include "emit/made.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

using gfx10::NULL_CODE;

R<void> Lower::valu(const Inst& inst, std::size_t b, std::size_t i) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    const std::string_view name = inst.name();
    const auto& compares = x->res->waterfall.compares;
    if (std::ranges::find(compares, Site{b, i}) != compares.end()) {
        lane(inst, true);
        return {};
    }
    if (name.starts_with("v_cmp_") || name.starts_with("v_cmpx_")) {
        const std::string_view rest = name.starts_with("v_cmp_") ? name.substr(6) : name.substr(7);
        bool is_free = false;
        if (scalars.compares.contains(Site{b, i})) {
            is_free = true;
            for (Reg r : emit::operands(*x->p, inst)) {
                if (!r.is_v()) continue;
                auto rv = inst.read(r);
                if (!(rv && free.contains(*rv))) {
                    is_free = false;
                    break;
                }
            }
        }
        free_on = is_free;
        R<void> r = v.dpp ? R<void>{fail("a compare with DPP")} : compare(inst, rest);
        free_on = false;
        if (is_free && r && v.dst && v.dst->kind == Operand::Kind::Scalar) {
            if (auto lo = inst.write(Reg::s(v.dst->code))) free_bits.insert(*lo);
        }
        if (!r) {
            for (const auto& w : inst.writes) lane_fail[w.second] = r.error();
        }
        return r;
    }
    LTRY(g0, guard(b, i));
    std::optional<V> g = g0;
    if (v.dpp) {
        LTRY(de, dpp(inst, *v.dpp));
        auto [xv, enable] = de;
        if (g && enable) g = s.m.bin(cur, Bin::And, *g, *enable);
        else if (!g) g = enable;
        src0 = xv;
    }
    bool on = false;
    if (inst.writes.size() == 1 && inst.writes[0].first.is_v() && scalars.needed.contains(inst.writes[0].second)) {
        on = true;
        for (Reg r : emit::operands(*x->p, inst)) {
            if (!r.is_v()) continue;
            auto rv = inst.read(r);
            if (!(rv && free.contains(*rv))) {
                on = false;
                break;
            }
        }
    }
    free_on = on;
    R<void> r = valu_op(inst, g);
    free_on = false;
    src0.reset();
    return r;
}

R<std::pair<V, std::optional<V>>> Lower::dpp(const Inst& inst, Dpp d) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (v.src.empty() || v.src[0].kind != Operand::Kind::Vector) return fail("a DPP operand");
    auto rv = inst.read(Reg::v(v.src[0].code));
    if (!rv) return fail("a DPP operand");
    LTRY(xv, i32_of(*rv));
    const bool is_row = d.kind == Dpp::Kind::Row;
    const bool quad = is_row && d.ctrl <= 0xFF;
    const bool mesh_quad = s.mesh.has_value() && quad;
    if (!mesh_quad) LTRY_DO(cross_lane(quad));
    std::optional<std::array<std::uint32_t, 4>> pixel_quad;
    if (is_row && d.ctrl <= 0xFF && s.pixel) {
        std::array<std::uint32_t, 4> pk{};
        for (std::uint32_t p = 0; p < 4; ++p) pk[p] = (std::uint32_t{d.ctrl} >> (2 * p)) & 3;
        pixel_quad = pk;
    }
    if (pixel_quad && is_row && d.row_mask == 0xF && d.bank_mask == 0xF) {
        return std::pair<V, std::optional<V>>{quad_read(xv, *pixel_quad), std::nullopt};
    }
    const std::size_t c = cur;
    V lane_v = lane_index();
    auto k = [&](std::uint32_t n) { return s.m.i32(n); };
    V sixteen_mask = k(~15u);
    V low = k(15);
    V row = s.m.bin(c, Bin::And, lane_v, sixteen_mask);
    V pos = s.m.bin(c, Bin::And, lane_v, low);
    V srcv;
    std::optional<V> inside;
    std::optional<std::pair<std::uint8_t, std::uint8_t>> masks;
    bool zero = false;
    if (d.kind == Dpp::Kind::Lanes) {
        V seven = k(7);
        V not7 = k(~7u);
        V three = k(3);
        V p = s.m.bin(c, Bin::And, lane_v, seven);
        V sh = s.m.bin(c, Bin::Mul, p, three);
        V sel = k(d.sel);
        V pick = s.m.bin(c, Bin::LShr, sel, sh);
        pick = s.m.bin(c, Bin::And, pick, seven);
        V base = s.m.bin(c, Bin::And, lane_v, not7);
        srcv = s.m.bin(c, Bin::Or, base, pick);
    } else {
        const std::uint16_t ctrl = d.ctrl;
        const std::uint32_t n = ctrl & 15u;
        if (ctrl <= 0xFF) {
            V three = k(3);
            V one = k(1);
            V not3 = k(~3u);
            V p = s.m.bin(c, Bin::And, lane_v, three);
            V sh = s.m.bin(c, Bin::Shl, p, one);
            V perm = k(ctrl);
            V pick = s.m.bin(c, Bin::LShr, perm, sh);
            pick = s.m.bin(c, Bin::And, pick, three);
            V base = s.m.bin(c, Bin::And, lane_v, not3);
            srcv = s.m.bin(c, Bin::Or, base, pick);
        } else if ((ctrl >= 0x101 && ctrl <= 0x10F) || (ctrl >= 0x111 && ctrl <= 0x11F)) {
            V nn = k(n);
            const bool left_shift = ctrl < 0x110;
            Bin op = left_shift ? Bin::Add : Bin::Sub;
            std::uint8_t p = left_shift ? pred::IULT : pred::IUGE;
            srcv = s.m.bin(c, op, lane_v, nn);
            V bound = left_shift ? k(16 - n) : nn;
            inside = s.m.cmp(c, p, pos, bound);
        } else if (ctrl >= 0x121 && ctrl <= 0x12F) {
            V nn = k(n);
            V t = s.m.bin(c, Bin::Sub, pos, nn);
            t = s.m.bin(c, Bin::And, t, low);
            srcv = s.m.bin(c, Bin::Or, row, t);
        } else if (ctrl == 0x140 || ctrl == 0x141) {
            V m = k(ctrl == 0x140 ? 15 : 7);
            srcv = s.m.bin(c, Bin::Xor, lane_v, m);
        } else if (ctrl >= 0x150 && ctrl <= 0x15F) {
            V nn = k(n);
            srcv = s.m.bin(c, Bin::Or, row, nn);
        } else if (ctrl >= 0x160 && ctrl <= 0x16F) {
            V nn = k(n);
            srcv = s.m.bin(c, Bin::Xor, lane_v, nn);
        } else {
            return fail("a DPP lane pattern");
        }
        if (d.row_mask != 0xF || d.bank_mask != 0xF) masks = std::pair{d.row_mask, d.bank_mask};
        zero = d.bound_ctrl;
    }
    V r;
    if (pixel_quad) r = quad_read(xv, *pixel_quad);
    else if (mesh_quad) r = quad_pick(xv, srcv);
    else r = read_lane(xv, srcv);
    std::optional<V> enable;
    if (inside) {
        if (zero) {
            V z = k(0);
            r = s.m.select(c, *inside, r, z);
        } else {
            enable = inside;
        }
    }
    if (masks) {
        auto [rows, banks] = *masks;
        V clane_v = console_lane();
        V four = k(4);
        V two = k(2);
        V three = k(3);
        V ri = s.m.bin(c, Bin::LShr, clane_v, four);
        ri = s.m.bin(c, Bin::And, ri, three);
        V bi = s.m.bin(c, Bin::LShr, clane_v, two);
        bi = s.m.bin(c, Bin::And, bi, three);
        V rm = k(rows);
        V bm = k(banks);
        V rb = s.m.bin(c, Bin::LShr, rm, ri);
        V bb = s.m.bin(c, Bin::LShr, bm, bi);
        V both = s.m.bin(c, Bin::And, rb, bb);
        V one = k(1);
        V z = k(0);
        both = s.m.bin(c, Bin::And, both, one);
        V on = s.m.cmp(c, pred::NE, both, z);
        enable = enable ? s.m.bin(c, Bin::And, *enable, on) : on;
    }
    return std::pair{r, enable};
}

R<void> Lower::valu_op(const Inst& inst, std::optional<V> g) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    const std::string_view name = inst.name();
    const std::size_t c = cur;
    auto f = [&](std::size_t k) { return fsrc(inst, k); };
    auto sv = [&](std::size_t k) { return src(inst, k); };
    auto flt = [&](V r) { return write_f(inst, r, g); };
    auto integ = [&](V r) { return write_i(inst, r, g); };
    auto is = [&](std::initializer_list<std::string_view> names) {
        for (auto n : names) {
            if (name == n) return true;
        }
        return false;
    };
    auto mask_missing = [&]() {
        for (const auto& w : inst.writes) vals.try_emplace(w.second, Val::missing("a lane mask read as data"));
    };
    auto fbits = [&](float x) { return s.m.f32(std::bit_cast<std::uint32_t>(x)); };
    if (auto r = valu16(inst, name, g)) return *r;
    if (name.starts_with("v_pk_")) return packed16(inst, name.substr(5), g);
    if (name == "v_mad_u64_u32") {
        LTRY(a0, sv(0));
        LTRY(b0, sv(1));
        LTRY(xv, src64(inst, 2));
        Ty i64t = s.m.int_ty(64);
        s.flags |= flags::INT64;
        V a = s.m.cast(c, Cast::ZExt, a0, i64t);
        V b = s.m.cast(c, Cast::ZExt, b0, i64t);
        V product = s.m.bin(c, Bin::Mul, a, b);
        V r = s.m.bin(c, Bin::Add, product, xv);
        V carry = s.m.cmp(c, pred::IULT, r, xv);
        if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a 64-bit result");
        const std::uint8_t reg = v.dst->code;
        auto [lo, hi] = split64(r);
        write(inst, Reg::v(reg), lo, g);
        write(inst, Reg::v(static_cast<std::uint8_t>(reg + 1)), hi, g);
        if (v.carry && v.carry->kind == Operand::Kind::Scalar) {
            if (auto w = inst.write(Reg::s(v.carry->code))) lane_bits[*w] = carry;
        }
        mask_missing();
        return {};
    }
    if (is({"v_lshlrev_b64", "v_lshrrev_b64", "v_ashrrev_i64"})) {
        LTRY(n0, sv(0));
        LTRY(xv, src64(inst, 1));
        Ty i64t = s.m.int_ty(64);
        V k63 = s.m.i32(63);
        V n = s.m.bin(c, Bin::And, n0, k63);
        n = s.m.cast(c, Cast::ZExt, n, i64t);
        Bin op = name == "v_lshlrev_b64" ? Bin::Shl : name == "v_lshrrev_b64" ? Bin::LShr : Bin::AShr;
        V r = s.m.bin(c, op, xv, n);
        if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a 64-bit result");
        const std::uint8_t reg = v.dst->code;
        auto [lo, hi] = split64(r);
        write(inst, Reg::v(reg), lo, g);
        write(inst, Reg::v(static_cast<std::uint8_t>(reg + 1)), hi, g);
        return {};
    }
    if (is({"v_cubeid_f32", "v_cubesc_f32", "v_cubetc_f32", "v_cubema_f32"})) {
        LTRY(xv, f(0));
        LTRY(yv, f(1));
        LTRY(zv, f(2));
        V ax = unary(6, xv);
        V ay = unary(6, yv);
        V az = unary(6, zv);
        V zx = s.m.cmp(c, pred::OGE, az, ax);
        V zy = s.m.cmp(c, pred::OGE, az, ay);
        V zmaj = s.m.bin(c, Bin::And, zx, zy);
        V ymaj = s.m.cmp(c, pred::OGE, ay, ax);
        V zero = s.m.f32(0);
        auto neg = [&](V q) { return s.m.cmp(c, pred::OLT, q, zero); };
        auto minus = [&](V q) {
            V z = s.m.f32(0x80000000u);
            return s.m.bin(c, Bin::Sub, z, q);
        };
        auto pick = [&](V zq, V yq, V xq) {
            V t = s.m.select(c, ymaj, yq, xq);
            return s.m.select(c, zmaj, zq, t);
        };
        V r;
        if (name == "v_cubeid_f32") {
            V nz = neg(zv);
            V ny = neg(yv);
            V nx = neg(xv);
            V f5 = fbits(5.0f), f4 = fbits(4.0f), f3 = fbits(3.0f), f2 = fbits(2.0f), f1 = fbits(1.0f), f0 = fbits(0.0f);
            V zf = s.m.select(c, nz, f5, f4);
            V yf = s.m.select(c, ny, f3, f2);
            V xf = s.m.select(c, nx, f1, f0);
            r = pick(zf, yf, xf);
        } else if (name == "v_cubesc_f32") {
            V nz = neg(zv);
            V nx = neg(xv);
            V mx = minus(xv);
            V mz = minus(zv);
            V zf = s.m.select(c, nz, mx, xv);
            V xf = s.m.select(c, nx, zv, mz);
            r = pick(zf, xv, xf);
        } else if (name == "v_cubetc_f32") {
            V ny = neg(yv);
            V my = minus(yv);
            V mz = minus(zv);
            V yf = s.m.select(c, ny, mz, zv);
            r = pick(my, yf, my);
        } else {
            V t = pick(zv, yv, xv);
            V two = fbits(2.0f);
            r = s.m.bin(c, Bin::Mul, t, two);
        }
        return flt(r);
    }
    if (is({"v_movrels_b32", "v_movreld_b32", "v_movrelsd_b32"})) {
        auto m0v = inst.read(Reg::s(ir::M0));
        if (!m0v) return fail("M0");
        LTRY(m0, i32_of(*m0v));
        if (v.src.empty() || v.src[0].kind != Operand::Kind::Vector || !v.dst || v.dst->kind != Operand::Kind::Vector) {
            return fail("an M0-relative move");
        }
        const std::uint8_t sreg = v.src[0].code, dreg = v.dst->code;
        V value;
        if (name != "v_movreld_b32") {
            V r = s.m.i32(0);
            for (std::uint32_t k = 0; k <= 255u - sreg; ++k) {
                auto xr = inst.read(Reg::v(static_cast<std::uint8_t>(sreg + k)));
                if (!xr) break;
                LTRY(xv, i32_of(*xr));
                V kk = s.m.i32(k);
                V eq = s.m.cmp(c, pred::EQ, m0, kk);
                r = s.m.select(c, eq, xv, r);
            }
            value = r;
        } else {
            LTRY(a, sv(0));
            value = a;
        }
        if (name == "v_movrels_b32") return integ(value);
        for (std::uint32_t k = 0; k <= 255u - dreg; ++k) {
            Reg reg = Reg::v(static_cast<std::uint8_t>(dreg + k));
            if (!inst.write(reg)) break;
            V old;
            if (auto o = inst.read(reg)) {
                LTRY(ov, i32_of(*o));
                old = ov;
            } else {
                old = s.m.i32(0);
            }
            V kk = s.m.i32(k);
            V eq = s.m.cmp(c, pred::EQ, m0, kk);
            V xv = s.m.select(c, eq, value, old);
            write_placed(inst, reg, xv, g);
        }
        return {};
    }
    if (name == "v_swap_b32") {
        if (v.src.empty() || v.src[0].kind != Operand::Kind::Vector || !v.dst || v.dst->kind != Operand::Kind::Vector) {
            return fail("v_swap_b32");
        }
        const std::uint8_t sreg = v.src[0].code, dreg = v.dst->code;
        auto ar = inst.read(Reg::v(dreg));
        if (!ar) return fail("v_swap_b32");
        LTRY(a, i32_of(*ar));
        auto br = inst.read(Reg::v(sreg));
        if (!br) return fail("v_swap_b32");
        LTRY(b, i32_of(*br));
        write_placed(inst, Reg::v(dreg), b, g);
        if (dreg != sreg) write_placed(inst, Reg::v(sreg), a, g);
        return {};
    }
    if (name == "v_ffbh_u32" || name == "v_ffbh_i32") {
        LTRY(a, sv(0));
        V r = s.op(c, "unaryBits.i32", Attr::ReadNone, s.t.i32, name == "v_ffbh_u32" ? 33 : 34, std::array{a});
        return integ(r);
    }
    if (name == "v_mov_b32") {
        if (v.abs != 0 || v.neg != 0 || v.clamp || v.omod != 0) {
            LTRY(a, f(0));
            return flt(a);
        }
        LTRY(a, sv(0));
        return integ(a);
    }
    if (is({"v_add_f32", "v_sub_f32", "v_subrev_f32", "v_mul_f32", "v_mul_legacy_f32", "v_max_f32", "v_min_f32"})) {
        LTRY(a, f(0));
        LTRY(bb, f(1));
        V r;
        if (name == "v_add_f32") r = s.m.bin(c, Bin::Add, a, bb);
        else if (name == "v_sub_f32") r = s.m.bin(c, Bin::Sub, a, bb);
        else if (name == "v_subrev_f32") r = s.m.bin(c, Bin::Sub, bb, a);
        else if (name == "v_mul_f32") r = s.m.bin(c, Bin::Mul, a, bb);
        else if (name == "v_mul_legacy_f32") r = legacy_mul(inst, a, bb);
        else if (name == "v_max_f32") r = max_min(true, a, bb);
        else r = max_min(false, a, bb);
        return flt(r);
    }
    if (is({"v_fma_f32", "v_fmaak_f32", "v_fmamk_f32"})) {
        LTRY(a, f(0));
        LTRY(bb, f(1));
        LTRY(cc, f(2));
        return flt(fmad(a, bb, cc));
    }
    if (name == "v_div_scale_f32") {
        LTRY(a, f(0));
        LTRY(den, f(1));
        LTRY(num, f(2));
        V ai = as_int(a);
        V ni = as_int(num);
        V di = as_int(den);
        V k23 = s.m.i32(23);
        V k255 = s.m.i32(0xFF);
        V kabs = s.m.i32(0x7FFFFFFF);
        V zero = s.m.i32(0);
        V k23_exp = s.m.i32(23);
        V k232_exp = s.m.i32(232);
        V k96 = s.m.i32(96);
        auto exp_of = [&](V q) {
            V t = s.m.bin(c, Bin::LShr, q, k23);
            return s.m.bin(c, Bin::And, t, k255);
        };
        V e1 = exp_of(ni);
        V e2 = exp_of(di);
        V n_abs = s.m.bin(c, Bin::And, ni, kabs);
        V d_abs = s.m.bin(c, Bin::And, di, kabs);
        V z1 = s.m.cmp(c, pred::EQ, n_abs, zero);
        V z2 = s.m.cmp(c, pred::EQ, d_abs, zero);
        V any_zero = s.m.bin(c, Bin::Or, z1, z2);
        V s1 = s.m.cmp(c, pred::EQ, e1, k255);
        V s2 = s.m.cmp(c, pred::EQ, e2, k255);
        V a12 = s.m.bin(c, Bin::Or, s1, s2);
        V special = s.m.bin(c, Bin::Or, a12, any_zero);
        V is_den = s.m.cmp(c, pred::EQ, ai, di);
        V diff = s.m.bin(c, Bin::Sub, e2, e1);
        V den_tiny = s.m.cmp(c, pred::IULE, e2, k23_exp);
        V den_huge = s.m.cmp(c, pred::IUGE, e2, k232_exp);
        V num_tiny_exp = s.m.cmp(c, pred::IULE, e1, k23_exp);
        V num_huge = s.m.cmp(c, pred::IUGE, e1, k232_exp);
        V num_gap = s.m.cmp(c, pred::SGE, diff, k96);
        V t1 = s.m.boolean(true);
        V not_den_huge = s.m.bin(c, Bin::Xor, den_huge, t1);
        num_gap = s.m.bin(c, Bin::And, num_gap, not_den_huge);
        V num_tiny = s.m.bin(c, Bin::Or, num_tiny_exp, num_gap);
        V up_raw = s.m.select(c, is_den, den_tiny, num_tiny);
        V dn_raw = s.m.select(c, is_den, den_huge, num_huge);
        V t2 = s.m.boolean(true);
        V not_special = s.m.bin(c, Bin::Xor, special, t2);
        V up = s.m.bin(c, Bin::And, up_raw, not_special);
        V dn = s.m.bin(c, Bin::And, dn_raw, not_special);
        V x_tiny = s.m.bin(c, Bin::Xor, den_tiny, num_tiny);
        V x_huge = s.m.bin(c, Bin::Xor, den_huge, num_huge);
        V uncancelled = s.m.bin(c, Bin::Or, x_tiny, x_huge);
        V flag_raw = s.m.select(c, is_den, uncancelled, up_raw);
        V flag = s.m.bin(c, Bin::And, flag_raw, not_special);
        V k_up = s.m.f32(0x5F800000);
        V k_dn = s.m.f32(0x1F800000);
        V a_up = s.m.bin(c, Bin::Mul, a, k_up);
        V a_dn = s.m.bin(c, Bin::Mul, a, k_dn);
        V r = s.m.select(c, dn, a_dn, a);
        r = s.m.select(c, up, a_up, r);
        V qnan = s.m.f32(0x7FC00000);
        r = s.m.select(c, any_zero, qnan, r);
        LTRY_DO(flt(r));
        if (v.carry && v.carry->kind == Operand::Kind::Scalar) {
            if (auto w = inst.write(Reg::s(v.carry->code))) lane_bits[*w] = flag;
        }
        mask_missing();
        return {};
    }
    if (name == "v_div_fmas_f32") {
        LTRY(a, f(0));
        LTRY(bb, f(1));
        LTRY(cc, f(2));
        auto vr = inst.read(Reg::s(ir::VCC));
        std::optional<Bool> m;
        if (vr) {
            if (auto it = x->st->masks.find(*vr); it != x->st->masks.end()) m = it->second;
        }
        if (!m) return fail("v_div_fmas_f32 without VCC");
        LTRY(vcc, boolean(*m, c));
        V tmp = fmad(a, bb, cc);
        V ci = as_int(cc);
        V k23 = s.m.i32(23);
        V k255 = s.m.i32(0xFF);
        V k128 = s.m.i32(128);
        V sh = s.m.bin(c, Bin::LShr, ci, k23);
        V ex = s.m.bin(c, Bin::And, sh, k255);
        V exp_ge = s.m.cmp(c, pred::IUGE, ex, k128);
        V k_up = s.m.f32(0x5F800000);
        V k_dn = s.m.f32(0x1F800000);
        V scale = s.m.select(c, exp_ge, k_up, k_dn);
        V scaled = s.m.bin(c, Bin::Mul, tmp, scale);
        V r = s.m.select(c, vcc, scaled, tmp);
        return flt(r);
    }
    if (name == "v_div_fixup_f32") {
        LTRY(q, f(0));
        LTRY(den, f(1));
        LTRY(num, f(2));
        V qi = as_int(q);
        V di = as_int(den);
        V ni = as_int(num);
        V ksign = s.m.i32(0x80000000u);
        V kabs = s.m.i32(0x7FFFFFFF);
        V kinf = s.m.i32(0x7F800000);
        V kqnan_bit = s.m.i32(0x00400000);
        V kneg_qnan = s.m.i32(0xFFC00000u);
        V zero = s.m.i32(0);
        V xs = s.m.bin(c, Bin::Xor, ni, di);
        V sign = s.m.bin(c, Bin::And, xs, ksign);
        V q_abs = s.m.bin(c, Bin::And, qi, kabs);
        V d_abs = s.m.bin(c, Bin::And, di, kabs);
        V n_abs = s.m.bin(c, Bin::And, ni, kabs);
        V q_nan = s.m.cmp(c, pred::IUGT, q_abs, kinf);
        V d_nan = s.m.cmp(c, pred::IUGT, d_abs, kinf);
        V n_nan = s.m.cmp(c, pred::IUGT, n_abs, kinf);
        V d_inf = s.m.cmp(c, pred::EQ, d_abs, kinf);
        V n_inf = s.m.cmp(c, pred::EQ, n_abs, kinf);
        V d_zero = s.m.cmp(c, pred::EQ, d_abs, zero);
        V n_zero = s.m.cmp(c, pred::EQ, n_abs, zero);
        V both_inf = s.m.bin(c, Bin::And, n_inf, d_inf);
        V both_zero = s.m.bin(c, Bin::And, n_zero, d_zero);
        V invalid = s.m.bin(c, Bin::Or, both_inf, both_zero);
        V make_inf = s.m.bin(c, Bin::Or, n_inf, d_zero);
        V make_zero = s.m.bin(c, Bin::Or, d_inf, n_zero);
        V signed_q = s.m.bin(c, Bin::Or, sign, q_abs);
        V signed_inf = s.m.bin(c, Bin::Or, sign, kinf);
        V n_qnan = s.m.bin(c, Bin::Or, ni, kqnan_bit);
        V d_qnan = s.m.bin(c, Bin::Or, di, kqnan_bit);
        V r = s.m.select(c, q_nan, signed_inf, signed_q);
        r = s.m.select(c, make_zero, sign, r);
        r = s.m.select(c, make_inf, signed_inf, r);
        r = s.m.select(c, invalid, kneg_qnan, r);
        r = s.m.select(c, d_nan, d_qnan, r);
        r = s.m.select(c, n_nan, n_qnan, r);
        return flt(as_float(r));
    }
    if (is({"v_fmac_f32", "v_mac_f32", "v_mac_legacy_f32"})) {
        LTRY(a, f(0));
        LTRY(bb, f(1));
        if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("an accumulator");
        auto accv = inst.read(Reg::v(v.dst->code));
        if (!accv) return fail("an accumulator");
        V acc;
        if (auto it = floats.find(*accv); it != floats.end()) {
            acc = it->second;
        } else {
            LTRY(xv, i32_of(*accv));
            acc = as_float(xv);
        }
        V r;
        if (name == "v_fmac_f32") {
            r = fmad(a, bb, acc);
        } else if (name == "v_mac_f32") {
            V m = s.m.bin(c, Bin::Mul, a, bb);
            r = s.m.bin(c, Bin::Add, m, acc);
        } else {
            V m = legacy_mul(inst, a, bb);
            r = s.m.bin(c, Bin::Add, m, acc);
        }
        return flt(r);
    }
    if (is({"v_mad_f32", "v_madak_f32", "v_madmk_f32", "v_mad_legacy_f32"})) {
        LTRY(a, f(0));
        LTRY(bb, f(1));
        LTRY(cc, f(2));
        V m = name == "v_mad_legacy_f32" ? legacy_mul(inst, a, bb) : s.m.bin(c, Bin::Mul, a, bb);
        return flt(s.m.bin(c, Bin::Add, m, cc));
    }
    if (is({"v_max3_f32", "v_min3_f32", "v_med3_f32"})) {
        LTRY(a, f(0));
        LTRY(bb, f(1));
        LTRY(cc, f(2));
        V r;
        if (name == "v_max3_f32") {
            V t = max_min(true, a, bb);
            r = max_min(true, t, cc);
        } else if (name == "v_min3_f32") {
            V t = max_min(false, a, bb);
            r = max_min(false, t, cc);
        } else {
            r = med3(a, bb, cc);
        }
        return flt(r);
    }
    if (name == "v_rcp_f32" || name == "v_rcp_iflag_f32") {
        LTRY(a, f(0));
        V one = fbits(1.0f);
        return flt(s.m.bin(c, Bin::SDiv, one, a));
    }
    if (is({"v_rsq_f32", "v_sqrt_f32", "v_log_f32", "v_exp_f32", "v_fract_f32", "v_trunc_f32", "v_floor_f32", "v_ceil_f32",
            "v_rndne_f32", "v_sin_f32", "v_cos_f32"})) {
        LTRY(a, f(0));
        std::uint32_t op;
        if (name == "v_rsq_f32") op = 25;
        else if (name == "v_sqrt_f32") op = 24;
        else if (name == "v_log_f32") op = 23;
        else if (name == "v_exp_f32") op = 21;
        else if (name == "v_fract_f32") op = 22;
        else if (name == "v_trunc_f32") op = 29;
        else if (name == "v_floor_f32") op = 27;
        else if (name == "v_ceil_f32") op = 28;
        else if (name == "v_rndne_f32") op = 26;
        else if (name == "v_sin_f32") op = 13;
        else op = 12;
        V r;
        if (op == 12 || op == 13) r = trig_turns(a, op == 12);
        else if (op == 22) r = fract(a, 1.0f, std::bit_cast<float>(0x3F7FFFFFu));
        else r = unary(op, a);
        return flt(r);
    }
    if (is({"v_cvt_i32_f32", "v_cvt_u32_f32", "v_cvt_flr_i32_f32", "v_cvt_rpi_i32_f32"})) {
        LTRY(a0, f(0));
        V a = a0;
        if (name == "v_cvt_rpi_i32_f32") {
            V h = fbits(0.5f);
            a = s.m.bin(c, Bin::Add, a, h);
        }
        if (name != "v_cvt_i32_f32" && name != "v_cvt_u32_f32") a = unary(27, a);
        Cast op = name == "v_cvt_u32_f32" ? Cast::FpToUi : Cast::FpToSi;
        return integ(s.m.cast(c, op, a, s.t.i32));
    }
    if (name == "v_permlane16_b32" || name == "v_permlanex16_b32") {
        LTRY_DO(cross_lane(false));
        LTRY(xv, sv(0));
        LTRY(s1, sv(1));
        LTRY(s2, sv(2));
        Ty i32t = s.t.i32;
        V lane_v = s.op(c, "waveGetLaneIndex", Attr::ReadOnly, i32t, 111, std::span<const V>{});
        V k15 = s.m.i32(15), k8 = s.m.i32(8), k7 = s.m.i32(7), k2 = s.m.i32(2), k16 = s.m.i32(16), not31 = s.m.i32(~31u),
          not15 = s.m.i32(~15u);
        V low = s.m.bin(c, Bin::And, lane_v, k15);
        V hi_word = s.m.cmp(c, pred::IUGE, low, k8);
        V word = s.m.select(c, hi_word, s2, s1);
        V n = s.m.bin(c, Bin::And, low, k7);
        V sh = s.m.bin(c, Bin::Shl, n, k2);
        V pick = s.m.bin(c, Bin::LShr, word, sh);
        pick = s.m.bin(c, Bin::And, pick, k15);
        V row;
        if (name == "v_permlanex16_b32") {
            V half = s.m.bin(c, Bin::And, lane_v, not31);
            V other = s.m.bin(c, Bin::And, lane_v, k16);
            other = s.m.bin(c, Bin::Xor, other, k16);
            row = s.m.bin(c, Bin::Or, half, other);
        } else {
            row = s.m.bin(c, Bin::And, lane_v, not15);
        }
        V from = s.m.bin(c, Bin::Or, row, pick);
        return integ(read_lane(xv, from));
    }
    if (name == "v_cvt_f32_f64") {
        LTRY(pr, f64_pair(inst, 0));
        V bitsv = f64_to_f32_bits(pr.first, pr.second);
        return flt(as_float(bitsv));
    }
    if (is({"v_cvt_f32_i32", "v_cvt_f32_u32", "v_cvt_f32_ubyte0", "v_cvt_f32_ubyte1", "v_cvt_f32_ubyte2", "v_cvt_f32_ubyte3"})) {
        LTRY(a0, sv(0));
        V a = a0;
        if (name.starts_with("v_cvt_f32_ubyte")) {
            V sh = s.m.i32(8u * static_cast<std::uint32_t>(name[15] - '0'));
            V ff = s.m.i32(0xff);
            a = s.m.bin(c, Bin::LShr, a, sh);
            a = s.m.bin(c, Bin::And, a, ff);
        }
        Cast op = name == "v_cvt_f32_i32" ? Cast::SiToFp : Cast::UiToFp;
        return flt(s.m.cast(c, op, a, s.t.f32));
    }
    if (is({"v_fma_mix_f32", "v_fma_mixlo_f16", "v_fma_mixhi_f16"})) {
        std::vector<V> xs;
        for (std::size_t i = 0; i < 3; ++i) {
            if (i >= v.src.size()) return fail("a missing operand");
            const Operand& op = v.src[i];
            V xv;
            if ((v.opsel_hi >> i) & 1) {
                LTRY(x0, f16_operand(inst, op));
                V h = x0;
                if ((v.opsel >> i) & 1) {
                    V k16 = s.m.i32(16);
                    h = s.m.bin(c, Bin::LShr, x0, k16);
                }
                xv = s.op(c, "legacyF16ToF32", Attr::ReadNone, s.t.f32, 131, std::array{h});
            } else {
                LTRY(x0, operand(inst, op));
                xv = as_float(x0);
            }
            if ((v.neg_hi >> i) & 1) xv = unary(6, xv);
            if ((v.neg >> i) & 1) {
                V z = s.m.f32(0x80000000u);
                xv = s.m.bin(c, Bin::Sub, z, xv);
            }
            xs.push_back(xv);
        }
        V r = fmad(xs[0], xs[1], xs[2]);
        if (name == "v_fma_mix_f32") return flt(r);
        if (v.clamp) r = unary(7, r);
        if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a mixed-precision result");
        const std::uint8_t reg = v.dst->code;
        std::optional<V> got;
        if (auto o = inst.read(Reg::v(reg))) {
            auto rr = i32_of(*o);
            if (rr) got = *rr;
        }
        V old = got ? *got : s.m.i32(0);
        V h = f16_narrow(r);
        std::uint32_t keep;
        if (name == "v_fma_mixhi_f16") {
            V k16 = s.m.i32(16);
            h = s.m.bin(c, Bin::Shl, h, k16);
            keep = 0xFFFF;
        } else {
            keep = 0xFFFF0000u;
        }
        V keepv = s.m.i32(keep);
        old = s.m.bin(c, Bin::And, old, keepv);
        V xv = s.m.bin(c, Bin::Or, old, h);
        write(inst, Reg::v(reg), xv, g);
        return {};
    }
    if (name == "v_cvt_pkrtz_f16_f32") {
        LTRY(a, f(0));
        LTRY(bb, f(1));
        V lo = f16_bits(a, true);
        V hi = f16_bits(bb, true);
        V sh = s.m.i32(16);
        hi = s.m.bin(c, Bin::Shl, hi, sh);
        return integ(s.m.bin(c, Bin::Or, lo, hi));
    }
    if (name == "v_cvt_f16_f32" && v.opsel == 0) {
        LTRY(a, f(0));
        V r = f16_narrow(a);
        if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a 16-bit result outside a VGPR");
        r = low_half(inst, v.dst->code, r);
        return integ(r);
    }
    if (name == "v_pack_b32_f16") {
        std::vector<V> halves;
        for (std::size_t k = 0; k < 2; ++k) {
            if (k >= v.src.size()) return fail("a missing operand");
            LTRY(x0, f16_operand(inst, v.src[k]));
            V xv = x0;
            if ((v.opsel >> k) & 1) {
                V k16 = s.m.i32(16);
                xv = s.m.bin(c, Bin::LShr, xv, k16);
            }
            V mask = s.m.i32(((v.abs >> k) & 1) ? 0x7FFF : 0xFFFF);
            xv = s.m.bin(c, Bin::And, xv, mask);
            if ((v.neg >> k) & 1) {
                V sign = s.m.i32(0x8000);
                xv = s.m.bin(c, Bin::Xor, xv, sign);
            }
            halves.push_back(xv);
        }
        V k16 = s.m.i32(16);
        V hi = s.m.bin(c, Bin::Shl, halves[1], k16);
        return integ(s.m.bin(c, Bin::Or, halves[0], hi));
    }
    if (name == "v_cvt_f32_f16" && v.opsel == 0) {
        LTRY(a, sv(0));
        return flt(s.op(c, "legacyF16ToF32", Attr::ReadNone, s.t.f32, 131, std::array{a}));
    }
    if (name == "v_cndmask_b32") {
        std::optional<Value> mask;
        if (v.src.size() > 2 && v.src[2].kind == Operand::Kind::Scalar) mask = inst.read(Reg::s(v.src[2].code));
        constexpr Why UNTRACKED = "a select on an untracked mask";
        std::optional<V> answer;
        if (mask && free_on && free_bits.contains(*mask)) {
            if (auto it = lane_bits.find(*mask); it != lane_bits.end()) answer = it->second;
        }
        if (!answer) free_on = false;
        std::optional<Bool> tracked;
        if (mask) {
            if (auto it = x->st->masks.find(*mask); it != x->st->masks.end()) tracked = it->second;
        }
        V cond;
        if (answer) {
            cond = *answer;
        } else if (tracked) {
            LTRY(b, boolean(*tracked, c));
            cond = b;
        } else if (mask_data == MaskData::Console) {
            if (local) return fail("a constant lane mask in a half-wave");
            if (!mask) return fail(UNTRACKED);
            auto lo = i32_of(*mask);
            if (!lo) return fail(UNTRACKED);
            std::optional<Value> high;
            if (v.src.size() > 2 && v.src[2].kind == Operand::Kind::Scalar && x->native->wave64) {
                high = inst.read(Reg::s(static_cast<std::uint8_t>(v.src[2].code + 1)));
                if (!high) return fail(UNTRACKED);
            }
            std::optional<V> hi;
            if (high) {
                auto h = i32_of(*high);
                if (!h) return fail(UNTRACKED);
                hi = *h;
            }
            LTRY_DO(cross_lane(false));
            cond = lane_bit(c, *lo, hi);
        } else {
            return fail(UNTRACKED);
        }
        if (v.abs != 0 || v.neg != 0) {
            LTRY(a, f(0));
            LTRY(bb, f(1));
            return flt(s.m.select(c, cond, bb, a));
        }
        LTRY(a, sv(0));
        LTRY(bb, sv(1));
        return integ(s.m.select(c, cond, bb, a));
    }
    if (is({"v_add_co_u32", "v_sub_co_u32", "v_subrev_co_u32", "v_add_co_ci_u32", "v_sub_co_ci_u32", "v_subrev_co_ci_u32"})) {
        LTRY(a0, sv(0));
        LTRY(b0, sv(1));
        V a = a0, bb = b0;
        if (name.find("subrev") != std::string_view::npos) std::swap(a, bb);
        std::optional<V> cin;
        if (name.ends_with("_ci_u32")) {
            std::optional<Value> m;
            if (v.src.size() > 2 && v.src[2].kind == Operand::Kind::Scalar) m = inst.read(Reg::s(v.src[2].code));
            std::optional<Bool> mb;
            if (m) {
                if (auto it = x->st->masks.find(*m); it != x->st->masks.end()) mb = it->second;
            }
            if (!mb) return fail("a carry-in from an untracked mask");
            LTRY(ci, boolean(*mb, c));
            cin = ci;
        }
        auto [r, carry] = add_sub_carry(c, name.starts_with("v_add"), a, bb, cin);
        LTRY_DO(integ(r));
        if (v.carry && v.carry->kind == Operand::Kind::Scalar) {
            if (auto w = inst.write(Reg::s(v.carry->code))) lane_bits[*w] = carry;
        }
        mask_missing();
        return {};
    }
    if (name == "v_readlane_b32") {
        LTRY(a, sv(0));
        LTRY(lane_v, sv(1));
        if (mask_data == MaskData::Host && !lane_v.is_const()) {
            s.flags |= flags::WAVE_OPS;
        } else {
            LTRY_DO(cross_lane(false));
        }
        if (exchange) {
            const std::uint32_t slot = std::get<0>(*exchange);
            if (local && local_any) {
                V k31 = s.m.i32(31);
                V here = s.m.bin(cur, Bin::And, lane_v, k31);
                return integ(read_lane(a, here));
            }
            if (local) return fail("a lane read in a half-wave");
            if (std::get<1>(*exchange)) return integ(read_lane(a, lane_v));
            if (!all_lanes(cur_ir)) {
                need(cur_ir);
                return fail("a lane read where not every lane runs");
            }
            if (batch_slots) return integ(lane_reads(inst, a, lane_v));
            V cl = console_lane();
            V eq = s.m.cmp(cur, pred::EQ, cl, lane_v);
            V k = exchange_pair(slot);
            auto at = begin_guarded(eq);
            V lds = s.lds();
            V ptr = s.m.element(cur, lds, k);
            s.m.store(cur, ptr, a);
            end_guarded(at, {});
            const std::size_t c2 = cur;
            group_sync(c2);
            V ptr2 = s.m.element(c2, lds, k);
            V r = s.m.load(c2, ptr2);
            group_sync(c2);
            return integ(r);
        }
        return integ(read_lane(a, lane_v));
    }
    if (name == "v_writelane_b32") {
        LTRY(a, sv(0));
        LTRY(lane_v, sv(1));
        if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a lane write");
        V old;
        if (auto o = inst.read(Reg::v(v.dst->code))) {
            LTRY(ov, i32_of(*o));
            old = ov;
        } else {
            old = s.m.i32(0);
        }
        LTRY_DO(cross_lane(false));
        if (local && !local_any) return fail("a lane write in a half-wave");
        V me = console_lane();
        V eq = s.m.cmp(c, pred::EQ, me, lane_v);
        return integ(s.m.select(c, eq, a, old));
    }
    if (name == "v_readfirstlane_b32") {
        const auto& wreads = x->res->waterfall.reads;
        std::optional<Value> src_v;
        if (!v.src.empty() && v.src[0].kind == Operand::Kind::Vector) src_v = inst.read(Reg::v(v.src[0].code));
        if (!inst.writes.empty() && std::ranges::find(wreads, inst.writes.front().second) != wreads.end()) {
            LTRY(a, sv(0));
            return integ(a);
        }
        if (src_v && own_bits.alike.contains(*src_v)) {
            LTRY(a, sv(0));
            return integ(a);
        }
        if (made_of.reads.contains(cur_site) && src_v && made.contains(*src_v)) return integ(made.at(*src_v));
        if (scalars.reads.contains(Site{cur_ir, cur_inst}) && src_v && free.contains(*src_v)) return integ(free.at(*src_v));
        LTRY(a, sv(0));
        bool alike_v = true;
        if (!v.src.empty() && v.src[0].kind == Operand::Kind::Vector) {
            alike_v = src_v && (alike ? alike->holds(*src_v, cur_ir) : uniform.contains(*src_v));
        }
        if (alike_v && alike) return integ(a);
        auto [mine, any] = first_lane(a, g);
        const bool halves_x = exchange && !std::get<1>(*exchange) && !local;
        V r;
        if (halves_x && !alike_v) {
            if (!all_lanes(cur_ir)) return integ(mine);
            const std::size_t c2 = cur;
            if (!g && (shader_opt() & bitcode::opt::FIRST) != 0) {
                r = exchange_halves(c2, mine).first;
            } else {
                Ty i32t = s.t.i32;
                V has = s.m.cast(c2, Cast::ZExt, any, i32t);
                auto [lo_has, hi_has] = exchange_halves(c2, has);
                auto [lo, hi] = exchange_halves(c2, mine);
                V z = s.m.i32(0);
                V in_lo = s.m.cmp(c2, pred::NE, lo_has, z);
                V in_hi = s.m.cmp(c2, pred::NE, hi_has, z);
                hi = s.m.select(c2, in_hi, hi, lo);
                r = s.m.select(c2, in_lo, lo, hi);
            }
        } else {
            r = mine;
        }
        r = helper_reads_own(a, r);
        return integ(r);
    }
    LTRY(r, integer(inst, name));
    return integ(r);
}

R<V> Lower::src64(const Inst& inst, std::size_t k) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (((v.abs >> k) & 1) || ((v.neg >> k) & 1) || v.sdwa || v.dpp) return fail("64-bit operand modifiers");
    const std::size_t c = cur;
    Ty i64t = s.m.int_ty(64);
    s.flags |= flags::INT64;
    if (k >= v.src.size()) return fail("a missing operand");
    const Operand op = v.src[k];
    auto pair = [&](Reg r, Reg r1) -> R<V> {
        auto lr = inst.read(r);
        if (!lr) return fail("an unread operand");
        LTRY(lo, i32_of(*lr));
        auto hr = inst.read(r1);
        if (!hr) return fail("an unread operand");
        LTRY(hi, i32_of(*hr));
        return join64(lo, hi);
    };
    if (op.kind == Operand::Kind::Vector) return pair(Reg::v(op.code), Reg::v(static_cast<std::uint8_t>(op.code + 1)));
    if (op.kind == Operand::Kind::Scalar && op.code != NULL_CODE) {
        return pair(Reg::s(op.code), Reg::s(static_cast<std::uint8_t>(op.code + 1)));
    }
    if (op.kind == Operand::Kind::Const && op.code >= 128 && op.code <= 208) {
        auto xv = resource::inline_constant(op.code);
        if (!xv) return fail("a special operand");
        return s.m.int_const(i64t, std::int64_t{static_cast<std::int32_t>(*xv)});
    }
    LTRY(xv, operand(inst, op));
    return s.m.cast(c, Cast::ZExt, xv, i64t);
}

R<std::pair<V, V>> Lower::f64_pair(const Inst& inst, std::size_t k) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (v.sdwa || v.dpp) return fail("64-bit operand modifiers");
    if (k >= v.src.size()) return fail("a missing operand");
    const Operand op = v.src[k];
    auto pair = [&](Reg r, Reg r1) -> R<std::pair<V, V>> {
        auto lr = inst.read(r);
        if (!lr) return fail("an unread operand");
        LTRY(lo, i32_of(*lr));
        auto hr = inst.read(r1);
        if (!hr) return fail("an unread operand");
        LTRY(hi, i32_of(*hr));
        return std::pair{lo, hi};
    };
    V lo, hi;
    if (op.kind == Operand::Kind::Vector) {
        LTRY(p, pair(Reg::v(op.code), Reg::v(static_cast<std::uint8_t>(op.code + 1))));
        lo = p.first, hi = p.second;
    } else if (op.kind == Operand::Kind::Scalar && op.code != NULL_CODE) {
        LTRY(p, pair(Reg::s(op.code), Reg::s(static_cast<std::uint8_t>(op.code + 1))));
        lo = p.first, hi = p.second;
    } else if (op.kind == Operand::Kind::Const && op.code == 128) {
        lo = s.m.i32(0);
        hi = s.m.i32(0);
    } else if (op.kind == Operand::Kind::Const && op.code >= 240 && op.code <= 248) {
        static constexpr double INLINE_F64[9] = {0.5, -0.5, 1.0, -1.0, 2.0, -2.0, 4.0, -4.0, 1.0 / 6.283185307179586};
        const std::uint64_t bits = std::bit_cast<std::uint64_t>(INLINE_F64[op.code - 240]);
        lo = s.m.i32(static_cast<std::uint32_t>(bits));
        hi = s.m.i32(static_cast<std::uint32_t>(bits >> 32));
    } else if (op.kind == Operand::Kind::Literal) {
        lo = s.m.i32(0);
        hi = s.m.i32(op.value);
    } else {
        return fail("a 64-bit float operand");
    }
    const std::size_t c = cur;
    if ((v.abs >> k) & 1) {
        V mask = s.m.i32(0x7FFFFFFF);
        hi = s.m.bin(c, Bin::And, hi, mask);
    }
    if ((v.neg >> k) & 1) {
        V sign = s.m.i32(0x80000000u);
        hi = s.m.bin(c, Bin::Xor, hi, sign);
    }
    return std::pair{lo, hi};
}

V Lower::f64_to_f32_bits(V lo, V hi) {
    const std::size_t c = cur;
    V k0 = s.m.i32(0);
    V k1 = s.m.i32(1);
    V sign_mask = s.m.i32(0x80000000u);
    V sign = s.m.bin(c, Bin::And, hi, sign_mask);
    V k20 = s.m.i32(20);
    V k7ff = s.m.i32(0x7FF);
    V exp64 = s.m.bin(c, Bin::LShr, hi, k20);
    exp64 = s.m.bin(c, Bin::And, exp64, k7ff);
    V frac_mask = s.m.i32(0x000FFFFF);
    V frac_hi = s.m.bin(c, Bin::And, hi, frac_mask);
    V frac_any = s.m.bin(c, Bin::Or, frac_hi, lo);
    V frac_nz = s.m.cmp(c, pred::NE, frac_any, k0);
    V k3 = s.m.i32(3);
    V k29 = s.m.i32(29);
    V m23_hi = s.m.bin(c, Bin::Shl, frac_hi, k3);
    V m23_lo = s.m.bin(c, Bin::LShr, lo, k29);
    V m23 = s.m.bin(c, Bin::Or, m23_hi, m23_lo);
    V rem_mask = s.m.i32(0x1FFFFFFF);
    V rem = s.m.bin(c, Bin::And, lo, rem_mask);
    V half_rem = s.m.i32(0x10000000);
    V gt_half = s.m.cmp(c, pred::IUGT, rem, half_rem);
    V eq_half = s.m.cmp(c, pred::EQ, rem, half_rem);
    V m23_odd_bit = s.m.bin(c, Bin::And, m23, k1);
    V m23_odd = s.m.cmp(c, pred::NE, m23_odd_bit, k0);
    V tie_up = s.m.bin(c, Bin::And, eq_half, m23_odd);
    V norm_round = s.m.bin(c, Bin::Or, gt_half, tie_up);
    V norm_inc = s.m.select(c, norm_round, k1, k0);
    V k896 = s.m.i32(896);
    V k23 = s.m.i32(23);
    V exp32 = s.m.bin(c, Bin::Sub, exp64, k896);
    V exp32_sh = s.m.bin(c, Bin::Shl, exp32, k23);
    V norm_body = s.m.bin(c, Bin::Add, exp32_sh, m23);
    norm_body = s.m.bin(c, Bin::Add, norm_body, norm_inc);
    V norm_res = s.m.bin(c, Bin::Or, sign, norm_body);
    V k897 = s.m.i32(897);
    V k32 = s.m.i32(32);
    V k31 = s.m.i32(31);
    V imp = s.m.i32(0x00800000);
    V sig24 = s.m.bin(c, Bin::Or, imp, m23);
    V raw_shift = s.m.bin(c, Bin::Sub, k897, exp64);
    V lt1 = s.m.cmp(c, pred::IULT, raw_shift, k1);
    V shift = s.m.select(c, lt1, k1, raw_shift);
    V gt23 = s.m.cmp(c, pred::IUGT, shift, k23);
    shift = s.m.select(c, gt23, k23, shift);
    V sub_m = s.m.bin(c, Bin::LShr, sig24, shift);
    V inv_shift = s.m.bin(c, Bin::Sub, k32, shift);
    V lost = s.m.bin(c, Bin::Shl, sig24, inv_shift);
    V round_bit = s.m.bin(c, Bin::LShr, lost, k31);
    V round_on = s.m.cmp(c, pred::NE, round_bit, k0);
    V low31 = s.m.i32(0x7FFFFFFF);
    V lost_lo = s.m.bin(c, Bin::And, lost, low31);
    V sticky = s.m.bin(c, Bin::Or, lost_lo, rem);
    V sticky_on = s.m.cmp(c, pred::NE, sticky, k0);
    V sub_odd_bit = s.m.bin(c, Bin::And, sub_m, k1);
    V sub_odd = s.m.cmp(c, pred::NE, sub_odd_bit, k0);
    V sub_tie = s.m.bin(c, Bin::Or, sticky_on, sub_odd);
    V sub_round = s.m.bin(c, Bin::And, round_on, sub_tie);
    V sub_inc = s.m.select(c, sub_round, k1, k0);
    V sub_body = s.m.bin(c, Bin::Add, sub_m, sub_inc);
    V sub_res = s.m.bin(c, Bin::Or, sign, sub_body);
    V k873 = s.m.i32(873);
    V eq873 = s.m.cmp(c, pred::EQ, exp64, k873);
    V round_min = s.m.bin(c, Bin::And, eq873, frac_nz);
    V min_bit = s.m.select(c, round_min, k1, k0);
    V under_res = s.m.bin(c, Bin::Or, sign, min_bit);
    V is_exp_all = s.m.cmp(c, pred::EQ, exp64, k7ff);
    V nan = s.m.bin(c, Bin::And, is_exp_all, frac_nz);
    V inf_bits = s.m.i32(0x7F800000);
    V qnan_bits = s.m.i32(0x7FC00000);
    V nan_body = s.m.bin(c, Bin::Or, qnan_bits, m23);
    V over_body = s.m.select(c, nan, nan_body, inf_bits);
    V over_res = s.m.bin(c, Bin::Or, sign, over_body);
    V k874 = s.m.i32(874);
    V k1151 = s.m.i32(1151);
    V is_under = s.m.cmp(c, pred::IULT, exp64, k874);
    V is_sub = s.m.cmp(c, pred::IULT, exp64, k897);
    V is_over = s.m.cmp(c, pred::IUGE, exp64, k1151);
    V r = s.m.select(c, is_over, over_res, norm_res);
    r = s.m.select(c, is_sub, sub_res, r);
    return s.m.select(c, is_under, under_res, r);
}

V Lower::join64(V lo, V hi) {
    const std::size_t c = cur;
    Ty ty = s.m.int_ty(64);
    lo = s.m.cast(c, Cast::ZExt, lo, ty);
    hi = s.m.cast(c, Cast::ZExt, hi, ty);
    V shift = s.m.int_const(ty, 32);
    hi = s.m.bin(c, Bin::Shl, hi, shift);
    return s.m.bin(c, Bin::Or, lo, hi);
}

std::pair<V, V> Lower::split64(V xv) {
    const std::size_t c = cur;
    Ty i64t = s.m.int_ty(64);
    V k32 = s.m.int_const(i64t, 32);
    V lo = s.m.cast(c, Cast::Trunc, xv, s.t.i32);
    V hi = s.m.bin(c, Bin::LShr, xv, k32);
    hi = s.m.cast(c, Cast::Trunc, hi, s.t.i32);
    return {lo, hi};
}

R<V> Lower::half_src(const Inst& inst, std::size_t k) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (k >= v.src.size()) return fail("a missing operand");
    const Operand op = v.src[k];
    bool high = ((v.opsel >> k) & 1) != 0;
    if (v.sdwa) {
        const std::uint8_t sel = k < v.sdwa->src_sel.size() ? v.sdwa->src_sel[k] : std::uint8_t{6};
        if (sel == 5) high = true;
        else if (sel != 4 && sel != 6) return fail("a byte select on a 16-bit operation");
    }
    V xv;
    if (src0 && k == 0) {
        xv = *src0;
    } else {
        LTRY(o, f16_operand(inst, op));
        xv = o;
    }
    const std::size_t c = cur;
    if (high) {
        V k16 = s.m.i32(16);
        xv = s.m.bin(c, Bin::LShr, xv, k16);
    }
    V m = s.m.i32(0xFFFF);
    return s.m.bin(c, Bin::And, xv, m);
}

R<V> Lower::half_fsrc(const Inst& inst, std::size_t k) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    LTRY(h, half_src(inst, k));
    Ty f32t = s.t.f32;
    V fv = s.op(cur, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{h});
    if ((v.abs >> k) & 1) fv = unary(6, fv);
    if ((v.neg >> k) & 1) {
        V z = s.m.f32(0x80000000u);
        fv = s.m.bin(cur, Bin::Sub, z, fv);
    }
    return fv;
}

R<void> Lower::write_half(const Inst& inst, V xv, std::optional<V> g) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a 16-bit result outside a VGPR");
    const std::uint8_t reg = v.dst->code;
    bool high = ((v.opsel >> 3) & 1) != 0;
    bool keep = true;
    if (v.sdwa) {
        const std::uint8_t sel = v.sdwa->dst_sel, unused = v.sdwa->dst_unused;
        if (sel == 4 && unused == 2) {
        } else if (sel == 5 && unused == 2) {
            high = true;
        } else if (sel == 4 || sel == 6) {
            keep = false;
        } else if (sel == 5) {
            high = true, keep = false;
        } else {
            return fail("an SDWA destination of a 16-bit operation");
        }
    }
    const std::size_t c = cur;
    std::optional<V> got;
    if (auto o = inst.read(Reg::v(reg))) {
        auto rr = i32_of(*o);
        if (rr && keep) got = *rr;
    }
    V old = got ? *got : s.m.i32(0);
    V k16 = s.m.i32(16);
    V low = s.m.i32(0xFFFF);
    xv = s.m.bin(c, Bin::And, xv, low);
    V r;
    if (high) {
        V o = s.m.bin(c, Bin::And, old, low);
        V sh = s.m.bin(c, Bin::Shl, xv, k16);
        r = s.m.bin(c, Bin::Or, o, sh);
    } else {
        V keepv = s.m.i32(0xFFFF0000u);
        V o = s.m.bin(c, Bin::And, old, keepv);
        r = s.m.bin(c, Bin::Or, o, xv);
    }
    write_placed(inst, Reg::v(reg), r, g);
    return {};
}

namespace {
constexpr std::string_view FLOAT2[] = {"v_add_f16", "v_sub_f16", "v_subrev_f16", "v_mul_f16", "v_max_f16", "v_min_f16"};
constexpr std::string_view FLOAT3[] = {"v_fma_f16", "v_mad_f16", "v_fmac_f16", "v_mac_f16", "v_max3_f16", "v_min3_f16", "v_med3_f16"};
constexpr std::string_view FLOAT1[] = {"v_rcp_f16",   "v_sqrt_f16",  "v_rsq_f16",  "v_log_f16",  "v_exp_f16",
                                       "v_fract_f16", "v_trunc_f16", "v_floor_f16", "v_ceil_f16", "v_rndne_f16",
                                       "v_sin_f16",   "v_cos_f16",   "v_cvt_f16_u16", "v_cvt_f16_i16"};
constexpr std::string_view INT16[] = {"v_add_nc_u16",  "v_sub_nc_u16",  "v_subrev_nc_u16", "v_mul_lo_u16",
                                      "v_lshlrev_b16", "v_lshrrev_b16", "v_ashrrev_i16",   "v_max_u16",
                                      "v_max_i16",     "v_min_u16",     "v_min_i16",       "v_cvt_u16_f16",
                                      "v_cvt_i16_f16", "v_cvt_norm_i16_f16", "v_cvt_norm_u16_f16"};
template <std::size_t N>
bool listed_in(const std::string_view (&l)[N], std::string_view n) {
    return std::ranges::find(l, n) != std::end(l);
}
}  // namespace

std::optional<R<void>> Lower::valu16(const Inst& inst, std::string_view name, std::optional<V> g) {
    if (!listed_in(FLOAT1, name) && !listed_in(FLOAT2, name) && !listed_in(FLOAT3, name) && !listed_in(INT16, name) &&
        name != "v_cvt_f16_f32" && name != "v_cvt_f32_f16") {
        return std::nullopt;
    }
    return valu16_op(inst, name, g, FLOAT1, FLOAT2, FLOAT3);
}

R<void> Lower::valu16_op(const Inst& inst, std::string_view name, std::optional<V> g, std::span<const std::string_view> float1,
                         std::span<const std::string_view> float2, std::span<const std::string_view> float3) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    const std::size_t c = cur;
    Ty i32t = s.t.i32;
    Ty f32t = s.t.f32;
    auto in = [&](std::span<const std::string_view> l) { return std::ranges::find(l, name) != l.end(); };
    if (name == "v_cvt_f32_f16") {
        LTRY(fv, half_fsrc(inst, 0));
        return write_f(inst, fv, g);
    }
    auto float_result = [&](V fv) -> R<void> {
        if (v.omod != 0) {
            static constexpr float FACTOR[] = {1.0f, 2.0f, 4.0f, 0.5f};
            V k = s.m.f32(std::bit_cast<std::uint32_t>(FACTOR[v.omod & 3]));
            fv = s.m.bin(cur, Bin::Mul, fv, k);
        }
        if (v.clamp) fv = unary(7, fv);
        V h = f16_narrow(fv);
        return write_half(inst, h, g);
    };
    if (name == "v_cvt_f16_f32") {
        LTRY(fv, fsrc(inst, 0));
        return float_result(fv);
    }
    if (in(float2)) {
        LTRY(a, half_fsrc(inst, 0));
        LTRY(b, half_fsrc(inst, 1));
        V r;
        if (name == "v_add_f16") r = s.m.bin(c, Bin::Add, a, b);
        else if (name == "v_sub_f16") r = s.m.bin(c, Bin::Sub, a, b);
        else if (name == "v_subrev_f16") r = s.m.bin(c, Bin::Sub, b, a);
        else if (name == "v_mul_f16") r = s.m.bin(c, Bin::Mul, a, b);
        else if (name == "v_max_f16") r = max_min(true, a, b);
        else r = max_min(false, a, b);
        return float_result(r);
    }
    if (in(float3)) {
        LTRY(a, half_fsrc(inst, 0));
        LTRY(b, half_fsrc(inst, 1));
        V acc;
        if (name == "v_fmac_f16" || name == "v_mac_f16") {
            if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("an accumulator");
            auto av = inst.read(Reg::v(v.dst->code));
            if (!av) return fail("an accumulator");
            LTRY(xv, i32_of(*av));
            if ((v.opsel >> 3) & 1) {
                V k16 = s.m.i32(16);
                xv = s.m.bin(c, Bin::LShr, xv, k16);
            }
            V m = s.m.i32(0xFFFF);
            xv = s.m.bin(c, Bin::And, xv, m);
            acc = s.op(c, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{xv});
        } else {
            LTRY(a2, half_fsrc(inst, 2));
            acc = a2;
        }
        V r;
        if (name == "v_fma_f16" || name == "v_fmac_f16" || name == "v_mad_f16" || name == "v_mac_f16") {
            r = fmad(a, b, acc);
        } else if (name == "v_max3_f16") {
            V t = max_min(true, a, b);
            r = max_min(true, t, acc);
        } else if (name == "v_min3_f16") {
            V t = max_min(false, a, b);
            r = max_min(false, t, acc);
        } else {
            r = med3(a, b, acc);
        }
        return float_result(r);
    }
    if (in(float1)) {
        V r;
        if (name == "v_cvt_f16_u16" || name == "v_cvt_f16_i16") {
            LTRY(x0, half_src(inst, 0));
            V xv = x0;
            Cast op = Cast::UiToFp;
            if (name == "v_cvt_f16_i16") {
                V k16 = s.m.i32(16);
                V t = s.m.bin(c, Bin::Shl, xv, k16);
                xv = s.m.bin(c, Bin::AShr, t, k16);
                op = Cast::SiToFp;
            }
            r = s.m.cast(c, op, xv, f32t);
        } else if (name == "v_rcp_f16") {
            LTRY(a, half_fsrc(inst, 0));
            V one = s.m.f32(std::bit_cast<std::uint32_t>(1.0f));
            r = s.m.bin(c, Bin::SDiv, one, a);
        } else {
            LTRY(a, half_fsrc(inst, 0));
            std::uint32_t op;
            if (name == "v_sqrt_f16") op = 24;
            else if (name == "v_rsq_f16") op = 25;
            else if (name == "v_log_f16") op = 23;
            else if (name == "v_exp_f16") op = 21;
            else if (name == "v_fract_f16") op = 22;
            else if (name == "v_trunc_f16") op = 29;
            else if (name == "v_floor_f16") op = 27;
            else if (name == "v_ceil_f16") op = 28;
            else if (name == "v_rndne_f16") op = 26;
            else if (name == "v_sin_f16") op = 13;
            else op = 12;
            if (op == 12 || op == 13) r = trig_turns(a, op == 12);
            else if (op == 22) r = fract(a, 1.0f - 1.0f / 4096.0f, 1.0f - 1.0f / 2048.0f);
            else r = unary(op, a);
        }
        return float_result(r);
    }
    if (name == "v_cvt_u16_f16" || name == "v_cvt_i16_f16") {
        if (v.clamp || v.omod != 0) return fail("modifiers on a 16-bit integer operation");
        LTRY(a, half_fsrc(inst, 0));
        const bool u = name == "v_cvt_u16_f16";
        V lo = s.m.f32(std::bit_cast<std::uint32_t>(u ? 0.0f : -32768.0f));
        V hi = s.m.f32(std::bit_cast<std::uint32_t>(u ? 65535.0f : 32767.0f));
        V t = binary(35, a, lo);
        t = binary(36, t, hi);
        V r = s.m.cast(c, Cast::FpToSi, t, i32t);
        V nan = s.m.cmp(c, pred::UNO, a, a);
        V z = s.m.i32(0);
        r = s.m.select(c, nan, z, r);
        return write_half(inst, r, g);
    }
    if (name == "v_cvt_norm_i16_f16" || name == "v_cvt_norm_u16_f16") {
        if (v.clamp || v.omod != 0) return fail("modifiers on a 16-bit integer operation");
        LTRY(r, cvt_norm16(inst, name == "v_cvt_norm_i16_f16"));
        return write_half(inst, r, g);
    }
    if (v.clamp || v.omod != 0 || v.abs != 0 || v.neg != 0) return fail("modifiers on a 16-bit integer operation");
    LTRY(a0, half_src(inst, 0));
    LTRY(b0, half_src(inst, 1));
    V a = a0, b = b0;
    V k16 = s.m.i32(16);
    auto sext = [&](V xv) {
        V t = s.m.bin(c, Bin::Shl, xv, k16);
        return s.m.bin(c, Bin::AShr, t, k16);
    };
    if (name.ends_with("_i16")) {
        a = sext(a);
        b = sext(b);
    }
    V k15 = s.m.i32(15);
    V r;
    if (name == "v_add_nc_u16") r = s.m.bin(c, Bin::Add, a, b);
    else if (name == "v_sub_nc_u16") r = s.m.bin(c, Bin::Sub, a, b);
    else if (name == "v_subrev_nc_u16") r = s.m.bin(c, Bin::Sub, b, a);
    else if (name == "v_mul_lo_u16") r = s.m.bin(c, Bin::Mul, a, b);
    else if (name == "v_lshlrev_b16" || name == "v_lshrrev_b16" || name == "v_ashrrev_i16") {
        V sh = s.m.bin(c, Bin::And, a, k15);
        V xv = name == "v_ashrrev_i16" ? sext(b) : b;
        Bin op = name == "v_lshlrev_b16" ? Bin::Shl : name == "v_lshrrev_b16" ? Bin::LShr : Bin::AShr;
        r = s.m.bin(c, op, xv, sh);
    } else {
        std::uint8_t p = name == "v_max_u16" ? pred::IUGT : name == "v_min_u16" ? pred::IULT : name == "v_max_i16" ? pred::SGT : pred::SLT;
        V t = s.m.cmp(c, p, a, b);
        r = s.m.select(c, t, a, b);
    }
    return write_half(inst, r, g);
}

R<V> Lower::cvt_norm16(const Inst& inst, bool is_signed) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    const std::size_t c = cur;
    auto k = [&](std::uint32_t xv) { return s.m.i32(xv); };
    LTRY(h0, half_src(inst, 0));
    V h = h0;
    if (v.abs & 1) {
        V m = k(0x7FFF);
        h = s.m.bin(c, Bin::And, h, m);
    }
    if (v.neg & 1) {
        V m = k(0x8000);
        h = s.m.bin(c, Bin::Xor, h, m);
    }
    const std::uint32_t scale = is_signed ? 0x7FFF : 0xFFFF;
    V k0 = k(0), k1 = k(1), k10 = k(10);
    V mag_mask = k(0x7FFF);
    V mag = s.m.bin(c, Bin::And, h, mag_mask);
    V k15 = k(15);
    V neg = s.m.bin(c, Bin::LShr, h, k15);
    neg = s.m.cmp(c, pred::NE, neg, k0);
    V ex = s.m.bin(c, Bin::LShr, mag, k10);
    V man_mask = k(0x3FF);
    V man = s.m.bin(c, Bin::And, mag, man_mask);
    V implicit = k(0x400);
    V normal = s.m.bin(c, Bin::Or, man, implicit);
    V sub = s.m.cmp(c, pred::EQ, ex, k0);
    V m = s.m.select(c, sub, man, normal);
    V k25 = k(25);
    V s_norm = s.m.bin(c, Bin::Sub, k25, ex);
    V k24 = k(24);
    V sh = s.m.select(c, sub, k24, s_norm);
    V ks = k(scale);
    V p = s.m.bin(c, Bin::Mul, m, ks);
    V q = s.m.bin(c, Bin::LShr, p, sh);
    V one_s = s.m.bin(c, Bin::Shl, k1, sh);
    V low_mask = s.m.bin(c, Bin::Sub, one_s, k1);
    V rem = s.m.bin(c, Bin::And, p, low_mask);
    V half = s.m.bin(c, Bin::LShr, one_s, k1);
    V above = s.m.cmp(c, pred::IUGT, rem, half);
    V tie = s.m.cmp(c, pred::EQ, rem, half);
    V odd = s.m.bin(c, Bin::And, q, k1);
    odd = s.m.cmp(c, pred::NE, odd, k0);
    V tie_up = s.m.bin(c, Bin::And, tie, odd);
    V up = s.m.bin(c, Bin::Or, above, tie_up);
    V r = s.m.select(c, up, k1, k0);
    r = s.m.bin(c, Bin::Add, q, r);
    V one_h = k(0x3C00);
    V big = s.m.cmp(c, pred::IUGE, mag, one_h);
    r = s.m.select(c, big, ks, r);
    V inf = k(0x7C00);
    V nan = s.m.cmp(c, pred::IUGT, mag, inf);
    r = s.m.select(c, nan, k0, r);
    if (is_signed) {
        V n = s.m.bin(c, Bin::Sub, k0, r);
        r = s.m.select(c, neg, n, r);
    } else {
        r = s.m.select(c, neg, k0, r);
    }
    V m16 = k(0xFFFF);
    return s.m.bin(c, Bin::And, r, m16);
}

R<V> Lower::packed_src(const Inst& inst, std::size_t k, bool high, bool is_float) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (k >= v.src.size()) return fail("a missing operand");
    const Operand op = v.src[k];
    const bool sel = (((high ? v.opsel_hi : v.opsel) >> k) & 1) != 0;
    V xv;
    if (is_float) {
        LTRY(o, f16_operand(inst, op));
        xv = o;
    } else {
        LTRY(o, operand(inst, op));
        xv = o;
    }
    const std::size_t c = cur;
    if (sel) {
        V k16 = s.m.i32(16);
        xv = s.m.bin(c, Bin::LShr, xv, k16);
    }
    V m = s.m.i32(0xFFFF);
    return s.m.bin(c, Bin::And, xv, m);
}

R<void> Lower::packed16(const Inst& inst, std::string_view op, std::optional<V> g) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    const bool is_float = op.ends_with("_f16");
    std::size_t n;
    if (op == "fma_f16" || op == "mad_u16" || op == "mad_i16") {
        n = 3;
    } else if (op == "add_f16" || op == "mul_f16" || op == "min_f16" || op == "max_f16" || op == "add_u16" || op == "sub_u16" ||
               op == "add_i16" || op == "sub_i16" || op == "mul_lo_u16" || op == "lshlrev_b16" || op == "lshrrev_b16" ||
               op == "ashrrev_i16" || op == "max_u16" || op == "min_u16" || op == "max_i16" || op == "min_i16") {
        n = 2;
    } else {
        return fail("a packed 16-bit operation");
    }
    if (v.omod != 0 || (!is_float && (v.clamp || v.neg != 0 || v.neg_hi != 0))) return fail("modifiers on a packed integer operation");
    const std::size_t c = cur;
    Ty f32t = s.t.f32;
    std::vector<V> halves;
    for (bool high : {false, true}) {
        std::vector<V> xs;
        for (std::size_t k = 0; k < n; ++k) {
            LTRY(h, packed_src(inst, k, high, is_float));
            if (is_float) {
                V fv = s.op(c, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{h});
                const std::uint8_t neg = high ? v.neg_hi : v.neg;
                if ((neg >> k) & 1) {
                    V z = s.m.f32(0x80000000u);
                    fv = s.m.bin(c, Bin::Sub, z, fv);
                }
                xs.push_back(fv);
            } else {
                xs.push_back(h);
            }
        }
        V r;
        if (is_float) {
            V fv;
            if (op == "add_f16") fv = s.m.bin(c, Bin::Add, xs[0], xs[1]);
            else if (op == "mul_f16") fv = s.m.bin(c, Bin::Mul, xs[0], xs[1]);
            else if (op == "min_f16") fv = max_min(false, xs[0], xs[1]);
            else if (op == "max_f16") fv = max_min(true, xs[0], xs[1]);
            else fv = fmad(xs[0], xs[1], xs[2]);
            if (v.clamp) fv = unary(7, fv);
            r = f16_narrow(fv);
        } else {
            V k16 = s.m.i32(16);
            auto sext = [&](V xv) {
                V t = s.m.bin(c, Bin::Shl, xv, k16);
                return s.m.bin(c, Bin::AShr, t, k16);
            };
            if (op.ends_with("_i16")) {
                for (V& xv : xs) xv = sext(xv);
            }
            V k15 = s.m.i32(15);
            if (op == "add_u16" || op == "add_i16") r = s.m.bin(c, Bin::Add, xs[0], xs[1]);
            else if (op == "sub_u16" || op == "sub_i16") r = s.m.bin(c, Bin::Sub, xs[0], xs[1]);
            else if (op == "mul_lo_u16") r = s.m.bin(c, Bin::Mul, xs[0], xs[1]);
            else if (op == "mad_u16" || op == "mad_i16") {
                V m = s.m.bin(c, Bin::Mul, xs[0], xs[1]);
                r = s.m.bin(c, Bin::Add, m, xs[2]);
            } else if (op == "lshlrev_b16" || op == "lshrrev_b16" || op == "ashrrev_i16") {
                V sh = s.m.bin(c, Bin::And, xs[0], k15);
                Bin o = op == "lshlrev_b16" ? Bin::Shl : op == "lshrrev_b16" ? Bin::LShr : Bin::AShr;
                V xv = op == "ashrrev_i16" ? sext(xs[1]) : xs[1];
                r = s.m.bin(c, o, xv, sh);
            } else {
                std::uint8_t p = op == "max_u16" ? pred::IUGT : op == "min_u16" ? pred::IULT : op == "max_i16" ? pred::SGT : pred::SLT;
                V t = s.m.cmp(c, p, xs[0], xs[1]);
                r = s.m.select(c, t, xs[0], xs[1]);
            }
        }
        V m = s.m.i32(0xFFFF);
        halves.push_back(s.m.bin(c, Bin::And, r, m));
    }
    V k16 = s.m.i32(16);
    V hi = s.m.bin(c, Bin::Shl, halves[1], k16);
    V r = s.m.bin(c, Bin::Or, halves[0], hi);
    if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a packed result outside a VGPR");
    write(inst, Reg::v(v.dst->code), r, g);
    return {};
}

R<V> Lower::integer(const Inst& inst, std::string_view name) {
    const std::size_t c = cur;
    auto sv = [&](std::size_t k) { return src(inst, k); };
    auto k = [&](std::uint32_t xv) { return s.m.i32(xv); };
    auto m31 = [&](V xv) {
        V k31 = s.m.i32(31);
        return s.m.bin(c, Bin::And, xv, k31);
    };
    auto is = [&](std::initializer_list<std::string_view> names) {
        for (auto n : names) {
            if (name == n) return true;
        }
        return false;
    };
    if (is({"v_and_b32", "v_or_b32", "v_xor_b32", "v_add_nc_u32", "v_sub_nc_u32", "v_subrev_nc_u32", "v_mul_lo_u32"})) {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        if (name == "v_and_b32") return s.m.bin(c, Bin::And, a, b);
        if (name == "v_or_b32") return s.m.bin(c, Bin::Or, a, b);
        if (name == "v_xor_b32") return s.m.bin(c, Bin::Xor, a, b);
        if (name == "v_add_nc_u32") return s.m.bin(c, Bin::Add, a, b);
        if (name == "v_sub_nc_u32") return s.m.bin(c, Bin::Sub, a, b);
        if (name == "v_subrev_nc_u32") return s.m.bin(c, Bin::Sub, b, a);
        return s.m.bin(c, Bin::Mul, a, b);
    }
    if (name == "v_xnor_b32") {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        V xv = s.m.bin(c, Bin::Xor, a, b);
        V ones = k(UINT32_MAX);
        return s.m.bin(c, Bin::Xor, xv, ones);
    }
    if (name == "v_not_b32") {
        LTRY(a, sv(0));
        V ones = k(UINT32_MAX);
        return s.m.bin(c, Bin::Xor, a, ones);
    }
    if (is({"v_lshlrev_b32", "v_lshrrev_b32", "v_ashrrev_i32"})) {
        LTRY(sh0, sv(0));
        LTRY(a, sv(1));
        V sh = m31(sh0);
        Bin op = name == "v_lshlrev_b32" ? Bin::Shl : name == "v_lshrrev_b32" ? Bin::LShr : Bin::AShr;
        return s.m.bin(c, op, a, sh);
    }
    if (is({"v_lshl_add_u32", "v_lshl_or_b32", "v_add_lshl_u32", "v_and_or_b32", "v_or3_b32", "v_xad_u32", "v_add3_u32", "v_xor3_b32"})) {
        LTRY(a, sv(0));
        LTRY(b0, sv(1));
        LTRY(d0, sv(2));
        if (name == "v_lshl_add_u32" || name == "v_lshl_or_b32") {
            V b = m31(b0);
            V t = s.m.bin(c, Bin::Shl, a, b);
            return s.m.bin(c, name == "v_lshl_add_u32" ? Bin::Add : Bin::Or, t, d0);
        }
        if (name == "v_add_lshl_u32") {
            V t = s.m.bin(c, Bin::Add, a, b0);
            V d = m31(d0);
            return s.m.bin(c, Bin::Shl, t, d);
        }
        Bin o1, o2;
        if (name == "v_and_or_b32") o1 = Bin::And, o2 = Bin::Or;
        else if (name == "v_or3_b32") o1 = Bin::Or, o2 = Bin::Or;
        else if (name == "v_xad_u32") o1 = Bin::Xor, o2 = Bin::Add;
        else if (name == "v_add3_u32") o1 = Bin::Add, o2 = Bin::Add;
        else o1 = Bin::Xor, o2 = Bin::Xor;
        V t = s.m.bin(c, o1, a, b0);
        return s.m.bin(c, o2, t, d0);
    }
    if (name == "v_mul_u32_u24" || name == "v_mul_i32_i24") {
        LTRY(a0, sv(0));
        LTRY(b0, sv(1));
        V sh = k(8);
        Bin op = name == "v_mul_i32_i24" ? Bin::AShr : Bin::LShr;
        V a = s.m.bin(c, Bin::Shl, a0, sh);
        a = s.m.bin(c, op, a, sh);
        V b = s.m.bin(c, Bin::Shl, b0, sh);
        b = s.m.bin(c, op, b, sh);
        return s.m.bin(c, Bin::Mul, a, b);
    }
    if (name == "v_bfe_u32" || name == "v_bfe_i32") {
        LTRY(a, sv(0));
        LTRY(off, sv(1));
        LTRY(w0, sv(2));
        V w = m31(w0);
        return bfe(a, off, w, name == "v_bfe_i32");
    }
    if (name == "v_bfi_b32") {
        LTRY(m, sv(0));
        LTRY(a, sv(1));
        LTRY(b, sv(2));
        V ones = k(UINT32_MAX);
        V nm = s.m.bin(c, Bin::Xor, m, ones);
        V xv = s.m.bin(c, Bin::And, m, a);
        V y = s.m.bin(c, Bin::And, nm, b);
        return s.m.bin(c, Bin::Or, xv, y);
    }
    if (is({"v_max_i32", "v_min_i32", "v_max_u32", "v_min_u32"})) {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        std::uint8_t p = name == "v_max_i32" ? pred::SGT : name == "v_min_i32" ? pred::SLT : name == "v_max_u32" ? pred::IUGT : pred::IULT;
        V t = s.m.cmp(c, p, a, b);
        return s.m.select(c, t, a, b);
    }
    if (name == "v_mul_hi_u32" || name == "v_mul_hi_i32") {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        return mul_hi(a, b, name == "v_mul_hi_i32");
    }
    if (name == "v_alignbit_b32" || name == "v_alignbyte_b32") {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        LTRY(sh0, sv(2));
        V sh;
        if (name == "v_alignbyte_b32") {
            V three = k(3);
            V t = s.m.bin(c, Bin::And, sh0, three);
            V k3 = k(3);
            sh = s.m.bin(c, Bin::Shl, t, k3);
        } else {
            sh = m31(sh0);
        }
        V k32 = k(32);
        V lo = s.m.bin(c, Bin::LShr, b, sh);
        V left = s.m.bin(c, Bin::Sub, k32, sh);
        left = m31(left);
        V hi = s.m.bin(c, Bin::Shl, a, left);
        V zero = k(0);
        V none = s.m.cmp(c, pred::EQ, sh, zero);
        hi = s.m.select(c, none, zero, hi);
        return s.m.bin(c, Bin::Or, lo, hi);
    }
    if (name == "v_bfrev_b32") {
        LTRY(a, sv(0));
        return s.op(c, "unary.i32", Attr::ReadNone, s.t.i32, 30, std::array{a});
    }
    if (name == "v_bcnt_u32_b32") {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        V n = s.op(c, "unaryBits.i32", Attr::ReadNone, s.t.i32, 31, std::array{a});
        return s.m.bin(c, Bin::Add, n, b);
    }
    if (name == "v_mad_u32_u24" || name == "v_mad_i32_i24") {
        LTRY(a0, sv(0));
        LTRY(b0, sv(1));
        LTRY(d, sv(2));
        V sh = k(8);
        Bin op = name == "v_mad_i32_i24" ? Bin::AShr : Bin::LShr;
        V a = s.m.bin(c, Bin::Shl, a0, sh);
        a = s.m.bin(c, op, a, sh);
        V b = s.m.bin(c, Bin::Shl, b0, sh);
        b = s.m.bin(c, op, b, sh);
        V m = s.m.bin(c, Bin::Mul, a, b);
        return s.m.bin(c, Bin::Add, m, d);
    }
    if (is({"v_min3_i32", "v_max3_i32", "v_min3_u32", "v_max3_u32", "v_med3_i32", "v_med3_u32"})) {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        LTRY(d, sv(2));
        const bool sg = name.ends_with("i32");
        const std::uint8_t lt = sg ? pred::SLT : pred::IULT, gt = sg ? pred::SGT : pred::IUGT;
        auto pick = [&](std::uint8_t p, V xv, V y) {
            V t = s.m.cmp(c, p, xv, y);
            return s.m.select(c, t, xv, y);
        };
        auto kind = name.substr(2, 4);
        if (kind == "min3") {
            V t = pick(lt, a, b);
            return pick(lt, t, d);
        }
        if (kind == "max3") {
            V t = pick(gt, a, b);
            return pick(gt, t, d);
        }
        V lo = pick(lt, a, b);
        V hi = pick(gt, a, b);
        V t = pick(lt, hi, d);
        return pick(gt, lo, t);
    }
    if (name == "v_perm_b32") {
        const auto& v = std::get<gfx10::Valu>(inst.fields);
        std::uint32_t sel;
        if (v.src.size() > 2 && v.src[2].kind == Operand::Kind::Literal) {
            sel = v.src[2].value;
        } else if (v.src.size() > 2 && v.src[2].kind == Operand::Kind::Const) {
            auto xv = resource::inline_constant(v.src[2].code);
            if (!xv) return fail(name);
            sel = *xv;
        } else {
            LTRY(a, sv(0));
            LTRY(b, sv(1));
            LTRY(svv, sv(2));
            V r = k(0);
            for (std::uint32_t i = 0; i < 4; ++i) {
                V sh = k(8 * i);
                V ff = k(0xFF);
                V sl = s.m.bin(c, Bin::LShr, svv, sh);
                sl = s.m.bin(c, Bin::And, sl, ff);
                V four = k(4);
                V zero = k(0);
                V high = s.m.bin(c, Bin::And, sl, four);
                high = s.m.cmp(c, pred::NE, high, zero);
                V word = s.m.select(c, high, a, b);
                V three = k(3);
                V index = s.m.bin(c, Bin::And, sl, three);
                V bitsv = s.m.bin(c, Bin::Shl, index, three);
                V xv = s.m.bin(c, Bin::LShr, word, bitsv);
                V byte = s.m.bin(c, Bin::And, xv, ff);
                const std::array<std::tuple<std::uint32_t, V, std::uint32_t>, 4> signs{
                    {{8, b, 15}, {9, b, 31}, {10, a, 15}, {11, a, 31}}};
                for (const auto& [n, srcv, bit] : signs) {
                    V left = k(31 - bit);
                    V t = s.m.bin(c, Bin::Shl, srcv, left);
                    V k31 = k(31);
                    t = s.m.bin(c, Bin::AShr, t, k31);
                    t = s.m.bin(c, Bin::And, t, ff);
                    V kn = k(n);
                    V eq = s.m.cmp(c, pred::EQ, sl, kn);
                    byte = s.m.select(c, eq, t, byte);
                }
                V k12 = k(12);
                V z = k(0);
                V is12 = s.m.cmp(c, pred::EQ, sl, k12);
                byte = s.m.select(c, is12, z, byte);
                V above = s.m.cmp(c, pred::IUGT, sl, k12);
                byte = s.m.select(c, above, ff, byte);
                V at = k(8 * i);
                byte = s.m.bin(c, Bin::Shl, byte, at);
                r = s.m.bin(c, Bin::Or, r, byte);
            }
            return r;
        }
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        V r = k(0);
        for (std::uint32_t i = 0; i < 4; ++i) {
            const std::uint32_t pick = (sel >> (8 * i)) & 0xFF;
            V byte;
            if (pick <= 7) {
                V srcv = pick < 4 ? b : a;
                const std::uint32_t n = pick < 4 ? pick : pick - 4;
                V sh = k(8 * n);
                V t = s.m.bin(c, Bin::LShr, srcv, sh);
                V ff = k(0xFF);
                byte = s.m.bin(c, Bin::And, t, ff);
            } else if (pick <= 11) {
                V srcv = pick < 10 ? b : a;
                const std::uint32_t bit = pick % 2 == 0 ? 15 : 31;
                V left = k(31 - bit);
                V t = s.m.bin(c, Bin::Shl, srcv, left);
                V k31 = k(31);
                t = s.m.bin(c, Bin::AShr, t, k31);
                V ff = k(0xFF);
                byte = s.m.bin(c, Bin::And, t, ff);
            } else if (pick == 12) {
                continue;
            } else {
                byte = k(0xFF);
            }
            V at = k(8 * i);
            byte = s.m.bin(c, Bin::Shl, byte, at);
            r = s.m.bin(c, Bin::Or, r, byte);
        }
        return r;
    }
    if (name == "v_bfm_b32") {
        LTRY(a0, sv(0));
        LTRY(b0, sv(1));
        V one = k(1);
        V a = m31(a0);
        V b = m31(b0);
        V m = s.m.bin(c, Bin::Shl, one, a);
        m = s.m.bin(c, Bin::Sub, m, one);
        return s.m.bin(c, Bin::Shl, m, b);
    }
    if (name == "v_cvt_pk_u8_f32") {
        LTRY(f0, fsrc(inst, 0));
        LTRY(b, sv(1));
        LTRY(d0, sv(2));
        V fv = unary(26, f0);
        V zero = s.m.f32(0);
        V max = s.m.f32(std::bit_cast<std::uint32_t>(255.0f));
        fv = binary(35, fv, zero);
        fv = binary(36, fv, max);
        V xv = s.m.cast(c, Cast::FpToUi, fv, s.t.i32);
        V three = k(3);
        V k3 = k(3);
        V sh = s.m.bin(c, Bin::And, b, three);
        sh = s.m.bin(c, Bin::Shl, sh, k3);
        xv = s.m.bin(c, Bin::Shl, xv, sh);
        V ff = k(0xFF);
        V hole = s.m.bin(c, Bin::Shl, ff, sh);
        V ones = k(UINT32_MAX);
        hole = s.m.bin(c, Bin::Xor, hole, ones);
        V d = s.m.bin(c, Bin::And, d0, hole);
        return s.m.bin(c, Bin::Or, d, xv);
    }
    if (name == "v_ffbl_b32") {
        LTRY(a, sv(0));
        return s.op(c, "unaryBits.i32", Attr::ReadNone, s.t.i32, 32, std::array{a});
    }
    if (name == "v_mbcnt_lo_u32_b32" || name == "v_mbcnt_hi_u32_b32") {
        LTRY(a, sv(0));
        LTRY(b, sv(1));
        if (mask_data == MaskData::Host) {
            const auto& v = std::get<gfx10::Valu>(inst.fields);
            bool host = false;
            if (!v.src.empty()) {
                const Operand& o = v.src[0];
                if (o.kind == Operand::Kind::Const && o.code == 193) {
                    host = true;
                } else if (o.kind == Operand::Kind::Scalar) {
                    auto m = inst.read(Reg::s(o.code));
                    host = m && (x->st->masks.contains(*m) || x->st->highs.contains(*m));
                }
            }
            if (!host) return fail("v_mbcnt of a mask that is no ballot (console lane layout)");
            s.flags |= flags::WAVE_OPS;
        } else if (!s.mesh) {
            LTRY_DO(cross_lane(false));
        }
        V lane_v = console_lane();
        V below;
        if (name == "v_mbcnt_lo_u32_b32") {
            below = lane_v;
        } else {
            V k32 = k(32);
            V z = k(0);
            V t = s.m.bin(c, Bin::Sub, lane_v, k32);
            V low = s.m.cmp(c, pred::IULT, lane_v, k32);
            below = s.m.select(c, low, z, t);
        }
        V one = k(1);
        V k32 = k(32);
        V ones = k(UINT32_MAX);
        V sh = m31(below);
        V m = s.m.bin(c, Bin::Shl, one, sh);
        m = s.m.bin(c, Bin::Sub, m, one);
        V full = s.m.cmp(c, pred::IUGE, below, k32);
        m = s.m.select(c, full, ones, m);
        V xv = s.m.bin(c, Bin::And, a, m);
        V n = s.op(c, "unaryBits.i32", Attr::ReadNone, s.t.i32, 31, std::array{xv});
        return s.m.bin(c, Bin::Add, n, b);
    }
    return fail(name);
}

R<void> Lower::compare(const Inst& inst, std::string_view rest) {
    const auto us = rest.rfind('_');
    if (us == std::string_view::npos) return fail("a compare");
    const std::string_view op = rest.substr(0, us), ty = rest.substr(us + 1);
    const std::size_t c = cur;
    V r;
    if ((ty == "f32" || ty == "f16") && op == "class") {
        const bool f16 = ty == "f16";
        V xv;
        if (f16) {
            const auto& v = std::get<gfx10::Valu>(inst.fields);
            LTRY(h0, half_src(inst, 0));
            V h = h0;
            if (v.abs & 1) {
                V m = s.m.i32(0x7FFF);
                h = s.m.bin(c, Bin::And, h, m);
            }
            if (v.neg & 1) {
                V sg = s.m.i32(0x8000);
                h = s.m.bin(c, Bin::Xor, h, sg);
            }
            xv = h;
        } else {
            LTRY(fv, fsrc(inst, 0));
            xv = as_int(fv);
        }
        LTRY(mask, src(inst, 1));
        auto k = [&](std::uint32_t q) { return s.m.i32(q); };
        const std::uint32_t exp_sh = f16 ? 10 : 23, sign_sh = f16 ? 15 : 31, exp_mask = f16 ? 0x1F : 0xFF,
                            mant_mask = f16 ? 0x03FF : 0x7FFFFF, quiet_bit = f16 ? 0x0200 : 0x400000;
        V k_exp = k(exp_sh);
        V k_sign = k(sign_sh);
        V k_emax = k(exp_mask);
        V mant = k(mant_mask);
        V quiet = k(quiet_bit);
        V e = s.m.bin(c, Bin::LShr, xv, k_exp);
        e = s.m.bin(c, Bin::And, e, k_emax);
        V m = s.m.bin(c, Bin::And, xv, mant);
        V neg = s.m.bin(c, Bin::LShr, xv, k_sign);
        V zero = k(0);
        V e0 = s.m.cmp(c, pred::EQ, e, zero);
        V emax = s.m.cmp(c, pred::EQ, e, k_emax);
        V m0 = s.m.cmp(c, pred::EQ, m, zero);
        V q = s.m.bin(c, Bin::And, xv, quiet);
        q = s.m.cmp(c, pred::NE, q, zero);
        V normal = k(8);
        V inf = k(9);
        V zero_c = k(6);
        V denorm = k(7);
        V t = s.m.select(c, m0, zero_c, denorm);
        t = s.m.select(c, e0, t, normal);
        t = s.m.select(c, emax, inf, t);
        V eleven = k(11);
        V mirrored = s.m.bin(c, Bin::Sub, eleven, t);
        V is_neg = s.m.cmp(c, pred::NE, neg, zero);
        t = s.m.select(c, is_neg, mirrored, t);
        V one = k(1);
        V snan = k(0);
        V nan_class = s.m.select(c, q, one, snan);
        V yes = s.m.boolean(true);
        V nan = s.m.bin(c, Bin::Xor, m0, yes);
        nan = s.m.bin(c, Bin::And, nan, emax);
        t = s.m.select(c, nan, nan_class, t);
        V bit = s.m.bin(c, Bin::LShr, mask, t);
        bit = s.m.bin(c, Bin::And, bit, one);
        r = s.m.cmp(c, pred::NE, bit, zero);
    } else if (ty == "f32" || ty == "f16") {
        if (op == "f" || op == "tru") {
            lane(inst, op == "tru");
            return {};
        }
        V a, b;
        if (ty == "f16") {
            LTRY(a0, half_fsrc(inst, 0));
            LTRY(b0, half_fsrc(inst, 1));
            a = a0, b = b0;
        } else {
            LTRY(a0, fsrc(inst, 0));
            LTRY(b0, fsrc(inst, 1));
            a = a0, b = b0;
        }
        if (op == "lg") {
            V lt = s.m.cmp(c, pred::OLT, a, b);
            V gt = s.m.cmp(c, pred::OGT, a, b);
            r = s.m.bin(c, Bin::Or, lt, gt);
        } else {
            std::uint8_t p;
            if (op == "lt") p = pred::OLT;
            else if (op == "eq") p = pred::OEQ;
            else if (op == "le") p = pred::OLE;
            else if (op == "gt") p = pred::OGT;
            else if (op == "ge") p = pred::OGE;
            else if (op == "o") p = pred::ORD;
            else if (op == "u") p = pred::UNO;
            else if (op == "nge") p = pred::ULT;
            else if (op == "nlg") p = pred::UEQ;
            else if (op == "ngt") p = pred::ULE;
            else if (op == "nle") p = pred::UGT;
            else if (op == "neq") p = pred::UNE;
            else if (op == "nlt") p = pred::UGE;
            else return fail(inst.name());
            r = s.m.cmp(c, p, a, b);
        }
    } else if (ty == "u64" || ty == "i64") {
        LTRY(a, src64(inst, 0));
        LTRY(b, src64(inst, 1));
        const bool sg = ty == "i64";
        std::uint8_t p;
        if (op == "eq") p = pred::EQ;
        else if (op == "ne" || op == "lg") p = pred::NE;
        else if (op == "lt") p = sg ? pred::SLT : pred::IULT;
        else if (op == "le") p = sg ? pred::SLE : pred::IULE;
        else if (op == "gt") p = sg ? pred::SGT : pred::IUGT;
        else if (op == "ge") p = sg ? pred::SGE : pred::IUGE;
        else return fail("a 64-bit compare");
        r = s.m.cmp(c, p, a, b);
    } else if (ty == "u32" || ty == "i32" || ty == "u16" || ty == "i16") {
        V a, b;
        if (ty.ends_with("16")) {
            LTRY(a0, half_src(inst, 0));
            LTRY(b0, half_src(inst, 1));
            a = a0, b = b0;
            if (ty == "i16") {
                V k16 = s.m.i32(16);
                for (V* xp : {&a, &b}) {
                    V t = s.m.bin(c, Bin::Shl, *xp, k16);
                    *xp = s.m.bin(c, Bin::AShr, t, k16);
                }
            }
        } else {
            LTRY(a0, src(inst, 0));
            LTRY(b0, src(inst, 1));
            a = a0, b = b0;
        }
        const bool sg = ty == "i32" || ty == "i16";
        std::uint8_t p;
        if (op == "eq") p = pred::EQ;
        else if (op == "ne" || op == "lg") p = pred::NE;
        else if (op == "lt") p = sg ? pred::SLT : pred::IULT;
        else if (op == "le") p = sg ? pred::SLE : pred::IULE;
        else if (op == "gt") p = sg ? pred::SGT : pred::IUGT;
        else if (op == "ge") p = sg ? pred::SGE : pred::IUGE;
        else if (op == "f" || op == "t") {
            lane(inst, op == "t");
            return {};
        } else {
            return fail("an integer compare");
        }
        r = s.m.cmp(c, p, a, b);
    } else {
        return fail(inst.name());
    }
    lane_bits_for(inst, r);
    return {};
}

void Lower::lane(const Inst& inst, std::optional<bool> value) {
    V b = s.m.boolean(value == true);
    lane_bits_for(inst, b);
}

void Lower::lane_bits_for(const Inst& inst, V r) {
    const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
    if (!v) return;
    std::optional<std::uint8_t> code;
    if (inst.name().starts_with("v_cmpx")) code = EXEC;
    else if (v->dst && v->dst->kind == Operand::Kind::Scalar) code = v->dst->code;
    if (code) {
        if (auto lo = inst.write(Reg::s(*code))) lane_bits[*lo] = r;
    }
    for (const auto& w : inst.writes) vals.try_emplace(w.second, Val::missing("a lane mask read as data"));
}

}  // namespace larp::shader::emit::lower
