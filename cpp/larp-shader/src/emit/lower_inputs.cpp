// Lower: inputs, values, user data and title memory.
#include <algorithm>
#include <bit>
#include <string>

#include "emit/lower.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"
#include "larp/shader/spill.hpp"

namespace larp::shader::emit::lower {

namespace {
std::optional<std::uint8_t> interp_mode(Barycentric kind) {
    switch (kind) {
    case Barycentric::PerspectiveCenter: return std::uint8_t{2};
    case Barycentric::PerspectiveCentroid: return std::uint8_t{3};
    case Barycentric::PerspectiveSample: return std::uint8_t{6};
    case Barycentric::LinearCenter: return std::uint8_t{4};
    case Barycentric::LinearCentroid: return std::uint8_t{5};
    case Barycentric::LinearSample: return std::uint8_t{7};
    default: return std::nullopt;
    }
}
bool is_root(const RootType& r, RootType::Kind k) { return r.kind == k; }
}  // namespace

RS<void> Lower::inputs() {
    std::unordered_map<Value, Input> io_inputs;
    for (const auto& [v, i] : x->io->inputs) io_inputs[v] = i;
    for (const auto& [reg, v] : x->p->inputs) {
        auto io = io_inputs.find(v);
        Val val;
        if (reg.is_s() && params.contains(v)) continue;
        if (reg.is_v() && io != io_inputs.end() && io->second.kind == Input::Kind::Barycentric) continue;
        if (reg.is_s()) {
            std::uint8_t n = reg.n;
            if (io != io_inputs.end()) {
                val = input(io->second);
            } else if (n <= 105 && x->io->initialized_sgprs && n >= *x->io->initialized_sgprs) {
                val = Val::i32(s.m.i32(0));
            } else if (n >= ir::PARKED) {
                val = Val::i32(s.m.i32(0));
            } else {
                val = Val::missing("a hardware SGPR input");
            }
        } else if (reg.kind == Reg::Kind::Scc) {
            val = Val::missing("SCC on entry");
        } else {
            val = io != io_inputs.end() ? input(io->second) : Val::i32(s.m.i32(0));
        }
        vals[v] = val;
    }
    return {};
}

Val Lower::input(Input in) {
    std::uint8_t kind, col;
    switch (in.kind) {
    case Input::Kind::VertexId: kind = 1, col = 0; break;
    case Input::Kind::InstanceId: kind = 2, col = 0; break;
    case Input::Kind::Position: kind = 3, col = in.index; break;
    case Input::Kind::Attribute: {
        auto f = find_input(in.row, in.index);
        if (!f) return Val::missing("a vertex input the signature lacks");
        return load_input(f->first, f->second);
    }
    case Input::Kind::Barycentric: return barycentric(in.barycentric, in.index);
    case Input::Kind::PrimitiveId: return Val::missing("the primitive id");
    case Input::Kind::FrontFace: kind = 13, col = 0; break;
    case Input::Kind::ThreadIdInGroup: return thread_id(in.index);
    case Input::Kind::GroupId: {
        Val id = compute_id("groupId.i32", 94, in.index);
        if (!one_dimensional()) return id;
        V base = host_word(root_other(USER_GROUP_BASE), 0, 0);
        return Val::i32(s.m.bin(s.entry, Bin::Add, id.v, base));
    }
    case Input::Kind::GroupInfo: return Val::missing("the thread-group info SGPR");
    case Input::Kind::MeshGroup: {
        Val g = compute_id("groupId.i32", 94, 0);
        V n = s.m.i32(x->mesh_stride);
        return Val::i32(s.m.bin(s.entry, Bin::Mul, g.v, n));
    }
    case Input::Kind::MergedWaveInfo: {
        V f = mesh_thread();
        V shift = s.m.i32(static_cast<std::uint32_t>(std::countr_zero(wave_lanes())));
        V w = s.m.bin(s.entry, Bin::LShr, f, shift);
        V k24 = s.m.i32(24);
        return Val::i32(s.m.bin(s.entry, Bin::Shl, w, k24));
    }
    default: return Val::missing("a pixel system input");
    }
    auto next_row = [&] {
        std::uint32_t r = 0;
        for (const auto& e : s.inputs) {
            if (e.row) r = std::max(r, *e.row + 1);
        }
        return r;
    };
    std::uint32_t free_row = next_row();
    std::size_t id;
    auto pos = std::ranges::find_if(s.inputs, [&](const SigElement& e) { return e.kind == kind; });
    if (pos != s.inputs.end()) {
        id = static_cast<std::size_t>(pos - s.inputs.begin());
        if (kind != 3 && !s.inputs[id].row) s.inputs[id].row = free_row;
    } else if (kind >= 3) {
        return Val::missing("a pixel system input the signature lacks");
    } else {
        std::uint32_t row = next_row();
        SigElement e;
        e.name = kind == 1 ? "SV_VertexID" : "SV_InstanceID";
        e.index = 0;
        e.kind = kind;
        e.comp = 5;
        e.interp = 0;
        e.row = row;
        e.col = 0;
        e.cols = 1;
        e.usage = 0;
        e.half = false;
        s.inputs.push_back(std::move(e));
        id = s.inputs.size() - 1;
    }
    return load_input(id, col);
}

bool Lower::one_dimensional() const {
    constexpr std::uint32_t MOST = 20;
    auto reads = [&](std::uint8_t c) {
        return std::ranges::any_of(x->io->inputs, [&](const auto& i) {
            return i.second.kind == Input::Kind::GroupId && i.second.index == c;
        });
    };
    std::uint32_t words = 0;
    for (const auto& e : x->native->layout) words = std::max(words, std::uint32_t{e.user_data} + e.sgprs);
    return std::holds_alternative<ComputeIo>(x->native->io) && reads(0) && !reads(1) && !reads(2) && words <= MOST &&
           !spill::is_spilled(*x->native);
}

Val Lower::compute_id(std::string_view name, std::uint32_t opcode, std::uint8_t c) {
    std::size_t entry = s.entry;
    V cv = s.m.i32(c);
    return Val::i32(s.op(entry, name, Attr::ReadNone, s.t.i32, opcode, std::array{cv}));
}

std::optional<std::pair<std::size_t, std::uint8_t>> Lower::find_input(std::uint8_t row, std::uint8_t channel) const {
    for (std::size_t id = 0; id < s.inputs.size(); ++id) {
        const auto& e = s.inputs[id];
        if (!e.row) continue;
        if (*e.row == row && channel >= e.col && channel < e.col + e.cols) {
            return std::pair{id, static_cast<std::uint8_t>(channel - e.col)};
        }
    }
    return std::nullopt;
}

Val Lower::load_input(std::size_t id, std::uint8_t col) {
    if (s.inputs[id].half) return Val::missing("a 16-bit input");
    return load_any_input(id, col);
}

Val Lower::load_any_input(std::size_t id, std::uint8_t col) {
    auto& e = s.inputs[id];
    e.usage = static_cast<std::uint8_t>(e.usage | 1u << col);
    const bool is_int = e.comp != 9, bit = e.comp == 1;
    Ty ty = bit ? s.t.i1 : is_int ? s.t.i32 : s.t.f32;
    std::string_view suffix = bit ? ".i1" : is_int ? ".i32" : ".f32";
    std::size_t entry = s.entry;
    V a0 = s.m.i32(static_cast<std::uint32_t>(id));
    V a1 = s.m.i32(0);
    V a2 = s.m.i8(col);
    V a3 = s.m.undef(s.t.i32);
    V v = s.op(entry, "loadInput" + std::string(suffix), Attr::ReadNone, ty, 4, std::array{a0, a1, a2, a3});
    if (bit) return Val::i32(s.m.cast(entry, Cast::ZExt, v, s.t.i32));
    if (is_int) return Val::i32(v);
    return Val::i32(s.m.cast(entry, Cast::Bitcast, v, s.t.i32));
}

R<Val> Lower::get(Value v) {
    if (phi_at.contains(v)) read_phis.insert(v);
    if (free_on) {
        if (auto f = free.find(v); f != free.end()) return Val::i32(f->second);
    }
    const bool mask = x->st->masks.contains(v) || x->st->highs.contains(v);
    auto it = vals.find(v);
    if ((it == vals.end() || it->second.kind == Val::Kind::Missing) && mask_ok && mask) {
        LTRY(d, mask_dword(v));
        return Val::i32(d);
    }
    if (it != vals.end()) {
        if (it->second.kind == Val::Kind::Missing) return fail(it->second.why);
        return it->second;
    }
    if (auto pd = params.find(v); pd != params.end()) {
        auto [param, dword] = pd->second;
        Val val = user(param, dword);
        vals[v] = val;
        return val;
    }
    if (auto loaded = lazy_barycentric(v)) {
        if (!*loaded) return fail(loaded->error());
        return vals.at(v);
    }
    return fail("a value defined after its use");
}

std::optional<R<void>> Lower::lazy_barycentric(Value v) {
    const Input* found = nullptr;
    for (const auto& [w, i] : x->io->inputs) {
        if (i.kind == Input::Kind::Barycentric && w == v) {
            found = &i;
            break;
        }
    }
    if (!found) return std::nullopt;
    Val val = barycentric(found->barycentric, found->index);
    vals[v] = val;
    if (val.kind == Val::Kind::Missing) return R<void>(fail(val.why));
    return R<void>{};
}

Val Lower::barycentric(Barycentric kind, std::uint8_t index) {
    auto mode = interp_mode(kind);
    if (!mode) return Val::missing("pull-model barycentrics");
    if (index > 1) return Val::missing("pull-model barycentrics");
    auto bary = [](const SigElement& e) { return e.kind == 28; };
    std::size_t id;
    auto pos = std::ranges::find_if(s.inputs, [&](const SigElement& e) { return bary(e) && (e.interp == *mode || e.usage == 0); });
    if (pos != s.inputs.end()) {
        id = static_cast<std::size_t>(pos - s.inputs.begin());
    } else {
        auto count = static_cast<std::uint32_t>(std::ranges::count_if(s.inputs, bary));
        if (count >= 2) return Val::missing("barycentrics of a third interpolation mode");
        SigElement e;
        e.name = "SV_Barycentrics";
        e.index = count;
        e.kind = 28;
        e.comp = 9;
        e.interp = *mode;
        e.row = std::nullopt;
        e.col = 0;
        e.cols = 3;
        e.usage = 0;
        e.half = false;
        s.inputs.push_back(std::move(e));
        id = s.inputs.size() - 1;
    }
    auto& e = s.inputs[id];
    if (e.col != 0 || e.cols < 3) return Val::missing("a console barycentrics element without i and j");
    e.row = std::nullopt;
    e.interp = *mode;
    s.flags |= flags::BARYCENTRICS;
    return load_any_input(id, static_cast<std::uint8_t>(index + 1));
}

R<V> Lower::i32_of(Value v) {
    LTRY(val, get(v));
    switch (val.kind) {
    case Val::Kind::I32: return val.v;
    case Val::Kind::Bit: return s.m.cast(cur, Cast::ZExt, val.v, s.t.i32);
    default: return fail(val.why);
    }
}

Val Lower::user(std::size_t param, std::uint32_t dword) {
    const RootParam& rp = x->native->layout[param];
    switch (rp.root.kind) {
    case RootType::Kind::ResourceHeap:
    case RootType::Kind::SamplerHeap: return Val::i32(s.m.i32(0));
    case RootType::Kind::Constants:
    case RootType::Kind::Table: break;
    default: return Val::missing("a root descriptor");
    }
    std::uint32_t index = std::uint32_t{rp.user_data} + dword - user_first();
    user_reads[index] = UserData{index, rp.slot, rp.root, dword};
    return Val::i32(user_at(index));
}

std::uint32_t Lower::user_first() const { return spill::is_spilled(*x->native) ? 16 : 0; }

V Lower::host_word(RootType root, std::uint8_t slot, std::uint32_t dword) {
    std::optional<std::uint32_t> known;
    for (const auto& [_, u] : user_reads) {
        if (u.root == root && u.slot == slot && u.dword == dword) {
            known = u.index;
            break;
        }
    }
    std::uint32_t index;
    if (known) {
        index = *known;
    } else {
        std::uint32_t first = user_first();
        std::uint32_t most = 0;
        for (const auto& e : x->native->layout) most = std::max(most, std::uint32_t{e.user_data} + e.sgprs);
        index = most > first ? most - first : 0;
        while (user_reads.contains(index)) ++index;
        user_reads[index] = UserData{index, slot, root, dword};
    }
    return user_at(index);
}

V Lower::user_at(std::uint32_t index) {
    s.user_data = std::max(s.user_data, index + 1);
    if (!user_data) user_data = s.user_data_handle();
    V h = *user_data;
    std::size_t entry = s.entry;
    V row = s.m.i32(index / 4);
    V r = s.op(entry, "cbufferLoadLegacy.i32", Attr::ReadOnly, s.t.cbuf_ret, 59, std::array{h, row});
    return s.m.extract(entry, r, index % 4);
}

bool Lower::computed_with(Value v, std::uint32_t depth) const {
    for (const auto& blk : x->p->blocks) {
        for (const Inst& i : blk.insts) {
            if (std::ranges::none_of(i.reads, [&](const auto& r) { return r.second == v; })) continue;
            std::string_view name = i.name();
            bool moves = name == "s_mov_b32" || name == "s_mov_b64" || name == "v_mov_b32" || name == "v_readfirstlane_b32" ||
                         name == "v_readlane_b32" || name == "v_writelane_b32" || name == "v_cndmask_b32";
            bool alu = std::holds_alternative<gfx10::fields::Sop>(i.fields) || std::holds_alternative<gfx10::Valu>(i.fields);
            bool hit = false;
            if (alu && moves) {
                hit = depth > 0 && std::ranges::any_of(i.writes, [&](const auto& w) { return computed_with(w.second, depth - 1); });
            } else if (alu) {
                hit = !(name.starts_with("v_cmp") || name.starts_with("s_cmp"));
            }
            if (hit) return true;
        }
    }
    return false;
}

std::optional<std::pair<V, V>> Lower::view_address(Site site) {
    auto ai = scalar.find(site);
    if (ai == scalar.end()) return std::nullopt;
    Address a = ai->second;
    if (a.param >= x->native->layout.size()) return std::nullopt;
    RootParam rp = x->native->layout[a.param];
    if (!is_root(rp.root, RootType::Kind::Table) || a.dynamic || a.offset % 32 != 0) return std::nullopt;
    std::uint32_t dword = a.offset / 4;
    const UsedResource* used = nullptr;
    for (const auto& u : x->native->used) {
        if (is_root(u.root, RootType::Kind::Table) && u.user_data == rp.user_data && u.table_offset_dwords <= dword) {
            if (!used || u.table_offset_dwords >= used->table_offset_dwords) used = &u;
        }
    }
    if (!used) return std::nullopt;
    if (used->dwords != 4 || !(used->kind.kind == ResourceType::Kind::Srv || used->kind.kind == ResourceType::Kind::Uav)) {
        return std::nullopt;
    }
    V lo = host_word(root_other(USER_VIEW_ADDRESS), rp.slot, dword);
    V hi = host_word(root_other(USER_VIEW_ADDRESS + 1), rp.slot, dword);
    return std::pair{lo, hi};
}

const UsedResource* Lower::counted_view(Site site, std::uint32_t count) const {
    if (!by_hash::current_lowering().counted || count != 4) return nullptr;
    auto ai = scalar.find(site);
    if (ai == scalar.end()) return nullptr;
    const Address& a = ai->second;
    if (a.dynamic || a.offset % 4 != 0) return nullptr;
    Source src = Source::loaded(site, 0);
    const UsedResource* u = used_kind(src);
    if (u && u->kind.kind == ResourceType::Kind::Srv && u->dwords == 4 && u->stride > 0 && u->table_offset_dwords == a.offset / 4) {
        return u;
    }
    return nullptr;
}

std::pair<V, V> Lower::address_plus(V lo, V hi, std::int32_t off) {
    if (off == 0) return {lo, hi};
    std::size_t c = cur;
    Ty i32t = s.t.i32;
    V k = s.m.i32(static_cast<std::uint32_t>(off));
    V sum = s.m.bin(c, Bin::Add, lo, k);
    V wrapped = s.m.cmp(c, off > 0 ? pred::IULT : pred::IUGT, sum, lo);
    V one = s.m.cast(c, Cast::ZExt, wrapped, i32t);
    V h = s.m.bin(c, off > 0 ? Bin::Add : Bin::Sub, hi, one);
    return {sum, h};
}

std::pair<V, V> Lower::memory(V lo, V hi, std::optional<V> guard_v) {
    std::size_t c = cur;
    Ty i32t = s.t.i32, res = s.t.res_ret;
    auto k = [&](std::uint32_t v) { return s.m.i32(v); };
    V k16 = k(16);
    V k8 = k(0xFF);
    V low = s.m.bin(c, Bin::LShr, lo, k16);
    V high = s.m.bin(c, Bin::And, hi, k8);
    high = s.m.bin(c, Bin::Shl, high, k16);
    V page = s.m.bin(c, Bin::Or, low, high);
    V last = k(MEMORY_PAGES - 1);
    page = s.op(c, "binary.i32", Attr::ReadNone, i32t, 40, std::array{page, last});
    V k3 = k(3);
    V at = s.m.bin(c, Bin::Shl, page, k3);
    V directory = s.root_srv_handle(SLOT_MEMORY);
    V iu = s.m.undef(i32t);
    V both = s.m.i8(3);
    V align = k(4);
    V entry = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, res, 139, std::array{directory, at, iu, both, align});
    V copy0 = s.m.extract(c, entry, 0);
    V start0 = s.m.extract(c, entry, 1);
    V copy = as_int(copy0);
    V start = as_int(start0);
    V zero = k(0);
    V missing = s.m.cmp(c, pred::EQ, copy, zero);
    if (guard_v) missing = s.m.bin(c, Bin::And, missing, *guard_v);
    V places = k(MEMORY_FAULTS - 1);
    V place = s.m.bin(c, Bin::URem, page, places);
    V one = k(1);
    place = s.m.bin(c, Bin::Add, place, one);
    V k2 = k(2);
    place = s.m.bin(c, Bin::Shl, place, k2);
    V faults = s.root_uav_handle(SLOT_FAULTS);
    Ty void_t = s.t.void_;
    V mask = s.m.i8(1);
    auto g = begin_guarded(missing);
    s.op(cur, "rawBufferStore.i32", Attr::NoUnwind, void_t, 140, std::array{faults, place, iu, page, iu, iu, iu, mask, align});
    end_guarded(g, {});
    std::size_t c2 = cur;
    V base = host_word(root_other(USER_MEMORY_BASE), 0, 0);
    V slot = s.m.bin(c2, Bin::Add, base, copy);
    V h = s.heap_handle(c2, slot, false, true, {11 | 0x1000, 0});
    V k64k = k(0xFFFF);
    V within = s.m.bin(c2, Bin::And, lo, k64k);
    V byte = s.m.bin(c2, Bin::Add, start, within);
    return {h, byte};
}

