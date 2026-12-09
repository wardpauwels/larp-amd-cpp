// Lower: results, guarded code, thread ids, mesh outputs, quad and lane reads.
#include <algorithm>
#include <bit>

#include "emit/container.hpp"
#include "emit/lower.hpp"
#include "emit/regions.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

void Lower::set(std::optional<Value> v, Val val) {
    if (v) vals[*v] = val;
}

void Lower::write(const Inst& inst, Reg reg, V xv, std::optional<V> g) {
    auto sd = sdwa_dst(inst);
    if (sd && reg.is_v()) xv = place_bits(inst, reg, xv, sd->first, sd->second);
    write_placed(inst, reg, xv, g);
}

void Lower::write_placed(const Inst& inst, Reg reg, V xv, std::optional<V> g) {
    auto fresh = inst.write(reg);
    if (!fresh) return;
    const bool was_free = std::exchange(free_on, false);
    if (was_free && reg.is_v()) free[*fresh] = xv;
    if (g && reg.is_v()) {
        V old = kept(inst, reg, false);
        xv = s.m.select(cur, *g, xv, old);
    }
    free_on = was_free;
    vals[*fresh] = Val::i32(xv);
}

V Lower::kept(const Inst& inst, Reg reg, bool is_float) {
    auto o = inst.read(reg);
    const bool read = o && read_phis.contains(*o);
    std::optional<V> got;
    if (o) {
        auto r = is_float ? float_of(*o) : i32_of(*o);
        if (r) got = *r;
    }
    V old = got ? *got : is_float ? s.m.f32(0) : s.m.i32(0);
    if (o && !read) read_phis.erase(*o);
    return old;
}

std::optional<std::pair<std::uint8_t, std::uint8_t>> Lower::sdwa_dst(const Inst& inst) {
    const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
    if (!v || !v->sdwa) return std::nullopt;
    if (v->sdwa->dst_sel < 6) return std::pair{v->sdwa->dst_sel, v->sdwa->dst_unused};
    return std::nullopt;
}

V Lower::place_bits(const Inst& inst, Reg reg, V xv, std::uint8_t sel, std::uint8_t unused) {
    std::size_t c = cur;
    std::uint32_t width, at;
    if (sel < 4) {
        width = 8, at = 8u * sel;
    } else {
        width = 16, at = 16u * (sel - 4u);
    }
    V l = s.m.i32(32 - width);
    V t = s.m.bin(c, Bin::Shl, xv, l);
    V r = s.m.i32(32 - width - at);
    if (unused == 1) return s.m.bin(c, Bin::AShr, t, r);
    V field = s.m.bin(c, Bin::LShr, t, r);
    if (unused != 2) return field;
    std::optional<V> got;
    if (auto o = inst.read(reg)) {
        auto rr = i32_of(*o);
        if (rr) got = *rr;
    }
    V old = got ? *got : s.m.i32(0);
    V keep = s.m.i32(~(static_cast<std::uint32_t>((1ull << width) - 1) << at));
    old = s.m.bin(c, Bin::And, old, keep);
    return s.m.bin(c, Bin::Or, old, field);
}

R<void> Lower::write_f(const Inst& inst, V f, std::optional<V> g) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (v.omod != 0) {
        static constexpr float FACTOR[] = {1.0f, 2.0f, 4.0f, 0.5f};
        V c = s.m.f32(std::bit_cast<std::uint32_t>(FACTOR[v.omod & 3]));
        f = s.m.bin(cur, Bin::Mul, f, c);
    }
    if (v.clamp) f = unary(7, f);
    if (!v.dst || v.dst->kind != Operand::Kind::Vector) return fail("a float result outside a VGPR");
    Reg reg = Reg::v(v.dst->code);
    auto sd = sdwa_dst(inst);
    auto fresh = inst.write(reg);
    if (!g && !sd && fresh) {
        V xv = as_int(f);
        write(inst, reg, xv, std::nullopt);
        floats[*fresh] = f;
    } else if (g && !sd && fresh) {
        const bool was_free = std::exchange(free_on, false);
        if (was_free) {
            V xv = as_int(f);
            free[*fresh] = xv;
        }
        V old = kept(inst, reg, true);
        V picked = s.m.select(cur, *g, f, old);
        V xv = as_int(picked);
        free_on = was_free;
        vals[*fresh] = Val::i32(xv);
        floats[*fresh] = picked;
    } else {
        V xv = as_int(f);
        write(inst, reg, xv, g);
    }
    return {};
}

