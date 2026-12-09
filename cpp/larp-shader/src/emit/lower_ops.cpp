// Lower: operands and float helpers.
#include <bit>

#include "emit/lower.hpp"
#include "emit/slots.hpp"

namespace larp::shader::emit::lower {

R<V> Lower::operand(const Inst& inst, const Operand& op) {
    switch (op.kind) {
    case Operand::Kind::Scalar: {
        if (op.code == gfx10::NULL_CODE) return s.m.i32(0);
        auto v = inst.read(Reg::s(op.code));
        if (!v) return fail("an unread operand");
        return i32_of(*v);
    }
    case Operand::Kind::Vector: {
        auto v = inst.read(Reg::v(op.code));
        if (!v) return fail("an unread operand");
        return i32_of(*v);
    }
    case Operand::Kind::Const: {
        auto k = resource::inline_constant(op.code);
        if (!k) return fail("a special operand (vccz, execz, scc, lds_direct)");
        return s.m.i32(*k);
    }
    case Operand::Kind::Literal: return s.m.i32(op.value);
    default: return fail("an attribute operand");
    }
}

R<V> Lower::f16_operand(const Inst& inst, const Operand& op) {
    if (op.kind == Operand::Kind::Const && op.code >= 240 && op.code <= 248) return s.m.i32(inline_f16(op.code));
    return operand(inst, op);
}

V Lower::as_float(V xv) { return s.m.cast(cur, Cast::Bitcast, xv, s.t.f32); }

V Lower::as_int(V f) { return s.m.cast(cur, Cast::Bitcast, f, s.t.i32); }

std::optional<std::pair<std::uint8_t, bool>> Lower::sdwa_src(const Inst& inst, std::size_t k) {
    const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
    if (!v || !v->sdwa) return std::nullopt;
    if (k >= v->sdwa->src_sel.size()) return std::nullopt;
    std::uint8_t sel = v->sdwa->src_sel[k];
    bool sext = (v->sdwa->sext >> k & 1) != 0;
    if (sel < 6) return std::pair{sel, sext};
    return std::nullopt;
}

V Lower::select_bits(V xv, std::uint8_t sel, bool sext) {
    std::size_t c = cur;
    std::uint32_t width, at;
    if (sel < 4) {
        width = 8, at = 8u * sel;
    } else {
        width = 16, at = 16u * (sel - 4u);
    }
    V l = s.m.i32(32 - width - at);
    V t = s.m.bin(c, Bin::Shl, xv, l);
    V r = s.m.i32(32 - width);
    return s.m.bin(c, sext ? Bin::AShr : Bin::LShr, t, r);
}

R<V> Lower::fsrc(const Inst& inst, std::size_t k) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (k >= v.src.size()) return fail("a missing operand");
    const Operand op = v.src[k];
    auto selected = sdwa_src(inst, k);
    V f;
    if (selected) {
        LTRY(xv, operand(inst, op));
        V b = select_bits(xv, selected->first, selected->second);
        f = as_float(b);
    } else if (k == 0 && src0) {
        f = as_float(*src0);
    } else if ((op.kind == Operand::Kind::Vector || op.kind == Operand::Kind::Scalar) &&
               !(op.kind == Operand::Kind::Scalar && op.code == gfx10::NULL_CODE)) {
        Reg r = op.kind == Operand::Kind::Vector ? Reg::v(op.code) : Reg::s(op.code);
        auto val = inst.read(r);
        if (!val) return fail("an unread operand");
        if (auto fl = floats.find(*val); fl != floats.end()) {
            f = fl->second;
        } else {
            LTRY(xv, i32_of(*val));
            f = as_float(xv);
        }
    } else {
        LTRY(xv, operand(inst, op));
        f = as_float(xv);
    }
    if ((v.abs >> k & 1) != 0) f = unary(6, f);
    if ((v.neg >> k & 1) != 0) {
        V z = s.m.f32(0x80000000u);
        f = s.m.bin(cur, Bin::Sub, z, f);
    }
    return f;
}

bool Lower::same_fsrc(const Inst& inst, std::size_t j, std::size_t k) const {
    const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
    if (!v) return false;
    auto replaced = [&](std::size_t i) { return i == 0 && src0.has_value(); };
    auto modifiers = [&](std::size_t i) { return std::pair{v->abs >> i & 1, v->neg >> i & 1}; };
    auto at = [&](std::size_t i) -> std::optional<Operand> {
        if (i < v->src.size()) return v->src[i];
        return std::nullopt;
    };
    return at(j).has_value() && at(j) == at(k) && !replaced(j) && !replaced(k) && sdwa_src(inst, j) == sdwa_src(inst, k) &&
           modifiers(j) == modifiers(k);
}

R<V> Lower::src(const Inst& inst, std::size_t k) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (k >= v.src.size()) return fail("a missing operand");
    const Operand op = v.src[k];
    if ((v.abs >> k & 1) != 0 || (v.neg >> k & 1) != 0) return fail("integer operand modifiers");
    if (src0 && k == 0) return *src0;
    LTRY(xv, operand(inst, op));
    if (auto sel = sdwa_src(inst, k)) return select_bits(xv, sel->first, sel->second);
    return xv;
}