R<void> Lower::memory_flat(const Inst& inst, std::size_t b, std::size_t i) {
    const auto& f = std::get<gfx10::fields::Flat>(inst.fields);
    if (f.lds || (f.saddr && !(f.saddr->kind == Operand::Kind::Scalar && f.saddr->code == gfx10::NULL_CODE))) {
        return fail("a global address with a scalar base");
    }
    if (!f.addr || f.addr->kind != Operand::Kind::Vector) return fail("a global address not in VGPRs");
    const std::uint8_t areg = f.addr->code;
    auto word = [&](std::uint8_t k) -> R<V> {
        auto v = inst.read(Reg::v(static_cast<std::uint8_t>(areg + k)));
        if (!v) return fail("a global address");
        return i32_of(*v);
    };
    LTRY(lo0, word(0));
    LTRY(hi0, word(1));
    auto [lo, hi] = address_plus(lo0, hi0, std::int32_t{f.offset});
    LTRY(guard_v, guard(b, i));
    Ty i32t = s.t.i32, res = s.t.res_ret, void_t = s.t.void_;
    V iu = s.m.undef(i32t);
    V align = s.m.i32(4);
    std::string_view name = inst.name();
    auto count = [&](std::string_view rest) -> R<std::uint8_t> {
        if (rest == "dword") return std::uint8_t{1};
        if (rest == "dwordx2") return std::uint8_t{2};
        if (rest == "dwordx3") return std::uint8_t{3};
        if (rest == "dwordx4") return std::uint8_t{4};
        return fail(name);
    };
    if (name.starts_with("global_load_")) {
        LTRY(n, count(name.substr(12)));
        if (!f.dst || f.dst->kind != Operand::Kind::Vector) return fail("a global load result");
        std::uint8_t reg = f.dst->code;
        auto [h, byte] = memory(lo, hi, guard_v);
        std::size_t c = cur;
        V mask = s.m.i8(static_cast<std::uint8_t>((1u << n) - 1));
        V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, res, 139, std::array{h, byte, iu, mask, align});
        for (std::uint8_t k = 0; k < n; ++k) {
            V xv = s.m.extract(c, r, k);
            xv = as_int(xv);
            write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xv, guard_v);
        }
        return {};
    }
    if (name.starts_with("global_store_")) {
        LTRY(n, count(name.substr(13)));
        if (!f.data) return fail("global store data");
        LTRY(vs, vgprs(inst, *f.data, n));
        auto [h, byte] = memory(lo, hi, guard_v);
        std::vector<V> args{h, byte, iu};
        args.insert(args.end(), vs.begin(), vs.end());
        args.resize(3 + 4, iu);
        args.push_back(s.m.i8(static_cast<std::uint8_t>((1u << n) - 1)));
        args.push_back(align);
        auto at = begin_guarded(guard_v);
        s.op(cur, "rawBufferStore.i32", Attr::NoUnwind, void_t, 140, args);
        end_guarded(at, {});
        return {};
    }
    if (!name.starts_with("global_atomic_")) return fail(name);
    std::string_view op = name.substr(14);
    if (!f.data) return fail("global atomic data");
    LTRY(dv, vgprs(inst, *f.data, 1));
    V v = dv[0];
    std::optional<std::uint8_t> back;
    if (f.dst && f.dst->kind == Operand::Kind::Vector && f.cache.glc) back = f.dst->code;
    V old;
    std::optional<Value> oldv;
    if (back) oldv = inst.read(Reg::v(*back));
    if (oldv) {
        LTRY(o, i32_of(*oldv));
        old = o;
    } else {
        old = s.m.i32(0);
    }
    auto [h, byte] = memory(lo, hi, guard_v);
    std::size_t c = cur;
    std::optional<std::pair<std::uint32_t, V>> simple;
    if (op == "add") {
        simple = std::pair{0u, v};
    } else if (op == "sub") {
        V zero = s.m.i32(0);
        simple = std::pair{0u, s.m.bin(c, Bin::Sub, zero, v)};
    } else if (op == "and") {
        simple = std::pair{1u, v};
    } else if (op == "or") {
        simple = std::pair{2u, v};
    } else if (op == "xor") {
        simple = std::pair{3u, v};
    } else if (op == "smin") {
        simple = std::pair{4u, v};
    } else if (op == "smax") {
        simple = std::pair{5u, v};
    } else if (op == "umin") {
        simple = std::pair{6u, v};
    } else if (op == "umax") {
        simple = std::pair{7u, v};
    } else if (op == "swap") {
        simple = std::pair{8u, v};
    } else if (op == "fmin" || op == "fmax") {
    } else {
        return fail(name);
    }
    auto at = begin_guarded(guard_v);
    V was;
    if (simple) {
        V code = s.m.i32(simple->first);
        was = s.op(cur, "atomicBinOp.i32", Attr::NoUnwind, i32t, 78, std::array{h, code, byte, iu, iu, simple->second});
    } else {
        std::size_t head = cur;
        V mask = s.m.i8(1);
        V first = s.op(head, "rawBufferLoad.f32", Attr::ReadOnly, res, 139, std::array{h, byte, iu, mask, align});
        first = s.m.extract(head, first, 0);
        first = as_int(first);
        std::size_t pass = s.m.new_block();
        std::size_t done = s.m.new_block();
        s.m.terminate(head, Term::br(pass));
        cur = pass;
        V seen = s.m.phi(pass, i32t);
        V n = s.m.phi(pass, i32t);
        Ty f32t = s.t.f32;
        V fv = as_float(v);
        V fseen = as_float(seen);
        std::uint32_t pick = op == "fmin" ? 36 : 35;
        V wanted = s.op(pass, "binary.f32", Attr::ReadNone, f32t, pick, std::array{fseen, fv});
        wanted = as_int(wanted);
        V found = s.op(pass, "atomicCompareExchange.i32", Attr::NoUnwind, i32t, 79, std::array{h, byte, iu, iu, seen, wanted});
        V one = s.m.i32(1);
        V n1 = s.m.bin(pass, Bin::Add, n, one);
        V lost = s.m.cmp(pass, pred::NE, found, seen);
        V limit = s.m.i32(1u << 16);
        V more = s.m.cmp(pass, pred::IULT, n1, limit);
        V again = s.m.bin(pass, Bin::And, lost, more);
        s.m.terminate(pass, Term::cond_br(again, pass, done));
        V zero = s.m.i32(0);
        s.m.set_phi(seen, {{first, head}, {found, pass}});
        s.m.set_phi(n, {{zero, head}, {n1, pass}});
        cur = done;
        was = found;
    }
    std::array<std::pair<V, V>, 1> keep{std::pair{was, old}};
    was = end_guarded(at, keep)[0];
    if (back) write(inst, Reg::v(*back), was, std::nullopt);
    return {};
}