R<void> Lower::write_i(const Inst& inst, V xv, std::optional<V> g) {
    const auto& v = std::get<gfx10::Valu>(inst.fields);
    if (v.clamp || v.omod != 0) return fail("integer output modifiers");
    if (v.dst && v.dst->kind == Operand::Kind::Vector) {
        write(inst, Reg::v(v.dst->code), xv, g);
    } else if (v.dst && v.dst->kind == Operand::Kind::Scalar) {
        write(inst, Reg::s(v.dst->code), xv, std::nullopt);
    } else {
        return fail("a result without a register");
    }
    return {};
}

std::optional<std::pair<std::size_t, std::size_t>> Lower::begin_guarded(std::optional<V> g) {
    if (!g) return std::nullopt;
    std::size_t then = s.m.new_block();
    std::size_t join = s.m.new_block();
    s.m.terminate(cur, Term::cond_br(*g, then, join));
    std::size_t head = cur;
    cur = then;
    return std::pair{head, join};
}

std::vector<V> Lower::end_guarded(std::optional<std::pair<std::size_t, std::size_t>> at, std::span<const std::pair<V, V>> values) {
    std::vector<V> out;
    if (!at) {
        for (const auto& v : values) out.push_back(v.first);
        return out;
    }
    auto [head, join] = *at;
    std::size_t then = cur;
    s.m.terminate(then, Term::br(join));
    cur = join;
    for (const auto& [inside, outside] : values) {
        Ty ty = s.m.type_of(inside);
        V phi = s.m.phi(join, ty);
        s.m.set_phi(phi, {{inside, then}, {outside, head}});
        out.push_back(phi);
    }
    return out;
}

R<void> Lower::cross_lane(bool quad) {
    if (s.mesh) return fail("a cross-lane operation in a mesh shader");
    if (!s.threads && !(quad && s.pixel)) return fail("a cross-lane operation outside compute");
    s.flags |= flags::WAVE_OPS;
    return {};
}

Val Lower::thread_id(std::uint8_t c) {
    if (!console_lanes && !s.flat_group()) return compute_id("threadIdInGroup.i32", 95, c);
    auto [tx, ty, tz] = *s.threads;
    (void)tz;
    std::size_t e = s.entry;
    Ty i32t = s.t.i32;
    auto pick = [&](V f) {
        V xk = s.m.i32(tx);
        V yk = s.m.i32(ty);
        V xy = s.m.i32(tx * ty);
        if (c == 0) return s.m.bin(e, Bin::URem, f, xk);
        if (c == 1) {
            V t = s.m.bin(e, Bin::UDiv, f, xk);
            return s.m.bin(e, Bin::URem, t, yk);
        }
        return s.m.bin(e, Bin::UDiv, f, xy);
    };
    if (!console_lanes) {
        V f = s.op(e, "flattenedThreadIdInGroup.i32", Attr::ReadNone, i32t, 96, std::span<const V>{});
        return Val::i32(pick(f));
    }
    if (halves) {
        V f = console_thread();
        s.flags |= flags::WAVE_OPS;
        return Val::i32(pick(f));
    }
    V flat_id = s.op(e, "flattenedThreadIdInGroup.i32", Attr::ReadNone, i32t, 96, std::span<const V>{});
    V first = s.op(e, "waveReadLaneFirst.i32", Attr::NoUnwind, i32t, 118, std::array{flat_id});
    std::uint32_t w = *s.wave_size;
    V mask = s.m.i32(~(w - 1));
    V base = s.m.bin(e, Bin::And, first, mask);
    V lane = lane_index();
    V f = s.m.bin(e, Bin::Add, base, lane);
    s.flags |= flags::WAVE_OPS;
    return Val::i32(pick(f));
}

