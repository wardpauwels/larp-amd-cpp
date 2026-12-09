// Lower: the code table, global loads, whole-wave sections and wave reductions.
#include <algorithm>
#include <string>

#include "emit/lower.hpp"
#include "emit/regions.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

R<V> Lower::code_dword(V byte) {
    if (!code_table) {
        std::optional<std::uint32_t> first;
        auto take = [&](const Address& a) {
            if (a.param != resource::CODE) return;
            std::uint32_t o = a.offset & ~3u;
            if (!first || o < *first) first = o;
        };
        for (const auto& sc : x->res->scalar) take(sc.second);
        for (const auto& d : x->res->descriptors) {
            for (const Source* l : d.source.leaves()) {
                if (l->kind == Source::Kind::Built) take(l->address);
            }
        }
        if (!first) return fail("a code table");
        std::size_t code_end_sz = 0;
        for (const auto& blk : x->p->blocks) {
            for (const auto& i : blk.insts) code_end_sz = std::max(code_end_sz, i.machine.offset + 4 * i.machine.words.size());
        }
        auto code_end = static_cast<std::uint32_t>(code_end_sz);
        std::uint32_t f = *first;
        if (static_cast<std::size_t>(code_end) < x->native->code.size()) f = std::max(f, code_end & ~3u);
        const auto& code = x->native->code;
        if (f > code.size()) return fail("a code table past the code");
        std::vector<std::uint32_t> words;
        for (std::size_t k = f; k < code.size(); k += 4) {
            std::uint32_t w = 0;
            for (std::size_t j = 0; j < 4 && k + j < code.size(); ++j) w |= std::uint32_t{code[k + j]} << (8 * j);
            words.push_back(w);
        }
        if (words.empty()) return fail("a code table past the code");
        std::vector<V> elems;
        for (std::uint32_t w : words) elems.push_back(s.m.i32(w));
        Ty arr = s.m.array(static_cast<std::uint32_t>(words.size()), s.t.i32);
        V init = s.m.aggregate(arr, elems);
        V g = s.m.constant_global("code", init);
        code_table = std::tuple{g, f, static_cast<std::uint32_t>(words.size())};
    }
    auto [g, base, len] = *code_table;
    std::size_t c = cur;
    V k = s.m.i32(base);
    V rel = s.m.bin(c, Bin::Sub, byte, k);
    V two = s.m.i32(2);
    V index = s.m.bin(c, Bin::LShr, rel, two);
    V last = s.m.i32(len - 1);
    V over = s.m.cmp(c, pred::IUGT, index, last);
    index = s.m.select(c, over, last, index);
    V at = s.m.element(c, g, index);
    return s.m.load(c, at);
}

