// Lower: scalar memory (constant buffers, descriptor data, the code's tables) and
// typed buffer formats.
#include <bit>
#include <numeric>

#include "emit/lower.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

using gfx10::NULL_CODE;

namespace {

std::optional<std::uint32_t> dword_count(std::string_view name, std::string_view prefix) {
    if (!name.starts_with(prefix)) return std::nullopt;
    auto rest = name.substr(prefix.size());
    if (rest == "") return 1;
    if (rest == "x2") return 2;
    if (rest == "x4") return 4;
    if (rest == "x8") return 8;
    if (rest == "x16") return 16;
    return std::nullopt;
}

bool is_kind(const UsedResource* u, ResourceType::Kind k) { return u && u->kind.kind == k; }

}  // namespace

R<void> Lower::smem(const Inst& inst, Site site) {
    const auto& f = std::get<gfx10::fields::Smem>(inst.fields);
    const std::string_view name = inst.name();
    if (auto it = scalar.find(site); it != scalar.end() && it->second.param == resource::CODE) return code_smem(inst, it->second);
    if (auto it = scalar.find(site); it != scalar.end() && it->second.param == resource::MEMORY) return memory_smem(inst);
    if (!name.starts_with("s_buffer_load_dword")) return descriptor_data(inst, site);
    auto count_o = dword_count(name, "s_buffer_load_dword");
    if (!count_o) return fail("a scalar buffer load");
    const std::uint32_t count = *count_o;
    if (!f.data || f.data->kind != Operand::Kind::Scalar) return fail("a scalar buffer load");
    const std::uint8_t code = f.data->code;
    auto di = descriptors.find(std::pair{site, false});
    if (di == descriptors.end()) return fail("an untracked descriptor");
    const Source& src = *di->second;
    const UsedResource* kind = used_kind(src);
    const std::size_t c = cur;
    LTRY(bo, built_offset(src));
    auto [base, extra] = bo;
    const std::uint32_t offset = static_cast<std::uint32_t>(f.offset) + base;
    V addr = s.m.i32(offset);
    if (extra) addr = s.m.bin(c, Bin::Add, addr, *extra);
    if (!(f.soffset.kind == Operand::Kind::Scalar && f.soffset.code == NULL_CODE)) {
        LTRY(so, operand(inst, f.soffset));
        addr = s.m.bin(c, Bin::Add, addr, so);
    }
    auto sreg = [&](std::uint32_t k) { return Reg::s(static_cast<std::uint8_t>(code + k)); };
    if (src.kind == Source::Kind::Built && src.address.param == resource::CODE) {
        for (std::uint32_t k = 0; k < count; ++k) {
            V off = s.m.i32(4 * k);
            V a = s.m.bin(c, Bin::Add, addr, off);
            LTRY(xv, code_dword(a));
            write(inst, sreg(k), xv, std::nullopt);
        }
        return {};
    }
    std::optional<V> picked;
    if (!kind) {
        LTRY(st, slot_stride(src));
        picked = st;
    }
    if (picked) {
        const V stride = *picked;
        V zero = s.m.i32(0);
        V is_buffer = s.m.cmp(cur, pred::NE, stride, zero);
        auto at = begin_guarded(is_buffer);
        LTRY(h, handle(site, src, false, {11, 0}));
        LTRY(shift, view_shift(src));
        std::vector<std::pair<V, V>> raw;
        for (std::uint32_t k = 0; k < count; ++k) {
            std::size_t b = cur;
            V off = s.m.i32(4 * k);
            V a = s.m.bin(b, Bin::Add, addr, off);
            if (shift) a = shifted(a, *shift);
            V mask = s.m.i8(1);
            V u = s.m.undef(s.t.i32);
            V al = s.m.i32(4);
            V r = s.op(b, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, a, u, mask, al});
            V xv = s.m.extract(b, r, 0);
            xv = as_int(xv);
            raw.push_back({xv, zero});
        }
        auto raw_v = end_guarded(at, raw);
        V other = s.m.cmp(cur, pred::EQ, stride, zero);
        auto at2 = begin_guarded(other);
        LTRY(h2, handle(site, src, false, {13, 0x10000}));
        std::vector<std::pair<V, V>> both;
        for (std::size_t k = 0; k < raw_v.size(); ++k) {
            std::size_t b = cur;
            V off = s.m.i32(4 * static_cast<std::uint32_t>(k));
            V a = s.m.bin(b, Bin::Add, addr, off);
            V xv = cbuffer_dword(h2, a);
            both.push_back({xv, raw_v[k]});
        }
        auto both_v = end_guarded(at2, both);
        for (std::size_t k = 0; k < both_v.size(); ++k) write(inst, sreg(static_cast<std::uint32_t>(k)), both_v[k], std::nullopt);
        return {};
    }
    if (is_kind(kind, ResourceType::Kind::Srv)) {
        LTRY(h, handle(site, src, false, {11, 0}));
        LTRY(shift, view_shift(src));
        for (std::uint32_t k = 0; k < count; ++k) {
            V off = s.m.i32(4 * k);
            V a = s.m.bin(c, Bin::Add, addr, off);
            if (shift) a = shifted(a, *shift);
            V mask = s.m.i8(1);
            V u = s.m.undef(s.t.i32);
            V al = s.m.i32(4);
            V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, a, u, mask, al});
            V xv = s.m.extract(c, r, 0);
            xv = as_int(xv);
            write(inst, sreg(k), xv, std::nullopt);
        }
        return {};
    }
    std::optional<std::uint32_t> constant;
    if (addr.is_const() && f.soffset.kind == Operand::Kind::Scalar && f.soffset.code == NULL_CODE && !extra) constant = offset;
    LTRY(tc, table_constants(src));
    if (tc) {
        auto [h, at] = *tc;
        std::optional<std::uint32_t> end;
        if (constant) {
            std::uint64_t e = std::uint64_t{*constant} + 4ull * count;
            end = static_cast<std::uint32_t>(std::min<std::uint64_t>(e, UINT32_MAX));
        }
        note_constants(src, end);
        std::unordered_map<std::uint32_t, V> rows;
        for (std::uint32_t k = 0; k < count; ++k) {
            V xv;
            if (constant) {
                std::uint32_t byte = *constant + 4 * k;
                V row;
                if (auto it = rows.find(byte >> 4); it != rows.end()) {
                    row = it->second;
                } else {
                    row = constants_row(h, at, byte >> 4);
                    rows[byte >> 4] = row;
                }
                xv = s.m.extract(c, row, (byte >> 2) & 3);
                xv = as_int(xv);
            } else {
                V off = s.m.i32(4 * k);
                V a = s.m.bin(c, Bin::Add, addr, off);
                xv = constants_dword(h, at, a);
            }
            write(inst, sreg(k), xv, std::nullopt);
        }
        return {};
    }
    LTRY(h, handle(site, src, false, {13, 0x10000}));
    std::unordered_map<std::uint32_t, V> rows;
    for (std::uint32_t k = 0; k < count; ++k) {
        V xv;
        if (constant) {
            std::uint32_t byte = *constant + 4 * k;
            V row;
            if (auto it = rows.find(byte >> 4); it != rows.end()) {
                row = it->second;
            } else {
                V ri = s.m.i32(byte >> 4);
                row = s.op(c, "cbufferLoadLegacy.i32", Attr::ReadOnly, s.t.cbuf_ret, 59, std::array{h, ri});
                rows[byte >> 4] = row;
            }
            xv = s.m.extract(c, row, (byte >> 2) & 3);
        } else {
            V off = s.m.i32(4 * k);
            V a = s.m.bin(c, Bin::Add, addr, off);
            xv = cbuffer_dword(h, a);
        }
        write(inst, sreg(k), xv, std::nullopt);
    }
    return {};
}