V Lower::unary(std::uint32_t op, V f) { return s.op(cur, "unary.f32", Attr::ReadNone, s.t.f32, op, std::array{f}); }

V Lower::binary(std::uint32_t op, V a, V b) { return s.op(cur, "binary.f32", Attr::ReadNone, s.t.f32, op, std::array{a, b}); }

V Lower::max_min(bool max, V a, V b) {
    std::size_t c = cur;
    V r = binary(max ? 35 : 36, a, b);
    V ia = as_int(a);
    V ib = as_int(b);
    V either = s.m.bin(c, Bin::Or, ia, ib);
    V magnitude = s.m.i32(0x7FFFFFFF);
    either = s.m.bin(c, Bin::And, either, magnitude);
    V zero = s.m.i32(0);
    V zeros = s.m.cmp(c, pred::EQ, either, zero);
    V sign = s.m.bin(c, max ? Bin::And : Bin::Or, ia, ib);
    V sgn = as_float(sign);
    return s.m.select(c, zeros, sgn, r);
}

V Lower::fmad(V a, V b, V c) { return s.op(cur, "tertiary.f32", Attr::ReadNone, s.t.f32, 46, std::array{a, b, c}); }

V Lower::f16_narrow(V f) {
    bool rtz = mode16 == std::uint8_t{3};
    return f16_bits(f, rtz);
}

V Lower::f16_bits(V f, bool rtz) {
    std::size_t c = cur;
    V xv = as_int(f);
    auto k = [&](std::uint32_t v) { return s.m.i32(v); };
    V k13 = k(13);
    V k16 = k(16);
    V k31 = k(31);
    V t = s.m.bin(c, Bin::LShr, xv, k16);
    V m = k(0x8000);
    V sign = s.m.bin(c, Bin::And, t, m);
    m = k(0x7FFFFFFF);
    V a = s.m.bin(c, Bin::And, xv, m);
    V bias = k(0x38000000);
    V rebased = s.m.bin(c, Bin::Sub, a, bias);
    V normal;
    if (rtz) {
        normal = s.m.bin(c, Bin::LShr, rebased, k13);
    } else {
        V one = k(1);
        V lsb = s.m.bin(c, Bin::LShr, rebased, k13);
        lsb = s.m.bin(c, Bin::And, lsb, one);
        V half = k(0xFFF);
        V up = s.m.bin(c, Bin::Add, rebased, half);
        up = s.m.bin(c, Bin::Add, up, lsb);
        normal = s.m.bin(c, Bin::LShr, up, k13);
    }
    V inf = k(0x7C00);
    V big = k(rtz ? 0x7BFF : 0x7C00);
    V over = s.m.cmp(c, pred::IUGE, normal, inf);
    normal = s.m.select(c, over, big, normal);
    V infinity = k(0x7F800000);
    V is_inf = s.m.cmp(c, pred::EQ, a, infinity);
    normal = s.m.select(c, is_inf, inf, normal);
    V k23 = k(23);
    V e = s.m.bin(c, Bin::LShr, a, k23);
    V k126 = k(126);
    V sh = s.m.bin(c, Bin::Sub, k126, e);
    V far = s.m.cmp(c, pred::IUGT, sh, k31);
    sh = s.m.select(c, far, k31, sh);
    V frac = k(0x7FFFFF);
    V hidden = k(0x800000);
    V zero = k(0);
    V mant = s.m.bin(c, Bin::And, a, frac);
    mant = s.m.bin(c, Bin::Or, mant, hidden);
    V f32_denormal = s.m.cmp(c, pred::EQ, e, zero);
    mant = s.m.select(c, f32_denormal, zero, mant);
    V q = s.m.bin(c, Bin::LShr, mant, sh);
    V den;
    if (rtz) {
        den = q;
    } else {
        V one = k(1);
        V s1 = s.m.bin(c, Bin::Sub, sh, one);
        V half = s.m.bin(c, Bin::LShr, mant, s1);
        half = s.m.bin(c, Bin::And, half, one);
        V below = s.m.bin(c, Bin::Shl, one, s1);
        below = s.m.bin(c, Bin::Sub, below, one);
        V rest = s.m.bin(c, Bin::And, mant, below);
        rest = s.m.cmp(c, pred::NE, rest, zero);
        rest = s.m.cast(c, Cast::ZExt, rest, s.t.i32);
        V lsb = s.m.bin(c, Bin::And, q, one);
        V tie = s.m.bin(c, Bin::Or, rest, lsb);
        V up = s.m.bin(c, Bin::And, half, tie);
        den = s.m.bin(c, Bin::Add, q, up);
    }
    V min_normal = k(0x38800000);
    V small = s.m.cmp(c, pred::IULT, a, min_normal);
    V r = s.m.select(c, small, den, normal);
    V is_nan = s.m.cmp(c, pred::IUGT, a, infinity);
    V payload = s.m.bin(c, Bin::LShr, a, k13);
    V low10 = k(0x3FF);
    V quiet = k(0x7E00);
    payload = s.m.bin(c, Bin::And, payload, low10);
    V nan = s.m.bin(c, Bin::Or, payload, quiet);
    r = s.m.select(c, is_nan, nan, r);
    return s.m.bin(c, Bin::Or, r, sign);
}

