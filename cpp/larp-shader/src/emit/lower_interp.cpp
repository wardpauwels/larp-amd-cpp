// Lower: attribute interpolation (v_interp_*).
#include <string>

#include "emit/lower.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

namespace {
std::optional<std::uint8_t> interp_mode_of(Barycentric kind) {
    switch (kind) {
    case Barycentric::PerspectiveCenter: return std::uint8_t{2};
    case Barycentric::PerspectiveCentroid: return std::uint8_t{3};
    case Barycentric::PerspectiveSample: return std::uint8_t{6};
    case Barycentric::LinearCenter: return std::uint8_t{4};
    case Barycentric::LinearCentroid: return std::uint8_t{5};
    default: return std::nullopt;
    }
}
}  // namespace

R<void> Lower::interp(const Inst& inst, Site site) {
    auto found = interps.find(site);
    if (found == interps.end()) return fail("the first half of an interpolation");
    const Interp& it = *found->second;
    const std::string_view name = inst.name();
    Operand dst;
    std::optional<Operand> srcop;
    if (const auto* vi = std::get_if<gfx10::fields::Vintrp>(&inst.fields)) {
        dst = vi->dst;
        srcop = vi->src;
    } else {
        const auto& v = std::get<gfx10::Valu>(inst.fields);
        if (v.abs != 0 || v.neg != 0) return fail("interpolation operand modifiers");
        if (!v.dst) return fail("an interpolation");
        dst = *v.dst;
        if (v.src.size() > 1) srcop = v.src[1];
    }
    if (dst.kind != Operand::Kind::Vector) return fail("an interpolation");
    const std::uint8_t reg = dst.code;
    auto flt = [&](std::optional<Operand> op) -> R<V> {
        if (!op) return fail("an interpolation operand");
        LTRY(xv, operand(inst, *op));
        return as_float(xv);
    };
    std::optional<V> add;
    io::Attribute attribute;
    Eval eval;
    switch (it.kind) {
    case Interp::Kind::Interpolated: {
        auto mode = interp_mode_of(it.barycentric);
        if (!mode) return fail("pull-model interpolation");
        if (per_vertex(it.attribute.row)) {
            std::array<std::optional<V>, 2> ij;
            for (std::size_t index = 0; index < 2; ++index) {
                Val bv = barycentric(it.barycentric, static_cast<std::uint8_t>(index));
                if (bv.kind == Val::Kind::Missing) return fail(bv.why);
                ij[index] = as_float(bv.v);
            }
            eval = Eval::weights(true, ij[0], ij[1]);
        } else {
            eval = Eval::of_mode(*mode);
        }
        attribute = it.attribute;
        break;
    }
    case Interp::Kind::Vertex:
        if (it.vertex == 2) {
            attribute = it.attribute;
            eval = Eval::of_mode(1);
        } else if (interpolated(it.attribute.row)) {
            std::optional<V> one = s.m.f32(std::bit_cast<std::uint32_t>(1.0f));
            attribute = it.attribute;
            eval = it.vertex == 0 ? Eval::weights(false, one, std::nullopt) : Eval::weights(false, std::nullopt, one);
        } else {
            return fail("a non-provoking vertex value");
        }
        break;
    case Interp::Kind::Weighted:
        attribute = it.attribute;
        if (name.starts_with("v_interp_p1")) {
            LTRY(i, flt(srcop));
            eval = Eval::weights(true, i, std::nullopt);
        } else {
            std::optional<Operand> old;
            if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
                if (v->src.size() > 2) old = v->src[2];
            } else {
                old = dst;
            }
            LTRY(a, flt(old));
            add = a;
            LTRY(j, flt(srcop));
            eval = Eval::weights(false, std::nullopt, j);
        }
        break;
    }
    std::optional<std::pair<bool, std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>>>> packing;
    if (const auto* ps = std::get_if<stage_io::Ps>(&x->native->io)) {
        for (const auto& in : ps->inputs) {
            if (in.row == attribute.row && in.fp16) {
                std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>> packs;
                if (in.pack2) packs = input_packs(x->native->io, s.inputs);
                packing = std::pair{in.pack2, std::move(packs)};
                break;
            }
        }
    }
    const bool f16 = name.ends_with("_f16");
    auto total = [&](std::uint8_t row, std::uint8_t ch) -> R<V> {
        LTRY(xv, eval_channel(row, ch, eval));
        V fv = as_float(xv);
        if (add) return s.m.bin(cur, Bin::Add, *add, fv);
        return fv;
    };
    V xv;
    if (!packing) {
        if (f16 || attribute.high) return fail("a 16-bit read of a 32-bit input");
        LTRY(t, total(attribute.row, attribute.channel));
        xv = as_int(t);
    } else {
        const bool pack2 = packing->first;
        const auto& packs = packing->second;
        auto half = [&](std::uint8_t h) -> R<std::optional<V>> {
            std::optional<std::pair<std::uint8_t, std::uint8_t>> srcp;
            if (pack2) srcp = packed_half(s.inputs, packs, attribute.row, h);
            else if (h % 2 == 0) srcp = std::pair{attribute.row, static_cast<std::uint8_t>(h / 2)};
            if (!srcp) return std::optional<V>{};
            LTRY(t, total(srcp->first, srcp->second));
            return std::optional<V>{t};
        };
        const std::uint8_t h = static_cast<std::uint8_t>(2 * attribute.channel + (attribute.high ? 1 : 0));
        const std::size_t c = cur;
        if (name == "v_interp_p1ll_f16") {
            LTRY(fo, half(h));
            if (!fo) return fail("a packed input half no element holds");
            xv = as_int(*fo);
        } else if (f16) {
            LTRY(fo, half(h));
            if (!fo) return fail("a packed input half no element holds");
            V lo = f16_narrow(*fo);
            xv = low_half(inst, reg, lo);
        } else if (eval.is_mode && eval.mode == 1) {
            const std::uint8_t h0 = static_cast<std::uint8_t>(2 * attribute.channel);
            V z = s.m.i32(0);
            LTRY(lf, half(h0));
            V lo = lf ? f16_narrow(*lf) : z;
            LTRY(hf, half(static_cast<std::uint8_t>(h0 + 1)));
            V hi = hf ? f16_narrow(*hf) : z;
            V k16 = s.m.i32(16);
            hi = s.m.bin(c, Bin::Shl, hi, k16);
            xv = s.m.bin(c, Bin::Or, lo, hi);
        } else {
            return fail("32-bit interpolation of a 16-bit input");
        }
    }
    write(inst, Reg::v(reg), xv, std::nullopt);
    return {};
}

