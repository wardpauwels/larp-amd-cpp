// Lower: descriptor handles, heap indices and the host's slot tables.
#include <algorithm>

#include "emit/lower.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"
#include "larp/shader/spill.hpp"

namespace larp::shader::emit::lower {

using gfx10::NULL_CODE;
using RK = RootType::Kind;
using TK = ResourceType::Kind;

R<std::pair<std::uint32_t, std::optional<V>>> Lower::built_offset(const Source& src) {
    if (src.kind != Source::Kind::Built) return std::pair<std::uint32_t, std::optional<V>>{0, std::nullopt};
    const Address& address = src.address;
    std::optional<V> xv;
    if (address.dynamic) {
        LTRY(d, i32_of(*address.dynamic));
        xv = d;
    }
    if (auto bias = root_bias(address.param)) xv = xv ? s.m.bin(cur, Bin::Add, *xv, *bias) : *bias;
    return std::pair{address.offset, xv};
}

std::optional<V> Lower::root_bias(std::size_t param) {
    const auto& layout = x->native->layout;
    if (param >= layout.size()) return std::nullopt;
    const RootParam rp = layout[param];
    if (rp.root.kind != RK::Descriptor) return std::nullopt;
    std::optional<TK> kind;
    for (const auto& u : x->native->used) {
        if (u.user_data == rp.user_data) {
            kind = u.kind.kind;
            break;
        }
    }
    bool biased = false;
    if (kind == TK::Uav) biased = true;
    else if (kind == TK::Srv) biased = spill::is_spilled(*x->native);
    if (!biased) return std::nullopt;
    return host_word(root_other(USER_VIEW_BIAS), rp.slot, 0);
}

const UsedResource* Lower::used_kind(const Source& src) const {
    using K = Source::Kind;
    if (src.kind == K::Phi || src.kind == K::Select || src.kind == K::Lanes) {
        if (src.args.empty()) return nullptr;
        return used_kind(src.args.front());
    }
    if (src.kind == K::LanePhi) {
        for (std::size_t k = 0; k < src.args.size(); ++k) {
            if (k < src.present.size() && !src.present[k]) continue;
            if (auto u = used_kind(src.args[k])) return u;
        }
        return nullptr;
    }
    const auto& layout = x->native->layout;
    if (src.kind == K::Built) {
        if (src.address.param >= layout.size()) return nullptr;
        const auto& rp = layout[src.address.param];
        for (const auto& u : x->native->used) {
            if (u.root.kind == RK::Descriptor && u.user_data == rp.user_data) return &u;
        }
        return nullptr;
    }
    if (src.kind != K::Loaded && src.kind != K::Fetched) return nullptr;
    auto a = scalar.find(src.load);
    if (a == scalar.end()) return nullptr;
    if (a->second.param >= layout.size()) return nullptr;
    const auto& rp = layout[a->second.param];
    if (rp.root.kind != RK::Table) return nullptr;
    const std::uint32_t dword = a->second.offset / 4 + src.first;
    const UsedResource* best = nullptr;
    for (const auto& u : x->native->used) {
        if (u.root.kind == RK::Table && u.user_data == rp.user_data && u.table_offset_dwords <= dword) {
            if (!best || u.table_offset_dwords >= best->table_offset_dwords) best = &u;
        }
    }
    return best;
}

R<V> Lower::size_view_handle(Site site, std::uint8_t first, const Source& src, std::pair<std::uint32_t, std::uint32_t> props,
                             bool buffer) {
    const auto& loads = x->res->waterfall.loads;
    if (!buffer || std::ranges::find(loads, site) != loads.end()) return handle(site, src, false, props);
    LTRY(index0, heap_index(site, first, false));
    V index = listed(src, index0, false, props);
    return s.heap_handle(cur, index, false, true, props);
}

R<V> Lower::handle([[maybe_unused]] Site site, const Source& src, bool sampler, std::pair<std::uint32_t, std::uint32_t> props) {
    using K = Source::Kind;
    switch (src.kind) {
    case K::Loaded: {
        auto key = std::tuple{cur, src.load, src.first, sampler, props};
        if (auto it = handles.find(key); it != handles.end()) return it->second;
        LTRY(index0, heap_index(src.load, src.first, sampler));
        V index = listed(src, index0, sampler, props);
        const auto& loads = x->res->waterfall.loads;
        const bool per_lane = std::ranges::find(loads, src.load) != loads.end();
        V h = s.heap_handle(cur, index, sampler, per_lane, props);
        handles[key] = h;
        return h;
    }
    case K::Constant: {
        if (!sampler) return fail("a constant resource descriptor");
        if (src.constant.size() < 4) return fail("a sampler constant");
        std::array<std::uint32_t, 4> words{src.constant[0], src.constant[1], src.constant[2], src.constant[3]};
        const bool cmp = (props.first & 0x8000) != 0;
        const std::uint64_t cmps = s.cmp_samplers;
        std::optional<std::size_t> found;
        for (std::size_t n = 0; n < samplers.size(); ++n) {
            if (samplers[n] == words && (((cmps >> n) & 1) != 0) == cmp) {
                found = n;
                break;
            }
        }
        std::size_t n;
        if (found) {
            n = *found;
        } else {
            n = samplers.size();
            if (n >= 64) return fail("more than 64 immediate samplers");
            samplers.push_back(words);
            if (cmp) s.cmp_samplers |= 1ull << n;
        }
        return s.sampler_handle(cur, static_cast<std::uint32_t>(n));
    }
    case K::Built: {
        const auto& layout = x->native->layout;
        if (src.address.param >= layout.size()) return fail("a descriptor built around a table in the code");
        const RootParam rp = layout[src.address.param];
        std::optional<TK> kind;
        for (const auto& u : x->native->used) {
            if (u.user_data == rp.user_data) {
                kind = u.kind.kind;
                break;
            }
        }
        if (rp.root.kind == RK::Descriptor) {
            if ((kind == TK::Cbv || !kind) && props.first == 13) return s.root_cbv_handle(rp.slot);
            if (kind == TK::Srv && props.first == 11) return s.root_srv_handle(rp.slot);
            if (kind == TK::Uav && (props.first == 11 || props.first == 0x100b)) return s.root_uav_handle(rp.slot);
            if (kind == TK::Srv && props.first == 0x100b) return fail("a write through a root SRV");
        }
        return fail("a typed root view");
    }
    case K::Phi: {
        LTRY(per_lane, split_join(src));
        LTRY(phi0, descriptor_phi(src.block, src.args, sampler, 8));
        V phi = listed(src, phi0, sampler, props);
        return s.heap_handle(cur, phi, sampler, per_lane, props);
    }
    case K::Select: {
        LTRY(per_lane, split_join(src));
        LTRY(index0, select_index(src.value, src.args, sampler));
        V index = listed(src, index0, sampler, props);
        return s.heap_handle(cur, index, sampler, per_lane, props);
    }
    case K::Fetched:
    case K::Lanes:
    case K::LanePhi: {
        LTRY(index0, lane_heap_index(src, sampler));
        V index = listed(src, index0, sampler, props);
        return s.heap_handle(cur, index, sampler, true, props);
    }
    }
    return fail("a descriptor");
}

namespace {
void split_preds(const Program& p, const std::optional<std::vector<bool>>& whole, const Source& src, std::vector<std::size_t>& out) {
    if (src.kind == Source::Kind::Phi) {
        for (std::size_t q : p.blocks[src.block].preds) {
            if (!(whole && q < whole->size() && (*whole)[q])) out.push_back(q);
        }
        for (const auto& a : src.args) split_preds(p, whole, a, out);
    } else if (src.kind == Source::Kind::Select) {
        for (const auto& a : src.args) split_preds(p, whole, a, out);
    }
}
}  // namespace

R<bool> Lower::split_join(const Source& src) const {
    if (joined_alike(src)) return false;
    const bool widenable = std::holds_alternative<ComputeIo>(x->native->io) && !(x->native->wave64 && host_uses_wave32()) &&
                           !mode_on(Mode::LanePairs) && !mode_on(Mode::LocalWaves) && !host_is_amd() && whole_blocks.has_value();
    if (!widenable || mode_on(Mode::SplitJoins)) return true;
    std::vector<std::size_t> preds;
    split_preds(*x->p, whole_blocks, src, preds);
    for (std::size_t q : preds) need(q);
    return fail(LANE_MASK);
}

bool Lower::joined_alike(const Source& src) const {
    using K = Source::Kind;
    switch (src.kind) {
    case K::Phi: {
        for (std::size_t q : x->p->blocks[src.block].preds) {
            if (!(whole_blocks && q < whole_blocks->size() && (*whole_blocks)[q])) return false;
        }
        return std::ranges::all_of(src.args, [&](const Source& a) { return joined_alike(a); });
    }
    case K::Select: return std::ranges::all_of(src.args, [&](const Source& a) { return joined_alike(a); });
    case K::Fetched:
    case K::Lanes:
    case K::LanePhi: return false;
    default: return true;
    }
}

V Lower::listed(const Source& src, V index, bool sampler, std::pair<std::uint32_t, std::uint32_t> props) {
    if (sampler) return index;
    if (props != std::pair<std::uint32_t, std::uint32_t>{11, 0}) {
        note_slot(src);
        return index;
    }
    if (through_tables(src, false)) return std::get<1>(in_heap(index));
    return index;
}

bool Lower::read_as_numbers(Site site, const Inst& inst) const {
    const Program& p = *x->p;
    const Readers& r = readers;
    std::unordered_set<Value> values;
    std::vector<Value> work;
    for (const auto& w : inst.writes) {
        if (values.insert(w.second).second) work.push_back(w.second);
    }
    while (!work.empty()) {
        Value v = work.back();
        work.pop_back();
        if (auto it = r.phis.find(v); it != r.phis.end()) {
            for (Value phi : it->second) {
                if (values.insert(phi).second) work.push_back(phi);
            }
        }
    }
    const Set<Site>* takes = nullptr;
    if (auto it = r.taken.find(site); it != r.taken.end()) takes = &it->second;
    for (Value v : values) {
        auto it = r.insts.find(v);
        if (it == r.insts.end()) continue;
        for (const Site& bi : it->second) {
            if (takes && takes->contains(bi)) continue;
            const Inst& at = p.blocks[bi.first].insts[bi.second];
            auto operands = ir::operand_reads(p, at);
            for (const auto& rd : at.reads) {
                if (values.contains(rd.second) && std::ranges::find(operands, rd.first) != operands.end()) return true;
            }
        }
    }
    return false;
}

void Lower::note_slot(const Source& src) {
    const auto& layout = x->native->layout;
    const auto& loads = x->res->waterfall.loads;
    for (const Source* leaf : src.leaves()) {
        if (leaf->kind != Source::Kind::Loaded && leaf->kind != Source::Kind::Fetched) continue;
        auto a = scalar.find(leaf->load);
        if (a == scalar.end()) continue;
        if (a->second.param >= layout.size()) continue;
        const auto& rp = layout[a->second.param];
        if (rp.root.kind != RK::Table) continue;
        const bool fixed = leaf->kind == Source::Kind::Loaded && !a->second.dynamic && std::ranges::find(loads, leaf->load) == loads.end();
        const std::uint32_t entry = fixed ? (a->second.offset / 4 + leaf->first) / 8 : EVERY_ENTRY;
        slot_entries.insert({rp.slot, entry});
    }
}

std::tuple<V, V, V> Lower::in_heap(V entry) {
    const std::size_t c = cur;
    V zero = s.m.i32(0);
    V top = s.m.i32(31);
    V flag = s.m.bin(c, Bin::LShr, entry, top);
    V inh = s.m.cmp(c, pred::NE, flag, zero);
    V heap_view = s.m.i32(heap_view_slot());
    V slot = s.m.select(c, inh, heap_view, entry);
    V four = s.m.i32(4);
    V offset = s.m.bin(c, Bin::Shl, entry, four);
    return {inh, slot, offset};
}

namespace {
void walk_leaves(const Source& src, std::vector<const Source*>& leaves) {
    using K = Source::Kind;
    if (src.kind == K::Phi || src.kind == K::Select || src.kind == K::Lanes) {
        for (const auto& a : src.args) walk_leaves(a, leaves);
    } else if (src.kind == K::LanePhi) {
        for (std::size_t k = 0; k < src.args.size(); ++k) {
            if (k < src.present.size() && !src.present[k]) continue;
            walk_leaves(src.args[k], leaves);
        }
    } else {
        leaves.push_back(&src);
    }
}
}  // namespace

bool Lower::through_tables(const Source& src, bool all) const {
    std::vector<const Source*> leaves;
    walk_leaves(src, leaves);
    const auto& layout = x->native->layout;
    auto tabled = [&](const Source* leaf) {
        if (leaf->kind != Source::Kind::Loaded && leaf->kind != Source::Kind::Fetched) return false;
        auto a = scalar.find(leaf->load);
        if (a == scalar.end() || a->second.param >= layout.size()) return false;
        return layout[a->second.param].root.kind == RK::Table;
    };
    if (all) return !leaves.empty() && std::ranges::all_of(leaves, tabled);
    return std::ranges::any_of(leaves, tabled);
}

R<std::optional<std::pair<V, V>>> Lower::table_constants(const Source& src) {
    using K = Source::Kind;
    using Out = std::optional<std::pair<V, V>>;
    if (!through_tables(src, false)) return Out{};
    if (!through_tables(src, true)) return fail("a constant view chosen between a table's and another descriptor");
    V entry;
    bool per_lane;
    switch (src.kind) {
    case K::Loaded: {
        auto key = std::tuple{cur, src.load, src.first};
        if (auto it = constants.find(key); it != constants.end()) return Out{it->second};
        LTRY(e, heap_index(src.load, src.first, false));
        entry = e;
        const auto& loads = x->res->waterfall.loads;
        per_lane = std::ranges::find(loads, src.load) != loads.end();
        break;
    }
    case K::Phi: {
        LTRY(pl, split_join(src));
        LTRY(e, descriptor_phi(src.block, src.args, false, 8));
        entry = e, per_lane = pl;
        break;
    }
    case K::Select: {
        LTRY(pl, split_join(src));
        LTRY(e, select_index(src.value, src.args, false));
        entry = e, per_lane = pl;
        break;
    }
    case K::Fetched:
    case K::Lanes:
    case K::LanePhi: {
        LTRY(e, lane_heap_index(src, false));
        entry = e, per_lane = true;
        break;
    }
    default: return Out{};
    }
    const std::size_t c = cur;
    V zero = s.m.i32(0);
    auto [inh, slot, offset] = in_heap(entry);
    V at = s.m.select(c, inh, offset, zero);
    V h = s.heap_handle(c, slot, false, per_lane, {11, 0});
    if (src.kind == K::Loaded) constants[std::tuple{c, src.load, src.first}] = {h, at};
    return Out{std::pair{h, at}};
}

V Lower::constants_row(V h, V at, std::uint32_t row) {
    const std::size_t c = cur;
    V k = s.m.i32(row << 4);
    V byte = s.m.bin(c, Bin::Add, at, k);
    V iu = s.m.undef(s.t.i32);
    V mask = s.m.i8(15);
    V align = s.m.i32(4);
    return s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, byte, iu, mask, align});
}

