// The free functions of the Rust `emit::lower` (see lower.hpp).
#include <algorithm>
#include <cassert>

#include "emit/lower.hpp"
#include "emit/regions.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

using gfx10::NULL_CODE;

std::uint32_t inline_f16(std::uint8_t c) {
    static constexpr std::uint32_t T[] = {0x3800, 0xB800, 0x3C00, 0xBC00, 0x4000, 0xC000, 0x4400, 0xC400, 0x3118};
    return T[c - 240];
}

std::optional<std::pair<std::span<const std::uint32_t>, Numeric>> buffer_format(std::uint8_t format) {
    using enum Numeric;
    static constexpr Numeric NORM[] = {Unorm, Snorm, Uscaled, Sscaled, Uint, Sint};
    static constexpr Numeric ALL[] = {Unorm, Snorm, Uscaled, Sscaled, Uint, Sint, Float};
    static constexpr Numeric WIDE[] = {Uint, Sint, Float};
    static constexpr std::uint32_t B8[] = {8}, B16[] = {16}, B8_8[] = {8, 8}, B32[] = {32}, B16_16[] = {16, 16},
                                   B11_11_10[] = {11, 11, 10}, B10_11_11[] = {10, 11, 11}, B2_10[] = {2, 10, 10, 10},
                                   B10_2[] = {10, 10, 10, 2}, B8x4[] = {8, 8, 8, 8}, B32_32[] = {32, 32},
                                   B16x4[] = {16, 16, 16, 16}, B32x3[] = {32, 32, 32}, B32x4[] = {32, 32, 32, 32};
    struct Family {
        std::span<const std::uint32_t> bits;
        std::span<const Numeric> numerics;
    };
    static const Family FAMILIES[14] = {
        {B8, NORM},      {B16, ALL},          {B8_8, NORM},       {B32, WIDE},       {B16_16, ALL},
        {B11_11_10, ALL}, {B10_11_11, ALL},   {B2_10, NORM},      {B10_2, NORM},     {B8x4, NORM},
        {B32_32, WIDE},  {B16x4, ALL},        {B32x3, WIDE},      {B32x4, WIDE},
    };
    if (format == 0) return std::nullopt;
    std::size_t n = format - 1u;
    for (const Family& f : FAMILIES) {
        if (n < f.numerics.size()) return std::pair{f.bits, f.numerics[n]};
        n -= f.numerics.size();
    }
    return std::nullopt;
}

std::uint32_t half_shift(std::uint32_t width) {
    assert(width == 10 || width == 11 || width == 16);
    return width == 16 ? 0 : 15 - width;
}

Readers Readers::of(const Program& p, const Resources& res) {
    Readers r;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (const auto& phi : block.phis) {
            for (Value a : phi.args) r.phis[a].push_back(phi.value);
        }
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            for (const auto& [_, v] : block.insts[i].reads) r.insts[v].push_back({b, i});
        }
    }
    for (const auto& d : res.descriptors) {
        for (const Source* leaf : d.source.leaves()) {
            if (leaf->kind == Source::Kind::Loaded || leaf->kind == Source::Kind::Fetched) r.taken[leaf->load].insert(d.site);
        }
    }
    return r;
}

std::optional<std::uint8_t> round16_after(const Inst& inst, std::optional<std::uint8_t> mode) {
    std::string_view name = inst.name();
    if (name == "s_round_mode") {
        if (const auto* s = std::get_if<gfx10::fields::Sopp>(&inst.fields)) return static_cast<std::uint8_t>(s->imm >> 2 & 3);
        return mode;
    }
    if (name == "s_setreg_imm32_b32" || name == "s_setreg_b32") {
        const auto* s = std::get_if<gfx10::fields::Sop>(&inst.fields);
        if (!s || !s->imm) return mode;
        std::uint32_t h = *s->imm;
        std::uint32_t id = h & 0x3F, off = h >> 6 & 0x1F, size = (h >> 11 & 0x1F) + 1;
        if (id != 1 || off >= 4 || off + size <= 2) return mode;
        if (!s->src.empty() && s->src[0].kind == Operand::Kind::Literal && off <= 2 && off + size >= 4) {
            return static_cast<std::uint8_t>(s->src[0].value >> (2 - off) & 3);
        }
        return std::nullopt;
    }
    return mode;
}

std::vector<std::optional<std::uint8_t>> round16(const Program& p) {
    std::vector<std::optional<std::optional<std::uint8_t>>> entry(p.blocks.size());
    entry[0] = std::optional<std::uint8_t>(std::uint8_t{0});
    auto order = ir::reverse_postorder(p.blocks);
    for (;;) {
        bool changed = false;
        for (std::size_t b : order) {
            if (!entry[b]) continue;
            std::optional<std::uint8_t> m = *entry[b];
            for (const auto& inst : p.blocks[b].insts) m = round16_after(inst, m);
            for (std::size_t s : p.blocks[b].exit.successors()) {
                std::optional<std::optional<std::uint8_t>> next;
                if (!entry[s]) {
                    next = m;
                } else if (*entry[s] == m) {
                    continue;
                } else {
                    next = std::optional<std::uint8_t>();
                }
                if (entry[s] != next) {
                    entry[s] = next;
                    changed = true;
                }
            }
        }
        if (!changed) {
            std::vector<std::optional<std::uint8_t>> out;
            out.reserve(entry.size());
            for (const auto& e : entry) out.push_back(e ? *e : std::nullopt);
            return out;
        }
    }
}