R<void> Lower::mesh_prologue(Mesh mesh) {
    const std::uint32_t threads = (*s.threads)[0];
    if (mesh.topology != 2) return fail("a mesh shader not drawing triangles");
    if (threads > 128 || mesh.max_vertices > 256 || mesh.max_primitives > 256) return fail("a mesh shader beyond the host's limits");
    auto fits = [&](const Mesh& m) {
        return container::mesh_output_bytes(s.outputs, s.prims, m.max_vertices, m.max_primitives) <= container::MESH_OUTPUT_LIMIT;
    };
    if (!fits(mesh)) {
        mesh.max_vertices = std::min(mesh.max_vertices, threads);
        mesh.max_primitives = std::min(mesh.max_primitives, threads);
        s.mesh = mesh;
    }
    if (mesh_counts) return {};
    std::size_t e = s.entry;
    Ty void_t = s.t.void_;
    V v = s.m.i32(mesh.max_vertices);
    V p = s.m.i32(mesh.max_primitives);
    s.op(e, "setMeshOutputCounts", Attr::NoUnwind, void_t, 168, std::array{v, p});
    V flat_id = mesh_thread();
    V z = s.m.i32(0);
    const std::uint32_t passes = (mesh.max_primitives + std::max(threads, 1u) - 1) / std::max(threads, 1u);
    for (std::uint32_t pass = 0; pass < passes; ++pass) {
        V index;
        if (pass == 0) {
            index = flat_id;
        } else {
            V past = s.m.i32(pass * threads);
            index = s.m.bin(cur, Bin::Add, flat_id, past);
        }
        std::optional<V> g;
        if ((pass + 1) * threads > mesh.max_primitives) g = s.m.cmp(cur, pred::IULT, index, p);
        auto at = begin_guarded(g);
        s.op(cur, "emitIndices", Attr::NoUnwind, void_t, 169, std::array{index, z, z, z});
        end_guarded(at, {});
    }
    return {};
}

R<void> Lower::mesh_request(const Inst& inst) {
    if (!mesh_counts) return {};
    std::uint32_t base = mesh_counts->second;
    auto m0v = inst.read(Reg::s(ir::M0));
    if (!m0v) return fail("M0");
    LTRY(m0, i32_of(*m0v));
    V lds = s.lds();
    std::size_t c = cur;
    V at = s.m.i32(base);
    V flag = s.m.i32(base + 1);
    V z = s.m.i32(0);
    at = s.m.element(c, lds, at);
    s.m.store(c, at, m0);
    flag = s.m.element(c, lds, flag);
    s.m.store(c, flag, z);
    return {};
}