V Lower::constants_dword(V h, V at, V a) {
    const std::size_t c = cur;
    V whole = s.m.i32(~3u);
    a = s.m.bin(c, Bin::And, a, whole);
    V byte = s.m.bin(c, Bin::Add, at, a);
    V iu = s.m.undef(s.t.i32);
    V mask = s.m.i8(1);
    V align = s.m.i32(4);
    V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, byte, iu, mask, align});
    V xv = s.m.extract(c, r, 0);
    return as_int(xv);
}

void Lower::note_constants(const Source& src, std::optional<std::uint32_t> end) {
    auto place = table_place(src);
    if (!place) return;
    auto& e = constant_reads[*place];
    if (end) e.first = std::max(e.first, *end);
    else e.second += 1;
}

R<V> Lower::select_index(Value scc, std::span<const Source> args, bool sampler) {
    if (args.size() != 2 || args[0].kind != Source::Kind::Loaded || args[1].kind != Source::Kind::Loaded) {
        return fail("a descriptor chosen by a condition");
    }
    LTRY(val, get(scc));
    if (val.kind != Val::Kind::Bit) return fail("SCC without a value");
    const V cond = val.v;
    LTRY(set_v, heap_index(args[0].load, args[0].first, sampler));
    LTRY(clear, heap_index(args[1].load, args[1].first, sampler));
    return s.m.select(cur, cond, set_v, clear);
}