std::optional<std::vector<std::pair<std::size_t, std::size_t>>> scalar_escapes(const Program& p, const Structured& st) {
    auto is_mask = [&](Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    auto scalar = [&](Reg r, Value v) {
        switch (r.kind) {
        case Reg::Kind::S: return r.n != EXEC && r.n != EXEC + 1 && !is_mask(v);
        case Reg::Kind::Scc: return !st.scc_some.contains(v);
        default: return false;
        }
    };
    std::unordered_map<Value, std::size_t> def;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (const auto& phi : block.phis) {
            if (scalar(phi.reg, phi.value)) def[phi.value] = b;
        }
        for (const auto& inst : block.insts) {
            for (const auto& [r, w] : inst.writes) {
                if (scalar(r, w)) def[w] = b;
            }
        }
    }
    auto regions = lane_regions(st);
    if (!regions) return std::nullopt;
    std::vector<std::pair<std::size_t, std::size_t>> out;
    for (const auto& [_, region] : *regions) {
        auto inside = [&](std::size_t b) { return b < region.size() && region[b]; };
        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
            if (inside(b)) continue;
            const auto& block = p.blocks[b];
            for (const auto& phi : block.phis) {
                for (std::size_t q : block.preds) {
                    if (inside(q) && scalar(phi.reg, phi.value)) out.push_back({p.blocks[q].offset, block.offset});
                }
            }
            for (const auto& inst : block.insts) {
                for (const auto& [r_, v] : inst.reads) {
                    auto d = def.find(v);
                    if (d != def.end() && inside(d->second)) out.push_back({p.blocks[d->second].offset, block.offset});
                }
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::optional<std::vector<std::size_t>> branches_around(const Structured& st, const std::vector<std::size_t>& needs) {
    auto regions = lane_regions(st);
    if (!regions) return std::nullopt;
    std::vector<std::size_t> out;
    for (const auto& [d, region] : *regions) {
        if (std::ranges::any_of(needs, [&](std::size_t b) { return b < region.size() && region[b]; })) {
            if (d >= st.wave_any.size() || !st.wave_any[d]) return std::nullopt;
            out.push_back(d);
        }
    }
    return out;
}

std::optional<std::vector<std::size_t>> branches_around_of(const Program& p, const Structured& st, const Resources& res,
                                                           const std::vector<std::size_t>& needs) {
    if (by_hash::current_lowering().alike) {
        auto a = find_alike(p, st, res.waterfall.reads);
        if (!a) return std::nullopt;
        return a->branches_around(st, needs);
    }
    return branches_around(st, needs);
}

bool needs_every_lane(std::string_view what) {
    return what.ends_with("where not every lane runs") || what == MASK_ELSEWHERE;
}

namespace {
thread_local std::vector<std::size_t> NEEDS;
thread_local std::array<std::uint32_t, 2> LIVE_QUADS{};
}  // namespace

std::vector<std::size_t> take_needs() { return std::exchange(NEEDS, {}); }
void need(std::size_t block) {
    if (std::ranges::find(NEEDS, block) == NEEDS.end()) NEEDS.push_back(block);
}
std::array<std::uint32_t, 2> take_live_quads() { return std::exchange(LIVE_QUADS, {}); }
void add_live_quads(std::size_t k) { LIVE_QUADS[k] += 1; }
void reset_live_quads() { LIVE_QUADS = {}; }

std::unordered_set<Value> lane_uniform(const Program& p, const Structured& st, const std::vector<bool>& all) {
    auto is_mask = [&](Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    auto in_all = [&](std::size_t q) { return q < all.size() && all[q]; };
    std::unordered_set<Value> same;
    for (std::size_t b : ir::reverse_postorder(p.blocks)) {
        const auto& block = p.blocks[b];
        bool whole = std::ranges::all_of(block.preds, in_all);
        for (const auto& phi : block.phis) {
            if (phi.reg.is_v() && whole && std::ranges::all_of(phi.args, [&](Value a) { return same.contains(a); })) {
                same.insert(phi.value);
            }
        }
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const Inst& inst = block.insts[i];
            std::string_view name = inst.name();
            const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
            if (!v || v->dpp || v->sdwa || name.starts_with("v_mbcnt") || name.starts_with("v_cmpx") ||
                name.starts_with("v_div_fmas") || name.find("lane") != std::string_view::npos) {
                continue;
            }
            bool reads_dst = name == "v_fmac_f32" || name == "v_mac_f32" || name == "v_fmac_f16" || name == "v_mac_f16" ||
                             name == "v_swap_b32" || name == "v_swap_b16" || name.starts_with("v_dot");
            std::vector<Operand> ops = v->src;
            if (reads_dst && v->dst) ops.push_back(*v->dst);
            if (st.guards[b][i]) continue;
            bool alike = std::ranges::all_of(ops, [&](const Operand& op) {
                switch (op.kind) {
                case Operand::Kind::Vector: {
                    bool any = false;
                    for (const auto& [r, x] : inst.reads) {
                        if (r.is_v() && r.n >= op.code) {
                            any = true;
                            if (!same.contains(x)) return false;
                        }
                    }
                    return any;
                }
                case Operand::Kind::Scalar: {
                    if (op.code == NULL_CODE) return true;
                    unsigned end = std::min<unsigned>(255, unsigned{op.code} + op.dwords);
                    for (unsigned c = op.code; c < end; ++c) {
                        auto x = inst.read(Reg::s(static_cast<std::uint8_t>(c)));
                        if (x && is_mask(*x) && !same.contains(*x)) return false;
                    }
                    return true;
                }
                case Operand::Kind::Const: return !(op.code >= 251 && op.code <= 254);
                case Operand::Kind::Attr: return false;
                default: return true;
                }
            });
            if (alike) {
                for (const auto& [r, w] : inst.writes) {
                    if (r.kind != Reg::Kind::Scc) same.insert(w);
                }
            }
        }
    }
    return same;
}

MadeOf scalar_made(const Program& p, const Structured& st, const std::vector<bool>& all, const std::vector<Value>& per_lane) {
    static constexpr std::string_view PLAIN[] = {
        "v_mov_b32", "v_add_f32", "v_sub_f32", "v_subrev_f32", "v_mul_f32", "v_mul_legacy_f32",
        "v_rcp_f32", "v_rcp_iflag_f32", "v_rsq_f32", "v_sqrt_f32", "v_max_f32", "v_min_f32",
        "v_fma_f32", "v_mad_f32", "v_mad_legacy_f32", "v_cvt_f32_u32", "v_cvt_f32_i32",
        "v_cvt_u32_f32", "v_cvt_i32_f32", "v_add_nc_u32", "v_sub_nc_u32", "v_subrev_nc_u32",
        "v_mul_lo_u32", "v_mul_hi_u32", "v_lshlrev_b32", "v_lshrrev_b32", "v_ashrrev_i32",
        "v_and_b32", "v_or_b32", "v_xor_b32", "v_not_b32", "v_lshl_add_u32", "v_add3_u32",
        "v_min_u32", "v_max_u32", "v_floor_f32", "v_trunc_f32", "v_rndne_f32", "v_ceil_f32",
        "v_cvt_f32_f16", "v_cvt_f32_ubyte0", "v_cvt_f32_ubyte1", "v_cvt_f32_ubyte2",
        "v_cvt_f32_ubyte3", "v_fma_mix_f32",
    };
    using SiteV = std::pair<std::size_t, std::size_t>;
    const std::size_t n = p.blocks.size();
    auto is_mask = [&](Value v) { return st.masks.contains(v) || st.highs.contains(v); };
    auto scalar = [](Reg r) { return r.kind == Reg::Kind::Scc || (r.kind == Reg::Kind::S && r.n != EXEC && r.n != EXEC + 1); };
    std::unordered_set<Value> tainted(per_lane.begin(), per_lane.end());
    std::unordered_map<Value, std::size_t> def;
    for (std::size_t b = 0; b < n; ++b) {
        for (const auto& phi : p.blocks[b].phis) def[phi.value] = b;
        for (const auto& i : p.blocks[b].insts) {
            for (const auto& w : i.writes) def[w.second] = b;
        }
    }
    bool changed = !tainted.empty();
    while (changed) {
        changed = false;
        for (const auto& block : p.blocks) {
            for (const auto& phi : block.phis) {
                if (scalar(phi.reg) && std::ranges::any_of(phi.args, [&](Value a) { return tainted.contains(a); })) {
                    changed |= tainted.insert(phi.value).second;
                }
            }
            for (const auto& inst : block.insts) {
                if (std::ranges::any_of(inst.reads, [&](const auto& r) { return scalar(r.first) && tainted.contains(r.second); })) {
                    for (const auto& w : inst.writes) {
                        if (scalar(w.first)) changed |= tainted.insert(w.second).second;
                    }
                }
            }
        }
    }
    auto onward = [&](std::size_t from, const std::vector<SiteV>& walls) {
        std::vector<bool> seen(n, false);
        std::vector<std::size_t> stack;
        for (std::size_t s : p.blocks[from].exit.successors()) stack.push_back(s);
        while (!stack.empty()) {
            std::size_t x = stack.back();
            stack.pop_back();
            bool was = seen[x];
            seen[x] = true;
            if (!was && std::ranges::none_of(walls, [&](const SiteV& w) { return w.first == x; })) {
                for (std::size_t s : p.blocks[x].exit.successors()) stack.push_back(s);
            }
        }
        return seen;
    };
    structure::Bools bools = st.bools;
    auto covers = [&](const std::vector<SiteV>& sites, SiteV at) {
        std::optional<Bool> here = st.guards[at.first][at.second];
        return std::ranges::all_of(sites, [&](const SiteV& site) {
            auto [b, i] = site;
            std::optional<Bool> there = st.guards[b][i];
            if (!there) return true;
            Bool g = *there;
            if (there != here && !(here && bools.implies(*here, g)) && !bools.implies(st.reach[at.first], g)) return false;
            if (b == at.first && i < at.second) return true;
            std::vector<bool> after = onward(b, sites);
            for (const Atom& a : st.bools.support(g)) {
                for (Value v : a.values()) {
                    auto d = def.find(v);
                    if (d == def.end()) continue;
                    std::size_t dd = d->second;
                    bool ok = !after[dd] ||
                              !(dd == at.first || (std::ranges::none_of(sites, [&](const SiteV& w) { return w.first == dd; }) &&
                                                   onward(dd, sites)[at.first]));
                    if (!ok) return false;
                }
            }
            return true;
        });
    };
    std::vector<std::unordered_map<std::size_t, wave::Section>> sections;
    sections.reserve(n);
    for (std::size_t b = 0; b < n; ++b) sections.push_back(wave::sections(p, b));
    std::unordered_map<Value, std::vector<SiteV>> sites;
    MadeOf out;
    auto order = ir::reverse_postorder(p.blocks);
    changed = true;
    while (changed) {
        changed = false;
        for (std::size_t b : order) {
            const auto& block = p.blocks[b];
            for (const auto& phi : block.phis) {
                if (!phi.reg.is_v() || sites.contains(phi.value) ||
                    !std::ranges::all_of(block.preds, [&](std::size_t q) { return q < all.size() && all[q]; }) ||
                    !std::ranges::all_of(phi.args, [&](Value a) { return sites.contains(a); })) {
                    continue;
                }
                std::vector<SiteV> from;
                for (Value a : phi.args) {
                    const auto& s = sites.at(a);
                    from.insert(from.end(), s.begin(), s.end());
                }
                std::sort(from.begin(), from.end());
                from.erase(std::unique(from.begin(), from.end()), from.end());
                sites[phi.value] = std::move(from);
                out.makes.insert(phi.value);
                changed = true;
            }
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                const Inst& inst = block.insts[i];
                std::string_view name = inst.name();
                if (std::ranges::any_of(sections[b], [&](const auto& e) { return i > e.first && i < e.second.end; })) continue;
                auto made_at = [&](std::uint8_t reg) {
                    auto y = inst.read(Reg::v(reg));
                    if (!y) return false;
                    auto s = sites.find(*y);
                    return s != sites.end() && covers(s->second, {b, i});
                };
                if (name == "v_readfirstlane_b32") {
                    const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
                    if (v && !v->src.empty() && v->src[0].kind == Operand::Kind::Vector && made_at(v->src[0].code)) {
                        changed |= out.reads.insert({b, i}).second;
                    }
                    continue;
                }
                if (out.evals.contains(SiteV{b, i})) continue;
                if (std::ranges::any_of(inst.reads, [&](const auto& r) { return scalar(r.first) && (tainted.contains(r.second) || is_mask(r.second)); }) ||
                    std::ranges::any_of(inst.writes, [](const auto& w) { return !w.first.is_v(); }) || inst.writes.empty()) {
                    continue;
                }
                bool ok = false;
                if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
                    ok = std::ranges::find(PLAIN, name) != std::end(PLAIN) && !v->dpp && !v->sdwa && inst.writes.size() == 1 && v->dst &&
                         v->dst->kind == Operand::Kind::Vector && v->dst->dwords == 1 &&
                         std::ranges::all_of(v->src, [&](const Operand& op) {
                             switch (op.kind) {
                             case Operand::Kind::Vector: return op.dwords == 1 && made_at(op.code);
                             case Operand::Kind::Scalar:
                             case Operand::Kind::Const:
                             case Operand::Kind::Literal: return true;
                             default: return false;
                             }
                         });
                } else if (const auto* f = std::get_if<gfx10::fields::Buffer>(&inst.fields)) {
                    ok = name.starts_with("buffer_load_") && !f->lds && !f->tfe &&
                         (f->soffset.kind == Operand::Kind::Scalar || f->soffset.kind == Operand::Kind::Const);
                    if (ok && f->addr.kind == Operand::Kind::Vector && (f->offen || f->idxen)) {
                        for (std::uint8_t k = 0; k < f->addr.dwords && ok; ++k) ok = made_at(static_cast<std::uint8_t>(f->addr.code + k));
                    }
                } else if (const auto* img = std::get_if<gfx10::fields::Image>(&inst.fields)) {
                    ok = (name == "image_load" || name == "image_load_mip") &&
                         std::ranges::all_of(img->addr, [&](const Operand& op) {
                             if (op.kind != Operand::Kind::Vector) return false;
                             for (std::uint8_t k = 0; k < op.dwords; ++k) {
                                 if (!made_at(static_cast<std::uint8_t>(op.code + k))) return false;
                             }
                             return true;
                         });
                }
                if (ok) {
                    for (const auto& w : inst.writes) {
                        sites[w.second] = {SiteV{b, i}};
                        out.makes.insert(w.second);
                    }
                    out.evals.insert({b, i});
                    changed = true;
                }
            }
        }
    }
    return out;
}

namespace {

// What a register value holds, for wave_local.
struct WaveKind {
    enum class K : std::uint8_t { Plain, First, Total, Prefix, Base, Mixed };
    K k = K::Plain;
    wave::Op op = wave::Op::AddU;
    static WaveKind of(K k) { return {k, wave::Op::AddU}; }
    static WaveKind total(wave::Op op) { return {K::Total, op}; }
    friend bool operator==(const WaveKind& a, const WaveKind& b) { return a.k == b.k && (a.k != K::Total || a.op == b.op); }
};

}  // namespace

std::expected<void, std::pair<std::size_t, Why>> wave_local(const Program& p, const Structured& st) {
    using wave::Op;
    using wave::Shape;
    using K = WaveKind::K;
    constexpr Why FIRST = "a wave's first-lane number used as data";
    constexpr Why TOTAL = "a count or sum over the wave used as data";
    constexpr Why PREFIX = "a count or sum over the lanes below used without a reserved base";
    constexpr Why MIXED = "a value that depends on the wave on some paths only";
    constexpr Why EFFECT = "a write by the wave's first lane other than its reservation";
    const WaveKind Plain = WaveKind::of(K::Plain), Mixed = WaveKind::of(K::Mixed), Base = WaveKind::of(K::Base),
                   Prefix = WaveKind::of(K::Prefix), First = WaveKind::of(K::First);
    const bool lds_counter = by_hash::current_lowering().own_barriers.has_value();
    using Kinds = std::unordered_map<Value, WaveKind>;
    auto of = [&](const Kinds& kind, std::optional<Value> v) {
        if (!v) return Plain;
        auto it = kind.find(*v);
        return it == kind.end() ? Plain : it->second;
    };
    auto put = [&](Kinds& kind, Value v, WaveKind k) {
        if (k == Plain) {
            kind.erase(v);
        } else {
            kind[v] = k;
        }
    };
    auto wild = [](WaveKind k) { return k.k != K::Plain && k.k != K::Base; };
    auto why = [&](WaveKind k) {
        switch (k.k) {
        case K::First: return FIRST;
        case K::Total: return TOTAL;
        case K::Prefix: return PREFIX;
        default: return MIXED;
        }
    };
    auto first_mask = [&](const std::unordered_set<Value>& firsts, std::optional<Value> m) {
        if (!m) return false;
        auto b = st.masks.find(*m);
        if (b == st.masks.end()) return false;
        for (const Atom& a : st.bools.support(b->second)) {
            if (a.kind == Atom::Kind::Lane && firsts.contains(a.a)) return true;
        }
        return false;
    };
    auto step = [&](const Inst& inst, const Kinds& kind, std::unordered_set<Value>& firsts) -> R<std::pair<WaveKind, bool>> {
        std::string_view name = inst.name();
        auto val = [&](const Operand& op) -> std::optional<Value> {
            if (op.kind == Operand::Kind::Vector) return inst.read(Reg::v(op.code));
            if (op.kind == Operand::Kind::Scalar && op.code != NULL_CODE) return inst.read(Reg::s(op.code));
            return std::nullopt;
        };
        std::vector<Operand> ops;
        if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
            ops = v->src;
        } else if (const auto* s = std::get_if<gfx10::fields::Sop>(&inst.fields)) {
            ops = s->src;
            if ((name == "s_addk_i32" || name == "s_mulk_i32") && s->dst) ops.push_back(*s->dst);
        } else if (const auto* f = std::get_if<gfx10::fields::Buffer>(&inst.fields)) {
            if ((name.find("_atomic_") != std::string_view::npos || name.find("_store_") != std::string_view::npos) && f->data) {
                ops.push_back(*f->data);
            }
        } else if (const auto* d = std::get_if<gfx10::fields::Ds>(&inst.fields)) {
            if (name == "ds_add_rtn_u32" && lds_counter) ops = d->data;
        }
        std::vector<WaveKind> kinds;
        for (const auto& o : ops) kinds.push_back(of(kind, val(o)));
        std::vector<Value> named;
        for (const auto& o : ops) {
            if (auto v = val(o)) named.push_back(*v);
        }
        for (const auto& [r, v] : inst.reads) {
            bool kept = r.is_v() && std::ranges::any_of(inst.writes, [&](const auto& w) { return w.first == r; });
            if ((r.is_s() && (r.n == EXEC || r.n == EXEC + 1)) || kept || std::ranges::find(named, v) != named.end()) continue;
            WaveKind k = of(kind, v);
            if (wild(k)) return fail(why(k));
        }
        WaveKind w = Mixed;
        for (WaveKind k : kinds) {
            if (wild(k)) {
                w = k;
                break;
            }
        }
        auto sum = [](WaveKind k) { return k == WaveKind::total(Op::AddU); };
        auto is_mask = [&](const Operand& o) {
            auto v = val(o);
            return v && (st.masks.contains(*v) || st.highs.contains(*v));
        };
        auto any_wild = std::ranges::any_of(kinds, wild);
        auto is = [&](std::initializer_list<std::string_view> names) { return std::ranges::find(names, name) != names.end(); };
        bool reserved = false;
        WaveKind out;
        const std::size_t nk = kinds.size();
        if (is({"s_ff1_i32_b64", "s_ff1_i32_b32"}) && !ops.empty() && is_mask(ops[0])) {
            out = First;
        } else if (is({"s_bcnt1_i32_b64", "s_bcnt1_i32_b32"}) && !ops.empty() && is_mask(ops[0])) {
            out = WaveKind::total(Op::AddU);
        } else if (is({"v_mbcnt_lo_u32_b32", "v_mbcnt_hi_u32_b32"}) && nk == 2) {
            bool sc = ops[0].kind == Operand::Kind::Scalar;
            WaveKind b = kinds[1];
            if (b == Prefix || (sc && (b == Plain || b == Base))) {
                out = Prefix;
            } else if (!sc && (b == Plain || b == Base)) {
                out = Plain;
            } else {
                return fail(why(b));
            }
        } else if (!any_wild) {
            bool derives = std::holds_alternative<gfx10::Valu>(inst.fields) || std::holds_alternative<gfx10::fields::Sop>(inst.fields);
            out = derives && std::ranges::find(kinds, Base) != kinds.end() ? Base : Plain;
        } else if (is({"v_mov_b32", "s_mov_b32"}) && nk == 1) {
            out = kinds[0];
        } else if (is({"v_cmp_eq_i32", "v_cmp_eq_u32", "v_cmpx_eq_i32", "v_cmpx_eq_u32"}) && nk == 2) {
            const Operand* lane = nullptr;
            if (kinds[0] == First && !wild(kinds[1])) {
                lane = &ops[1];
            } else if (kinds[1] == First && !wild(kinds[0])) {
                lane = &ops[0];
            } else {
                return fail(why(w));
            }
            if (lane->kind != Operand::Kind::Vector) return fail(FIRST);
            std::optional<Value> mask;
            if (name.starts_with("v_cmpx")) {
                mask = inst.write(Reg::s(EXEC));
            } else if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
                if (v->dst && v->dst->kind == Operand::Kind::Scalar) mask = inst.write(Reg::s(v->dst->code));
            }
            if (mask) firsts.insert(*mask);
            out = Plain;
        } else if (is({"v_add_nc_u32", "s_add_i32"}) && nk == 2) {
            WaveKind a = kinds[0], b = kinds[1];
            if ((a == Prefix && b == Base) || (a == Base && b == Prefix)) {
                out = Base;
            } else if ((a == Prefix && (b == Plain || b == Prefix)) || (a == Plain && b == Prefix)) {
                out = Prefix;
            } else if (sum(a) && sum(b)) {
                out = a;
            } else {
                return fail(why(w));
            }
        } else if (is({"v_sub_nc_u32", "s_sub_i32"}) && nk == 2) {
            WaveKind a = kinds[0], b = kinds[1];
            if (a == Base && b == Prefix) {
                out = Base;
            } else if (a == Prefix && b == Plain) {
                out = Prefix;
            } else if (a == Plain && sum(b) && ops[0] == Operand::constant(128)) {
                out = b;
            } else {
                return fail(why(w));
            }
        } else if (is({"s_mul_i32", "v_mul_lo_u32", "v_mul_u32_u24"}) && nk == 2) {
            WaveKind a = kinds[0], b = kinds[1];
            auto ok = [&](WaveKind x) { return sum(x) || x == Prefix; };
            if (b == Plain && ok(a)) {
                out = a;
            } else if (a == Plain && ok(b)) {
                out = b;
            } else {
                return fail(why(w));
            }
        } else if (name == "s_lshl_b32" && nk == 2 && kinds[1] == Plain && (sum(kinds[0]) || kinds[0] == Prefix)) {
            out = kinds[0];
        } else if (name == "v_lshlrev_b32" && nk == 2 && kinds[0] == Plain && (sum(kinds[1]) || kinds[1] == Prefix)) {
            out = kinds[1];
        } else if (name == "v_lshl_add_u32" && nk == 3 && kinds[0] == Prefix && kinds[1] == Plain && !wild(kinds[2])) {
            out = kinds[2] == Base ? Base : Prefix;
        } else if (name == "v_mad_u32_u24" && nk == 3 &&
                   ((kinds[0] == Prefix && kinds[1] == Plain) || (kinds[0] == Plain && kinds[1] == Prefix)) && !wild(kinds[2])) {
            out = kinds[2] == Base ? Base : Prefix;
        } else if (name == "ds_add_rtn_u32" && nk == 1 && kinds[0] == WaveKind::total(Op::AddU) && lds_counter) {
            if (!first_mask(firsts, inst.read(Reg::s(EXEC)))) return fail(TOTAL);
            reserved = true;
            out = Base;
        } else if (nk == 1 && kinds[0].k == K::Total && name.find("_atomic_") != std::string_view::npos) {
            std::string_view want;
            switch (kinds[0].op) {
            case Op::AddU: want = "buffer_atomic_add"; break;
            case Op::MinU: want = "buffer_atomic_umin"; break;
            case Op::MaxU: want = "buffer_atomic_umax"; break;
            case Op::MinI: want = "buffer_atomic_smin"; break;
            case Op::MaxI: want = "buffer_atomic_smax"; break;
            case Op::Or: want = "buffer_atomic_or"; break;
            case Op::And: want = "buffer_atomic_and"; break;
            case Op::Xor: want = "buffer_atomic_xor"; break;
            default: want = ""; break;
            }
            if (name != want || !first_mask(firsts, inst.read(Reg::s(EXEC)))) return fail(TOTAL);
            reserved = true;
            out = Base;
        } else {
            return fail(why(w));
        }
        return std::pair{out, reserved};
    };
    std::vector<std::unordered_map<std::size_t, wave::Section>> sections;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) sections.push_back(wave::sections(p, b));
    auto order = ir::reverse_postorder(p.blocks);
    using Err = std::pair<std::size_t, Why>;
    auto pass = [&](Kinds& kind, std::unordered_set<Value>& firsts, bool check) -> std::expected<void, Err> {
        std::unordered_map<Value, std::pair<std::size_t, Bool>> own;
        for (std::size_t b : order) {
            const auto& block = p.blocks[b];
            for (const auto& phi : block.phis) {
                WaveKind k = Plain;
                for (std::size_t n = 0; n < phi.args.size(); ++n) {
                    WaveKind x = of(kind, phi.args[n]);
                    if (n == 0) {
                        k = x;
                    } else if (k == x) {
                    } else if (k == Plain && (x == Base || x == Prefix)) {
                        k = x;
                    } else if ((k == Base || k == Prefix) && x == Plain) {
                    } else {
                        k = Mixed;
                    }
                }
                put(kind, phi.value, k);
            }
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                const Inst& inst = block.insts[i];
                const wave::Section* sec = nullptr;
                for (const auto& [s, se] : sections[b]) {
                    if (i > s && i < se.end) {
                        sec = &se;
                        break;
                    }
                }
                if (sec) {
                    for (const auto& [_, w] : inst.writes) {
                        WaveKind k = Mixed;
                        auto sh = sec->shapes.find(w);
                        if (sh != sec->shapes.end()) {
                            const Shape& s = sh->second;
                            switch (s.kind) {
                            case Shape::Kind::K: k = Plain; break;
                            case Shape::Kind::Value: k = of(kind, s.a); break;
                            case Shape::Kind::Masked: k = of(kind, s.a); break;
                            case Shape::Kind::Active: {
                                WaveKind src = of(kind, s.a);
                                if (src == Plain || src == Base) {
                                    k = WaveKind::total(s.op);
                                } else if (src.k == K::Total && src.op == s.op && first_mask(firsts, s.b)) {
                                    k = WaveKind::total(s.op);
                                } else {
                                    k = Mixed;
                                }
                                break;
                            }
                            case Shape::Kind::Prefix: {
                                if (s.op != Op::AddU) break;
                                WaveKind src = of(kind, s.a);
                                if (src == Plain || src == Base) {
                                    k = Prefix;
                                } else if (src == WaveKind::total(Op::AddU) && first_mask(firsts, s.b)) {
                                    k = Prefix;
                                }
                                break;
                            }
                            default: break;
                            }
                        }
                        put(kind, w, k);
                    }
                    continue;
                }
                std::string_view name = inst.name();
                if (name.starts_with("s_cbranch")) continue;
                std::vector<Value> held;
                if (auto g = st.guards[b][i]) {
                    for (const auto& r : inst.reads) {
                        auto o = own.find(r.second);
                        auto kk = kind.find(r.second);
                        if (o != own.end() && o->second == std::pair{b, *g} && kk != kind.end() && kk->second == Mixed) {
                            held.push_back(r.second);
                        }
                    }
                }
                for (Value v : held) kind.erase(v);
                auto stepped = step(inst, kind, firsts);
                for (Value v : held) kind[v] = Mixed;
                WaveKind k = Mixed;
                bool reserved = false;
                if (stepped) {
                    std::tie(k, reserved) = *stepped;
                } else if (check) {
                    return std::unexpected(Err{inst.machine.offset, stepped.error()});
                }
                bool effect = std::holds_alternative<gfx10::fields::Exp>(inst.fields) ||
                              (std::holds_alternative<gfx10::fields::Flat>(inst.fields) && !name.starts_with("global_load_")) ||
                              name.find("store") != std::string_view::npos || name.find("atomic") != std::string_view::npos ||
                              (std::holds_alternative<gfx10::fields::Ds>(inst.fields) &&
                               !(name.starts_with("ds_read") || name.starts_with("ds_swizzle") || name.find("permute") != std::string_view::npos));
                if (check && effect && !reserved && first_mask(firsts, inst.read(Reg::s(EXEC)))) {
                    return std::unexpected(Err{inst.machine.offset, EFFECT});
                }
                auto guard = st.guards[b][i];
                for (const auto& [r, w] : inst.writes) {
                    WaveKind kw = k;
                    if (r.kind == Reg::Kind::Scc && !name.starts_with("s_bcnt1")) kw = wild(k) ? Mixed : Plain;
                    if (guard && r.is_v() && kw == Plain) {
                        auto old = inst.read(r);
                        WaveKind was = of(kind, old);
                        if (was == First || was.k == K::Total || was == Prefix || (was == Mixed && old && own.contains(*old))) {
                            kw = Mixed;
                            own[w] = {b, *guard};
                        }
                    }
                    put(kind, w, kw);
                }
            }
            if (check && !block.insts.empty()) {
                const Inst& last = block.insts.back();
                auto scc = last.read(Reg::scc());
                if (last.name().starts_with("s_cbranch_scc") && scc && wild(of(kind, *scc))) {
                    const LaneExit& e = st.exits[b];
                    bool own_bit = false;
                    if (e.kind == LaneExit::Kind::Branch) {
                        own_bit = std::ranges::none_of(st.bools.support(e.when), [&](const Atom& a) {
                            return a.kind == Atom::Kind::Uniform && a.a == *scc;
                        });
                    }
                    if (!own_bit) return std::unexpected(Err{last.machine.offset, TOTAL});
                }
            }
        }
        return {};
    };
    Kinds kind;
    std::unordered_set<Value> firsts;
    bool settled = false;
    for (int round = 0; round < 16; ++round) {
        Kinds before = kind;
        std::size_t before_firsts = firsts.size();
        LTRY_DO(pass(kind, firsts, false));
        if (before == kind && before_firsts == firsts.size()) {
            settled = true;
            break;
        }
    }
    if (!settled) return std::unexpected(Err{0, MIXED});
    return pass(kind, firsts, true);
}