void Lower::mesh_counts_now() {
    if (!mesh_counts || !s.mesh) return;
    const std::uint32_t base = mesh_counts->second;
    const Mesh mesh = *s.mesh;
    const std::uint32_t threads = (*s.threads)[0];
    V lds = s.lds();
    std::size_t c = cur;
    V at = s.m.i32(base);
    at = s.m.element(c, lds, at);
    V word = s.m.load(c, at);
    V mask = s.m.i32(0xFFF);
    V twelve = s.m.i32(12);
    V v = s.m.bin(c, Bin::And, word, mask);
    V p = s.m.bin(c, Bin::LShr, word, twelve);
    p = s.m.bin(c, Bin::And, p, mask);
    auto within = [&](V xv, std::uint32_t max) {
        V mx = s.m.i32(max);
        V below = s.m.cmp(c, pred::IULT, xv, mx);
        return s.m.select(c, below, xv, mx);
    };
    v = within(v, mesh.max_vertices);
    p = within(p, mesh.max_primitives);
    Ty void_t = s.t.void_;
    s.op(c, "setMeshOutputCounts", Attr::NoUnwind, void_t, 168, std::array{v, p});
    V flag = s.m.i32(base + 1);
    flag = s.m.element(c, lds, flag);
    flag = s.m.load(c, flag);
    V z = s.m.i32(0);
    V exported_v = s.m.cmp(c, pred::NE, flag, z);
    V flat_id = mesh_thread();
    const std::uint32_t passes = (mesh.max_primitives + std::max(threads, 1u) - 1) / std::max(threads, 1u);
    for (std::uint32_t pass = 0; pass < passes; ++pass) {
        std::size_t c2 = cur;
        V index;
        if (pass == 0) {
            index = flat_id;
        } else {
            V past = s.m.i32(pass * threads);
            index = s.m.bin(c2, Bin::Add, flat_id, past);
        }
        V inside = s.m.cmp(c2, pred::IULT, index, p);
        V g = s.m.bin(c2, Bin::And, exported_v, inside);
        auto atg = begin_guarded(g);
        s.op(cur, "emitIndices", Attr::NoUnwind, void_t, 169, std::array{index, z, z, z});
        end_guarded(atg, {});
    }
}

V Lower::mesh_thread() {
    if (flat_) return *flat_;
    std::size_t e = s.entry;
    V f = s.op(e, "flattenedThreadIdInGroup.i32", Attr::ReadNone, s.t.i32, 96, std::span<const V>{});
    flat_ = f;
    return f;
}

std::uint32_t Lower::wave_lanes() const { return x->native->wave64 ? 64 : 32; }

V Lower::lane_index() {
    if (s.mesh) {
        V f = mesh_thread();
        V m = s.m.i32(wave_lanes() - 1);
        return s.m.bin(s.entry, Bin::And, f, m);
    }
    return s.op(cur, "waveGetLaneIndex", Attr::ReadOnly, s.t.i32, 111, std::span<const V>{});
}

V Lower::quad_pick(V xv, V srcv) {
    s.flags |= flags::WAVE_OPS;
    std::size_t c = cur;
    V three = s.m.i32(3);
    V q = s.m.bin(c, Bin::And, srcv, three);
    V r = xv;
    for (std::uint32_t n = 0; n < 4; ++n) {
        V kn = s.m.i32(n);
        V read = s.op(c, "quadReadLaneAt.i32", Attr::NoUnwind, s.t.i32, 122, std::array{xv, kn});
        V is = s.m.cmp(c, pred::EQ, q, kn);
        r = s.m.select(c, is, read, r);
    }
    return r;
}

V Lower::quad_read(V xv, std::array<std::uint32_t, 4> pick) {
    s.flags |= flags::WAVE_OPS;
    std::size_t c = cur;
    Ty i32t = s.t.i32;
    if (std::ranges::all_of(pick, [&](std::uint32_t q) { return q == pick[0]; })) {
        V k = s.m.i32(pick[0]);
        return s.op(c, "quadReadLaneAt.i32", Attr::NoUnwind, i32t, 122, std::array{xv, k});
    }
    std::array<std::uint32_t, 4> by{};
    for (std::uint32_t p = 0; p < 4; ++p) by[p] = pick[p] ^ p;
    std::array<std::optional<V>, 4> across{};
    across[0] = xv;
    for (std::uint32_t d : by) {
        if (!across[d]) {
            V op = s.m.i8(static_cast<std::uint8_t>(d - 1));
            across[d] = s.op(c, "quadOp.i32", Attr::NoUnwind, i32t, 123, std::array{xv, op});
        }
    }
    auto read = [&](std::uint32_t d) { return *across[d]; };
    if (std::ranges::all_of(by, [&](std::uint32_t d) { return d == by[0]; })) return read(by[0]);
    V pos = quad_position();
    V r = read(by[0]);
    for (std::uint32_t p = 1; p < 4; ++p) {
        if (by[p] != by[0]) {
            V kp = s.m.i32(p);
            V is = s.m.cmp(c, pred::EQ, pos, kp);
            r = s.m.select(c, is, read(by[p]), r);
        }
    }
    return r;
}