R<void> Lower::memory_smem(const Inst& inst) {
    const auto* sm = std::get_if<gfx10::fields::Smem>(&inst.fields);
    if (!sm || !sm->data || sm->data->kind != Operand::Kind::Scalar || sm->base.kind != Operand::Kind::Scalar) {
        return fail("a scalar load from memory");
    }
    const std::uint8_t code = sm->data->code, base = sm->base.code;
    const std::int32_t offset = sm->offset;
    const Operand soffset = sm->soffset;
    std::string_view name = inst.name();
    std::uint8_t count;
    if (!name.starts_with("s_load_dword")) return fail("a scalar memory access by address");
    std::string_view rest = name.substr(12);
    if (rest == "") {
        count = 1;
    } else if (rest == "x2") {
        count = 2;
    } else if (rest == "x4") {
        count = 4;
    } else if (rest == "x8") {
        count = 8;
    } else if (rest == "x16") {
        count = 16;
    } else {
        return fail("a scalar memory access by address");
    }
    auto word = [&](std::uint8_t k) -> R<V> {
        auto v = inst.read(Reg::s(static_cast<std::uint8_t>(base + k)));
        if (!v) return fail("an address not in SGPRs");
        return i32_of(*v);
    };
    LTRY(lo0, word(0));
    LTRY(hi0, word(1));
    V lo = lo0, hi = hi0;
    std::size_t c = cur;
    Ty i32t = s.t.i32, res = s.t.res_ret;
    if (!(soffset.kind == Operand::Kind::Scalar && soffset.code == gfx10::NULL_CODE)) {
        LTRY(so, operand(inst, soffset));
        V sum = s.m.bin(c, Bin::Add, lo, so);
        V carry = s.m.cmp(c, pred::IULT, sum, lo);
        carry = s.m.cast(c, Cast::ZExt, carry, i32t);
        hi = s.m.bin(c, Bin::Add, hi, carry);
        lo = sum;
    }
    V iu = s.m.undef(i32t);
    V align = s.m.i32(4);
    for (std::uint8_t first = 0; first < count; first = static_cast<std::uint8_t>(first + 4)) {
        std::uint8_t n = std::min<std::uint8_t>(static_cast<std::uint8_t>(count - first), 4);
        auto [plo, phi_] = address_plus(lo, hi, offset + 4 * std::int32_t{first});
        auto [h, byte] = memory(plo, phi_, std::nullopt);
        std::size_t c2 = cur;
        V mask = s.m.i8(static_cast<std::uint8_t>((1u << n) - 1));
        V r = s.op(c2, "rawBufferLoad.f32", Attr::ReadOnly, res, 139, std::array{h, byte, iu, mask, align});
        for (std::uint8_t k = 0; k < n; ++k) {
            V xv = s.m.extract(c2, r, k);
            xv = as_int(xv);
            write(inst, Reg::s(static_cast<std::uint8_t>(code + first + k)), xv, std::nullopt);
        }
    }
    return {};
}

