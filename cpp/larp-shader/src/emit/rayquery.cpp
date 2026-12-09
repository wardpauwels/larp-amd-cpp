// The synthetic instructions of `sites` as inline DXIL ray queries
// (AllocateRayQuery, TraceRayInline, Proceed, CommittedStatus), and the counting
// of the sites with a candidate body (diagnostics builds). The Rust
// `emit::lower::rayquery`.
#include <bit>

#include "emit/lower.hpp"
#include "emit/sites.hpp"

namespace larp::shader::emit::lower {

using sites::Meaning;

R<void> Lower::synthetic(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn) {
    const sites::Site* site = sites::site(syn.site);
    if (!site) return fail("a ray-query site not in the table");
    switch (syn.kind) {
    case sites::Kind::Init: {
        V zero = s.m.i32(0);
        for (std::uint8_t k = 0; k < sites::SPARES; ++k) write_placed(inst, Reg::v(static_cast<std::uint8_t>(syn.spare + k)), zero, std::nullopt);
        return {};
    }
    case sites::Kind::Query: {
        LTRY(guard, this->guard(b, i));
        LTRY(q, ray_query(inst, syn, *site, guard));
        for (const auto& o : site->outputs) {
            LTRY(v, ray_output(inst, o.reg, o.meaning, q.hit, q.t));
            write_placed(inst, Reg::v(o.reg), v, guard);
        }
        return {};
    }
    case sites::Kind::Trace: return ray_trace(inst, b, i, syn, *site);
    case sites::Kind::Proceed: return ray_proceed(inst, syn);
    case sites::Kind::Candidate: return ray_candidate(inst, b, i, syn, *site);
    case sites::Kind::Commit: return ray_commit(inst, b, i, syn, *site);
    case sites::Kind::Committed: return ray_committed(inst, b, i, syn, *site);
    }
    return fail("a synthetic instruction");
}

R<V> Lower::ray_output(const Inst& inst, std::uint8_t reg, Meaning meaning, V hit, std::optional<V> t) {
    V one = s.m.i32(1);
    V zero = s.m.i32(0);
    switch (meaning) {
    case Meaning::Hit: return s.m.select(cur, hit, one, zero);
    case Meaning::Zero: return zero;
    case Meaning::CommittedTOrEntry: {
        auto e = inst.read(Reg::v(reg));
        if (!e) return fail("an unread committed-t output");
        LTRY(entry, i32_of(*e));
        if (!t) return fail("a committed-t output without the query's t");
        V tv = as_int(*t);
        return s.m.select(cur, hit, tv, entry);
    }
    default: return fail("an output a query without a candidate body cannot give");
    }
}

R<Lower::Traced> Lower::ray_query(const Inst& inst, sites::Synthetic syn, const sites::Site& site, std::optional<V> guard) {
    LTRY(ray, site_ray(inst, syn, site));
    Ty i1 = s.t.i1, i32t = s.t.i32, f32t = s.t.f32, voidt = s.t.void_;
    V fls = s.m.boolean(false);
    V no_t = s.m.f32(0);
    auto gate = begin_guarded(guard);
    const std::size_t c = cur;
    V valid = ray_valid(ray.tmin, ray.tmax, ray.origin, ray.direction);
    const std::size_t trace = s.m.new_block();
    const std::size_t walk = s.m.new_block();
    const std::size_t done = s.m.new_block();
    const std::size_t join = s.m.new_block();
    s.m.terminate(c, Term::cond_br(valid, trace, join));
    V flags = s.m.i32(site.flags);
    V rq = s.op(trace, "allocateRayQuery", Attr::NoUnwind, i32t, 178, std::array{flags});
    V mask = s.m.i32(site.mask);
    std::vector<V> args{rq, ray.handle, flags, mask};
    args.insert(args.end(), ray.origin.begin(), ray.origin.end());
    args.push_back(ray.tmin);
    args.insert(args.end(), ray.direction.begin(), ray.direction.end());
    args.push_back(ray.tmax);
    s.op(trace, "rayQuery_TraceRayInline", Attr::NoUnwind, voidt, 179, args);
    s.m.terminate(trace, Term::br(walk));
    V more = s.op(walk, "rayQuery_Proceed.i1", Attr::NoUnwind, i1, 180, std::array{rq});
    s.m.terminate(walk, Term::cond_br(more, walk, done));
    V status = s.op(done, "rayQuery_StateScalar.i32", Attr::ReadOnly, i32t, 184, std::array{rq});
    V one = s.m.i32(1);
    V hit = s.m.cmp(done, pred::EQ, status, one);
    std::optional<V> t;
    if (site.needs_t()) t = s.op(done, "rayQuery_StateScalar.f32", Attr::ReadOnly, f32t, 200, std::array{rq});
    s.m.terminate(done, Term::br(join));
    cur = join;
    V phi = s.m.phi(join, i1);
    s.m.set_phi(phi, {{hit, done}, {fls, c}});
    std::vector<std::pair<V, V>> values{{phi, fls}};
    if (t) {
        V phi_t = s.m.phi(join, f32t);
        s.m.set_phi(phi_t, {{*t, done}, {no_t, c}});
        values.emplace_back(phi_t, no_t);
    }
    auto out = end_guarded(gate, values);
    Traced r{out[0], std::nullopt};
    if (t) r.t = out[1];
    return r;
}

R<Lower::Ray> Lower::site_ray(const Inst& inst, sites::Synthetic syn, const sites::Site& site) {
    auto k = sites::view_slot(syn.site);
    if (!k) return fail("a ray-query site not in the table");
    if (*k >= sites::RTAS_VIEWS) return fail("more structure views in a program than structure slots");
    LTRY(sd, rtas_view(site.view));
    host_word(root_other(sites::USER_RTAS + *k), sd.first, sd.second);
    V handle = s.rtas_handle(static_cast<std::uint8_t>(sites::SLOT_RTAS + *k));
    std::vector<V> bits;
    bits.reserve(8);
    for (std::uint8_t r : site.ray) {
        auto v = inst.read(Reg::v(r));
        if (!v) return fail("an unread ray register");
        LTRY(xv, i32_of(*v));
        bits.push_back(xv);
    }
    V tmin_bits;
    if (!site.tmin.is_reg) {
        tmin_bits = s.m.i32(std::bit_cast<std::uint32_t>(site.tmin.value));
    } else {
        auto v = inst.read(Reg::v(site.tmin.reg));
        if (!v) return fail("an unread t min register");
        LTRY(xv, i32_of(*v));
        tmin_bits = xv;
    }
    bits.push_back(tmin_bits);
    std::vector<V> xf;
    for (V bv : bits) xf.push_back(as_float(bv));
    Ray r;
    r.handle = handle;
    r.tmax = xf[0];
    r.origin = {xf[1], xf[2], xf[3]};
    r.direction = {xf[4], xf[5], xf[6]};
    r.tmin = xf[7];
    r.ray = {bits[1], bits[2], bits[3], bits[4], bits[5], bits[6], bits[7], bits[0]};
    return r;
}

V Lower::ray_valid(V tmin, V tmax, std::array<V, 3> origin, std::array<V, 3> direction) {
    const std::size_t c = cur;
    V valid = s.m.cmp(c, pred::OLE, tmin, tmax);
    for (const auto* arr : {&origin, &direction}) {
        for (V v : *arr) {
            V ordered = s.m.cmp(c, pred::ORD, v, v);
            valid = s.m.bin(c, Bin::And, valid, ordered);
        }
    }
    return valid;
}

R<std::pair<std::uint8_t, std::uint32_t>> Lower::rtas_view(std::size_t offset) {
    std::optional<Site> at;
    for (std::size_t b = 0; b < x->p->blocks.size() && !at; ++b) {
        const auto& insts = x->p->blocks[b].insts;
        for (std::size_t i = 0; i < insts.size(); ++i) {
            if (insts[i].machine.offset == offset) {
                at = Site{b, i};
                break;
            }
        }
    }
    if (!at) return fail("a ray-query site's structure view load is gone");
    auto a = scalar.find(*at);
    if (a == scalar.end()) return fail("an untracked structure view load");
    if (a->second.param >= x->native->layout.size()) return fail("a structure view not in a table");
    const auto& rp = x->native->layout[a->second.param];
    if (rp.root.kind != RootType::Kind::Table || a->second.dynamic || a->second.offset % 32 != 0) {
        return fail("a structure view not at a fixed place of a table");
    }
    return std::pair{rp.slot, a->second.offset / 4};
}

R<void> Lower::ray_trace(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site) {
    LTRY(guard, this->guard(b, i));
    LTRY(ray, site_ray(inst, syn, site));
    Ty i32t = s.t.i32, voidt = s.t.void_;
    const std::size_t c = cur;
    V flags = s.m.i32(site.flags);
    V rq = s.op(c, "allocateRayQuery", Attr::NoUnwind, i32t, 178, std::array{flags});
    V valid = ray_valid(ray.tmin, ray.tmax, ray.origin, ray.direction);
    V traced = guard ? s.m.bin(c, Bin::And, *guard, valid) : valid;
    const std::size_t trace = s.m.new_block();
    const std::size_t join = s.m.new_block();
    s.m.terminate(c, Term::cond_br(traced, trace, join));
    V mask = s.m.i32(site.mask);
    std::vector<V> args{rq, ray.handle, flags, mask};
    args.insert(args.end(), ray.origin.begin(), ray.origin.end());
    args.push_back(ray.tmin);
    args.insert(args.end(), ray.direction.begin(), ray.direction.end());
    args.push_back(ray.tmax);
    s.op(trace, "rayQuery_TraceRayInline", Attr::NoUnwind, voidt, 179, args);
    if (sites::counted()) body_count(trace, syn, 0);
    s.m.terminate(trace, Term::br(join));
    cur = join;
    ray_queries.insert_or_assign(syn.site, OpenQuery{rq, traced, ray.ray});
    return {};
}

R<OpenQuery> Lower::open_query(sites::Synthetic syn) const {
    auto q = ray_queries.find(syn.site);
    if (q == ray_queries.end()) return fail("a ray query used before its trace");
    return q->second;
}

R<void> Lower::ray_proceed(const Inst& inst, sites::Synthetic syn) {
    LTRY(q, open_query(syn));
    Ty i1 = s.t.i1, i32t = s.t.i32;
    const std::size_t c = cur;
    const std::size_t step = s.m.new_block();
    const std::size_t join = s.m.new_block();
    s.m.terminate(c, Term::cond_br(q.traced, step, join));
    V more = s.op(step, "rayQuery_Proceed.i1", Attr::NoUnwind, i1, 180, std::array{q.rq});
    V fls = s.m.boolean(false);
    std::vector<std::pair<V, std::size_t>> into{{fls, c}, {more, step}};
    if (sites::counted()) {
        const std::size_t count = s.m.new_block();
        s.m.terminate(step, Term::cond_br(more, count, join));
        body_count(count, syn, 1);
        s.m.terminate(count, Term::br(join));
        into.emplace_back(more, count);
    } else {
        s.m.terminate(step, Term::br(join));
    }
    cur = join;
    V phi = s.m.phi(join, i1);
    s.m.set_phi(phi, std::move(into));
    V flag = s.m.cast(join, Cast::ZExt, phi, i32t);
    write_placed(inst, syn.proceed(), flag, std::nullopt);
    return {};
}

std::vector<V> Lower::query_fields(std::size_t c, V rq, bool committed) {
    Ty i32t = s.t.i32;
    static constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 5> OPS{{{202, 208}, {214, 215}, {201, 207}, {203, 209}, {204, 210}}};
    std::vector<V> out;
    out.reserve(OPS.size());
    for (std::size_t slot = 0; slot < OPS.size(); ++slot) {
        const std::uint32_t op = committed ? OPS[slot].second : OPS[slot].first;
        V v = s.op(c, "rayQuery_StateScalar.i32", Attr::ReadOnly, i32t, op, std::array{rq});
        if (slot == 3) {
            V eight = s.m.i32(8);
            v = s.m.bin(c, Bin::Shl, v, eight);
        }
        out.push_back(v);
    }
    return out;
}

std::array<V, 2> Lower::query_barycentrics(std::size_t c, V rq, bool committed) {
    Ty f32t = s.t.f32;
    const std::uint32_t op = committed ? 194 : 193;
    V i = s.m.i8(0);
    V j = s.m.i8(1);
    V bi = s.op(c, "rayQuery_StateVector.f32", Attr::ReadOnly, f32t, op, std::array{rq, i});
    V bj = s.op(c, "rayQuery_StateVector.f32", Attr::ReadOnly, f32t, op, std::array{rq, j});
    return {bi, bj};
}

V Lower::hit_kind(std::size_t c, V front) {
    V f = s.m.i32(0xFE);
    V k = s.m.i32(0xFF);
    return s.m.select(c, front, f, k);
}

R<void> Lower::ray_candidate(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site) {
    if (!site.body) return fail("a candidate at a site without a body");
    const sites::Body& body = *site.body;
    LTRY(q, open_query(syn));
    Ty i1 = s.t.i1, f32t = s.t.f32;
    LTRY(guard, this->guard(b, i));
    auto gate = begin_guarded(guard);
    const std::size_t c = cur;
    V zero = s.m.i32(0);
    V t = s.op(c, "rayQuery_StateScalar.f32", Attr::ReadOnly, f32t, 199, std::array{q.rq});
    V front = s.op(c, "rayQuery_StateScalar.i1", Attr::ReadOnly, i1, 191, std::array{q.rq});
    std::optional<std::array<V, 2>> bary;
    if (std::ranges::any_of(body.candidates, [](const sites::Output& o) { return o.meaning == Meaning::BaryI || o.meaning == Meaning::BaryJ; })) {
        bary = query_barycentrics(c, q.rq, false);
    }
    std::vector<Reg> regs;
    std::vector<std::pair<V, V>> values;
    for (const auto& o : body.candidates) {
        V v;
        switch (o.meaning) {
        case Meaning::T: v = as_int(t); break;
        case Meaning::HitKind: v = hit_kind(c, front); break;
        case Meaning::Hit:
        case Meaning::Instance: v = s.m.i32(1); break;
        case Meaning::BaryI:
        case Meaning::BaryJ:
            if (!bary) return fail("barycentrics not read");
            v = as_int(o.meaning == Meaning::BaryI ? (*bary)[0] : (*bary)[1]);
            break;
        case Meaning::Zero: v = zero; break;
        case Meaning::CommittedTOrEntry: return fail("a candidate register the query cannot give");
        }
        regs.push_back(Reg::v(o.reg));
        values.emplace_back(v, zero);
    }
    const auto cf = syn.candidate_fields();
    const auto fields = query_fields(c, q.rq, false);
    for (std::size_t k = 0; k < cf.size() && k < fields.size(); ++k) {
        regs.push_back(cf[k]);
        values.emplace_back(fields[k], zero);
    }
    auto out = end_guarded(gate, values);
    for (std::size_t k = 0; k < regs.size() && k < out.size(); ++k) write_placed(inst, regs[k], out[k], guard);
    return {};
}

R<void> Lower::ray_commit(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site) {
    if (!site.body) return fail("a commit at a site without a body");
    const sites::Body& body = *site.body;
    LTRY(q, open_query(syn));
    Ty voidt = s.t.void_;
    LTRY(guard, this->guard(b, i));
    auto dv = inst.read(Reg::v(body.decision));
    if (!dv) return fail("an unread decision register");
    LTRY(d, i32_of(*dv));
    const std::size_t c = cur;
    const std::uint8_t p = body.commit.ne ? pred::NE : pred::EQ;
    V want = s.m.i32(body.commit.value);
    V yes = s.m.cmp(c, p, d, want);
    if (guard) yes = s.m.bin(c, Bin::And, *guard, yes);
    const std::size_t commit = s.m.new_block();
    const std::size_t join = s.m.new_block();
    s.m.terminate(c, Term::cond_br(yes, commit, join));
    s.op(commit, "rayQuery_CommitNonOpaqueTriangleHit", Attr::NoUnwind, voidt, 182, std::array{q.rq});
    if (sites::counted()) body_count(commit, syn, 2);
    s.m.terminate(commit, Term::br(join));
    cur = join;
    return {};
}

R<void> Lower::ray_committed(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site) {
    LTRY(q, open_query(syn));
    Ty i1 = s.t.i1, i32t = s.t.i32, f32t = s.t.f32;
    LTRY(guard, this->guard(b, i));
    const std::size_t c = cur;
    V run = guard ? s.m.bin(c, Bin::And, *guard, q.traced) : q.traced;
    auto gate = begin_guarded(run);
    const std::size_t d = cur;
    V status = s.op(d, "rayQuery_StateScalar.i32", Attr::ReadOnly, i32t, 184, std::array{q.rq});
    V one = s.m.i32(1);
    V hit0 = s.m.cmp(d, pred::EQ, status, one);
    V t0 = s.op(d, "rayQuery_StateScalar.f32", Attr::ReadOnly, f32t, 200, std::array{q.rq});
    V front0 = s.op(d, "rayQuery_StateScalar.i1", Attr::ReadOnly, i1, 192, std::array{q.rq});
    const bool needs_bary = std::ranges::any_of(site.outputs, [](const sites::Output& o) {
        return o.meaning == Meaning::BaryI || o.meaning == Meaning::BaryJ;
    });
    std::optional<std::array<V, 2>> bary0;
    if (needs_bary) bary0 = query_barycentrics(d, q.rq, true);
    const auto fields0 = query_fields(d, q.rq, true);
    V geometry0 = s.op(d, "rayQuery_StateScalar.i32", Attr::ReadOnly, i32t, 209, std::array{q.rq});
    V fls = s.m.boolean(false);
    V zero = s.m.i32(0);
    V no_t = s.m.f32(0);
    std::vector<std::pair<V, V>> values{{hit0, fls}, {t0, no_t}, {front0, fls}, {geometry0, zero}};
    if (bary0) {
        for (V v : *bary0) values.emplace_back(v, no_t);
    }
    for (V v : fields0) values.emplace_back(v, zero);
    auto out = end_guarded(gate, values);
    const std::size_t j = cur;
    V hit = out[0];
    V t = as_int(out[1]);
    V front = out[2];
    V geometry = out[3];
    const std::size_t nb = needs_bary ? 2 : 0;
    std::vector<V> bary;
    for (std::size_t k = 4; k < 4 + nb; ++k) bary.push_back(as_int(out[k]));
    std::vector<V> fields;
    for (std::size_t k = 4 + nb; k < out.size(); ++k) fields.push_back(s.m.select(j, hit, out[k], zero));
    V kind = hit_kind(j, front);
    std::vector<Reg> regs;
    std::vector<V> vals;
    for (const auto& o : site.outputs) {
        auto at_e = [&]() -> R<V> {
            auto v = inst.read(Reg::v(o.reg));
            if (!v) return fail("an unread output register");
            return i32_of(*v);
        };
        V v;
        switch (o.meaning) {
        case Meaning::Hit:
        case Meaning::Instance: v = s.m.select(j, hit, one, zero); break;
        case Meaning::Zero: v = zero; break;
        case Meaning::CommittedTOrEntry: {
            LTRY(e, at_e());
            v = s.m.select(j, hit, t, e);
            break;
        }
        case Meaning::HitKind: {
            LTRY(e, at_e());
            v = s.m.select(j, hit, kind, e);
            break;
        }
        case Meaning::BaryI:
        case Meaning::BaryJ: {
            LTRY(e, at_e());
            V bv = bary[o.meaning == Meaning::BaryJ ? 1 : 0];
            v = s.m.select(j, hit, bv, e);
            break;
        }
        case Meaning::T: return fail("an output the committed hit cannot give");
        }
        regs.push_back(Reg::v(o.reg));
        vals.push_back(v);
    }
    for (Reg r : syn.committed_fields()) regs.push_back(r);
    vals.insert(vals.end(), fields.begin(), fields.end());
    if (sites::counted()) {
        const std::size_t count = s.m.new_block();
        const std::size_t after = s.m.new_block();
        s.m.terminate(j, Term::cond_br(hit, count, after));
        body_count(count, syn, 3);
        s.m.terminate(count, Term::br(after));
        cur = after;
        if (syn.site < sites::SAMPLE_SITES) {
            V fr = s.m.cast(after, Cast::ZExt, front, i32t);
            V index = fields[2], id = fields[0], primitive = fields[4];
            V geo = s.m.select(after, hit, geometry, zero);
            V none = s.m.i32(0);
            std::vector<V> record(q.ray.begin(), q.ray.end());
            for (V v : {t, index, id, geo, primitive, fr, none, none}) record.push_back(v);
            body_sample(syn, hit, record);
        }
    }
    for (std::size_t k = 0; k < regs.size() && k < vals.size(); ++k) write_placed(inst, regs[k], vals[k], guard);
    return {};
}

void Lower::body_count(std::size_t block, sites::Synthetic syn, std::uint32_t cell) {
    Ty i32t = s.t.i32;
    V h = s.root_uav_handle(sites::SLOT_RT_COUNTS);
    V zero = s.m.i32(0);
    V one = s.m.i32(1);
    V byte = s.m.i32((syn.site * 4 + cell) * 4);
    V iu = s.m.undef(i32t);
    s.op(block, "atomicBinOp.i32", Attr::NoUnwind, i32t, 78, std::array{h, zero, byte, iu, iu, one});
}

void Lower::body_sample(sites::Synthetic syn, V hit, std::span<const V> record) {
    Ty i32t = s.t.i32, voidt = s.t.void_;
    const std::size_t c = cur;
    const std::uint32_t area = sites::SAMPLES_AT + syn.site * sites::SITE_SAMPLES;
    const std::size_t take = s.m.new_block();
    const std::size_t store = s.m.new_block();
    const std::size_t join = s.m.new_block();
    s.m.terminate(c, Term::cond_br(hit, take, join));
    V h = s.root_uav_handle(sites::SLOT_RT_COUNTS);
    V iu = s.m.undef(i32t);
    V zero = s.m.i32(0);
    V one = s.m.i32(1);
    V four = s.m.i32(4);
    V counter = s.m.i32(area * 4);
    V n = s.op(take, "atomicBinOp.i32", Attr::NoUnwind, i32t, 78, std::array{h, zero, counter, iu, iu, one});
    V limit = s.m.i32(sites::SAMPLES_KEPT);
    V room = s.m.cmp(take, pred::IULT, n, limit);
    s.m.terminate(take, Term::cond_br(room, store, join));
    V stride = s.m.i32(sites::SAMPLE_DWORDS);
    V first = s.m.i32(area + 1);
    V at = s.m.bin(store, Bin::Mul, n, stride);
    at = s.m.bin(store, Bin::Add, first, at);
    at = s.m.bin(store, Bin::Mul, at, four);
    V mask = s.m.i8(0xF);
    V align = s.m.i32(4);
    for (std::size_t qd = 0; qd * 4 < record.size(); ++qd) {
        V off = s.m.i32(static_cast<std::uint32_t>(16 * qd));
        V byte = s.m.bin(store, Bin::Add, at, off);
        std::vector<V> args{h, byte, iu};
        for (std::size_t k = qd * 4; k < std::min(record.size(), qd * 4 + 4); ++k) args.push_back(record[k]);
        args.push_back(mask);
        args.push_back(align);
        s.op(store, "rawBufferStore.i32", Attr::NoUnwind, voidt, 140, args);
    }
    s.m.terminate(store, Term::br(join));
    cur = join;
}

}  // namespace larp::shader::emit::lower