R<V> Lower::descriptor_phi(std::size_t blk, std::span<const Source> args, bool sampler, std::uint32_t depth) {
    constexpr Why WHY = "a descriptor chosen by control flow";
    const Program& p = *x->p;
    std::vector<std::pair<V, std::size_t>> incoming;
    const auto& preds = p.blocks[blk].preds;
    for (std::size_t n = 0; n < std::min(preds.size(), args.size()); ++n) {
        const std::size_t q = preds[n];
        const Source& arg = args[n];
        if (!block[q]) continue;
        if (!tail[q]) return fail(WHY);
        std::size_t at = *tail[q];
        if (auto e = edges.find(std::pair{q, blk}); e != edges.end()) at = e->second;
        V index;
        if (arg.kind == Source::Kind::Loaded) {
            const std::size_t here = std::exchange(cur, at);
            auto r = heap_index(arg.load, arg.first, sampler);
            cur = here;
            if (!r) return std::unexpected(r.error());
            index = *r;
        } else if (arg.kind == Source::Kind::Phi && depth > 0) {
            LTRY(r, descriptor_phi(arg.block, arg.args, sampler, depth - 1));
            index = r;
        } else {
            return fail(WHY);
        }
        incoming.push_back({index, at});
    }
    if (!block[blk]) return fail(WHY);
    const std::size_t join = *block[blk];
    V phi = s.m.phi(join, s.t.i32);
    s.m.set_phi(phi, std::move(incoming));
    return phi;
}