namespace {

std::vector<std::size_t> lane_succ(const Structured& st, std::size_t b) {
    const LaneExit& e = st.exits[b];
    switch (e.kind) {
    case LaneExit::Kind::Jump: return {e.taken};
    case LaneExit::Kind::Branch: return {e.taken, e.not_taken};
    default: return {};
    }
}

std::size_t find_root(std::vector<std::size_t>& region, std::size_t b) {
    while (region[b] != b) {
        region[b] = region[region[b]];
        b = region[b];
    }
    return b;
}

std::pair<std::vector<Atom>, std::vector<Atom>> half_atoms(const Program& p, Value lane) {
    std::vector<Atom> lower, upper;
    for (const auto& block : p.blocks) {
        for (const Inst& inst : block.insts) {
            const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
            if (!v) continue;
            std::string_view name = inst.name();
            std::string_view rest;
            if (name.starts_with("v_cmpx_")) {
                rest = name.substr(7);
            } else if (name.starts_with("v_cmp_")) {
                rest = name.substr(6);
            } else {
                continue;
            }
            std::string_view test;
            if (rest.ends_with("_u32") || rest.ends_with("_i32")) {
                test = rest.substr(0, rest.size() - 4);
            } else {
                continue;
            }
            if (v->dpp || v->sdwa) continue;
            auto k = [](const Operand& o) -> std::optional<std::uint32_t> {
                if (o.kind == Operand::Kind::Const) {
                    auto c = resource::inline_constant(o.code);
                    if (c && *c < 64) return c;
                    return std::nullopt;
                }
                if (o.kind == Operand::Kind::Literal && o.value < 64) return o.value;
                return std::nullopt;
            };
            auto is_lane = [&](const Operand& o) { return o.kind == Operand::Kind::Vector && inst.read(Reg::v(o.code)) == lane; };
            std::string_view t;
            std::uint32_t kk = 0;
            if (v->src.size() == 2 && is_lane(v->src[1])) {
                auto c = k(v->src[0]);
                if (!c) continue;
                if (test == "gt") {
                    t = "lt";
                } else if (test == "lt") {
                    t = "gt";
                } else if (test == "ge") {
                    t = "le";
                } else if (test == "le") {
                    t = "ge";
                } else if (test == "eq") {
                    t = "eq";
                } else {
                    continue;
                }
                kk = *c;
            } else if (v->src.size() == 2 && is_lane(v->src[0])) {
                auto c = k(v->src[1]);
                if (!c) continue;
                t = test;
                kk = *c;
            } else {
                continue;
            }
            bool low;
            if (t == "lt" && kk <= 32) {
                low = true;
            } else if (t == "le" && kk <= 31) {
                low = true;
            } else if (t == "eq") {
                low = kk <= 31;
            } else if (t == "gt" && kk >= 31) {
                low = false;
            } else if (t == "ge" && kk >= 32) {
                low = false;
            } else {
                continue;
            }
            for (const auto& w : inst.writes) {
                if (w.first.is_s()) (low ? lower : upper).push_back(Atom::lane(w.second));
            }
        }
    }
    return {lower, upper};
}

bool holds_only_with(const Structured& st, Bool b, const Atom& a, Map<std::pair<Bool, Atom>, bool>& memo) {
    if (b == Bool::FALSE) return true;
    if (auto it = memo.find(std::pair{b, a}); it != memo.end()) return it->second;
    bool r;
    auto node = st.bools.node(b);
    if (!node) {
        r = false;
    } else if (node->atom == a) {
        r = node->lo == Bool::FALSE;
    } else {
        r = holds_only_with(st, node->lo, a, memo) && holds_only_with(st, node->hi, a, memo);
    }
    memo[std::pair{b, a}] = r;
    return r;
}

LdsUse lds_use(const Inst& inst) {
    std::string_view name = inst.name();
    if (std::holds_alternative<gfx10::fields::Ds>(inst.fields)) {
        if (name.starts_with("ds_swizzle") || name.find("permute") != std::string_view::npos) return LdsUse::None;
        if (name.starts_with("ds_read")) return LdsUse::Read;
        return LdsUse::Write;
    }
    if (const auto* f = std::get_if<gfx10::fields::Buffer>(&inst.fields); f && f->lds) return LdsUse::Write;
    if (const auto* f = std::get_if<gfx10::fields::Flat>(&inst.fields); f && f->lds) return LdsUse::Write;
    if (std::holds_alternative<gfx10::fields::Sopp>(inst.fields) && name == "s_barrier") return LdsUse::Barrier;
    return LdsUse::None;
}

}  // namespace