R<void> Lower::flat(const Inst& inst, std::size_t b, std::size_t i) {
    const auto& f = std::get<gfx10::fields::Flat>(inst.fields);
    std::string_view name = inst.name();
    if (auto a = scalar.find(Site{b, i}); a != scalar.end() && a->second.param == resource::MEMORY) return memory_flat(inst, b, i);
    if (!name.starts_with("global_load_")) return fail("a global memory write");
    std::string_view rest = name.substr(12);
    std::uint32_t n;
    std::optional<std::pair<std::uint32_t, bool>> sub;
    if (rest == "dword") {
        n = 1;
    } else if (rest == "dwordx2") {
        n = 2;
    } else if (rest == "dwordx3") {
        n = 3;
    } else if (rest == "dwordx4") {
        n = 4;
    } else if (rest == "ubyte") {
        n = 1, sub = std::pair{8u, false};
    } else if (rest == "sbyte") {
        n = 1, sub = std::pair{8u, true};
    } else if (rest == "ushort") {
        n = 1, sub = std::pair{16u, false};
    } else if (rest == "sshort") {
        n = 1, sub = std::pair{16u, true};
    } else {
        return fail(name);
    }
    auto ai = scalar.find(Site{b, i});
    if (ai == scalar.end()) return fail("an untracked global address");
    Address a = ai->second;
    LTRY(guard_v, guard(b, i));
    if (!f.dst || f.dst->kind != Operand::Kind::Vector) return fail("a global load result");
    std::uint8_t reg = f.dst->code;
    std::size_t c = cur;
    V off = s.m.i32(a.offset);
    if (a.dynamic) {
        LTRY(d, i32_of(*a.dynamic));
        off = s.m.bin(c, Bin::Add, off, d);
    }
    std::optional<V> h;
    if (a.param != resource::CODE) {
        Source src;
        src.kind = Source::Kind::Built;
        src.address = a;
        src.bits = 0;
        src.words = {0, 0};
        if (auto bias = root_bias(a.param)) off = s.m.bin(c, Bin::Add, off, *bias);
        LTRY(hh, handle(Site{b, i}, src, false, {11, 0}));
        h = hh;
    }
    auto dword = [&](V byte) -> R<V> {
        if (!h) return code_dword(byte);
        std::size_t cc = cur;
        V u = s.m.undef(s.t.i32);
        V mask = s.m.i8(1);
        V al = s.m.i32(4);
        V r = s.op(cc, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{*h, byte, u, mask, al});
        V xx = s.m.extract(cc, r, 0);
        return as_int(xx);
    };
    for (std::uint32_t k = 0; k < n; ++k) {
        V xv;
        if (!sub) {
            V four = s.m.i32(4 * k);
            V at = s.m.bin(c, Bin::Add, off, four);
            LTRY(d, dword(at));
            xv = d;
        } else {
            auto [width, is_signed] = *sub;
            V not3 = s.m.i32(~3u);
            V three = s.m.i32(3);
            V at = s.m.bin(c, Bin::And, off, not3);
            LTRY(w, dword(at));
            V byte = s.m.bin(c, Bin::And, off, three);
            V sh = s.m.bin(c, Bin::Shl, byte, three);
            V v1 = s.m.bin(c, Bin::LShr, w, sh);
            V l = s.m.i32(32 - width);
            V v2 = s.m.bin(c, Bin::Shl, v1, l);
            xv = s.m.bin(c, is_signed ? Bin::AShr : Bin::LShr, v2, l);
        }
        write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xv, guard_v);
    }
    return {};
}

void Lower::find_sections() {
    const Program& p = *x->p;
    std::unordered_map<Value, std::tuple<std::size_t, std::size_t, std::size_t>> inside;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        auto found = wave::sections(p, b);
        for (const auto& [start, sec] : found) {
            for (std::size_t i = start + 1; i < sec.end; ++i) {
                for (const auto& w : p.blocks[b].insts[i].writes) inside[w.second] = {b, start, sec.end};
            }
        }
        if (!found.empty()) sections[b] = std::move(found);
    }
    if (inside.empty()) return;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& blk = p.blocks[b];
        for (const auto& phi : blk.phis) {
            for (Value a : phi.args) {
                if (inside.contains(a)) section_out.insert(a);
            }
        }
        for (std::size_t i = 0; i < blk.insts.size(); ++i) {
            for (const auto& [_, r] : blk.insts[i].reads) {
                auto it = inside.find(r);
                if (it == inside.end()) continue;
                auto [sb, start, end] = it->second;
                if (!(sb == b && i > start && i < end)) section_out.insert(r);
            }
        }
    }
}

void Lower::section_inst(std::size_t b, std::size_t i, std::size_t start) {
    constexpr Why UNKNOWN = "a whole-wave section step the simulation does not follow";
    const Inst& inst = x->p->blocks[b].insts[i];
    for (const auto& [_, w] : inst.writes) {
        Val val;
        if (section_out.contains(w)) {
            const auto& shapes = sections.at(b).at(start).shapes;
            auto sh = shapes.find(w);
            bool own = std::ranges::find(own_bits.totals, w) != own_bits.totals.end();
            if (sh == shapes.end()) {
                val = Val::missing(UNKNOWN);
            } else {
                auto r = shape(sh->second, own);
                val = r ? Val::i32(*r) : Val::missing(r.error());
            }
        } else {
            val = Val::missing(UNKNOWN);
        }
        vals[w] = val;
    }
}