std::array<V, 3> Lower::quad_lanes(Value v, V xv) {
    s.flags |= flags::WAVE_OPS;
    if (!quad_every) quad_every = all_lane_blocks(*x->st);
    const std::optional<std::vector<bool>> every_q = *quad_every;
    auto runs = [&](std::size_t b) { return every_q && b < every_q->size() && (*every_q)[b]; };
    std::size_t at;
    if (runs(cur_ir)) {
        at = cur;
    } else if (auto d = def_block.find(v); d == def_block.end()) {
        at = s.entry;
    } else if (runs(d->second)) {
        at = tail[d->second].value_or(cur);
    } else {
        at = cur;
    }
    Ty i32t = s.t.i32;
    if (at != cur) {
        auto it = vals.find(v);
        if (it != vals.end() && it->second.kind == Val::Kind::I32) {
            xv = it->second.v;
        } else if (it != vals.end() && it->second.kind == Val::Kind::Bit) {
            xv = s.m.cast(at, Cast::ZExt, it->second.v, i32t);
        } else {
            at = cur;
        }
    }
    V lane = s.op(at, "waveGetLaneIndex", Attr::ReadOnly, i32t, 111, std::span<const V>{});
    V not3 = s.m.i32(~3u);
    V first = s.m.bin(at, Bin::And, lane, not3);
    std::array<V, 3> r{xv, xv, xv};
    for (std::uint32_t k = 0; k < 3; ++k) {
        V srcv;
        if (k == 0) {
            srcv = first;
        } else {
            V kk = s.m.i32(k);
            srcv = s.m.bin(at, Bin::Or, first, kk);
        }
        r[k] = s.op(at, "waveReadLaneAt.i32", Attr::NoUnwind, i32t, 117, std::array{xv, srcv});
    }
    return r;
}

V Lower::quad_position() {
    if (quad_pos) return *quad_pos;
    std::size_t e = s.entry;
    Ty i32t = s.t.i32;
    V lane = s.op(e, "waveGetLaneIndex", Attr::ReadOnly, i32t, 111, std::span<const V>{});
    V pos = s.m.i32(0);
    for (std::uint32_t n = 1; n < 4; ++n) {
        V kn = s.m.i32(n);
        V theirs = s.op(e, "quadReadLaneAt.i32", Attr::NoUnwind, i32t, 122, std::array{lane, kn});
        V is = s.m.cmp(e, pred::EQ, theirs, lane);
        pos = s.m.select(e, is, kn, pos);
    }
    quad_pos = pos;
    return pos;
}

R<V> Lower::quad_live(Value v) {
    if (auto it = quad_live_.find(v); it != quad_live_.end()) return it->second;
    V t = s.m.boolean(true);
    std::optional<std::size_t> at;
    if (auto d = def_block.find(v); d != def_block.end()) at = d->second;
    if (!s.pixel || at != cur_ir) return t;
    if (!quad_whole) quad_whole = quad_blocks(*x->st);
    const auto& whole = *quad_whole;
    auto live = x->st->masks.find(v);
    if (!(whole && (*whole)[cur_ir]) || live == x->st->masks.end()) {
        if (quad_live_on.insert(v).second) add_live_quads(1);
        return t;
    }
    std::size_t c = cur;
    LTRY(own0, boolean(live->second, c));
    s.flags |= flags::WAVE_OPS;
    V helper = s.op(c, "isHelperLane.i1", Attr::ReadOnly, s.t.i1, 221, std::span<const V>{});
    V not_helper = s.m.bin(c, Bin::Xor, helper, t);
    V own = s.m.bin(c, Bin::And, own0, not_helper);
    own = s.m.cast(c, Cast::ZExt, own, s.t.i32);
    V any = own;
    for (std::uint32_t n = 0; n < 4; ++n) {
        V kn = s.m.i32(n);
        V read = s.op(c, "quadReadLaneAt.i32", Attr::NoUnwind, s.t.i32, 122, std::array{own, kn});
        any = s.m.bin(c, Bin::Or, any, read);
    }
    V z = s.m.i32(0);
    V q = s.m.cmp(c, pred::NE, any, z);
    add_live_quads(0);
    quad_live_[v] = q;
    return q;
}