std::optional<std::vector<Meetings>> lds_meetings(const Program& p, const Structured& st, const std::vector<bool>& all,
                                                  std::optional<Value> lane) {
    const std::size_t n = st.exits.size();
    std::vector<std::size_t> region(n);
    for (std::size_t b = 0; b < n; ++b) region[b] = b;
    for (std::size_t b = 0; b < n; ++b) {
        for (std::size_t t : lane_succ(st, b)) {
            if (!all[b] && !all[t]) {
                std::size_t x = find_root(region, b), y = find_root(region, t);
                region[x] = y;
            }
        }
    }
    std::vector<bool> reads(n, false), writes(n, false);
    for (std::size_t b = 0; b < std::min(n, p.blocks.size()); ++b) {
        if (all[b]) continue;
        std::size_t r = find_root(region, b);
        for (const Inst& i : p.blocks[b].insts) {
            std::string_view name = i.name();
            if (!std::holds_alternative<gfx10::fields::Ds>(i.fields) || name.starts_with("ds_swizzle") ||
                name.find("permute") != std::string_view::npos) {
                continue;
            }
            if (name.starts_with("ds_read")) {
                reads[r] = true;
            } else {
                writes[r] = true;
            }
        }
    }
    std::optional<std::pair<std::vector<Atom>, std::vector<Atom>>> halves;
    if (lane) halves = half_atoms(p, *lane);
    Map<std::pair<Bool, Atom>, bool> memo;
    for (std::size_t r = 0; r < n; ++r) {
        if (!(reads[r] && writes[r])) continue;
        std::vector<std::size_t> blocks;
        for (std::size_t b = 0; b < n; ++b) {
            if (!all[b] && find_root(region, b) == r) blocks.push_back(b);
        }
        bool one_half = false;
        if (blocks.size() == 1 && halves) {
            std::size_t b = blocks[0];
            bool skipped = false;
            const auto& preds = p.blocks[b].preds;
            if (preds.size() == 1 && st.exits[b].kind == LaneExit::Kind::Jump) {
                std::size_t d = preds[0], j = st.exits[b].taken;
                auto s = lane_succ(st, d);
                skipped = all[d] && all[j] && std::ranges::find(s, j) != s.end();
            }
            auto only = [&](const std::vector<Atom>& atoms) {
                return std::ranges::any_of(atoms, [&](const Atom& a) { return holds_only_with(st, st.reach[b], a, memo); });
            };
            one_half = skipped && (only(halves->first) || only(halves->second));
        }
        if (!one_half) return std::nullopt;
    }
    std::vector<Meetings> meet(n);
    for (std::size_t b = 0; b < n; ++b) {
        for (std::size_t t : lane_succ(st, b)) {
            if (all[b] && !all[t]) {
                std::size_t r = find_root(region, t);
                meet[b].exit = meet[b].exit || reads[r] || writes[r];
                meet[b].exit_writes = meet[b].exit_writes || writes[r];
            } else if (!all[b] && all[t]) {
                std::size_t r = find_root(region, b);
                meet[t].start = meet[t].start || reads[r] || writes[r];
            }
        }
    }
    return meet;
}