R<V> Lower::shape(const wave::Shape& sh, bool own) {
    using wave::Op;
    using SK = wave::Shape::Kind;
    Op op = sh.op;
    Value src = sh.a, mask = sh.b;
    std::uint32_t ident = sh.k;
    std::optional<bool> prefix;
    switch (sh.kind) {
    case SK::K: return s.m.i32(sh.k);
    case SK::Value: return i32_of(sh.a);
    case SK::Active: break;
    case SK::ActiveF64: return active_f64_sum(sh.a, sh.b, sh.c, sh.flag);
    case SK::Masked: {
        std::size_t c = cur;
        auto mi = x->st->masks.find(sh.b);
        if (mi == x->st->masks.end()) return fail("a wave reduction's untracked mask");
        LTRY(on, boolean(mi->second, c));
        LTRY(xv, i32_of(sh.a));
        V id = s.m.i32(sh.k);
        return s.m.select(c, on, xv, id);
    }
    case SK::Prefix: prefix = sh.flag; break;
    }
    if (mask_data == MaskData::None &&
        (prefix || !(op == Op::MinU || op == Op::MaxU || op == Op::MinI || op == Op::MaxI || op == Op::MinF || op == Op::MaxF))) {
        return fail("a wave reduction in a mesh shader");
    }
    std::size_t c = cur;
    auto mi = x->st->masks.find(mask);
    if (mi == x->st->masks.end()) return fail("a wave reduction's untracked mask");
    LTRY(on, boolean(mi->second, c));
    LTRY(x0, i32_of(src));
    V id = s.m.i32(ident);
    V xv = s.m.select(c, on, x0, id);
    s.flags |= flags::WAVE_OPS;
    if (op == Op::AddH) {
        if (prefix) return fail("a wave prefix of an operation other than a sum");
        return half_sum(xv);
    }
    const bool is_float = op == Op::AddF || op == Op::MinF || op == Op::MaxF;
    Ty i32t = s.t.i32, f32t = s.t.f32;
    V arg = is_float ? as_float(xv) : xv;
    Ty ty = is_float ? f32t : i32t;
    std::string sfx = is_float ? "f32" : "i32";
    V r;
    if (prefix) {
        if (!(op == Op::AddU || op == Op::AddF)) return fail("a wave prefix of an operation other than a sum");
        V k0 = s.m.i8(0);
        V k1 = s.m.i8(1);
        r = s.op(c, "wavePrefixOp." + sfx, Attr::NoUnwind, ty, 121, std::array{arg, k0, k1});
        if (*prefix) r = s.m.bin(c, Bin::Add, r, arg);
    } else if (op == Op::Or || op == Op::And || op == Op::Xor) {
        V k = s.m.i8(op == Op::And ? 0 : op == Op::Or ? 1 : 2);
        r = s.op(c, "waveActiveBit.i32", Attr::NoUnwind, i32t, 120, std::array{arg, k});
    } else {
        std::uint8_t code, unsig;
        switch (op) {
        case Op::AddU: code = 0, unsig = 1; break;
        case Op::AddF: code = 0, unsig = 0; break;
        case Op::MinU: code = 2, unsig = 1; break;
        case Op::MaxU: code = 3, unsig = 1; break;
        case Op::MinI:
        case Op::MinF: code = 2, unsig = 0; break;
        default: code = 3, unsig = 0; break;
        }
        V k = s.m.i8(code);
        V u = s.m.i8(unsig);
        r = s.op(c, "waveActiveOp." + sfx, Attr::NoUnwind, ty, 119, std::array{arg, k, u});
    }
    if (local || (exchange && std::get<1>(*exchange))) {
    } else if (own && !prefix && op == Op::Or && !all_lanes(cur_ir)) {
    } else if (exchange) {
        if (!all_lanes(cur_ir)) {
            need(cur_ir);
            return fail("a wave reduction where not every lane runs");
        }
        auto bits = [&](V v) { return is_float ? as_int(v) : v; };
        auto back = [&](V v) { return is_float ? as_float(v) : v; };
        if (prefix) {
            V k0 = s.m.i8(0);
            V ku = s.m.i8(is_float ? 0 : 1);
            V total = s.op(c, "waveActiveOp." + sfx, Attr::NoUnwind, ty, 119, std::array{arg, k0, ku});
            V tb = bits(total);
            std::size_t c2 = cur;
            auto [lo0, hi0] = exchange_halves(c2, tb);
            (void)hi0;
            V lo = back(lo0);
            V cl = console_lane();
            V k32 = s.m.i32(32);
            V upper = s.m.cmp(c2, pred::IUGE, cl, k32);
            V zero = is_float ? s.m.f32(0) : s.m.i32(0);
            V add = s.m.select(c2, upper, lo, zero);
            r = s.m.bin(c2, Bin::Add, r, add);
        } else {
            V rb = bits(r);
            std::size_t c2 = cur;
            auto [lo0, hi0] = exchange_halves(c2, rb);
            V lo = back(lo0);
            V hi = back(hi0);
            switch (op) {
            case Op::AddU:
            case Op::AddF: r = s.m.bin(c2, Bin::Add, lo, hi); break;
            case Op::Or: r = s.m.bin(c2, Bin::Or, lo, hi); break;
            case Op::And: r = s.m.bin(c2, Bin::And, lo, hi); break;
            case Op::Xor: r = s.m.bin(c2, Bin::Xor, lo, hi); break;
            default: {
                std::uint32_t code = op == Op::MaxF ? 35 : op == Op::MinF ? 36 : op == Op::MinU ? 40 : op == Op::MaxU ? 39 : op == Op::MinI ? 38 : 37;
                r = s.op(c2, "binary." + sfx, Attr::ReadNone, ty, code, std::array{lo, hi});
            }
            }
        }
    }
    return is_float ? as_int(r) : r;
}