R<void> Lower::descriptor_data(const Inst& inst, Site site) {
    constexpr Why OTHER = "a descriptor's address or format read as data";
    const auto& f = std::get<gfx10::fields::Smem>(inst.fields);
    if (!f.data || f.data->kind != Operand::Kind::Scalar) return fail("a scalar memory read as data");
    const std::uint8_t code = f.data->code;
    auto count_o = dword_count(inst.name(), "s_load_dword");
    if (!count_o) return fail("a scalar memory read as data");
    const std::uint32_t count = *count_o;
    const Parts* xp = x;
    auto uses = [&](Site of) {
        std::vector<std::pair<Site, std::uint8_t>> out;
        for (const auto& d : xp->res->descriptors) {
            if (d.role != Role::Resource) continue;
            for (const Source* l : d.source.leaves()) {
                if (l->kind == Source::Kind::Loaded && l->load == of) {
                    out.push_back({d.site, l->first});
                    break;
                }
            }
        }
        return out;
    };
    auto by_scalar_load = [&](const std::pair<Site, std::uint8_t>& u) {
        return std::holds_alternative<gfx10::fields::Smem>(xp->p->blocks[u.first.first].insts[u.first.second].fields);
    };
    auto use_of = [&](Site of) -> std::optional<std::pair<Site, std::uint8_t>> {
        auto us = uses(of);
        for (const auto& u : us) {
            if (!by_scalar_load(u)) return u;
        }
        if (!us.empty()) return us.front();
        return std::nullopt;
    };
    std::optional<Address> address;
    if (auto it = scalar.find(site); it != scalar.end()) address = it->second;
    auto twin = [&]() -> std::optional<std::pair<Site, std::uint8_t>> {
        if (!address) return std::nullopt;
        for (const auto& [s2, b2] : xp->res->scalar) {
            if (s2 != site && b2 == *address && xp->p->blocks[s2.first].insts[s2.second].name() == inst.name()) {
                if (auto u = use_of(s2)) return u;
            }
        }
        return std::nullopt;
    };
    auto use_at = use_of(site);
    if (!use_at) use_at = twin();
    std::uint8_t first;
    Source src;
    std::pair<std::uint32_t, std::uint32_t> props;
    std::optional<std::uint32_t> image;
    bool uav;
    const UsedResource* used;
    if (use_at) {
        auto [at, fst] = *use_at;
        first = fst;
        src = Source::loaded(site, fst);
        used = used_kind(src);
        const Inst& ui = xp->p->blocks[at.first].insts[at.second];
        const std::string_view un = ui.name();
        uav = un.find("store") != std::string_view::npos || un.find("atomic") != std::string_view::npos ||
              is_kind(used, ResourceType::Kind::Uav);
        const std::uint32_t u = uav ? 0x1000 : 0;
        if (const auto* im = std::get_if<gfx10::fields::Image>(&ui.fields)) {
            if (un.starts_with("image_bvh")) {
                props = {11, 0};
            } else {
                std::uint32_t k;
                switch (im->dim) {
                case 0: k = 1; break;
                case 1: k = 2; break;
                case 2: k = 4; break;
                case 4: k = 6; break;
                case 5: k = 7; break;
                default: return fail("an image dimension (cube or MSAA)");
                }
                props = {k | u, 0x409};
                image = k;
            }
        } else if (std::holds_alternative<gfx10::fields::Buffer>(ui.fields)) {
            if (un.starts_with("buffer_load_format") || un.starts_with("buffer_store_format")) {
                const bool halves_ = half_place(src, ui).has_value();
                props = {10 | u, halves_ ? 0x405u : 0x409u};
            } else {
                props = {11 | u, 0};
            }
            if (is_kind(used, ResourceType::Kind::Cbv)) {
                for (const auto& w : inst.writes) stale.insert(w.second);
                return fail("a constant buffer's descriptor read as data");
            }
        } else if (std::holds_alternative<gfx10::fields::Smem>(ui.fields)) {
            if (is_kind(used, ResourceType::Kind::Srv)) {
                props = {11, 0};
            } else {
                for (const auto& w : inst.writes) stale.insert(w.second);
                return fail("a constant buffer's descriptor read as data");
            }
        } else {
            return fail("a scalar memory read as data");
        }
    } else if (const UsedResource* cv = counted_view(site, count)) {
        first = 0;
        src = Source::loaded(site, 0);
        props = {11, 0};
        uav = false;
        used = cv;
    } else {
        if (std::ranges::find(xp->res->lane_copied, site) != xp->res->lane_copied.end() && address) {
            for (std::uint32_t k = 0; k < count; ++k) {
                V xv = s.m.i32(address->offset / 4 + k);
                write(inst, Reg::s(static_cast<std::uint8_t>(code + k)), xv, std::nullopt);
            }
            return {};
        }
        bool sampler = false;
        for (const auto& d : xp->res->descriptors) {
            if (d.role != Role::Sampler) continue;
            for (const Source* l : d.source.leaves()) {
                if (l->kind == Source::Kind::Loaded && l->load == site) {
                    sampler = true;
                    break;
                }
            }
            if (sampler) break;
        }
        if (sampler) {
            for (const auto& w : inst.writes) stale.insert(w.second);
            return fail("a sampler's descriptor read as data");
        }
        if (count <= 4) {
            if (auto va = view_address(site)) {
                auto [lo, hi] = *va;
                for (std::uint32_t k = 0; k < count; ++k) {
                    Reg reg = Reg::s(static_cast<std::uint8_t>(code + k));
                    if (k == 0) {
                        write(inst, reg, lo, std::nullopt);
                    } else if (k == 1) {
                        write(inst, reg, hi, std::nullopt);
                    } else if (auto v = inst.write(reg)) {
                        vals[*v] = Val::missing(OTHER);
                        stale.insert(*v);
                    }
                }
                return {};
            }
        }
        src = Source::loaded(site, 0);
        used = used_kind(src);
        if (!mode_on(Mode::Measured) || count != 8 || (used && used->kind.kind != ResourceType::Kind::Srv)) return fail(ONLY_DATA);
        first = 0;
        props = {2, 0x409};
        image = 2;
        uav = false;
    }
    if (!read_as_numbers(site, inst)) {
        for (const auto& w : inst.writes) {
            vals[w.second] = Val::missing(OTHER);
            stale.insert(w.second);
        }
        return {};
    }
    note_slot(src);
    LTRY(h, size_view_handle(site, first, src, props, !image.has_value()));
    const std::size_t c = cur;
    Ty i32t = s.t.i32;
    Ty dims = s.m.named_struct("dx.types.Dimensions", {i32t, i32t, i32t, i32t});
    V mip = image && !uav ? s.m.i32(0) : s.m.undef(i32t);
    V d = s.op(c, "getDimensions", Attr::ReadOnly, dims, 72, std::array{h, mip});
    auto field = [&](std::uint32_t k) { return s.m.extract(c, d, k); };
    std::vector<std::pair<std::uint32_t, V>> words;
    if (image) {
        const std::uint32_t kind = *image;
        V one = s.m.i32(1);
        V w = field(0);
        V height, depth;
        if (kind == 1) {
            height = one, depth = one;
        } else if (kind == 2) {
            height = field(1), depth = one;
        } else if (kind == 6) {
            height = one, depth = field(1);
        } else {
            height = field(1);
            depth = field(2);
        }
        V levels = uav ? one : field(3);
        auto less = [&](V xv) { return s.m.bin(c, Bin::Sub, xv, one); };
        w = less(w);
        height = less(height);
        depth = less(depth);
        levels = less(levels);
        V k30 = s.m.i32(30);
        V k2 = s.m.i32(2);
        V k14 = s.m.i32(14);
        V k16 = s.m.i32(16);
        V mask = s.m.i32(0x3FFF);
        V d1 = s.m.bin(c, Bin::Shl, w, k30);
        V hi = s.m.bin(c, Bin::LShr, w, k2);
        hi = s.m.bin(c, Bin::And, hi, mask);
        V ht = s.m.bin(c, Bin::Shl, height, k14);
        V d2 = s.m.bin(c, Bin::Or, hi, ht);
        static constexpr std::uint32_t TY[] = {0, 8, 9, 0, 10, 0, 12, 13};
        V base = s.m.i32(0xFAC | TY[kind] << 28);
        V last = s.m.bin(c, Bin::Shl, levels, k16);
        V d3 = s.m.bin(c, Bin::Or, base, last);
        words = {{1, d1}, {2, d2}, {3, d3}, {4, depth}};
    } else {
        V n = field(0);
        if ((props.first & 0xFF) == 11) {
            LTRY(shift, view_shift(src));
            if (shift) {
                V most = s.op(c, "binary.i32", Attr::ReadNone, i32t, 39, std::array{n, *shift});
                n = s.m.bin(c, Bin::Sub, most, *shift);
            }
        }
        const std::uint32_t stride = used ? used->stride : 0;
        if ((props.first & 0xFF) == 11 && stride > 1) {
            V k = s.m.i32(stride);
            n = s.m.bin(c, Bin::UDiv, n, k);
        }
        words = {{2, n}};
        bool computed = false;
        for (std::uint8_t k = 0; k < 2; ++k) {
            auto v = inst.write(Reg::s(static_cast<std::uint8_t>(code + first + k)));
            if (v && computed_with(*v, 6)) {
                computed = true;
                break;
            }
        }
        if (first == 0 && computed) {
            if (auto va = view_address(site)) {
                words.push_back({0, va->first});
                words.push_back({1, va->second});
            }
        }
    }
    for (std::uint32_t k = 0; k < count; ++k) {
        const std::uint32_t rel = k - std::uint32_t{first};
        auto it = std::ranges::find_if(words, [&](const auto& w) { return w.first == rel; });
        Reg reg = Reg::s(static_cast<std::uint8_t>(code + k));
        if (it != words.end()) {
            write(inst, reg, it->second, std::nullopt);
        } else if (auto v = inst.write(reg)) {
            vals[*v] = Val::missing(OTHER);
            stale.insert(*v);
        }
    }
    return {};
}