LdsLeft lds_left_out(const Program& p, const Structured& st, const std::vector<bool>& all, const std::vector<Meetings>* meet) {
    const std::size_t n = std::min({p.blocks.size(), st.exits.size(), all.size()});
    auto meet_at = [&](std::size_t b) { return meet && b < meet->size() ? (*meet)[b] : Meetings{}; };
    auto own = [&](std::size_t b) { return meet == nullptr || all[b]; };
    std::vector<std::unordered_set<std::size_t>> inside(n);
    for (std::size_t b = 0; b < n; ++b) {
        for (const auto& [start, sec] : wave::sections(p, b)) {
            for (std::size_t i = start + 1; i < sec.end; ++i) inside[b].insert(i);
        }
    }
    auto walk = [&](std::size_t b, bool dirty, LdsLeft* left) {
        Meetings m = meet_at(b);
        if (m.start) {
            if (!dirty && left) left->start[b] = true;
            dirty = false;
        }
        const auto& insts = p.blocks[b].insts;
        for (std::size_t i = 0; i < insts.size(); ++i) {
            bool lowered = !inside[b].contains(i);
            switch (lds_use(insts[i])) {
            case LdsUse::Write: dirty = true; break;
            case LdsUse::Read:
                if (lowered && own(b)) {
                    if (!dirty && left) left->reads.insert({b, i});
                    dirty = false;
                }
                break;
            case LdsUse::Barrier:
                if (lowered && all[b]) dirty = false;
                break;
            default: break;
            }
        }
        if (m.exit) {
            if (!dirty && !m.exit_writes && left) left->exit[b] = true;
            dirty = false;
        }
        return dirty;
    };
    std::vector<bool> dirty_in(n, false);
    for (;;) {
        bool changed = false;
        for (std::size_t b = 0; b < n; ++b) {
            if (!walk(b, dirty_in[b], nullptr)) continue;
            for (std::size_t t : lane_succ(st, b)) {
                if (t < n && !dirty_in[t]) {
                    dirty_in[t] = true;
                    changed = true;
                }
            }
        }
        if (!changed) break;
    }
    LdsLeft left;
    left.start.assign(n, false);
    left.exit.assign(n, false);
    for (std::size_t b = 0; b < n; ++b) walk(b, dirty_in[b], &left);
    return left;
}