R<V> Lower::active_f64_sum(Value lo_v, Value hi_v, Value mask, bool high) {
    if (mask_data == MaskData::None) return fail("a wave reduction in a mesh shader");
    std::size_t c = cur;
    auto mi = x->st->masks.find(mask);
    if (mi == x->st->masks.end()) return fail("a wave reduction's untracked mask");
    LTRY(on, boolean(mi->second, c));
    LTRY(lo0, i32_of(lo_v));
    LTRY(hi0, i32_of(hi_v));
    V z = s.m.i32(0);
    V lo = s.m.select(c, on, lo0, z);
    V hi = s.m.select(c, on, hi0, z);
    s.flags |= flags::WAVE_OPS | flags::DOUBLES;
    Ty f64t = s.m.double_ty();
    Ty i32t = s.t.i32;
    Ty split_ty = s.m.named_struct("dx.types.splitdouble", {i32t, i32t});
    V arg = s.op(c, "makeDouble.f64", Attr::ReadNone, f64t, 101, std::array{lo, hi});
    V k0 = s.m.i8(0);
    V k0b = s.m.i8(0);
    V sum = s.op(c, "waveActiveOp.f64", Attr::NoUnwind, f64t, 119, std::array{arg, k0, k0b});
    V split = s.op(c, "splitDouble.f64", Attr::ReadNone, split_ty, 102, std::array{sum});
    V r_lo = s.m.extract(c, split, 0);
    V r_hi = s.m.extract(c, split, 1);
    if (exchange) {
        if (!all_lanes(cur_ir)) {
            need(cur_ir);
            return fail("a wave reduction where not every lane runs");
        }
        auto [lo_0, lo_1] = exchange_halves(cur, r_lo);
        auto [hi_0, hi_1] = exchange_halves(cur, r_hi);
        std::size_t c2 = cur;
        V d0 = s.op(c2, "makeDouble.f64", Attr::ReadNone, f64t, 101, std::array{lo_0, hi_0});
        V d1 = s.op(c2, "makeDouble.f64", Attr::ReadNone, f64t, 101, std::array{lo_1, hi_1});
        V total = s.m.bin(c2, Bin::Add, d0, d1);
        V sp = s.op(c2, "splitDouble.f64", Attr::ReadNone, split_ty, 102, std::array{total});
        r_lo = s.m.extract(c2, sp, 0);
        r_hi = s.m.extract(c2, sp, 1);
    }
    return high ? r_hi : r_lo;
}