V Lower::bfe(V a, V off, V width, bool is_signed) {
    std::size_t c = cur;
    V k31 = s.m.i32(31);
    V k32 = s.m.i32(32);
    V zero = s.m.i32(0);
    V one = s.m.i32(1);
    V ones = s.m.i32(UINT32_MAX);
    off = s.m.bin(c, Bin::And, off, k31);
    V shifted = s.m.bin(c, is_signed ? Bin::AShr : Bin::LShr, a, off);
    V full = s.m.cmp(c, pred::IUGE, width, k32);
    V w = s.m.bin(c, Bin::And, width, k31);
    V mask = s.m.bin(c, Bin::Shl, one, w);
    mask = s.m.bin(c, Bin::Sub, mask, one);
    mask = s.m.select(c, full, ones, mask);
    V r = s.m.bin(c, Bin::And, shifted, mask);
    if (!is_signed) return r;
    V l = s.m.bin(c, Bin::Sub, k32, w);
    l = s.m.bin(c, Bin::And, l, k31);
    V t = s.m.bin(c, Bin::Shl, r, l);
    t = s.m.bin(c, Bin::AShr, t, l);
    V is0 = s.m.cmp(c, pred::EQ, w, zero);
    V keep = s.m.bin(c, Bin::Or, full, is0);
    return s.m.select(c, keep, r, t);
}

V Lower::is_nan_f32(V f) {
    std::size_t c = cur;
    V bits = as_int(f);
    V mask = s.m.i32(0x7FFFFFFF);
    V abs = s.m.bin(c, Bin::And, bits, mask);
    V inf = s.m.i32(0x7F800000);
    return s.m.cmp(c, pred::IUGT, abs, inf);
}

V Lower::med3(V a, V b, V third) {
    std::size_t c = cur;
    V lo = binary(36, a, b);
    V hi = binary(35, a, b);
    V t = binary(36, hi, third);
    V median = binary(35, lo, t);
    V least = binary(36, lo, third);
    V nan_a = is_nan_f32(a);
    V nan_b = is_nan_f32(b);
    V nan_3 = is_nan_f32(third);
    V nan_ab = s.m.bin(c, Bin::Or, nan_a, nan_b);
    V nan = s.m.bin(c, Bin::Or, nan_ab, nan_3);
    return s.m.select(c, nan, least, median);
}

V Lower::fract(V a, float threshold, float below_one) {
    std::size_t c = cur;
    V r = unary(22, a);
    V limit = s.m.f32(std::bit_cast<std::uint32_t>(threshold));
    V k = s.m.f32(std::bit_cast<std::uint32_t>(below_one));
    V over = s.m.cmp(c, pred::OGE, r, limit);
    return s.m.select(c, over, k, r);
}

V Lower::trig_turns(V xv, bool cosine) {
    std::size_t c = cur;
    V zero = s.m.f32(0);
    V whole = unary(26, xv);
    V part = s.m.bin(c, Bin::Sub, xv, whole);
    V is_zero = s.m.cmp(c, pred::OEQ, xv, zero);
    part = s.m.select(c, is_zero, xv, part);
    V k = s.m.f32(std::bit_cast<std::uint32_t>(TWO_PI));
    V angle = s.m.bin(c, Bin::Mul, part, k);
    V r = unary(cosine ? 12 : 13, angle);
    V at = s.m.f32(std::bit_cast<std::uint32_t>(cosine ? 0.25f : 0.5f));
    V size = unary(6, part);
    V exact = s.m.cmp(c, pred::OEQ, size, at);
    return s.m.select(c, exact, zero, r);
}

V Lower::mul_hi(V a, V b, bool is_signed) {
    std::size_t c = cur;
    Ty i64t = s.m.int_ty(64);
    Cast ext = is_signed ? Cast::SExt : Cast::ZExt;
    V a64 = s.m.cast(c, ext, a, i64t);
    V b64 = s.m.cast(c, ext, b, i64t);
    V m = s.m.bin(c, Bin::Mul, a64, b64);
    V k32 = s.m.int_const(i64t, 32);
    V hi = s.m.bin(c, Bin::LShr, m, k32);
    s.flags |= flags::INT64;
    return s.m.cast(c, Cast::Trunc, hi, s.t.i32);
}

V Lower::legacy_mul(const Inst& inst, V a, V b) {
    std::size_t c = cur;
    if (same_fsrc(inst, 0, 1)) return s.m.bin(c, Bin::Mul, a, a);
    V m = s.m.bin(c, Bin::Mul, a, b);
    V zero = s.m.f32(0);
    V az = s.m.cmp(c, pred::OEQ, a, zero);
    V bz = s.m.cmp(c, pred::OEQ, b, zero);
    V z = s.m.bin(c, Bin::Or, az, bz);
    return s.m.select(c, z, zero, m);
}

}  // namespace larp::shader::emit::lower