std::optional<Value> half_lane(const Program& p, const NativeProgram& native) {
    const auto* cs = std::get_if<ComputeIo>(&native.io);
    if (!cs) return std::nullopt;
    if (!by_hash::current_lowering().halves || !native.wave64 || cs->threads != std::array<std::uint32_t, 3>{64, 1, 1}) {
        return std::nullopt;
    }
    for (const auto& i : p.inputs) {
        if (i.first == Reg::v(0)) return i.second;
    }
    return std::nullopt;
}

bool lane_constant_masks(const Structured& st) {
    std::vector<Bool> work;
    for (const auto& row : st.guards) {
        for (const auto& g : row) {
            if (g) work.push_back(*g);
        }
    }
    for (const auto& e : st.exits) {
        if (e.kind == LaneExit::Kind::Branch) work.push_back(e.when);
    }
    std::unordered_set<Bool, structure::BoolHash> seen;
    std::unordered_set<Value> joins;
    while (!work.empty()) {
        Bool g = work.back();
        work.pop_back();
        if (!seen.insert(g).second) continue;
        for (const Atom& a : st.bools.support(g)) {
            if (a.kind == Atom::Kind::Opaque || a.kind == Atom::Kind::Constant) return true;
            if (a.kind == Atom::Kind::Phi && joins.insert(a.a).second) {
                if (auto e = st.phi_masks.find(a.a); e != st.phi_masks.end()) work.insert(work.end(), e->second.begin(), e->second.end());
            }
        }
    }
    return false;
}