V Lower::add_halves(V a, V b) {
    std::size_t c = cur;
    Ty f32t = s.t.f32;
    V low = s.m.i32(0xFFFF);
    auto wide = [&](V xx) {
        V h = s.m.bin(c, Bin::And, xx, low);
        return s.op(c, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{h});
    };
    V fa = wide(a);
    V fb = wide(b);
    V f = s.m.bin(c, Bin::Add, fa, fb);
    return f16_narrow(f);
}

R<V> Lower::half_sum(V xv) {
    constexpr Why WHERE = "a wave sum of 16-bit floats where not every lane runs";
    if (!s.threads) return fail("a wave sum of 16-bit floats outside compute");
    auto threads = *s.threads;
    if ((threads[0] * threads[1] * threads[2]) % 64 != 0) return fail("a wave sum of 16-bit floats in a wave that is not full");
    if (local) return fail("a wave sum of 16-bit floats in a half-wave");
    bool use_halves;
    if (exchange && !std::get<1>(*exchange)) {
        use_halves = true;
    } else if (!exchange && s.wave_size == 64u && x->p->wave64) {
        use_halves = false;
    } else {
        return fail("a wave sum of 16-bit floats on these waves");
    }
    bool every_here;
    if (use_halves) {
        every_here = all_lanes(cur_ir);
    } else {
        auto all = all_lane_blocks(*x->st);
        every_here = all && cur_ir < all->size() && (*all)[cur_ir];
    }
    if (!every_here) {
        if (use_halves) need(cur_ir);
        return fail(WHERE);
    }
    std::size_t c = cur;
    Ty i32t = s.t.i32;
    V lane = s.op(c, "waveGetLaneIndex", Attr::ReadOnly, i32t, 111, std::span<const V>{});
    V sum = xv;
    for (std::uint32_t step = 0; step < (use_halves ? 5u : 6u); ++step) {
        V bit = s.m.i32(1u << step);
        V partner = s.m.bin(c, Bin::Xor, lane, bit);
        V theirs = read_lane(sum, partner);
        sum = add_halves(sum, theirs);
    }
    V high = s.m.i32(0xFFFF0000u);
    V low = s.m.i32(0xFFFF);
    V zero = s.m.i32(0);
    V first = read_lane(xv, zero);
    first = s.m.bin(c, Bin::And, first, high);
    sum = s.m.bin(c, Bin::And, sum, low);
    V mine = s.m.bin(c, Bin::Or, first, sum);
    if (!use_halves) return mine;
    auto [lo, hi] = exchange_halves(c, mine);
    std::size_t c2 = cur;
    V total = add_halves(lo, hi);
    total = s.m.bin(c2, Bin::And, total, low);
    V f = s.m.bin(c2, Bin::And, lo, high);
    return s.m.bin(c2, Bin::Or, f, total);
}

}  // namespace larp::shader::emit::lower