R<std::optional<std::pair<std::vector<V>, V>>> Lower::chosen_samplers(Site site, const Source& src,
                                                                      std::pair<std::uint32_t, std::uint32_t> props) {
    constexpr Why WHY = "a descriptor chosen by control flow";
    using Out = std::optional<std::pair<std::vector<V>, V>>;
    if (src.kind != Source::Kind::Phi) return Out{};
    if (!by_hash::current_lowering().chosen_samplers ||
        !std::ranges::all_of(src.args, [](const Source& a) { return a.kind == Source::Kind::Constant && a.constant.size() >= 4; })) {
        return Out{};
    }
    const Program& p = *x->p;
    std::vector<const Source*> kinds;
    std::vector<V> hs;
    std::vector<std::pair<V, std::size_t>> incoming;
    const auto& preds = p.blocks[src.block].preds;
    for (std::size_t n = 0; n < std::min(preds.size(), src.args.size()); ++n) {
        const std::size_t q = preds[n];
        const Source& arg = src.args[n];
        if (!block[q]) continue;
        if (!tail[q]) return fail(WHY);
        std::size_t at = *tail[q];
        if (auto e = edges.find(std::pair{q, src.block}); e != edges.end()) at = e->second;
        std::size_t k = kinds.size();
        for (std::size_t j = 0; j < kinds.size(); ++j) {
            if (*kinds[j] == arg) {
                k = j;
                break;
            }
        }
        if (k == kinds.size()) {
            LTRY(h, handle(site, arg, true, props));
            hs.push_back(h);
            kinds.push_back(&arg);
            k = kinds.size() - 1;
        }
        incoming.push_back({s.m.i32(static_cast<std::uint32_t>(k)), at});
    }
    if (hs.empty()) return fail(WHY);
    if (!block[src.block]) return fail(WHY);
    const std::size_t join = *block[src.block];
    V phi = s.m.phi(join, s.t.i32);
    s.m.set_phi(phi, std::move(incoming));
    return Out{std::pair{std::move(hs), phi}};
}