bool implicit_derivatives(std::string_view name) {
    return name == "image_sample" || name == "image_sample_o" || name == "image_sample_cl" || name == "image_sample_b" ||
           name == "image_sample_b_cl";
}

bool quad_swizzle(std::uint32_t offset) {
    return (offset & 0x8000) != 0 || ((offset & 0x1C) == 0x1C && (offset & 0x380) == 0 && (offset >> 10 & 0x1F) < 4);
}

std::array<std::size_t, 3> lane_reads(const Program& p, HwStage stage, bool wave64) {
    std::array<std::size_t, 3> n{};
    for (const auto& block : p.blocks) {
        for (const Inst& inst : block.insts) {
            std::string_view name = inst.name();
            if (stage == HwStage::Ps) {
                if (const auto* d = std::get_if<gfx10::fields::Ds>(&inst.fields); d && name == "ds_swizzle_b32") {
                    n[0] += quad_swizzle(std::uint32_t{d->offset0} | std::uint32_t{d->offset1} << 8) ? 1 : 0;
                    continue;
                }
                if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
                    n[0] += v->dpp && v->dpp->kind == Dpp::Kind::Row && v->dpp->ctrl <= 0xFF ? 1 : 0;
                    continue;
                }
            }
            if (stage == HwStage::Cs && implicit_derivatives(name)) {
                n[1] += 1;
            } else if (stage == HwStage::Cs && wave64 && name == "ds_bpermute_b32") {
                n[2] += 1;
            }
        }
    }
    return n;
}

PackedLayout packed_layout(const std::vector<SigElement>& elements, const std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>>& packs_in) {
    auto of_row = [&](std::uint8_t r) {
        std::vector<const SigElement*> of;
        for (const auto& e : elements) {
            if (e.row == std::uint32_t{r}) of.push_back(&e);
        }
        std::stable_sort(of.begin(), of.end(), [](const SigElement* a, const SigElement* b) { return a->col < b->col; });
        return of;
    };
    auto packs = packs_in;
    std::sort(packs.begin(), packs.end());
    packs.erase(std::unique(packs.begin(), packs.end(), [](const auto& a, const auto& b) { return a.first == b.first; }), packs.end());
    using Placed = std::tuple<std::uint8_t, std::uint8_t, std::uint8_t, std::uint8_t>;
    std::vector<std::tuple<std::uint8_t, std::uint8_t, std::vector<Placed>>> layout;
    std::vector<std::tuple<std::uint8_t, std::uint8_t, std::uint8_t>> behind;
    for (const auto& [a, b] : packs) {
        std::vector<Placed> placed;
        std::uint8_t at = 0;
        if (!of_row(a).empty()) {
            std::vector<std::uint8_t> rows{a};
            if (b) rows.push_back(*b);
            for (std::uint8_t r : rows) {
                auto of = of_row(r);
                if (of.empty()) continue;
                const SigElement* lead = of[0];
                placed.push_back({at, r, lead->col, lead->cols});
                at = static_cast<std::uint8_t>(at + (lead->cols + 1) / 2);
                for (std::size_t k = 1; k < of.size(); ++k) behind.push_back({r, of[k]->col, of[k]->cols});
            }
        }
        layout.push_back({a, at, std::move(placed)});
    }
    std::sort(behind.begin(), behind.end());
    for (const auto& [r, col, cols] : behind) {
        std::uint8_t need = static_cast<std::uint8_t>((cols + 1) / 2);
        for (auto& p : layout) {
            if (std::get<1>(p) + need <= 4) {
                std::get<2>(p).push_back({std::get<1>(p), r, col, cols});
                std::get<1>(p) = static_cast<std::uint8_t>(std::get<1>(p) + need);
                break;
            }
        }
    }
    PackedLayout out;
    for (auto& [a, _, of] : layout) out.push_back({a, std::move(of)});
    return out;
}