V Lower::helper_reads_own(V own, V first) {
    if (!s.pixel) return first;
    std::size_t c = cur;
    V helper = s.op(c, "isHelperLane.i1", Attr::ReadOnly, s.t.i1, 221, std::span<const V>{});
    return s.m.select(c, helper, own, first);
}

std::pair<V, V> Lower::first_lane(V xv, std::optional<V> g) {
    std::size_t c = cur;
    Ty i32t = s.t.i32;
    s.flags |= flags::WAVE_OPS;
    V first = s.op(c, "waveReadLaneFirst.i32", Attr::NoUnwind, i32t, 118, std::array{xv});
    if (!g) return {first, s.m.boolean(true)};
    Ty four = s.m.named_struct("dx.types.fouri32", {i32t, i32t, i32t, i32t});
    V r = s.op(c, "waveActiveBallot", Attr::NoUnwind, four, 116, std::array{*g});
    V lo = s.m.extract(c, r, 0);
    V hi = s.m.extract(c, r, 1);
    V z = s.m.i32(0);
    V k32 = s.m.i32(32);
    V flo = s.op(c, "unaryBits.i32", Attr::ReadNone, i32t, 32, std::array{lo});
    V fhi = s.op(c, "unaryBits.i32", Attr::ReadNone, i32t, 32, std::array{hi});
    fhi = s.m.bin(c, Bin::Add, fhi, k32);
    V in_lo = s.m.cmp(c, pred::NE, lo, z);
    V in_hi = s.m.cmp(c, pred::NE, hi, z);
    V any = s.m.bin(c, Bin::Or, in_lo, in_hi);
    V lane = s.m.select(c, in_lo, flo, fhi);
    V me = mode_on(Mode::LanePairs) ? z : s.op(c, "waveGetLaneIndex", Attr::ReadOnly, i32t, 111, std::span<const V>{});
    lane = s.m.select(c, any, lane, me);
    V at = read_lane(xv, lane);
    return {s.m.select(c, any, at, first), any};
}

V Lower::read_lane(V xv, V lane) {
    return s.op(cur, "waveReadLaneAt.i32", Attr::NoUnwind, s.t.i32, 117, std::array{xv, lane});
}