bool Lower::per_vertex(std::uint8_t row) const {
    for (const auto& [_, i] : x->io->interps) {
        switch (i.kind) {
        case Interp::Kind::Weighted:
            if (i.attribute.row == row) return true;
            break;
        case Interp::Kind::Vertex:
            if (i.attribute.row == row && i.vertex != 2 && interpolated(row)) return true;
            break;
        case Interp::Kind::Interpolated: break;
        }
    }
    return false;
}

bool Lower::interpolated(std::uint8_t row) const {
    for (const auto& [_, i] : x->io->interps) {
        if (i.kind != Interp::Kind::Vertex && i.attribute.row == row) return true;
    }
    return false;
}

R<V> Lower::eval_channel(std::uint8_t row, std::uint8_t ch, Eval eval) {
    auto f = find_input(row, ch);
    if (!f) return fail("an input the signature lacks");
    const auto [id, col] = *f;
    const std::uint8_t mode = eval.is_mode ? eval.mode : std::uint8_t{1};
    SigElement& e = s.inputs[id];
    if (e.interp != mode && e.usage != 0) return fail("one input interpolated two ways");
    e.interp = mode;
    if (eval.is_mode) {
        Val v = load_any_input(id, col);
        if (v.kind != Val::Kind::I32) return fail("an input");
        return v.v;
    }
    V v0 = vertex_input(id, col, 0);
    const std::size_t c = cur;
    std::optional<V> acc;
    if (eval.p0) acc = v0;
    const std::array<std::pair<std::uint8_t, std::optional<V>>, 2> ws{{{std::uint8_t{1}, eval.i}, {std::uint8_t{2}, eval.j}}};
    for (const auto& [k, w] : ws) {
        if (!w) continue;
        V vk = vertex_input(id, col, k);
        V d = s.m.bin(c, Bin::Sub, vk, v0);
        acc = acc ? fmad(*w, d, *acc) : s.m.bin(c, Bin::Mul, *w, d);
    }
    if (!acc) return fail("an interpolation");
    return as_int(*acc);
}

V Lower::vertex_input(std::size_t id, std::uint8_t col, std::uint8_t k) {
    SigElement& e = s.inputs[id];
    e.usage |= static_cast<std::uint8_t>(1u << col);
    const bool is_int = e.comp != 9;
    Ty ty = is_int ? s.t.i32 : s.t.f32;
    const std::string nm = std::string("attributeAtVertex") + (is_int ? ".i32" : ".f32");
    s.flags |= flags::BARYCENTRICS;
    const auto entry = s.entry;
    V a0 = s.m.i32(static_cast<std::uint32_t>(id));
    V a1 = s.m.i32(0);
    V a2 = s.m.i8(col);
    V a3 = s.m.i8(k);
    V v = s.op(entry, nm, Attr::ReadNone, ty, 137, std::array{a0, a1, a2, a3});
    if (is_int) return s.m.cast(entry, Cast::Bitcast, v, s.t.f32);
    return v;
}

V Lower::low_half(const Inst& inst, std::uint8_t reg, V xv) {
    const std::size_t c = cur;
    std::optional<V> got;
    if (auto o = inst.read(Reg::v(reg))) {
        if (auto r = i32_of(*o)) got = *r;
    }
    V old = got ? *got : s.m.i32(0);
    V high = s.m.i32(0xFFFF0000u);
    V low = s.m.i32(0xFFFF);
    old = s.m.bin(c, Bin::And, old, high);
    xv = s.m.bin(c, Bin::And, xv, low);
    return s.m.bin(c, Bin::Or, old, xv);
}

}  // namespace larp::shader::emit::lower
