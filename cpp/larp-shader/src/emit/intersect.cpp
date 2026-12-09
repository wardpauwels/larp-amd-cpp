// The console's ray-tracing node test, image_bvh_intersect_ray and
// image_bvh64_intersect_ray, as inline DXIL (the Rust `emit::lower::intersect`).
// Float operations in a fixed order; nodes read from a host buffer or from the
// host's copies of title memory.
#include <bit>
#include <limits>

#include "emit/lower.hpp"
#include "larp/shader/bvh.hpp"

namespace larp::shader::emit::lower {

R<void> Lower::bvh(const Inst& inst, std::size_t b, std::size_t i) {
    const auto& im = std::get<gfx10::fields::Image>(inst.fields);
    if (im.a16 || im.d16 || im.tfe || im.lwe || im.dmask != 0xf) {
        return fail("a ray-tracing node test with 16-bit operands or a partial result");
    }
    const bool wide = inst.name() == "image_bvh64_intersect_ray";
    std::vector<std::uint8_t> regs;
    for (const Operand& a : im.addr) {
        if (a.kind == Operand::Kind::Vector) {
            for (std::uint8_t k = 0; k < a.dwords; ++k) regs.push_back(static_cast<std::uint8_t>(a.code + k));
        }
    }
    if (regs.size() != (wide ? 12u : 11u)) return fail("a ray-tracing node test's operands");
    if (im.data.kind != Operand::Kind::Vector) return fail("a ray-tracing node test's result");
    const std::uint8_t dst = im.data.code;
    const Site site{b, i};
    const resource::BvhNodes* nodes = nullptr;
    for (const auto& n : x->res->bvh) {
        if (n.first == site) {
            nodes = &n.second;
            break;
        }
    }
    if (!nodes) return fail("an untracked ray-tracing structure");
    bool sort = true, barycentrics = true;
    if (nodes->kind == resource::BvhNodes::Kind::Memory) {
        sort = (nodes->word1 & bvh::BOX_SORT) != 0;
        barycentrics = (nodes->word3 & bvh::RETURN_BARYCENTRICS) != 0;
    }
    if (!barycentrics) return fail("a ray-tracing structure that returns triangle ids");
    LTRY(guard, this->guard(b, i));
    std::vector<V> xs;
    xs.reserve(regs.size());
    for (std::uint8_t r : regs) {
        auto v = inst.read(Reg::v(r));
        if (!v) return fail("an unread operand");
        LTRY(xv, i32_of(*v));
        xs.push_back(xv);
    }
    const V pointer = xs[0];
    std::optional<V> pointer_high;
    if (wide) pointer_high = xs[1];
    std::vector<V> f;
    for (std::size_t k = 1 + (wide ? 1 : 0); k < xs.size(); ++k) f.push_back(as_float(xs[k]));
    const BvhRay ray{f[0], {f[1], f[2], f[3]}, {f[4], f[5], f[6]}, {f[7], f[8], f[9]}};
    const std::size_t c = cur;
    NodeAt at;
    if (nodes->kind == resource::BvhNodes::Kind::Resource) {
        auto sit = descriptors.find({site, false});
        if (sit == descriptors.end()) return fail("an untracked ray-tracing structure");
        const Source& src = *sit->second;
        LTRY(handle, this->handle(site, src, false, {11, 0}));
        V kind_bits = s.m.i32(~7u);
        V k3 = s.m.i32(3);
        V byte = s.m.bin(c, Bin::And, pointer, kind_bits);
        byte = s.m.bin(c, Bin::Shl, byte, k3);
        LTRY(shift, view_shift(src));
        if (shift) byte = shifted(byte, *shift);
        at.handle = handle;
        at.byte = byte;
    } else {
        if (im.rsrc.kind != Operand::Kind::Scalar) return fail("a ray-tracing structure descriptor not in SGPRs");
        const std::uint8_t code = im.rsrc.code;
        std::array<V, 2> words{pointer, pointer};
        for (std::uint8_t k = 0; k < 2; ++k) {
            auto v = inst.read(Reg::s(static_cast<std::uint8_t>(code + k)));
            if (!v) return fail("an unread operand");
            LTRY(w, i32_of(*v));
            words[k] = w;
        }
        auto [low, high] = bvh_address(words[0], words[1], pointer, pointer_high);
        auto [handle, byte] = memory(low, high, guard);
        at = NodeAt{true, handle, byte, low, high};
    }
    V zero = s.m.i32(0);
    auto gate = begin_guarded(guard);
    const std::size_t head = cur;
    V k4 = s.m.i32(4);
    V k6 = s.m.i32(6);
    V k7 = s.m.i32(7);
    V kind = s.m.bin(head, Bin::And, pointer, k7);
    V pair = s.m.bin(head, Bin::And, pointer, k6);
    V is_box = s.m.cmp(head, pred::EQ, pair, k4);
    V is_triangle = s.m.cmp(head, pred::IULT, kind, k4);
    const std::size_t box_block = s.m.new_block();
    const std::size_t leaf_block = s.m.new_block();
    const std::size_t triangle_block = s.m.new_block();
    const std::size_t join = s.m.new_block();
    s.m.terminate(head, Term::cond_br(is_box, box_block, leaf_block));
    s.m.terminate(leaf_block, Term::cond_br(is_triangle, triangle_block, join));
    cur = box_block;
    const auto boxes = bvh_boxes(at, kind, ray, sort);
    const std::size_t box_end = cur;
    s.m.terminate(box_end, Term::br(join));
    cur = triangle_block;
    const auto triangle = bvh_triangle(at, kind, ray);
    const std::size_t triangle_end = cur;
    s.m.terminate(triangle_end, Term::br(join));
    cur = join;
    std::array<V, 4> other;
    for (std::size_t k = 0; k < 4; ++k) other[k] = s.m.i32(std::bit_cast<std::uint32_t>(bvh::MISS[k]));
    Ty i32t = s.t.i32;
    std::vector<std::pair<V, V>> results;
    for (std::size_t k = 0; k < 4; ++k) {
        V phi = s.m.phi(join, i32t);
        s.m.set_phi(phi, {{boxes[k], box_end}, {triangle[k], triangle_end}, {other[k], leaf_block}});
        results.emplace_back(phi, zero);
    }
    const auto out = end_guarded(gate, results);
    for (std::size_t k = 0; k < out.size(); ++k) write(inst, Reg::v(static_cast<std::uint8_t>(dst + k)), out[k], guard);
    return {};
}

std::vector<V> Lower::bvh_node_words(const NodeAt& at, std::optional<V> base, std::uint32_t offset, std::uint32_t count) {
    V undef = s.m.undef(s.t.i32);
    V align = s.m.i32(4);
    std::optional<std::pair<V, V>> second;
    std::vector<V> out;
    out.reserve(count);
    for (std::uint32_t start = 0; start < count; start += 4) {
        const std::uint32_t n = std::min(count - start, 4u);
        const std::uint32_t node_byte = offset + 4 * start;
        V handle, byte;
        if (!at.memory || node_byte < 64) {
            handle = at.handle;
            byte = at.byte;
        } else {
            if (!second) {
                auto [lo, hi] = address_plus(at.low, at.high, 64);
                auto [h2, b2] = memory(lo, hi, std::nullopt);
                V k64 = s.m.i32(64);
                second = std::pair{h2, s.m.bin(cur, Bin::Sub, b2, k64)};
            }
            handle = second->first;
            byte = second->second;
        }
        const std::size_t c = cur;
        if (base) byte = s.m.bin(c, Bin::Add, byte, *base);
        V k = s.m.i32(node_byte);
        byte = s.m.bin(c, Bin::Add, byte, k);
        V mask = s.m.i8(static_cast<std::uint8_t>((1u << n) - 1));
        V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{handle, byte, undef, mask, align});
        for (std::uint32_t q = 0; q < n; ++q) {
            V fv = s.m.extract(c, r, q);
            out.push_back(as_int(fv));
        }
    }
    return out;
}