std::optional<std::pair<std::uint8_t, std::uint8_t>> packed_half(const std::vector<SigElement>& elements,
                                                                 const std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>>& packs,
                                                                 std::uint8_t a, std::uint8_t h) {
    auto layout = packed_layout(elements, packs);
    for (const auto& [first, of] : layout) {
        if (first != a) continue;
        for (const auto& [dword, row, col, cols] : of) {
            if (h < 2 * dword) continue;
            std::uint8_t k = static_cast<std::uint8_t>(h - 2 * dword);
            if (k < cols) return std::pair{row, static_cast<std::uint8_t>(col + k)};
        }
        return std::nullopt;
    }
    return std::nullopt;
}

std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>> input_packs(const StageIo& io, const std::vector<SigElement>& inputs) {
    const auto* ps = std::get_if<stage_io::Ps>(&io);
    if (!ps) return {};
    auto partners = half_input_partners(io, inputs);
    std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>> out;
    for (const auto& i : ps->inputs) {
        if (!(i.fp16 && i.pack2)) continue;
        std::optional<std::uint8_t> b;
        if (i.row2 != i.row) {
            b = i.row2;
        } else if (auto it = partners.find(i.row); it != partners.end()) {
            b = it->second;
        }
        out.push_back({i.row, b});
    }
    return out;
}

std::unordered_map<std::uint8_t, std::pair<bool, std::optional<std::uint8_t>>> half_outputs(const StageIo& io,
                                                                                         const std::vector<SigElement>& outputs) {
    const std::vector<VsOutput>* entries = nullptr;
    if (const auto* vs = std::get_if<stage_io::Vs>(&io)) {
        entries = &vs->outputs;
    } else if (const auto* ms = std::get_if<MeshIo>(&io)) {
        entries = &ms->outputs;
    } else {
        return {};
    }
    std::vector<const VsOutput*> per_vertex;
    for (const auto& o : *entries) {
        if ((o.param & 0x80) == 0) per_vertex.push_back(&o);
    }
    std::vector<std::uint8_t> free;
    for (const auto& e : outputs) {
        if (!(e.half && e.kind == 0) || !e.row || *e.row > 255) continue;
        auto r = static_cast<std::uint8_t>(*e.row);
        if (std::ranges::any_of(per_vertex, [&](const VsOutput* o) { return o->row == r; })) continue;
        free.push_back(r);
    }
    std::sort(free.begin(), free.end());
    free.erase(std::unique(free.begin(), free.end()), free.end());
    std::vector<const VsOutput*> halves;
    for (const VsOutput* o : per_vertex) {
        if (o->fp16) halves.push_back(o);
    }
    std::stable_sort(halves.begin(), halves.end(), [](const VsOutput* a, const VsOutput* b) { return a->row < b->row; });
    std::unordered_map<std::uint8_t, std::pair<bool, std::optional<std::uint8_t>>> out;
    for (const VsOutput* o : halves) {
        std::optional<std::uint8_t> b;
        if (o->pack2) {
            auto it = std::ranges::find_if(free, [&](std::uint8_t r) { return r > o->row; });
            if (it != free.end()) {
                b = *it;
                free.erase(it);
            }
        }
        out[o->row] = {o->pack2, b};
    }
    return out;
}

std::unordered_map<std::uint8_t, std::uint8_t> half_input_partners(const StageIo& io, const std::vector<SigElement>& inputs) {
    const auto* ps = std::get_if<stage_io::Ps>(&io);
    if (!ps) return {};
    const auto& entries = ps->inputs;
    std::vector<const PsInput*> packed;
    for (const auto& i : entries) {
        if (i.fp16 && i.pack2) packed.push_back(&i);
    }
    std::vector<std::uint8_t> free;
    for (const auto& e : inputs) {
        if (!(e.half && e.kind == 0) || !e.row || *e.row > 255) continue;
        auto r = static_cast<std::uint8_t>(*e.row);
        if (std::ranges::any_of(entries, [&](const PsInput& i) { return i.row == r; })) continue;
        if (std::ranges::any_of(packed, [&](const PsInput* i) { return i->row2 != i->row && i->row2 == r; })) continue;
        free.push_back(r);
    }
    std::sort(free.begin(), free.end());
    free.erase(std::unique(free.begin(), free.end()), free.end());
    std::vector<const PsInput*> missing;
    for (const PsInput* i : packed) {
        if (i->row2 == i->row) missing.push_back(i);
    }
    std::stable_sort(missing.begin(), missing.end(), [](const PsInput* a, const PsInput* b) { return a->row < b->row; });
    std::unordered_map<std::uint8_t, std::uint8_t> partners;
    for (const PsInput* i : missing) {
        auto it = std::ranges::find_if(free, [&](std::uint8_t r) { return r > i->row; });
        if (it != free.end()) {
            partners[i->row] = *it;
            free.erase(it);
        }
    }
    return partners;
}

bool early_depth(const StageIo& io, const std::vector<SigElement>& outputs) {
    constexpr std::uint32_t DEPTH_BEFORE_SHADER = 1u << 12;
    constexpr std::uint32_t EXPORTS = 0b111 | 1u << 8;
    const auto* ps = std::get_if<stage_io::Ps>(&io);
    if (!ps) return false;
    return (ps->db_shader_control & DEPTH_BEFORE_SHADER) != 0 && (ps->db_shader_control & EXPORTS) == 0 &&
           std::ranges::none_of(outputs, [](const SigElement& o) {
               return o.kind == 14 || o.kind == 17 || o.kind == 18 || o.kind == 19 || o.kind == 20;
           });
}

Result<Lowered> lower(const Parts& parts) {
    Map<Value, Why> bad;
    std::unordered_set<std::size_t> ask, together, wavewise;
    for (;;) {
        reset_live_quads();
        RS<Lowered> r = Lower(parts, bad, ask, together, wavewise).run();
        if (r) return std::move(*r);
        Stop& stop = r.error();
        switch (stop.kind) {
        case Stop::Kind::Retry:
            if (!bad.emplace(stop.value, stop.why).second) {
                return std::unexpected(ShaderError::unsupported(0, "a phi that does not settle"));
            }
            break;
        case Stop::Kind::Ask: {
            std::size_t before = ask.size() + together.size() + wavewise.size();
            ask.insert(stop.sites.begin(), stop.sites.end());
            together.insert(stop.held.begin(), stop.held.end());
            wavewise.insert(stop.own.begin(), stop.own.end());
            if (ask.size() + together.size() + wavewise.size() == before) {
                return std::unexpected(ShaderError::unsupported(0, "branches left out that do not settle"));
            }
            break;
        }
        case Stop::Kind::Fail: return std::unexpected(std::move(stop.error));
        }
    }
}

}  // namespace larp::shader::emit::lower