R<void> Lower::code_smem(const Inst& inst, Address a) {
    const auto& f = std::get<gfx10::fields::Smem>(inst.fields);
    if (!f.data || f.data->kind != Operand::Kind::Scalar) return fail("a scalar load");
    const std::uint8_t code = f.data->code;
    auto count_o = dword_count(inst.name(), "s_load_dword");
    if (!count_o) return fail("a scalar load from the code");
    const std::uint32_t count = *count_o;
    const std::size_t c = cur;
    V addr = s.m.i32(a.offset);
    if (a.dynamic) {
        const Value value = *a.dynamic;
        LTRY(d0, i32_of(value));
        V d = d0;
        bool per_lane = false;
        if (auto db = def_block.find(value); db != def_block.end()) {
            for (const Inst& q : x->p->blocks[db->second].insts) {
                if (std::ranges::any_of(q.writes, [&](const auto& w) { return w.second == value && w.first.is_v(); })) {
                    per_lane = true;
                    break;
                }
            }
        }
        if (per_lane) {
            s.flags |= flags::WAVE_OPS;
            Ty i32t = s.t.i32;
            d = s.op(c, "waveReadLaneFirst.i32", Attr::NoUnwind, i32t, 118, std::array{d});
        }
        addr = s.m.bin(c, Bin::Add, addr, d);
    }
    for (std::uint32_t k = 0; k < count; ++k) {
        V off = s.m.i32(4 * k);
        V at = s.m.bin(c, Bin::Add, addr, off);
        LTRY(xv, code_dword(at));
        write(inst, Reg::s(static_cast<std::uint8_t>(code + k)), xv, std::nullopt);
    }
    return {};
}

