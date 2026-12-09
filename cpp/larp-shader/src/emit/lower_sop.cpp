// Lower: scalar ALU (SOP1, SOP2, SOPK, SOPC).
#include "emit/lower.hpp"
#include "emit/slots.hpp"

namespace larp::shader::emit::lower {

using gfx10::NULL_CODE;

namespace {
bool one_of(std::string_view n, std::initializer_list<std::string_view> names) {
    for (auto x : names) {
        if (n == x) return true;
    }
    return false;
}
Bin logic_op(std::string_view name) {
    auto k = name.substr(2, 3);
    if (k == "and" || k == "nan") return Bin::And;
    if (k == "or_" || k == "orn" || k == "nor") return Bin::Or;
    return Bin::Xor;
}
}  // namespace

R<void> Lower::sop(const Inst& inst) {
    const auto& f = std::get<gfx10::fields::Sop>(inst.fields);
    const auto& dst = f.dst;
    const auto& src_ops = f.src;
    const std::string_view name = inst.name();
    const auto scc = inst.write(Reg::scc());
    std::optional<std::uint8_t> dst_code;
    if (dst && dst->kind == Operand::Kind::Scalar) dst_code = dst->code;
    std::optional<Value> lo;
    if (dst_code) lo = inst.write(Reg::s(*dst_code));
    if (inst.write(Reg::s(EXEC)) || is_mask(lo)) return fail(LANE_MASK);
    if (one_of(name, {"s_setreg_imm32_b32", "s_setreg_b32", "s_swappc_b64", "s_version"}) || name.starts_with("s_waitcnt")) {
        return fail("a register the emitter does not model");
    }
    if (name == "s_getpc_b64") {
        V z = s.m.i32(0);
        V at = s.m.i32(static_cast<std::uint32_t>(inst.machine.offset) + 4);
        std::optional<Value> hi;
        if (dst_code) hi = inst.write(Reg::s(static_cast<std::uint8_t>(*dst_code + 1)));
        set(lo, Val::i32(at));
        set(hi, Val::i32(z));
        return {};
    }
    const std::size_t c = cur;
    auto src32 = [&](std::size_t k) -> R<V> {
        if (k == 0 && (name == "s_addk_i32" || name == "s_mulk_i32")) {
            if (!dst) return fail("a missing operand");
            return operand(inst, *dst);
        }
        if (k >= src_ops.size()) return fail("a missing operand");
        return operand(inst, src_ops[k]);
    };
    auto sext16 = [&]() {
        return s.m.i32(static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(f.imm.value_or(0)))));
    };
    auto half = [&](std::size_t k, std::uint8_t h) -> R<V> {
        if (k < src_ops.size()) {
            const Operand& op = src_ops[k];
            if (op.kind == Operand::Kind::Scalar && op.code != NULL_CODE) {
                auto v = inst.read(Reg::s(static_cast<std::uint8_t>(op.code + h)));
                if (!v) return fail("an unread operand");
                return i32_of(*v);
            }
            if (h == 0) return operand(inst, op);
            if (op.kind == Operand::Kind::Const) {
                auto xv = resource::inline_constant(op.code);
                if (!xv) return fail("a special operand");
                return s.m.i32(static_cast<std::int32_t>(*xv) < 0 ? UINT32_MAX : 0);
            }
        }
        return s.m.i32(0);
    };
    if (name.starts_with("s_bitcmp")) {
        std::string_view op = name.substr(8);
        LTRY(bit, src32(1));
        V k31 = s.m.i32(31);
        V idx = s.m.bin(c, Bin::And, bit, k31);
        V word;
        if (op.ends_with("_b64")) {
            LTRY(a, half(0, 0));
            LTRY(b, half(0, 1));
            V k32 = s.m.i32(32);
            V upper = s.m.bin(c, Bin::And, bit, k32);
            V z = s.m.i32(0);
            upper = s.m.cmp(c, pred::NE, upper, z);
            word = s.m.select(c, upper, b, a);
        } else {
            LTRY(w, src32(0));
            word = w;
        }
        V shifted = s.m.bin(c, Bin::LShr, word, idx);
        V one = s.m.i32(1);
        V tested = s.m.bin(c, Bin::And, shifted, one);
        V want = s.m.i32(op.starts_with('1') ? 1 : 0);
        V r = s.m.cmp(c, pred::EQ, tested, want);
        set(scc, Val::bit(r));
        return {};
    }
    if (name.starts_with("s_cmp_") && name.ends_with("_u64")) {
        std::string_view op = name.substr(6);
        std::optional<V> r;
        for (std::uint8_t h = 0; h < 2; ++h) {
            LTRY(a, half(0, h));
            LTRY(b, half(1, h));
            V e = s.m.cmp(c, pred::EQ, a, b);
            r = r ? s.m.bin(c, Bin::And, *r, e) : e;
        }
        V rv = *r;
        if (op.starts_with("lg")) {
            V t = s.m.boolean(true);
            rv = s.m.bin(c, Bin::Xor, rv, t);
        }
        set(scc, Val::bit(rv));
        return {};
    }
    if (name.starts_with("s_cmp_") || name.starts_with("s_cmpk_")) {
        std::string_view op = name.starts_with("s_cmp_") ? name.substr(6) : name.substr(7);
        V a, b;
        if (name.starts_with("s_cmpk_")) {
            b = op.ends_with("_i32") ? sext16() : s.m.i32(std::uint32_t{f.imm.value_or(0)});
            LTRY(av, src32(0));
            a = av;
        } else {
            if (op.ends_with("64")) return fail("a 64-bit scalar compare");
            LTRY(av, src32(0));
            LTRY(bv, src32(1));
            a = av, b = bv;
        }
        const bool sg = op.ends_with("_i32");
        auto k = op.substr(0, 2);
        std::uint8_t p;
        if (k == "eq") p = pred::EQ;
        else if (k == "lg") p = pred::NE;
        else if (k == "gt") p = sg ? pred::SGT : pred::IUGT;
        else if (k == "ge") p = sg ? pred::SGE : pred::IUGE;
        else if (k == "lt") p = sg ? pred::SLT : pred::IULT;
        else if (k == "le") p = sg ? pred::SLE : pred::IULE;
        else return fail("a scalar compare");
        V r = s.m.cmp(c, p, a, b);
        set(scc, Val::bit(r));
        return {};
    }
    const bool wide = name.ends_with("_b64") || name.ends_with("_u64") || name.ends_with("_i64");
    if (wide) {
        std::optional<Value> hi;
        if (dst_code) hi = inst.write(Reg::s(static_cast<std::uint8_t>(*dst_code + 1)));
        auto nonzero = [&](V a, V b) {
            V o = s.m.bin(c, Bin::Or, a, b);
            V z = s.m.i32(0);
            return s.m.cmp(c, pred::NE, o, z);
        };
        if (name == "s_bcnt0_i32_b64" || name == "s_bcnt1_i32_b64") {
            LTRY(a, half(0, 0));
            LTRY(b, half(0, 1));
            Ty i32t = s.t.i32;
            V na = s.op(c, "unaryBits.i32", Attr::ReadNone, i32t, 31, std::array{a});
            V nb = s.op(c, "unaryBits.i32", Attr::ReadNone, i32t, 31, std::array{b});
            V ones = s.m.bin(c, Bin::Add, na, nb);
            V r = ones;
            if (name == "s_bcnt0_i32_b64") {
                V width = s.m.i32(64);
                r = s.m.bin(c, Bin::Sub, width, ones);
            }
            set(lo, Val::i32(r));
            V z = s.m.i32(0);
            V sc = s.m.cmp(c, pred::NE, r, z);
            set(scc, Val::bit(sc));
            return {};
        }
        if (name == "s_ff1_i32_b64") {
            LTRY(a, half(0, 0));
            LTRY(b, half(0, 1));
            Ty i32t = s.t.i32;
            V fa = s.op(c, "unaryBits.i32", Attr::ReadNone, i32t, 32, std::array{a});
            V fb = s.op(c, "unaryBits.i32", Attr::ReadNone, i32t, 32, std::array{b});
            V z = s.m.i32(0);
            V k32 = s.m.i32(32);
            V fb32 = s.m.bin(c, Bin::Add, fb, k32);
            V none = s.m.cmp(c, pred::EQ, b, z);
            fb = s.m.select(c, none, fb, fb32);
            V low = s.m.cmp(c, pred::NE, a, z);
            V r = s.m.select(c, low, fa, fb);
            set(lo, Val::i32(r));
            return {};
        }
        if (one_of(name, {"s_and_b64", "s_or_b64", "s_xor_b64", "s_andn2_b64", "s_orn2_b64", "s_nand_b64", "s_nor_b64",
                          "s_xnor_b64", "s_not_b64"})) {
            V ones = s.m.i32(UINT32_MAX);
            std::array<V, 2> r{};
            for (std::uint8_t h = 0; h < 2; ++h) {
                LTRY(a, half(0, h));
                V xv;
                if (name == "s_not_b64") {
                    xv = s.m.bin(c, Bin::Xor, a, ones);
                } else {
                    LTRY(b0, half(1, h));
                    V b = b0;
                    if (name.find("n2") != std::string_view::npos) b = s.m.bin(c, Bin::Xor, b, ones);
                    xv = s.m.bin(c, logic_op(name), a, b);
                    if (one_of(name, {"s_nand_b64", "s_nor_b64", "s_xnor_b64"})) xv = s.m.bin(c, Bin::Xor, xv, ones);
                }
                r[h] = xv;
            }
            set(lo, Val::i32(r[0]));
            set(hi, Val::i32(r[1]));
            V sc = nonzero(r[0], r[1]);
            set(scc, Val::bit(sc));
            return {};
        }
        if (name == "s_lshl_b64" || name == "s_lshr_b64" || name == "s_ashr_i64") {
            LTRY(a0, half(0, 0));
            LTRY(b0, half(0, 1));
            LTRY(n0, src32(1));
            Ty i64t = s.m.int_ty(64);
            s.flags |= flags::INT64;
            V a = s.m.cast(c, Cast::ZExt, a0, i64t);
            V b = s.m.cast(c, Cast::ZExt, b0, i64t);
            V k32 = s.m.int_const(i64t, 32);
            b = s.m.bin(c, Bin::Shl, b, k32);
            V xv = s.m.bin(c, Bin::Or, a, b);
            V k63 = s.m.i32(63);
            V n = s.m.bin(c, Bin::And, n0, k63);
            n = s.m.cast(c, Cast::ZExt, n, i64t);
            Bin op = name == "s_lshl_b64" ? Bin::Shl : name == "s_lshr_b64" ? Bin::LShr : Bin::AShr;
            V r = s.m.bin(c, op, xv, n);
            V rl = s.m.cast(c, Cast::Trunc, r, s.t.i32);
            V rh = s.m.bin(c, Bin::LShr, r, k32);
            rh = s.m.cast(c, Cast::Trunc, rh, s.t.i32);
            set(lo, Val::i32(rl));
            set(hi, Val::i32(rh));
            V sc = nonzero(rl, rh);
            set(scc, Val::bit(sc));
            return {};
        }
        if (name == "s_mov_b64") {
            for (auto [h, v] : {std::pair<std::uint8_t, std::optional<Value>>{std::uint8_t{0}, lo}, {std::uint8_t{1}, hi}}) {
                auto a = half(0, h);
                set(v, a ? Val::i32(*a) : Val::missing(a.error()));
            }
            return {};
        }
        if (name == "s_cselect_b64") {
            LTRY(cond, scc_in(inst));
            for (auto [h, v] : {std::pair<std::uint8_t, std::optional<Value>>{std::uint8_t{0}, lo}, {std::uint8_t{1}, hi}}) {
                LTRY(a, half(0, h));
                LTRY(b, half(1, h));
                V r = s.m.select(c, cond, a, b);
                set(v, Val::i32(r));
            }
            return {};
        }
        return fail(name);
    }
    V r;
    std::optional<V> carry;
    if (name == "s_mov_b32") {
        LTRY(a, src32(0));
        r = a;
    } else if (name == "s_movk_i32") {
        r = sext16();
    } else if (name == "s_cselect_b32") {
        LTRY(cond, scc_in(inst));
        LTRY(a, src32(0));
        LTRY(b, src32(1));
        r = s.m.select(c, cond, a, b);
    } else if (name == "s_sext_i32_i8" || name == "s_sext_i32_i16") {
        LTRY(a, src32(0));
        r = select_bits(a, name == "s_sext_i32_i8" ? std::uint8_t{0} : std::uint8_t{4}, true);
    } else if (name == "s_brev_b32") {
        LTRY(a, src32(0));
        r = s.op(c, "unary.i32", Attr::ReadNone, s.t.i32, 30, std::array{a});
    } else if (name == "s_not_b32") {
        LTRY(a, src32(0));
        V ones = s.m.i32(UINT32_MAX);
        r = s.m.bin(c, Bin::Xor, a, ones);
    } else if (one_of(name, {"s_add_u32", "s_add_i32", "s_addk_i32"})) {
        LTRY(a, src32(0));
        V b;
        if (name == "s_addk_i32") {
            b = sext16();
        } else {
            LTRY(bv, src32(1));
            b = bv;
        }
        r = s.m.bin(c, Bin::Add, a, b);
        if (name == "s_add_u32") carry = s.m.cmp(c, pred::IULT, r, a);
    } else if (name == "s_sub_u32" || name == "s_sub_i32") {
        LTRY(a, src32(0));
        LTRY(b, src32(1));
        r = s.m.bin(c, Bin::Sub, a, b);
        if (name == "s_sub_u32") carry = s.m.cmp(c, pred::IULT, a, b);
    } else if (name == "s_addc_u32" || name == "s_subb_u32") {
        LTRY(a, src32(0));
        LTRY(b, src32(1));
        LTRY(cin, scc_in(inst));
        auto [rv, k] = add_sub_carry(c, name == "s_addc_u32", a, b, cin);
        r = rv;
        carry = k;
    } else if (name == "s_mul_i32" || name == "s_mulk_i32") {
        LTRY(a, src32(0));
        V b;
        if (name == "s_mulk_i32") {
            b = sext16();
        } else {
            LTRY(bv, src32(1));
            b = bv;
        }
        r = s.m.bin(c, Bin::Mul, a, b);
    } else if (name == "s_mul_hi_u32" || name == "s_mul_hi_i32") {
        LTRY(a, src32(0));
        LTRY(b, src32(1));
        r = mul_hi(a, b, name.ends_with("i32"));
    } else if (name == "s_flbit_i32_b32" || name == "s_flbit_i32") {
        LTRY(a, src32(0));
        r = s.op(c, "unaryBits.i32", Attr::ReadNone, s.t.i32, name == "s_flbit_i32_b32" ? 33 : 34, std::array{a});
    } else if (name == "s_bcnt0_i32_b32") {
        LTRY(a, src32(0));
        V ones = s.op(c, "unaryBits.i32", Attr::ReadNone, s.t.i32, 31, std::array{a});
        V width = s.m.i32(32);
        r = s.m.bin(c, Bin::Sub, width, ones);
    } else if (name == "s_ff1_i32_b32" || name == "s_bcnt1_i32_b32") {
        LTRY(a, src32(0));
        r = s.op(c, "unaryBits.i32", Attr::ReadNone, s.t.i32, name == "s_ff1_i32_b32" ? 32 : 31, std::array{a});
    } else if (name == "s_bfe_u32" || name == "s_bfe_i32") {
        LTRY(a, src32(0));
        LTRY(b, src32(1));
        V k16 = s.m.i32(16);
        V k127 = s.m.i32(0x7F);
        V w = s.m.bin(c, Bin::LShr, b, k16);
        w = s.m.bin(c, Bin::And, w, k127);
        r = bfe(a, b, w, name == "s_bfe_i32");
    } else if (one_of(name, {"s_and_b32", "s_or_b32", "s_xor_b32", "s_andn2_b32", "s_orn2_b32", "s_nand_b32", "s_nor_b32",
                             "s_xnor_b32"})) {
        LTRY(a, src32(0));
        LTRY(b0, src32(1));
        V b = b0;
        V ones = s.m.i32(UINT32_MAX);
        if (name.find("n2") != std::string_view::npos) b = s.m.bin(c, Bin::Xor, b, ones);
        r = s.m.bin(c, logic_op(name), a, b);
        if (one_of(name, {"s_nand_b32", "s_nor_b32", "s_xnor_b32"})) r = s.m.bin(c, Bin::Xor, r, ones);
    } else if (one_of(name, {"s_lshl_b32", "s_lshr_b32", "s_ashr_i32"})) {
        LTRY(a, src32(0));
        LTRY(b0, src32(1));
        V k31 = s.m.i32(31);
        V b = s.m.bin(c, Bin::And, b0, k31);
        Bin op = name == "s_lshl_b32" ? Bin::Shl : name == "s_lshr_b32" ? Bin::LShr : Bin::AShr;
        r = s.m.bin(c, op, a, b);
    } else if (one_of(name, {"s_lshl1_add_u32", "s_lshl2_add_u32", "s_lshl3_add_u32", "s_lshl4_add_u32"})) {
        LTRY(a, src32(0));
        LTRY(b, src32(1));
        const std::uint32_t shift = static_cast<std::uint32_t>(name[6] - '0');
        V k = s.m.i32(shift);
        V t = s.m.bin(c, Bin::Shl, a, k);
        r = s.m.bin(c, Bin::Add, t, b);
        V hi_shift = s.m.i32(32 - shift);
        V hi = s.m.bin(c, Bin::LShr, a, hi_shift);
        V z = s.m.i32(0);
        V shift_ov = s.m.cmp(c, pred::NE, hi, z);
        V add_ov = s.m.cmp(c, pred::IULT, r, t);
        carry = s.m.bin(c, Bin::Or, shift_ov, add_ov);
    } else if (one_of(name, {"s_min_u32", "s_max_u32", "s_min_i32", "s_max_i32"})) {
        LTRY(a, src32(0));
        LTRY(b, src32(1));
        std::uint8_t p = name == "s_min_u32" ? pred::IULT : name == "s_max_u32" ? pred::IUGT : name == "s_min_i32" ? pred::SLT : pred::SGT;
        V t = s.m.cmp(c, p, a, b);
        r = s.m.select(c, t, a, b);
        carry = t;
    } else if (name == "s_abs_i32") {
        LTRY(a, src32(0));
        V z = s.m.i32(0);
        V neg = s.m.cmp(c, pred::SLT, a, z);
        V n = s.m.bin(c, Bin::Sub, z, a);
        r = s.m.select(c, neg, n, a);
    } else if (name == "s_bitset0_b32" || name == "s_bitset1_b32") {
        if (!dst) return fail("a missing operand");
        LTRY(old, operand(inst, *dst));
        LTRY(a0, src32(0));
        V k31 = s.m.i32(31);
        V one = s.m.i32(1);
        V a = s.m.bin(c, Bin::And, a0, k31);
        V bit = s.m.bin(c, Bin::Shl, one, a);
        if (name == "s_bitset1_b32") {
            r = s.m.bin(c, Bin::Or, old, bit);
        } else {
            V ones = s.m.i32(UINT32_MAX);
            V nb = s.m.bin(c, Bin::Xor, bit, ones);
            r = s.m.bin(c, Bin::And, old, nb);
        }
    } else if (name == "s_bfm_b32") {
        LTRY(a0, src32(0));
        LTRY(b0, src32(1));
        V k31 = s.m.i32(31);
        V one = s.m.i32(1);
        V a = s.m.bin(c, Bin::And, a0, k31);
        V b = s.m.bin(c, Bin::And, b0, k31);
        V m = s.m.bin(c, Bin::Shl, one, a);
        m = s.m.bin(c, Bin::Sub, m, one);
        r = s.m.bin(c, Bin::Shl, m, b);
    } else {
        return fail(name);
    }
    set(lo, Val::i32(r));
    if (scc) {
        Val val;
        if (carry) {
            val = Val::bit(*carry);
        } else if (one_of(name, {"s_mov_b32", "s_movk_i32", "s_cselect_b32", "s_brev_b32", "s_mul_i32", "s_mulk_i32"})) {
            return {};
        } else if (name.starts_with("s_add") || name.starts_with("s_sub")) {
            val = Val::missing("the carry of a scalar operation");
        } else {
            V z = s.m.i32(0);
            val = Val::bit(s.m.cmp(c, pred::NE, r, z));
        }
        vals[*scc] = val;
    }
    return {};
}

std::pair<V, V> Lower::add_sub_carry(std::size_t c, bool add, V a, V b, std::optional<V> cin) {
    Bin op = add ? Bin::Add : Bin::Sub;
    V r = s.m.bin(c, op, a, b);
    V carry = add ? s.m.cmp(c, pred::IULT, r, a) : s.m.cmp(c, pred::IULT, a, b);
    if (cin) {
        V one = s.m.cast(c, Cast::ZExt, *cin, s.t.i32);
        V t = r;
        r = s.m.bin(c, op, t, one);
        V edge = s.m.i32(add ? UINT32_MAX : 0);
        V at_edge = s.m.cmp(c, pred::EQ, t, edge);
        V more = s.m.bin(c, Bin::And, *cin, at_edge);
        carry = s.m.bin(c, Bin::Or, carry, more);
    }
    return {r, carry};
}

R<V> Lower::scc_in(const Inst& inst) {
    auto v = inst.read(Reg::scc());
    if (!v) return fail("an unread SCC");
    LTRY(val, get(*v));
    if (val.kind == Val::Kind::Bit) return val.v;
    return fail("SCC without a value");
}

}  // namespace larp::shader::emit::lower