V Lower::lane_reads(const Inst& inst, V xv, V lane) {
    const std::size_t b = cur_ir;
    if (auto it = lane_batch.find(std::pair{b, inst.machine.offset}); it != lane_batch.end()) return it->second;
    auto [first, per] = *batch_slots;
    const auto& insts = x->p->blocks[b].insts;
    std::size_t at = insts.size();
    for (std::size_t q = 0; q < insts.size(); ++q) {
        if (&insts[q] == &inst) {
            at = q;
            break;
        }
    }
    std::vector<std::pair<std::size_t, V>> batch{{inst.machine.offset, xv}};
    auto saved_src0 = std::exchange(src0, std::nullopt);
    for (std::size_t j = at + 1; j < insts.size(); ++j) {
        if (batch.size() == per) break;
        const Inst& q = insts[j];
        bool in_section = false;
        if (auto sb = sections.find(b); sb != sections.end()) {
            for (const auto& [st0, sec] : sb->second) {
                if (j >= st0 && j <= sec.end) {
                    in_section = true;
                    break;
                }
            }
        }
        if (q.name() != "v_readlane_b32" || in_section) continue;
        auto xq = src(q, 0);
        auto lq = src(q, 1);
        if (xq && lq && *lq == lane) batch.push_back({q.machine.offset, *xq});
    }
    src0 = saved_src0;
    std::size_t e = s.entry;
    V thread = console_thread();
    V six = s.m.i32(6);
    V w = s.m.bin(e, Bin::LShr, thread, six);
    V n = s.m.i32(per);
    V skip = s.m.bin(e, Bin::Mul, w, n);
    V k0 = s.m.i32(first);
    V base = s.m.bin(e, Bin::Add, k0, skip);
    V cl = console_lane();
    V is = s.m.cmp(cur, pred::EQ, cl, lane);
    V lds = s.lds();
    auto guarded = begin_guarded(is);
    for (std::size_t k = 0; k < batch.size(); ++k) {
        V kk = s.m.i32(static_cast<std::uint32_t>(k));
        V index = s.m.bin(cur, Bin::Add, base, kk);
        V ptr = s.m.element(cur, lds, index);
        s.m.store(cur, ptr, batch[k].second);
    }
    end_guarded(guarded, {});
    std::size_t c = cur;
    group_sync(c);
    V mine = xv;
    for (std::size_t k = 0; k < batch.size(); ++k) {
        V kk = s.m.i32(static_cast<std::uint32_t>(k));
        V index = s.m.bin(c, Bin::Add, base, kk);
        V ptr = s.m.element(c, lds, index);
        V r = s.m.load(c, ptr);
        lane_batch[std::pair{b, batch[k].first}] = r;
        if (k == 0) mine = r;
    }
    group_sync(c);
    return mine;
}

R<V> Lower::float_of(Value v) {
    if (auto it = floats.find(v); it != floats.end()) return it->second;
    LTRY(xv, i32_of(v));
    return as_float(xv);
}

R<std::vector<V>> Lower::vgprs(const Inst& inst, const Operand& op, std::uint8_t n) {
    if (op.kind != Operand::Kind::Vector) return fail("a vector operand");
    std::vector<V> out;
    for (std::uint8_t k = 0; k < n; ++k) {
        auto v = inst.read(Reg::v(static_cast<std::uint8_t>(op.code + k)));
        if (!v) return fail("an unread operand");
        LTRY(xv, i32_of(*v));
        out.push_back(xv);
    }
    return out;
}