std::pair<V, V> Lower::bvh_address(V word0, V word1, V pointer, std::optional<V> pointer_high) {
    const std::size_t c = cur;
    Ty i64t = s.m.int_ty(64);
    V zero = s.m.i32(0);
    V byte = s.m.i32(0xff);
    V base_high = s.m.bin(c, Bin::And, word1, byte);
    V base = join64(word0, base_high);
    V k8 = s.m.int_const(i64t, 8);
    base = s.m.bin(c, Bin::Shl, base, k8);
    V p = join64(pointer, pointer_high.value_or(zero));
    V k3 = s.m.int_const(i64t, 3);
    V k6 = s.m.int_const(i64t, 6);
    p = s.m.bin(c, Bin::LShr, p, k3);
    p = s.m.bin(c, Bin::Shl, p, k6);
    V a = s.m.bin(c, Bin::Add, base, p);
    s.flags |= flags::INT64;
    return split64(a);
}

std::array<V, 4> Lower::bvh_boxes(const NodeAt& at, V kind, const BvhRay& ray, bool sort) {
    const auto children = bvh_node_words(at, std::nullopt, 0, 4);
    const std::size_t head = cur;
    V k5 = s.m.i32(5);
    V wide = s.m.cmp(head, pred::EQ, kind, k5);
    const std::size_t wide_block = s.m.new_block();
    std::size_t half_block = s.m.new_block();
    const std::size_t join = s.m.new_block();
    s.m.terminate(head, Term::cond_br(wide, wide_block, half_block));
    cur = wide_block;
    V k16 = s.m.i32(16);
    auto words = bvh_node_words(at, std::nullopt, 16, 24);
    std::vector<V> floats;
    for (V w : words) floats.push_back(as_float(w));
    const std::size_t wide_end = cur;
    s.m.terminate(wide_end, Term::br(join));
    cur = half_block;
    words = bvh_node_words(at, std::nullopt, 16, 12);
    half_block = cur;
    Ty f32t = s.t.f32;
    std::vector<V> halves;
    halves.reserve(24);
    for (std::size_t n = 0; n < 24; ++n) {
        V h = words[n / 2];
        if (n % 2 == 1) h = s.m.bin(half_block, Bin::LShr, h, k16);
        halves.push_back(s.op(half_block, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{h}));
    }
    s.m.terminate(half_block, Term::br(join));
    cur = join;
    std::vector<V> coords;
    coords.reserve(24);
    for (std::size_t n = 0; n < 24; ++n) {
        V phi = s.m.phi(join, f32t);
        s.m.set_phi(phi, {{floats[n], wide_end}, {halves[n], half_block}});
        coords.push_back(phi);
    }
    V most = s.m.f32(std::bit_cast<std::uint32_t>(std::numeric_limits<float>::max()));
    V least = s.m.f32(std::bit_cast<std::uint32_t>(-std::numeric_limits<float>::max()));
    std::array<V, 3> inverse;
    for (std::size_t a = 0; a < 3; ++a) {
        V xv = binary(35, ray.inverse[a], least);
        inverse[a] = binary(36, xv, most);
    }
    const std::size_t c = join;
    V none = s.m.i32(bvh::NONE);
    V infinity = s.m.f32(std::bit_cast<std::uint32_t>(std::numeric_limits<float>::infinity()));
    V fzero = s.m.f32(0);
    std::array<V, 4> ids{none, none, none, none};
    std::array<V, 4> distances{infinity, infinity, infinity, infinity};
    for (std::size_t n = 0; n < 4; ++n) {
        const V* bx = &coords[6 * n];
        std::array<V, 3> nearv{fzero, fzero, fzero}, farv{fzero, fzero, fzero};
        for (std::size_t a = 0; a < 3; ++a) {
            V low = s.m.bin(c, Bin::Sub, bx[a], ray.origin[a]);
            low = s.m.bin(c, Bin::Mul, low, inverse[a]);
            V high = s.m.bin(c, Bin::Sub, bx[3 + a], ray.origin[a]);
            high = s.m.bin(c, Bin::Mul, high, inverse[a]);
            nearv[a] = binary(36, low, high);
            farv[a] = binary(35, low, high);
        }
        V enter = binary(35, nearv[0], nearv[1]);
        enter = binary(35, enter, nearv[2]);
        V leave = binary(36, farv[0], farv[1]);
        leave = binary(36, leave, farv[2]);
        V from = binary(35, enter, fzero);
        V through = s.m.cmp(c, pred::OGE, leave, from);
        V before = s.m.cmp(c, pred::OLT, enter, ray.extent);
        V off = is_nan_f32(bx[0]);
        V on = s.m.boolean(true);
        on = s.m.bin(c, Bin::Xor, off, on);
        V hit = s.m.bin(c, Bin::And, through, before);
        hit = s.m.bin(c, Bin::And, hit, on);
        ids[n] = s.m.select(c, hit, children[n], none);
        distances[n] = s.m.select(c, hit, enter, infinity);
    }
    if (sort) {
        static constexpr std::array<std::pair<std::size_t, std::size_t>, 5> NET{{{0, 1}, {2, 3}, {0, 2}, {1, 3}, {1, 2}}};
        for (auto [a, bb] : NET) {
            V swap = s.m.cmp(c, pred::OLT, distances[bb], distances[a]);
            V da = distances[a], db = distances[bb];
            distances[a] = s.m.select(c, swap, db, da);
            distances[bb] = s.m.select(c, swap, da, db);
            V ia = ids[a], ib = ids[bb];
            ids[a] = s.m.select(c, swap, ib, ia);
            ids[bb] = s.m.select(c, swap, ia, ib);
        }
    }
    return ids;
}