R<std::optional<V>> Lower::slot_stride(const Source& src) {
    LTRY(word, slot_word(src));
    if (!word) return std::optional<V>{};
    V bits = s.m.i32(VIEW_STRIDE_BITS);
    return std::optional<V>{s.m.bin(cur, Bin::And, *word, bits)};
}

R<std::optional<std::pair<V, V>>> Lower::integer_view(const Source& src) {
    LTRY(word, slot_word(src));
    if (!word) return std::optional<std::pair<V, V>>{};
    const std::size_t c = cur;
    V zero = s.m.i32(0);
    std::array<V, 2> out{};
    const std::array<std::uint32_t, 2> bits{VIEW_INTEGER, VIEW_SIGNED};
    for (std::size_t k = 0; k < 2; ++k) {
        V bit = s.m.i32(bits[k]);
        V xv = s.m.bin(c, Bin::And, *word, bit);
        out[k] = s.m.cmp(c, pred::NE, xv, zero);
    }
    return std::optional<std::pair<V, V>>{std::pair{out[0], out[1]}};
}

R<std::optional<V>> Lower::slot_word(const Source& src) {
    if (src.kind != Source::Kind::Loaded) return std::optional<V>{};
    const auto& layout = x->native->layout;
    auto a = scalar.find(src.load);
    const bool heap = a != scalar.end() && a->second.param < layout.size() && layout[a->second.param].root.kind == RK::ResourceHeap;
    if (!heap) return std::optional<V>{};
    auto key = std::tuple{cur, src.load, src.first};
    if (auto it = strides.find(key); it != strides.end()) return std::optional<V>{it->second};
    const std::size_t c = cur;
    LTRY(slot0, heap_index(src.load, src.first, false));
    V last = s.m.i32(SLOT_STRIDES_COUNT - 1);
    Ty i32t = s.t.i32;
    V slot = s.op(c, "binary.i32", Attr::ReadNone, i32t, 40, std::array{slot0, last});
    V two = s.m.i32(2);
    V byte = s.m.bin(c, Bin::Shl, slot, two);
    V h = s.root_srv_handle(SLOT_STRIDES);
    V iu = s.m.undef(s.t.i32);
    V mask = s.m.i8(1);
    V align = s.m.i32(4);
    V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, byte, iu, mask, align});
    V f = s.m.extract(c, r, 0);
    V v = as_int(f);
    strides[key] = v;
    return std::optional<V>{v};
}

