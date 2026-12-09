// Lower: buffer loads, stores and atomics (MUBUF, MTBUF).
#include <algorithm>
#include <string>

#include "emit/lower.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

using gfx10::NULL_CODE;

R<void> Lower::buffer(const Inst& inst, std::size_t b, std::size_t i) {
    const auto& bf = std::get<gfx10::fields::Buffer>(inst.fields);
    const std::string_view name = inst.name();
    if (name == "buffer_gl0_inv" || name == "buffer_gl1_inv") return {};
    if (bf.lds || bf.tfe) return fail("a buffer access to LDS or with tfe");
    if (bf.format && !name.starts_with("tbuffer_load_format_")) return fail(name);
    const Site site{b, i};
    LTRY(guard, this->guard(b, i));
    const std::size_t c = cur;
    const bool store = name.starts_with("buffer_store_");
    std::optional<std::uint32_t> atomic;
    if (name.starts_with("buffer_atomic_")) {
        const std::string_view a = name.substr(14);
        if (a == "add") atomic = 0;
        else if (a == "and") atomic = 1;
        else if (a == "or") atomic = 2;
        else if (a == "xor") atomic = 3;
        else if (a == "smin") atomic = 4;
        else if (a == "smax") atomic = 5;
        else if (a == "umin") atomic = 6;
        else if (a == "umax") atomic = 7;
        else if (a == "swap") atomic = 8;
        else if (a == "cmpswap") atomic = UINT32_MAX;
        else return fail(name);
    }
    std::optional<std::pair<std::uint32_t, bool>> narrow;
    if (name == "buffer_load_ubyte" || name == "buffer_store_byte") narrow = std::pair{8u, false};
    else if (name == "buffer_load_sbyte") narrow = std::pair{8u, true};
    else if (name == "buffer_load_ushort" || name == "buffer_store_short") narrow = std::pair{16u, false};
    else if (name == "buffer_load_sshort") narrow = std::pair{16u, true};
    const bool d16 = name.starts_with("buffer_") && name.find("_format_d16_") != std::string_view::npos;
    std::string plain(name);
    for (std::size_t p; (p = plain.find("_format_d16_")) != std::string::npos;) plain.replace(p, 12, "_format_");
    std::optional<std::string_view> rest;
    const std::string_view pv = plain;
    for (std::string_view pre : {"buffer_load_", "buffer_store_", "tbuffer_load_"}) {
        if (pv.starts_with(pre)) {
            rest = pv.substr(pre.size());
            break;
        }
    }
    bool typed;
    std::uint32_t count;
    if (atomic || narrow) typed = false, count = 1;
    else if (rest == "dword") typed = false, count = 1;
    else if (rest == "dwordx2") typed = false, count = 2;
    else if (rest == "dwordx3") typed = false, count = 3;
    else if (rest == "dwordx4") typed = false, count = 4;
    else if (rest == "format_x") typed = true, count = 1;
    else if (rest == "format_xy") typed = true, count = 2;
    else if (rest == "format_xyz") typed = true, count = 3;
    else if (rest == "format_xyzw") typed = true, count = 4;
    else return fail(name);
    if (bf.addr.kind != Operand::Kind::Vector) return fail("a buffer address");
    const std::uint8_t areg = bf.addr.code;
    auto vaddr = [&](std::uint8_t k) -> R<V> {
        auto v = inst.read(Reg::v(static_cast<std::uint8_t>(areg + k)));
        if (!v) return fail("a buffer address");
        return i32_of(*v);
    };
    std::optional<V> index;
    if (bf.idxen) {
        LTRY(ix, vaddr(0));
        index = ix;
    }
    V off = s.m.i32(bf.offset);
    if (bf.offen) {
        LTRY(o, vaddr(bf.idxen ? 1 : 0));
        off = s.m.bin(c, Bin::Add, off, o);
    }
    if (!((bf.soffset.kind == Operand::Kind::Scalar && bf.soffset.code == NULL_CODE) ||
          (bf.soffset.kind == Operand::Kind::Const && bf.soffset.code == 128))) {
        LTRY(so, operand(inst, bf.soffset));
        off = s.m.bin(c, Bin::Add, off, so);
    }
    auto sit = descriptors.find({site, false});
    if (sit == descriptors.end()) return fail("an untracked buffer");
    const Source& src = *sit->second;
    const UsedResource* used = used_kind(src);
    bool scalar_uint = false;
    if (typed && !d16 && used && used->kind.kind == ResourceType::Kind::Uav &&
        by_hash::current_lowering().uint_buffer == std::pair{used->user_data, used->table_offset_dwords}) {
        auto tp = table_place(src);
        scalar_uint = tp && tp->second == used->table_offset_dwords;
    }
    const auto half = typed ? half_place(src, inst) : std::nullopt;
    const bool halves = half.has_value();
    LTRY(bo, built_offset(src));
    if (bo.first != 0) {
        V bv = s.m.i32(bo.first);
        off = s.m.bin(c, Bin::Add, off, bv);
    }
    if (bo.second) off = s.m.bin(c, Bin::Add, off, *bo.second);
    LTRY(heap_stride, slot_stride(src));
    if (heap_stride && index && !typed && !used) {
        V at = s.m.bin(c, Bin::Mul, *index, *heap_stride);
        off = s.m.bin(c, Bin::Add, at, off);
        index.reset();
    }
    if (index && used && !typed && used->kind.kind != ResourceType::Kind::Cbv && used->stride >= 4 && used->stride % 4 == 0) {
        V k = s.m.i32(used->stride);
        V at = s.m.bin(c, Bin::Mul, *index, k);
        off = s.m.bin(c, Bin::Add, at, off);
        index.reset();
    }
    if (used && used->kind.kind == ResourceType::Kind::Cbv && !typed) {
        V byte = off;
        if (index) {
            V sixteen = s.m.i32(16);
            V rows = s.m.bin(c, Bin::Mul, *index, sixteen);
            byte = s.m.bin(c, Bin::Add, rows, off);
        }
        if (!bf.data || bf.data->kind != Operand::Kind::Vector) return fail("a buffer result");
        const std::uint8_t reg = bf.data->code;
        LTRY(placed, table_constants(src));
        if (placed) note_constants(src, std::nullopt);
        V h;
        if (placed) {
            h = placed->first;
        } else {
            LTRY(hh, handle(site, src, false, {13, 0x10000}));
            h = hh;
        }
        for (std::uint32_t k = 0; k < count; ++k) {
            V four = s.m.i32(4 * k);
            V a = s.m.bin(c, Bin::Add, byte, four);
            V xv = placed ? constants_dword(h, placed->second, a) : cbuffer_dword(h, a);
            write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xv, guard);
        }
        return {};
    }
    const bool uav = store || atomic || (used && used->kind.kind == ResourceType::Kind::Uav);
    const std::uint32_t u = uav ? 0x1000 : 0;
    V iu = s.m.undef(s.t.i32);
    if (!typed && index && used && used->stride == 1) {
        off = s.m.bin(c, Bin::Add, *index, off);
        index.reset();
    }
    if ((!typed || bf.format) && !index) {
        LTRY(shift, view_shift(src));
        if (shift) off = shifted(off, *shift);
    }
    if (narrow) {
        const auto [bits, sg] = *narrow;
        if (index) return fail("a byte or 16-bit buffer access by index");
        V byte = off;
        LTRY(h, handle(site, src, false, {11 | u, 0}));
        V k3 = s.m.i32(3);
        V within = s.m.bin(c, Bin::And, byte, k3);
        V aligned = s.m.bin(c, Bin::Sub, byte, within);
        V shift = s.m.bin(c, Bin::Shl, within, k3);
        V four = s.m.i32(4);
        V next = s.m.bin(c, Bin::Add, aligned, four);
        V ones = s.m.i32(bits == 8 ? 0xff : 0xffff);
        V zero = s.m.i32(0);
        V k8 = s.m.i32(8);
        V straddles = s.m.cmp(c, pred::EQ, within, k3);
        if (!store) {
            V mask = s.m.i8(1);
            V align = s.m.i32(4);
            auto dword = [&](V at) {
                V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, at, iu, mask, align});
                V f = s.m.extract(c, r, 0);
                return as_int(f);
            };
            V low = dword(aligned);
            V xv = s.m.bin(c, Bin::LShr, low, shift);
            if (bits == 16) {
                V high = dword(next);
                high = s.m.bin(c, Bin::Shl, high, k8);
                high = s.m.select(c, straddles, high, zero);
                xv = s.m.bin(c, Bin::Or, xv, high);
            }
            xv = s.m.bin(c, Bin::And, xv, ones);
            if (sg) {
                V up = s.m.i32(32 - bits);
                xv = s.m.bin(c, Bin::Shl, xv, up);
                xv = s.m.bin(c, Bin::AShr, xv, up);
            }
            if (!bf.data || bf.data->kind != Operand::Kind::Vector) return fail("a buffer result");
            write(inst, Reg::v(bf.data->code), xv, guard);
            return {};
        }
        if (!bf.data) return fail("buffer store data");
        LTRY(vv, vgprs(inst, *bf.data, 1));
        V v = s.m.bin(c, Bin::And, vv[0], ones);
        V all = s.m.i32(UINT32_MAX);
        V clear = s.m.bin(c, Bin::Shl, ones, shift);
        V keep = s.m.bin(c, Bin::Xor, clear, all);
        V set = s.m.bin(c, Bin::Shl, v, shift);
        V keep_next = s.m.i32(0xffffff00u);
        V set_next = s.m.bin(c, Bin::LShr, v, k8);
        V andv = s.m.i32(1);
        V orv = s.m.i32(2);
        Ty i32t = s.t.i32;
        auto at = begin_guarded(guard);
        for (auto [opv, xv] : {std::pair{andv, keep}, std::pair{orv, set}}) {
            s.op(cur, "atomicBinOp.i32", Attr::NoUnwind, i32t, 78, std::array{h, opv, aligned, iu, iu, xv});
        }
        if (bits == 16) {
            auto second = begin_guarded(straddles);
            for (auto [opv, xv] : {std::pair{andv, keep_next}, std::pair{orv, set_next}}) {
                s.op(cur, "atomicBinOp.i32", Attr::NoUnwind, i32t, 78, std::array{h, opv, next, iu, iu, xv});
            }
            end_guarded(second, {});
        }
        end_guarded(at, {});
        return {};
    }
    if (atomic) {
        const std::uint32_t op = *atomic;
        if (!bf.data) return fail("buffer atomic data");
        const Operand& d = *bf.data;
        LTRY(vals, vgprs(inst, d, op == UINT32_MAX ? 2 : 1));
        if (index) return fail("a structured buffer of unknown stride");
        LTRY(h, handle(site, src, false, {11 | u, 0}));
        const std::array<V, 3> coords{off, iu, iu};
        if (d.kind != Operand::Kind::Vector) return fail("buffer atomic data");
        const std::uint8_t reg = d.code;
        const bool returns = bf.cache.glc;
        V old;
        auto rv = inst.read(Reg::v(reg));
        if (rv && returns) {
            LTRY(o, i32_of(*rv));
            old = o;
        } else {
            old = s.m.i32(0);
        }
        std::optional<std::tuple<V, V, V>> typed_view;
        LTRY(iv, integer_view(src));
        if (heap_stride && iv) {
            V four = s.m.i32(4);
            V by_four = s.m.cmp(c, pred::EQ, *heap_stride, four);
            V tv = s.m.bin(c, Bin::And, iv->first, by_four);
            V two = s.m.i32(2);
            V element = s.m.bin(c, Bin::LShr, off, two);
            typed_view = std::tuple{tv, iv->second, element};
        }
        auto at = begin_guarded(guard);
        V r;
        if (!typed_view) {
            r = buffer_atomic(op, h, coords, vals);
        } else {
            const auto [tv, sgv, element] = *typed_view;
            const std::size_t on_typed = s.m.new_block();
            const std::size_t on_uint = s.m.new_block();
            const std::size_t on_sint = s.m.new_block();
            const std::size_t on_raw = s.m.new_block();
            const std::size_t join = s.m.new_block();
            s.m.terminate(cur, Term::cond_br(tv, on_typed, on_raw));
            s.m.terminate(on_typed, Term::cond_br(sgv, on_sint, on_uint));
            std::vector<std::pair<V, std::size_t>> ends;
            for (auto [block, component] : {std::pair{on_uint, 0x105u}, std::pair{on_sint, 0x104u}}) {
                cur = block;
                LTRY(th, handle(site, src, false, {10 | 0x1000, component}));
                V rr = buffer_atomic(op, th, {element, iu, iu}, vals);
                ends.emplace_back(rr, cur);
                s.m.terminate(cur, Term::br(join));
            }
            cur = on_raw;
            V rr = buffer_atomic(op, h, coords, vals);
            ends.emplace_back(rr, cur);
            s.m.terminate(cur, Term::br(join));
            cur = join;
            Ty i32t = s.t.i32;
            V phi = s.m.phi(join, i32t);
            s.m.set_phi(phi, std::move(ends));
            r = phi;
        }
        const std::array<std::pair<V, V>, 1> rold{{{r, old}}};
        r = end_guarded(at, rold)[0];
        if (returns) write(inst, Reg::v(reg), r, std::nullopt);
        return {};
    }
    if (store) {
        const std::uint32_t nregs = d16 ? (count + 1) / 2 : count;
        if (!bf.data) return fail("buffer store data");
        LTRY(vals0, vgprs(inst, *bf.data, static_cast<std::uint8_t>(nregs)));
        std::vector<V> vals = std::move(vals0);
        if (d16) {
            std::optional<std::pair<V, V>> integer;
            if (typed && !halves) {
                LTRY(iv, integer_view(src));
                integer = iv;
            }
            std::vector<V> wide;
            for (std::uint32_t k = 0; k < count; ++k) {
                V xv = vals[k / 2];
                if (k % 2 == 1) {
                    V k16 = s.m.i32(16);
                    xv = s.m.bin(c, Bin::LShr, xv, k16);
                }
                if (halves) {
                    V low = s.m.i32(0xffff);
                    wide.push_back(s.m.bin(c, Bin::And, xv, low));
                    continue;
                }
                Ty f32t = s.t.f32;
                V f = s.op(c, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{xv});
                V w = as_int(f);
                if (integer) {
                    V k16 = s.m.i32(16);
                    V low = s.m.i32(0xFFFF);
                    V zero_ext = s.m.bin(c, Bin::And, xv, low);
                    V up = s.m.bin(c, Bin::Shl, xv, k16);
                    V sign_ext = s.m.bin(c, Bin::AShr, up, k16);
                    V n = s.m.select(c, integer->second, sign_ext, zero_ext);
                    w = s.m.select(c, integer->first, n, w);
                }
                wide.push_back(w);
            }
            vals = std::move(wide);
        }
        std::vector<V> args;
        std::uint32_t opc;
        std::string_view opname;
        if (typed) {
            if (count != 4 || bf.offen || bf.offset != 0) return fail("a typed buffer store of some channels or at an offset");
            if (scalar_uint) {
                LTRY(hh, handle(site, src, false, {10 | u, 0x105}));
                args.push_back(hh);
                V z = s.m.i32(0);
                args.push_back(index.value_or(z));
                args.push_back(iu);
                args.insert(args.end(), vals.begin(), vals.end());
                opc = 69, opname = "bufferStore.i32";
            } else if (half) {
                half_views.insert(*half);
                half_accesses += 1;
                LTRY(hh, handle(site, src, false, {10 | u, 0x405}));
                args.push_back(hh);
                V z = s.m.i32(0);
                args.push_back(index.value_or(z));
                args.push_back(iu);
                args.insert(args.end(), vals.begin(), vals.end());
                opc = 69, opname = "bufferStore.i32";
            } else {
                LTRY(hh, handle(site, src, false, {10 | u, 0x409}));
                args.push_back(hh);
                V z = s.m.i32(0);
                args.push_back(index.value_or(z));
                args.push_back(iu);
                for (V xv : vals) args.push_back(as_float(xv));
                opc = 69, opname = "bufferStore.f32";
            }
        } else {
            if (index) return fail("a structured buffer of unknown stride");
            LTRY(hh, handle(site, src, false, {11 | u, 0}));
            args.push_back(hh);
            args.push_back(off);
            args.push_back(iu);
            args.insert(args.end(), vals.begin(), vals.end());
            args.resize(3 + 4, iu);
            opc = 140, opname = "rawBufferStore.i32";
        }
        args.push_back(s.m.i8(typed ? std::uint8_t{0xF} : static_cast<std::uint8_t>((1u << count) - 1)));
        if (!typed) args.push_back(s.m.i32(4));
        auto at = begin_guarded(guard);
        Ty voidt = s.t.void_;
        s.op(cur, opname, Attr::NoUnwind, voidt, opc, args);
        end_guarded(at, {});
        return {};
    }
    if (bf.format) {
        if (index) return fail("a typed-format load by index");
        LTRY(h, handle(site, src, false, {11 | u, 0}));
        if (!bf.data || bf.data->kind != Operand::Kind::Vector) return fail("a buffer result");
        const std::uint8_t reg = bf.data->code;
        LTRY(xs, format_load(h, off, *bf.format, count));
        for (std::size_t k = 0; k < xs.size(); ++k) write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xs[k], guard);
        return {};
    }
    V r;
    if (typed) {
        if (bf.offen || off.is_inst() || bf.offset != 0) return fail("a typed buffer load at an offset");
        if (uav) s.flags |= flags::TYPED_UAV_LOADS;
        V z = s.m.i32(0);
        V ix = index.value_or(z);
        if (scalar_uint || halves) {
            if (half) {
                half_views.insert(*half);
                half_accesses += 1;
            }
            const std::uint32_t kd = scalar_uint ? 0x105 : 0x405;
            LTRY(h, handle(site, src, false, {10 | u, kd}));
            Ty i32t = s.t.i32;
            Ty ret = s.m.named_struct("dx.types.ResRet.i32", std::vector<Ty>(5, i32t));
            r = s.op(c, "bufferLoad.i32", Attr::ReadOnly, ret, 68, std::array{h, ix, iu});
        } else {
            LTRY(h, handle(site, src, false, {10 | u, 0x409}));
            r = s.op(c, "bufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 68, std::array{h, ix, iu});
        }
    } else {
        V mask = s.m.i8(static_cast<std::uint8_t>((1u << count) - 1));
        V align = s.m.i32(4);
        if (index) return fail("a structured buffer of unknown stride");
        LTRY(h, handle(site, src, false, {11 | u, 0}));
        r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, off, iu, mask, align});
    }
    if (!bf.data || bf.data->kind != Operand::Kind::Vector) return fail("a buffer result");
    const std::uint8_t reg = bf.data->code;
    if (d16) {
        std::optional<std::pair<V, V>> integer;
        if (typed && !halves) {
            LTRY(iv, integer_view(src));
            integer = iv;
        }
        V k16 = s.m.i32(16);
        for (std::uint32_t k = 0; k < (count + 1) / 2; ++k) {
            std::optional<V> xv;
            for (std::uint32_t ch = std::min(2 * k + 2, count); ch-- > 2 * k;) {
                V f = s.m.extract(c, r, ch);
                V h;
                if (halves) {
                    V low = s.m.i32(0xffff);
                    h = s.m.bin(c, Bin::And, f, low);
                } else {
                    h = f16_bits(f, false);
                    if (integer) {
                        V bitsv = as_int(f);
                        V low = s.m.i32(0xffff);
                        low = s.m.bin(c, Bin::And, bitsv, low);
                        h = s.m.select(c, integer->first, low, h);
                    }
                }
                if (xv) {
                    V hi = s.m.bin(c, Bin::Shl, *xv, k16);
                    xv = s.m.bin(c, Bin::Or, h, hi);
                } else {
                    xv = h;
                }
            }
            write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), *xv, guard);
        }
        return {};
    }
    for (std::uint32_t k = 0; k < count; ++k) {
        V xv = s.m.extract(c, r, k);
        if (!(scalar_uint || halves)) xv = as_int(xv);
        write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xv, guard);
    }
    return {};
}

}  // namespace larp::shader::emit::lower