R<V> Lower::mask_dword(Value v) {
    Value lo = v;
    bool high = false;
    if (auto h = x->st->highs.find(v); h != x->st->highs.end()) {
        lo = h->second;
        high = true;
    }
    auto mi = x->st->masks.find(lo);
    if (mi == x->st->masks.end()) return fail(LANE_MASK);
    Bool m = mi->second;
    std::optional<std::size_t> made_at;
    if (auto d = def_block.find(lo); d != def_block.end()) made_at = d->second;
    const bool whole = exchange && !local && (!made_at || all_lanes(*made_at));
    if (!x->st->active.contains(lo) && !whole) {
        if (exchange && !local) need(made_at.value_or(0));
        return fail(MASK_ELSEWHERE);
    }
    std::pair<V, V> xy;
    if (auto bi = ballots.find(lo); bi != ballots.end()) {
        xy = bi->second;
    } else {
        std::size_t at;
        if (!made_at) {
            at = s.entry;
        } else if (*made_at == cur_ir) {
            at = cur;
        } else if (tail[*made_at]) {
            at = *tail[*made_at];
        } else {
            return fail("a lane mask written after its use");
        }
        if (!balloting.insert(lo).second) return fail("a lane mask whose lanes depend on its own value");
        auto bit = boolean(m, at);
        balloting.erase(lo);
        if (!bit) return fail(bit.error());
        Ty i32t = s.t.i32;
        Ty four = s.m.named_struct("dx.types.fouri32", {i32t, i32t, i32t, i32t});
        V r = s.op(at, "waveActiveBallot", Attr::NoUnwind, four, 116, std::array{*bit});
        s.flags |= flags::WAVE_OPS;
        V e0 = s.m.extract(at, r, 0);
        V e1 = s.m.extract(at, r, 1);
        xy = {e0, e1};
        if (exchange) {
            if (local) {
                if (!local_ok && !local_any) return fail("a lane mask read as data in a half-wave");
            } else if (!std::get<1>(*exchange) && !(!made_at || all_lanes(*made_at))) {
                need(made_at.value_or(0));
                return fail("a lane mask exchanged where not every lane runs");
            }
            xy = exchange_halves(at, xy.first);
        }
        ballots[lo] = xy;
    }
    return high ? xy.second : xy.first;
}

// @@more
}  // namespace larp::shader::emit::lower