R<std::optional<V>> Lower::view_shift(const Source& src) {
    using K = Source::Kind;
    V index;
    switch (src.kind) {
    case K::Built:
    case K::Constant: return std::optional<V>{};
    case K::Loaded: {
        auto key = std::tuple{cur, src.load, src.first};
        if (auto it = shifts.find(key); it != shifts.end()) return std::optional<V>{it->second};
        LTRY(i0, heap_index(src.load, src.first, false));
        V v = listed_shift(src, i0);
        shifts[key] = v;
        return std::optional<V>{v};
    }
    case K::Phi: {
        LTRY(i0, descriptor_phi(src.block, src.args, false, 8));
        index = i0;
        break;
    }
    case K::Select: {
        LTRY(i0, select_index(src.value, src.args, false));
        index = i0;
        break;
    }
    default: {
        LTRY(i0, lane_heap_index(src, false));
        index = i0;
        break;
    }
    }
    return std::optional<V>{listed_shift(src, index)};
}

V Lower::listed_shift(const Source& src, V index) {
    if (!through_tables(src, false)) return shift_at(index);
    auto [inh, slot, offset] = in_heap(index);
    (void)slot;
    V shift = shift_at(index);
    return s.m.select(cur, inh, offset, shift);
}

V Lower::shift_at(V index) {
    const std::size_t c = cur;
    V last = s.m.i32(SLOT_STRIDES_COUNT - 1);
    Ty i32t = s.t.i32;
    V slot = s.op(c, "binary.i32", Attr::ReadNone, i32t, 40, std::array{index, last});
    V two = s.m.i32(2);
    V byte = s.m.bin(c, Bin::Shl, slot, two);
    V h = s.root_srv_handle(SLOT_SHIFTS);
    V iu = s.m.undef(s.t.i32);
    V mask = s.m.i8(1);
    V align = s.m.i32(4);
    V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, byte, iu, mask, align});
    V f = s.m.extract(c, r, 0);
    return as_int(f);
}