V Lower::cbuffer_dword(V h, V a) {
    const std::size_t c = cur;
    V four = s.m.i32(4);
    V ri = s.m.bin(c, Bin::LShr, a, four);
    V r = s.op(c, "cbufferLoadLegacy.i32", Attr::ReadOnly, s.t.cbuf_ret, 59, std::array{h, ri});
    V two = s.m.i32(2);
    V three = s.m.i32(3);
    V comp = s.m.bin(c, Bin::LShr, a, two);
    comp = s.m.bin(c, Bin::And, comp, three);
    V xv = s.m.extract(c, r, 0);
    for (std::uint32_t j = 1; j < 4; ++j) {
        V e = s.m.extract(c, r, j);
        V jc = s.m.i32(j);
        V is = s.m.cmp(c, pred::EQ, comp, jc);
        xv = s.m.select(c, is, e, xv);
    }
    return xv;
}

R<std::vector<V>> Lower::format_load(V h, V off, std::uint8_t format, std::uint32_t channels) {
    auto bf = buffer_format(format);
    if (!bf) return fail("a buffer format");
    auto [bits, numeric] = *bf;
    const std::size_t c = cur;
    const std::uint32_t total = std::accumulate(bits.begin(), bits.end(), 0u);
    V u = s.m.undef(s.t.i32);
    V align = s.m.i32(4);
    auto load = [&](V at, std::uint32_t n) {
        V mask = s.m.i8(static_cast<std::uint8_t>((1u << n) - 1));
        V r = s.op(c, "rawBufferLoad.f32", Attr::ReadOnly, s.t.res_ret, 139, std::array{h, at, u, mask, align});
        std::vector<V> out;
        for (std::uint32_t k = 0; k < n; ++k) {
            V xv = s.m.extract(c, r, k);
            out.push_back(as_int(xv));
        }
        return out;
    };
    std::vector<V> words;
    if (total < 32) {
        V not3 = s.m.i32(~3u);
        V three = s.m.i32(3);
        V at = s.m.bin(c, Bin::And, off, not3);
        V w = load(at, 1)[0];
        V byte = s.m.bin(c, Bin::And, off, three);
        V sh = s.m.bin(c, Bin::Shl, byte, three);
        words = {s.m.bin(c, Bin::LShr, w, sh)};
    } else {
        words = load(off, total / 32);
    }
    std::vector<V> out;
    std::uint32_t at = 0;
    for (std::uint32_t w : bits) {
        V word = words[at / 32];
        V field;
        if (w == 32) {
            field = word;
        } else {
            V sh = s.m.i32(at % 32);
            V t = s.m.bin(c, Bin::LShr, word, sh);
            V m = s.m.i32((1u << w) - 1);
            field = s.m.bin(c, Bin::And, t, m);
        }
        at += w;
        auto sign_ext = [&]() {
            if (w == 32) return field;
            V k = s.m.i32(32 - w);
            V t = s.m.bin(c, Bin::Shl, field, k);
            return s.m.bin(c, Bin::AShr, t, k);
        };
        Ty f32t = s.t.f32;
        V xv;
        switch (numeric) {
        case Numeric::Unorm: {
            const std::uint64_t top = (1ull << w) - 1;
            V q;
            if (w <= 16) {
                V nq = norm_quotient(field, w);
                q = as_float(nq);
            } else {
                V fl = s.m.cast(c, Cast::UiToFp, field, f32t);
                V max = s.m.f32(std::bit_cast<std::uint32_t>(static_cast<float>(top)));
                q = s.m.bin(c, Bin::SDiv, fl, max);
            }
            V high = s.m.i32(static_cast<std::uint32_t>(top));
            V one = s.m.f32(std::bit_cast<std::uint32_t>(1.0f));
            V at_top = s.m.cmp(c, pred::EQ, field, high);
            q = s.m.select(c, at_top, one, q);
            xv = as_int(q);
            break;
        }
        case Numeric::Snorm: {
            V sv = sign_ext();
            const std::uint32_t top = (1u << (w - 1)) - 1;
            V q;
            if (w <= 17) {
                V zero = s.m.i32(0);
                V sign = s.m.i32(0x80000000u);
                V neg = s.m.cmp(c, pred::SLT, sv, zero);
                V minus = s.m.bin(c, Bin::Sub, zero, sv);
                V m = s.m.select(c, neg, minus, sv);
                V nq = norm_quotient(m, w - 1);
                sign = s.m.select(c, neg, sign, zero);
                nq = s.m.bin(c, Bin::Or, nq, sign);
                q = as_float(nq);
            } else {
                V fl = s.m.cast(c, Cast::SiToFp, sv, f32t);
                V max = s.m.f32(std::bit_cast<std::uint32_t>(static_cast<float>(top)));
                q = s.m.bin(c, Bin::SDiv, fl, max);
            }
            V high = s.m.i32(top);
            V one = s.m.f32(std::bit_cast<std::uint32_t>(1.0f));
            V at_top = s.m.cmp(c, pred::SGE, sv, high);
            q = s.m.select(c, at_top, one, q);
            V low = s.m.i32(0u - top);
            V minus_one = s.m.f32(std::bit_cast<std::uint32_t>(-1.0f));
            V at_bottom = s.m.cmp(c, pred::SLE, sv, low);
            q = s.m.select(c, at_bottom, minus_one, q);
            xv = as_int(q);
            break;
        }
        case Numeric::Uscaled: {
            V fl = s.m.cast(c, Cast::UiToFp, field, f32t);
            xv = as_int(fl);
            break;
        }
        case Numeric::Sscaled: {
            V sv = sign_ext();
            V fl = s.m.cast(c, Cast::SiToFp, sv, f32t);
            xv = as_int(fl);
            break;
        }
        case Numeric::Uint: xv = field; break;
        case Numeric::Sint: xv = sign_ext(); break;
        case Numeric::Float: {
            if (w == 32) {
                xv = field;
                break;
            }
            V hv = field;
            if (std::uint32_t k = half_shift(w); k != 0) {
                V sh = s.m.i32(k);
                hv = s.m.bin(c, Bin::Shl, field, sh);
            }
            V fl = s.op(c, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{hv});
            xv = as_int(fl);
            break;
        }
        }
        out.push_back(xv);
    }
    const std::uint32_t one = numeric == Numeric::Uint || numeric == Numeric::Sint ? 1u : std::bit_cast<std::uint32_t>(1.0f);
    for (std::uint32_t k = static_cast<std::uint32_t>(out.size()); k < channels; ++k) out.push_back(s.m.i32(k == 3 ? one : 0));
    out.resize(std::min<std::size_t>(out.size(), channels));
    return out;
}