std::array<V, 4> Lower::bvh_triangle(const NodeAt& at, V kind, const BvhRay& ray) {
    const std::size_t c = cur;
    auto k = [&](std::uint32_t v) { return s.m.i32(v); };
    V id = bvh_node_words(at, std::nullopt, 60, 1)[0];
    V k2 = k(2), k3 = k(3), k12 = k(12), k15 = k(15);
    V shift = s.m.bin(c, Bin::Shl, kind, k3);
    id = s.m.bin(c, Bin::LShr, id, shift);
    V i = s.m.bin(c, Bin::And, id, k3);
    V j = s.m.bin(c, Bin::LShr, id, k2);
    j = s.m.bin(c, Bin::And, j, k3);
    V first = s.m.bin(c, Bin::Sub, k3, i);
    first = s.m.bin(c, Bin::Sub, first, j);
    first = s.m.bin(c, Bin::And, first, k3);
    V k0 = k(0), k1 = k(1);
    std::array<V, 4> maps;
    for (std::uint32_t n = 0; n < 4; ++n) maps[n] = k(bvh::vertex_map(n));
    V is0 = s.m.cmp(c, pred::EQ, kind, k0);
    V is1 = s.m.cmp(c, pred::EQ, kind, k1);
    V is2 = s.m.cmp(c, pred::EQ, kind, k2);
    V map = s.m.select(c, is2, maps[2], maps[3]);
    map = s.m.select(c, is1, maps[1], map);
    map = s.m.select(c, is0, maps[0], map);
    std::vector<std::array<V, 3>> p;
    for (V n : {first, i, j}) {
        V nibble = s.m.bin(c, Bin::Shl, n, k2);
        V vertex = s.m.bin(c, Bin::LShr, map, nibble);
        vertex = s.m.bin(c, Bin::And, vertex, k15);
        V byte = s.m.bin(c, Bin::Mul, vertex, k12);
        const auto words = bvh_node_words(at, byte, 0, 3);
        std::array<V, 3> r;
        for (std::size_t a = 0; a < 3; ++a) {
            V fv = as_float(words[a]);
            r[a] = s.m.bin(c, Bin::Sub, fv, ray.origin[a]);
        }
        p.push_back(r);
    }
    V fzero = s.m.f32(0);
    std::array<V, 3> size;
    for (std::size_t a = 0; a < 3; ++a) size[a] = unary(6, ray.direction[a]);
    V xy = s.m.cmp(c, pred::OGE, size[0], size[1]);
    V xz = s.m.cmp(c, pred::OGE, size[0], size[2]);
    V yz = s.m.cmp(c, pred::OGE, size[1], size[2]);
    V z0 = s.m.bin(c, Bin::And, xy, xz);
    V on = s.m.boolean(true);
    V not_xy = s.m.bin(c, Bin::Xor, xy, on);
    V z1 = s.m.bin(c, Bin::And, not_xy, yz);
    auto pick = [&](const std::array<V, 3>& q, std::size_t n) {
        V rest = s.m.select(c, z1, q[(1 + n) % 3], q[(2 + n) % 3]);
        return s.m.select(c, z0, q[n % 3], rest);
    };
    V dz = pick(ray.direction, 0);
    V backwards = s.m.cmp(c, pred::OLT, dz, fzero);
    auto axes = [&](const std::array<V, 3>& q) {
        V xv = pick(q, 1);
        V y = pick(q, 2);
        V a0 = s.m.select(c, backwards, y, xv);
        V a1 = s.m.select(c, backwards, xv, y);
        V a2 = pick(q, 0);
        return std::array<V, 3>{a0, a1, a2};
    };
    const auto d = axes(ray.direction);
    V sz = pick(ray.inverse, 0);
    V sx = s.m.bin(c, Bin::Mul, d[0], sz);
    V sy = s.m.bin(c, Bin::Mul, d[1], sz);
    std::array<std::array<V, 3>, 3> sheared;
    for (std::size_t q = 0; q < 3; ++q) {
        const auto r = axes(p[q]);
        V xv = s.m.bin(c, Bin::Mul, sx, r[2]);
        xv = s.m.bin(c, Bin::Sub, r[0], xv);
        V y = s.m.bin(c, Bin::Mul, sy, r[2]);
        y = s.m.bin(c, Bin::Sub, r[1], y);
        V z = s.m.bin(c, Bin::Mul, sz, r[2]);
        sheared[q] = {xv, y, z};
    }
    const auto [ax, ay, az] = sheared[0];
    const auto [bx, by, bz] = sheared[1];
    const auto [cx, cy, cz] = sheared[2];
    auto cross = [&](V pp, V qq, V rr, V ss) {
        V a = s.m.bin(c, Bin::Mul, pp, qq);
        V bb = s.m.bin(c, Bin::Mul, rr, ss);
        return s.m.bin(c, Bin::Sub, a, bb);
    };
    V u = cross(cx, by, cy, bx);
    V v = cross(ax, cy, ay, cx);
    V w = cross(bx, ay, by, ax);
    auto any = [&](std::uint8_t pr) {
        V a = s.m.cmp(c, pr, u, fzero);
        V bb = s.m.cmp(c, pr, v, fzero);
        V dd = s.m.cmp(c, pr, w, fzero);
        a = s.m.bin(c, Bin::Or, a, bb);
        return s.m.bin(c, Bin::Or, a, dd);
    };
    V behind = any(pred::OLT);
    V before = any(pred::OGT);
    V outside = s.m.bin(c, Bin::And, behind, before);
    V inside = s.m.bin(c, Bin::Xor, outside, on);
    V det = s.m.bin(c, Bin::Add, v, w);
    det = s.m.bin(c, Bin::Add, u, det);
    V t = s.m.bin(c, Bin::Mul, u, az);
    V t2 = s.m.bin(c, Bin::Mul, v, bz);
    t = s.m.bin(c, Bin::Add, t, t2);
    t2 = s.m.bin(c, Bin::Mul, w, cz);
    t = s.m.bin(c, Bin::Add, t, t2);
    V front = s.m.cmp(c, pred::OGT, det, fzero);
    V front_ahead = s.m.cmp(c, pred::OGE, t, fzero);
    front = s.m.bin(c, Bin::And, front, front_ahead);
    V back = s.m.cmp(c, pred::OLT, det, fzero);
    V back_ahead = s.m.cmp(c, pred::OLE, t, fzero);
    back = s.m.bin(c, Bin::And, back, back_ahead);
    V ahead = s.m.bin(c, Bin::Or, front, back);
    V hit = s.m.bin(c, Bin::And, inside, ahead);
    std::array<V, 4> miss;
    for (std::size_t n = 0; n < 4; ++n) miss[n] = s.m.f32(std::bit_cast<std::uint32_t>(bvh::MISS[n]));
    const std::array<V, 4> outv{t, det, v, w};
    std::array<V, 4> r;
    for (std::size_t n = 0; n < 4; ++n) {
        V fv = s.m.select(c, hit, outv[n], miss[n]);
        r[n] = as_int(fv);
    }
    return r;
}

}  // namespace larp::shader::emit::lower