V Lower::shifted(V off, V shift) {
    const std::size_t c = cur;
    V biased = s.m.bin(c, Bin::Add, off, shift);
    V wrapped = s.m.cmp(c, pred::IULT, biased, shift);
    return s.m.select(c, wrapped, off, biased);
}

R<V> Lower::lane_heap_index(const Source& src, bool sampler) {
    using K = Source::Kind;
    switch (src.kind) {
    case K::Loaded: return heap_index(src.load, src.first, sampler);
    case K::Fetched: return fetched_index(src.load, src.first, sampler);
    case K::Lanes:
    case K::Select: {
        if (src.args.size() != 2) return fail("a descriptor chosen per lane");
        V cond;
        if (src.kind == K::Lanes) {
            auto m = x->st->masks.find(src.value);
            if (m == x->st->masks.end()) return fail("a descriptor chosen per lane by an untracked mask");
            LTRY(b, boolean(m->second, cur));
            cond = b;
        } else {
            LTRY(val, get(src.value));
            if (val.kind != Val::Kind::Bit) return fail("SCC without a value");
            cond = val.v;
        }
        LTRY(set_v, lane_heap_index(src.args[0], sampler));
        LTRY(clear, lane_heap_index(src.args[1], sampler));
        return s.m.select(cur, cond, set_v, clear);
    }
    case K::LanePhi: {
        if (!block[src.block]) return fail("a per-lane descriptor chosen by control flow");
        const std::size_t join = *block[src.block];
        std::vector<std::pair<V, std::size_t>> incoming;
        const auto& preds = x->p->blocks[src.block].preds;
        for (std::size_t n = 0; n < std::min(preds.size(), src.args.size()); ++n) {
            const std::size_t q = preds[n];
            if (!block[q]) continue;
            if (!tail[q]) return fail("a per-lane descriptor joined from a later block");
            std::size_t at = *tail[q];
            if (auto e = edges.find(std::pair{q, src.block}); e != edges.end()) at = e->second;
            V index;
            if (n >= src.present.size() || src.present[n]) {
                const std::size_t here = std::exchange(cur, at);
                auto r = lane_heap_index(src.args[n], sampler);
                cur = here;
                if (!r) return std::unexpected(r.error());
                index = *r;
            } else {
                index = s.m.i32(0);
            }
            incoming.push_back({index, at});
        }
        V phi = s.m.phi(join, s.t.i32);
        s.m.set_phi(phi, std::move(incoming));
        return phi;
    }
    default: return fail("a per-lane descriptor from neither a heap load nor a choice of them");
    }
}

namespace {
std::optional<RootType> heap_root(const NativeProgram& native, std::size_t param) {
    if (param >= native.layout.size()) return std::nullopt;
    RootType root = native.layout[param].root;
    if (root.kind == RK::Table || root.kind == RK::ResourceHeap || root.kind == RK::SamplerHeap) return root;
    return std::nullopt;
}
}  // namespace