V Lower::norm_quotient(V a, std::uint32_t w) {
    if (w == 11 || w == 12) return exact_norm(a, w);
    const std::size_t c = cur;
    const std::uint64_t d = (1ull << w) - 1;
    const std::uint64_t kk = (1ull << 32) / d, r = (1ull << 32) % d;
    auto k = [&](std::uint64_t v) { return s.m.i32(static_cast<std::uint32_t>(v)); };
    V one = k(1);
    V kv = k(kk);
    V q = s.m.bin(c, Bin::Mul, a, kv);
    if (r != 1) {
        V rv = k(r);
        V dv = k(d);
        V t = s.m.bin(c, Bin::Mul, a, rv);
        V more = s.m.bin(c, Bin::UDiv, t, dv);
        q = s.m.bin(c, Bin::Add, q, more);
    }
    V k8 = k(8);
    V top = s.m.bin(c, Bin::LShr, q, k8);
    top = s.m.cast(c, Cast::UiToFp, top, s.t.f32);
    top = as_int(top);
    V k23 = k(23);
    V e = s.m.bin(c, Bin::LShr, top, k23);
    V bias = k(127 + 15);
    V shift = s.m.bin(c, Bin::Sub, e, bias);
    V zero = k(0);
    V b24 = k(1u << 24);
    V fits = s.m.cmp(c, pred::IULT, q, b24);
    shift = s.m.select(c, fits, zero, shift);
    V up = s.m.bin(c, Bin::Shl, q, one);
    up = s.m.bin(c, Bin::LShr, up, shift);
    up = s.m.bin(c, Bin::And, up, one);
    V m = s.m.bin(c, Bin::LShr, q, shift);
    m = s.m.bin(c, Bin::Add, m, up);
    V fl = s.m.cast(c, Cast::UiToFp, m, s.t.f32);
    V b95 = k(127 - 32);
    V scale = s.m.bin(c, Bin::Add, shift, b95);
    scale = s.m.bin(c, Bin::Shl, scale, k23);
    scale = as_float(scale);
    fl = s.m.bin(c, Bin::Mul, fl, scale);
    return as_int(fl);
}