std::optional<std::pair<V, std::vector<std::pair<std::uint32_t, std::uint32_t>>>> Lower::first_thread_init(
    std::size_t b, std::size_t i, const Operand* addr, std::span<const Operand> data,
    std::span<const std::pair<std::uint32_t, std::uint32_t>> elements) {
    const auto* cs = std::get_if<ComputeIo>(&x->native->io);
    if (!cs) return std::nullopt;
    const Program& p = *x->p;
    const auto& insts = p.blocks[b].insts;
    std::optional<std::size_t> jo;
    for (std::size_t j = i; j-- > 0;) {
        if (insts[j].write(Reg::s(EXEC))) {
            jo = j;
            break;
        }
    }
    if (!jo) return std::nullopt;
    const std::size_t j = *jo;
    const auto* cmp = std::get_if<gfx10::Valu>(&insts[j].fields);
    if (!cmp) return std::nullopt;
    if (insts[j].name() != "v_cmpx_eq_u32") return std::nullopt;
    std::optional<Value> place;
    if (cmp->src.size() == 2) {
        const Operand &s0 = cmp->src[0], &s1 = cmp->src[1];
        if (s0 == Operand::constant(128) && s1.kind == Operand::Kind::Vector) {
            place = insts[j].read(Reg::v(s1.code));
        } else if (s0.kind == Operand::Kind::Vector && s1 == Operand::constant(128)) {
            place = insts[j].read(Reg::v(s0.code));
        } else {
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }
    if (!place) return std::nullopt;
    auto input = [&](Value v) -> std::optional<std::uint8_t> {
        for (const auto& in : p.inputs) {
            if (in.second == v) {
                if (in.first.is_v() && in.first.n <= 2) return in.first.n;
                return std::nullopt;
            }
        }
        return std::nullopt;
    };
    std::vector<std::uint8_t> parts;
    std::vector<Value> open{*place};
    while (!open.empty()) {
        Value v = open.back();
        open.pop_back();
        if (auto c = input(v)) {
            parts.push_back(*c);
            continue;
        }
        const Inst* made_by = nullptr;
        for (const auto& blk : p.blocks) {
            for (const auto& k : blk.insts) {
                if (std::ranges::any_of(k.writes, [&](const auto& w) { return w.second == v; })) {
                    made_by = &k;
                    break;
                }
            }
            if (made_by) break;
        }
        if (!made_by) return std::nullopt;
        const auto* orv = std::get_if<gfx10::Valu>(&made_by->fields);
        if (!orv) return std::nullopt;
        if (made_by->name() != "v_or_b32" || orv->sdwa || orv->dpp) return std::nullopt;
        for (const Operand& op : orv->src) {
            if (op.kind != Operand::Kind::Vector) return std::nullopt;
            auto r = made_by->read(Reg::v(op.code));
            if (!r) return std::nullopt;
            open.push_back(*r);
        }
        if (parts.size() + open.size() > 3) return std::nullopt;
    }
    for (std::uint8_t c = 0; c < 3; ++c) {
        if (cs->threads[c] > 1 && std::ranges::find(parts, c) == parts.end()) return std::nullopt;
    }
    auto constant = [&](const Operand& op) -> std::optional<std::uint32_t> {
        if (op.kind != Operand::Kind::Vector) return std::nullopt;
        std::optional<std::size_t> ko;
        for (std::size_t k = i; k-- > j + 1;) {
            if (insts[k].write(Reg::v(op.code))) {
                ko = k;
                break;
            }
        }
        if (!ko) return std::nullopt;
        const auto* mov = std::get_if<gfx10::Valu>(&insts[*ko].fields);
        if (!mov) return std::nullopt;
        if (insts[*ko].name() != "v_mov_b32" || mov->sdwa || mov->dpp) return std::nullopt;
        if (mov->src.size() != 1) return std::nullopt;
        if (mov->src[0].kind == Operand::Kind::Const) return resource::inline_constant(mov->src[0].code);
        if (mov->src[0].kind == Operand::Kind::Literal) return mov->src[0].value;
        return std::nullopt;
    };
    if (!addr) return std::nullopt;
    auto at = constant(*addr);
    if (!at) return std::nullopt;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    for (std::size_t e = 0; e < elements.size(); ++e) {
        auto [off, w] = elements[e];
        if (w != 1) return std::nullopt;
        if (*at > UINT32_MAX - off) return std::nullopt;
        std::uint32_t bytes = *at + off;
        if (bytes % 4 != 0 || bytes / 4 >= cs->lds_bytes() / 4) return std::nullopt;
        if (e >= data.size()) return std::nullopt;
        auto k = constant(data[e]);
        if (!k) return std::nullopt;
        out.push_back({bytes, *k});
    }
    V flat_id;
    if (console_lanes) {
        s.flags |= flags::WAVE_OPS;
        flat_id = console_thread();
    } else {
        std::size_t e = s.entry;
        flat_id = s.op(e, "flattenedThreadIdInGroup.i32", Attr::ReadNone, s.t.i32, 96, std::span<const V>{});
    }
    std::size_t c = cur;
    V zero = s.m.i32(0);
    return std::pair{s.m.cmp(c, pred::EQ, flat_id, zero), std::move(out)};
}

}  // namespace larp::shader::emit::lower