R<V> Lower::fetched_index(Site load, std::uint8_t first, bool sampler) {
    constexpr Why WHY = "a per-lane descriptor load";
    auto ai = scalar.find(load);
    if (ai == scalar.end()) return fail("an untracked descriptor load");
    const Address a = ai->second;
    auto root = heap_root(*x->native, a.param);
    if (!root) return fail("a descriptor outside the heaps");
    const Inst& li = x->p->blocks[load.first].insts[load.second];
    const auto* fl = std::get_if<gfx10::fields::Flat>(&li.fields);
    if (!fl || !fl->addr || fl->addr->kind != Operand::Kind::Vector) return fail(WHY);
    const std::size_t c = cur;
    auto av = li.read(Reg::v(fl->addr->code));
    if (!av) return fail(WHY);
    LTRY(at0, i32_of(*av));
    V at = at0;
    if (fl->saddr && fl->saddr->kind == Operand::Kind::Scalar && fl->saddr->code != NULL_CODE) {
        auto bv = li.read(Reg::s(fl->saddr->code));
        if (!bv) return fail(WHY);
        LTRY(base, i32_of(*bv));
        at = s.m.bin(c, Bin::Add, base, at);
    }
    V k = s.m.i32(static_cast<std::uint32_t>(static_cast<std::int32_t>(fl->offset)) + 4u * first);
    at = s.m.bin(c, Bin::Add, at, k);
    return heap_slot(*root, at, sampler);
}

R<V> Lower::heap_index(Site load, std::uint8_t first, bool sampler) {
    auto ai = scalar.find(load);
    if (ai == scalar.end()) return fail("an untracked descriptor load");
    const Address a = ai->second;
    auto root = heap_root(*x->native, a.param);
    if (!root) return fail("a descriptor outside the heaps");
    const Inst& li = x->p->blocks[load.first].insts[load.second];
    const auto* sm = std::get_if<gfx10::fields::Smem>(&li.fields);
    if (!sm) return fail("a descriptor load");
    if (sm->base.kind != Operand::Kind::Scalar) return fail("a descriptor load");
    const std::size_t c = cur;
    auto bv = li.read(Reg::s(sm->base.code));
    if (!bv) return fail("a descriptor load");
    LTRY(addr0, i32_of(*bv));
    V addr = addr0;
    V k = s.m.i32(static_cast<std::uint32_t>(sm->offset) + 4u * first);
    addr = s.m.bin(c, Bin::Add, addr, k);
    if (!(sm->soffset.kind == Operand::Kind::Scalar && sm->soffset.code == NULL_CODE)) {
        LTRY(so, operand(li, sm->soffset));
        addr = s.m.bin(c, Bin::Add, addr, so);
    }
    return heap_slot(*root, addr, sampler);
}

V Lower::heap_slot(RootType root, V addr, bool sampler) {
    const std::size_t c = cur;
    V shift = s.m.i32(sampler ? 4 : 5);
    V index = s.m.bin(c, Bin::LShr, addr, shift);
    if (sampler) return index;
    Ty i32t = s.t.i32;
    if (root.kind == RK::Table) {
        V two = s.m.i32(2);
        V byte = s.m.bin(c, Bin::Shl, index, two);
        V h = s.root_srv_handle(SLOT_TABLES);
        V iu = s.m.undef(i32t);
        V mask = s.m.i8(1);
        V align = s.m.i32(4);
        V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, byte, iu, mask, align});
        V f = s.m.extract(c, r, 0);
        return as_int(f);
    }
    if (root.kind == RK::ResourceHeap) {
        const std::uint32_t limit = view_title_limit();
        if (limit == 0) return index;
        V end = s.m.i32(limit);
        return s.op(c, "binary.i32", Attr::ReadNone, i32t, 40, std::array{index, end});
    }
    return index;
}

}  // namespace larp::shader::emit::lower