V Lower::exact_norm(V a, std::uint32_t w) {
    const std::size_t c = cur;
    const std::uint64_t d = (1ull << w) - 1;
    const std::uint64_t kk = (1ull << 32) / d, r = (1ull << 32) % d;
    auto k = [&](std::uint64_t v) { return s.m.i32(static_cast<std::uint32_t>(v)); };
    V one = k(1);
    V zero = k(0);
    V dv = k(d);
    V k8 = k(8);
    V kv = k(kk);
    V q = s.m.bin(c, Bin::Mul, a, kv);
    V rem = a;
    if (r != 1) {
        V rv = k(r);
        V t = s.m.bin(c, Bin::Mul, a, rv);
        V more = s.m.bin(c, Bin::UDiv, t, dv);
        q = s.m.bin(c, Bin::Add, q, more);
        rem = s.m.bin(c, Bin::URem, t, dv);
    }
    V bias = k(127 + 23 - 32);
    if (kk < (1ull << 24)) {
        V t = s.m.bin(c, Bin::Shl, rem, k8);
        V more = s.m.bin(c, Bin::UDiv, t, dv);
        V rest = s.m.bin(c, Bin::URem, t, dv);
        V wide = s.m.bin(c, Bin::Shl, q, k8);
        wide = s.m.bin(c, Bin::Or, wide, more);
        V limit = k(1u << 24);
        V small = s.m.cmp(c, pred::IULT, q, limit);
        q = s.m.select(c, small, wide, q);
        rem = s.m.select(c, small, rest, rem);
        V b40 = k(127 + 23 - 40);
        bias = s.m.select(c, small, b40, bias);
    }
    V shift = one;
    for (std::uint32_t bit = 25; bit < 32; ++bit) {
        V at = k(1ull << bit);
        V ge = s.m.cmp(c, pred::IUGE, q, at);
        V add = s.m.select(c, ge, one, zero);
        shift = s.m.bin(c, Bin::Add, shift, add);
    }
    V mant = s.m.bin(c, Bin::LShr, q, shift);
    V below = s.m.bin(c, Bin::Sub, shift, one);
    V half = s.m.bin(c, Bin::LShr, q, below);
    half = s.m.bin(c, Bin::And, half, one);
    V low = s.m.bin(c, Bin::Shl, one, below);
    low = s.m.bin(c, Bin::Sub, low, one);
    low = s.m.bin(c, Bin::And, q, low);
    V rest = s.m.bin(c, Bin::Or, low, rem);
    V sticky = s.m.cmp(c, pred::NE, rest, zero);
    V odd = s.m.bin(c, Bin::And, mant, one);
    V tie = s.m.select(c, sticky, one, odd);
    V up = s.m.bin(c, Bin::And, half, tie);
    mant = s.m.bin(c, Bin::Add, mant, up);
    V k24 = k(24);
    V carry = s.m.bin(c, Bin::LShr, mant, k24);
    mant = s.m.bin(c, Bin::LShr, mant, carry);
    V e = s.m.bin(c, Bin::Add, bias, shift);
    e = s.m.bin(c, Bin::Add, e, carry);
    V k23 = k(23);
    e = s.m.bin(c, Bin::Shl, e, k23);
    V fraction = k(0x7FFFFF);
    V m = s.m.bin(c, Bin::And, mant, fraction);
    V bitsv = s.m.bin(c, Bin::Or, e, m);
    V is_zero = s.m.cmp(c, pred::EQ, a, zero);
    return s.m.select(c, is_zero, zero, bitsv);
}

}  // namespace larp::shader::emit::lower
