// Lower's constructor (the Rust `Lower::new`).
#include <algorithm>

#include "emit/lower.hpp"
#include "emit/regions.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

Lower::Lower(const Parts& xp, const Map<Value, Why>& badp, const std::unordered_set<std::size_t>& askp,
             const std::unordered_set<std::size_t>& togetherp, const std::unordered_set<std::size_t>& wavewisep)
    : s(xp.native->stage == HwStage::Ps), x(&xp), bad(&badp), reordered(xp.st->bools), ask(&askp), together(&togetherp),
      wavewise(&wavewisep) {
    const Program& p = *xp.p;
    const Structured& st = *xp.st;
    const NativeProgram& native = *xp.native;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        for (std::size_t i = 0; i < p.blocks[b].phis.size(); ++i) phi_at[p.blocks[b].phis[i].value] = {b, i};
    }
    s.inputs = xp.inputs;
    s.outputs = xp.outputs;
    const bool quad_mask = s.pixel && mode_on(Mode::QuadMask);
    if (quad_mask && std::ranges::none_of(s.inputs, [](const SigElement& e) { return e.kind == 3; })) {
        std::uint32_t row = 0;
        for (const auto& e : s.inputs) {
            if (e.row) row = std::max(row, *e.row + 1);
        }
        SigElement pos;
        pos.name = "SV_Position";
        pos.index = 0;
        pos.kind = 3;
        pos.comp = 9;
        pos.interp = 4;
        pos.row = row;
        pos.col = 0;
        pos.cols = 4;
        pos.usage = 0;
        pos.half = false;
        s.inputs.push_back(std::move(pos));
    }
    if (!quad_mask && early_depth(native.io, xp.outputs)) s.flags |= flags::EARLY_DEPTH;
    s.ordered_views = by_hash::current_lowering().ordered_views;
    auto any_inst = [&](auto&& f) {
        for (const auto& blk : p.blocks) {
            for (const auto& i : blk.insts) {
                if (f(i)) return true;
            }
        }
        return false;
    };
    writes_uavs = any_inst([](const Inst& i) {
        bool mem = std::holds_alternative<gfx10::fields::Image>(i.fields) || std::holds_alternative<gfx10::fields::Buffer>(i.fields);
        std::string_view n = i.name();
        return mem && (n.find("store") != std::string_view::npos || n.find("atomic") != std::string_view::npos);
    });
    std::optional<Alike> alike_found;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> batch_found;
    if (const auto* cs = std::get_if<ComputeIo>(&native.io)) {
        s.threads = cs->threads;
        s.lds_dwords = cs->lds_bytes() / 4;
        auto own_barriers_dwords = by_hash::current_lowering().own_barriers;
        if (own_barriers_dwords) s.lds_dwords = std::min(s.lds_dwords, *own_barriers_dwords);
        const bool own_barriers = own_barriers_dwords.has_value() && mode_on(Mode::LocalWaves);
        console_lanes = any_inst([&](const Inst& i) {
                            std::string_view n = i.name();
                            const auto* v = std::get_if<gfx10::Valu>(&i.fields);
                            return implicit_derivatives(n) || n.starts_with("ds_swizzle") ||
                                   n.find("permute") != std::string_view::npos || n.starts_with("v_mbcnt") ||
                                   n == "v_readlane_b32" || n == "v_writelane_b32" || (v && v->dpp) || reads_mask_as_data(st, i);
                        }) ||
                        lane_constant_masks(st) || !st.wide.empty();
        std::uint32_t wave = native.wave64 ? 64 : 32;
        const std::uint32_t group = cs->threads[0] * cs->threads[1] * cs->threads[2];
        const bool one_wave = group <= wave;
        if (wave == 64 && host_uses_wave32() && (console_lanes || (one_wave && s.lds_dwords > 0))) {
            const bool crosses = any_inst([&](const Inst& i) {
                                     std::string_view n = i.name();
                                     return n.starts_with("v_mbcnt") || n == "v_readlane_b32" || n == "v_writelane_b32" ||
                                            n.starts_with("ds_permute") || reads_mask_as_data(st, i);
                                 }) ||
                                 lane_constant_masks(st) || !st.wide.empty();
            if (!crosses && (s.lds_dwords == 0 || group <= 32)) {
                wave = 32;
            } else {
                auto lds = [](const Inst& i) {
                    std::string_view n = i.name();
                    return std::holds_alternative<gfx10::fields::Ds>(i.fields) &&
                           !(n.starts_with("ds_swizzle") || n.find("permute") != std::string_view::npos);
                };
                if (by_hash::current_lowering().alike) alike_found = find_alike(p, st, xp.res->waterfall.reads);
                std::optional<std::vector<bool>> every_lane;
                if (alike_found) {
                    every_lane = alike_found->all;
                } else {
                    every_lane = all_lane_blocks(st);
                }
                if (every_lane) {
                    const std::vector<bool>& all = *every_lane;
                    auto within = [&](const std::vector<bool>& blocks) {
                        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
                            for (const auto& inst : p.blocks[b].insts) {
                                if (lds(inst) && !(b < blocks.size() && blocks[b])) return false;
                            }
                        }
                        return true;
                    };
                    const bool split = s.lds_dwords > 0 && group > 32;
                    bool lds_ok = !split || within(all);
                    std::vector<bool> tests = own_loop_tests(st).value_or(std::vector<bool>{});
                    std::vector<bool> once(all.size());
                    for (std::size_t b = 0; b < all.size(); ++b) once[b] = all[b] && !(b < tests.size() && tests[b]);
                    if (split && !own_barriers && !within(once)) {
                        auto lane = half_lane(p, native);
                        if (auto meet = lds_meetings(p, st, once, lane)) {
                            lds_meet = std::pair{once, std::move(*meet)};
                            lds_ok = true;
                        } else if (!lds_ok) {
                            if (auto meet2 = lds_meetings(p, st, all, lane)) {
                                lds_meet = std::pair{all, std::move(*meet2)};
                                lds_ok = true;
                            }
                        }
                    }
                    if (!lds_ok && !own_barriers) {
                        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
                            if (!(b < all.size() && all[b]) && std::ranges::any_of(p.blocks[b].insts, lds)) need(b);
                        }
                    }
                    if (lds_ok || own_barriers) {
                        wave = 32;
                        split_lds = s.lds_dwords > 0 && group > 32 && !own_barriers;
                        if (split_lds) {
                            if (lds_meet) {
                                lds_left = lds_left_out(p, st, lds_meet->first, &lds_meet->second);
                            } else {
                                lds_left = lds_left_out(p, st, all, nullptr);
                            }
                        }
                        if (crosses) {
                            exchange = std::tuple{s.lds_dwords, group <= 32, all};
                            if (!own_barriers) s.lds_dwords += 2 * ((group + 63) / 64);
                            if (by_hash::current_lowering().batch && group > 32) {
                                std::uint32_t most = 0;
                                for (const auto& blk : p.blocks) {
                                    auto c = static_cast<std::uint32_t>(std::ranges::count_if(
                                        blk.insts, [](const Inst& i) { return i.name() == "v_readlane_b32"; }));
                                    most = std::max(most, c);
                                }
                                if (most > 1) {
                                    batch_found = std::pair{s.lds_dwords, most};
                                    s.lds_dwords += most * ((group + 63) / 64);
                                }
                            }
                        }
                    }
                }
            }
        }
        if (wave == 32 && native.wave64) {
            halves = s.lds_dwords;
            s.lds_dwords += 1;
        }
        if (group > 32 && ir::gone_on() && !ir::left(p).empty()) {
            gone_slot = s.lds_dwords;
            s.lds_dwords += (group + 31) / 32;
        }
        if (console_lanes || (one_wave && s.lds_dwords > 0)) s.wave_size = wave;
    }
    if (const auto* ms = std::get_if<MeshIo>(&native.io)) {
        s.prims = xp.prims;
        s.threads = std::array<std::uint32_t, 3>{ms->threads, 1, 1};
        s.lds_dwords = (ms->lds_bytes + 3) / 4;
        s.mesh = Mesh{ms->max_vertices, ms->max_primitives, ms->topology};
        auto order = ir::reverse_postorder(p.blocks);
        std::vector<std::size_t> index(p.blocks.size(), SIZE_MAX);
        for (std::size_t n = 0; n < order.size(); ++n) index[order[n]] = n;
        auto idom = ir::idoms(p.blocks, order, index);
        std::vector<std::size_t> alloc;
        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
            bool req = std::ranges::any_of(p.blocks[b].insts, [](const Inst& i) {
                const auto* sp = std::get_if<gfx10::fields::Sopp>(&i.fields);
                return i.name() == "s_sendmsg" && sp && (sp->imm & 0xF) == GS_ALLOC_REQ;
            });
            if (req) alloc.push_back(b);
        }
        for (std::size_t b : order) {
            std::size_t d = b;
            bool dominated;
            for (;;) {
                if (std::ranges::find(alloc, d) != alloc.end()) {
                    dominated = true;
                    break;
                }
                if (idom[d] == d || idom[d] == SIZE_MAX) {
                    dominated = false;
                    break;
                }
                d = idom[d];
            }
            if (ms->lds_bytes == 0 || dominated) no_barrier.insert(b);
            if (dominated) alloc_region.insert(b);
        }
        if (mesh_counts_exact() && alloc.size() == 1 && s.lds_dwords + 2 <= MESH_GROUP_DWORDS) {
            auto all = every_thread_blocks(st);
            auto once = once_per_thread(st);
            if (all && once) {
                const std::size_t a = alloc[0];
                auto dominates = [&](std::size_t c, std::size_t b) {
                    for (;;) {
                        if (b == c) return true;
                        if (idom[b] == b || idom[b] == SIZE_MAX) return false;
                        b = idom[b];
                    }
                };
                auto first = [&](std::size_t b, std::string_view name) -> std::optional<std::size_t> {
                    const auto& insts = p.blocks[b].insts;
                    for (std::size_t k = 0; k < insts.size(); ++k) {
                        if (insts[k].name() == name) return k;
                    }
                    return std::nullopt;
                };
                const std::size_t request = first(a, "s_sendmsg").value_or(SIZE_MAX);
                std::optional<std::pair<std::size_t, std::size_t>> site;
                for (std::size_t b : order) {
                    if (!(index[b] > index[a] && !alloc_region.contains(b))) continue;
                    if (!((b < all->size() && (*all)[b]) && (b < once->size() && (*once)[b]))) continue;
                    if (auto at = first(b, "s_barrier")) {
                        site = std::pair{b, *at};
                        break;
                    }
                }
                bool fits = false;
                if (site) {
                    auto [c, at] = *site;
                    fits = true;
                    for (std::size_t b = 0; b < p.blocks.size() && fits; ++b) {
                        const auto& insts = p.blocks[b].insts;
                        for (std::size_t k = 0; k < insts.size(); ++k) {
                            if (!std::holds_alternative<gfx10::fields::Exp>(insts[k].fields)) continue;
                            bool ok = alloc_region.contains(b) ? (b != a || k > request) : (dominates(c, b) && (b != c || k > at));
                            if (!ok) {
                                fits = false;
                                break;
                            }
                        }
                    }
                }
                if (fits && site) {
                    mesh_counts = std::pair{site->first, s.lds_dwords};
                    s.lds_dwords += 2;
                }
            }
        }
        if (!mesh_counts) alloc_region.clear();
    }
    const bool local_waves = mode_on(Mode::LocalWaves);
    const bool exchange_alone = exchange && !std::get<1>(*exchange);
    if (exchange_alone && !local_waves) own_bits = find_own_bits(p, st);
    if (exchange_alone && mode_on(Mode::ConsoleBranches) && !local_waves) {
        std::vector<Value> per_lane = xp.res->waterfall.reads;
        per_lane.insert(per_lane.end(), own_bits.totals.begin(), own_bits.totals.end());
        per_lane.insert(per_lane.end(), own_bits.alike.begin(), own_bits.alike.end());
        made_of = scalar_made(p, st, std::get<2>(*exchange), per_lane);
    }
    if (exchange_alone && !local_waves && mode_on(Mode::Made)) scalars = find_made(p, st, std::get<2>(*exchange));
    block.assign(p.blocks.size(), std::nullopt);
    readers = Readers::of(p, *xp.res);
    for (const auto& [v, pp, d] : xp.res->params) params[v] = {pp, d};
    for (const auto& d : xp.res->descriptors) descriptors[std::pair{d.site, d.role == Role::Sampler}] = &d.source;
    for (const auto& [site, a] : xp.res->scalar) scalar[site] = a;
    for (const auto& e : xp.io->exports) exports[e.site] = &e;
    for (const auto& [site, i] : xp.io->interps) interps[site] = &i;
    for (const auto& [_, i] : xp.io->interps) {
        if (i.kind != Interp::Kind::Interpolated) continue;
        for (const Site& f : i.first) interps.try_emplace(f, &i);
    }
    exported.assign(p.blocks.size(), false);
    rpo.assign(p.blocks.size(), SIZE_MAX);
    tail.assign(p.blocks.size(), std::nullopt);
    local = exchange.has_value() && local_waves;
    local_any = mode_on(Mode::LocalAny);
    if (exchange_alone && !local_waves) uniform = lane_uniform(p, st, std::get<2>(*exchange));
    whole_blocks = all_lane_blocks(st);
    if (exchange_alone && !local_waves) alike = std::move(alike_found);
    batch_slots = local_waves ? std::nullopt : batch_found;
    half_outputs_ = half_outputs(native.io, xp.outputs);
    switch (native.stage) {
    case HwStage::Cs: mask_data = MaskData::Console; break;
    case HwStage::Ps:
    case HwStage::Vs: mask_data = MaskData::Host; break;
    default: mask_data = MaskData::None; break;
    }
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        for (const auto& i : p.blocks[b].insts) {
            for (const auto& w : i.writes) def_block[w.second] = b;
        }
        for (const auto& phi : p.blocks[b].phis) def_block[phi.value] = b;
    }
    rules = by_hash::current();
    if (!ir::left(p).empty()) every = all_lane_blocks(st);
    if (ir::gone_on()) left = ir::left(p);
    inner.assign(p.blocks.size(), std::nullopt);
    round16_ = round16(p);
    mode16 = std::uint8_t{0};
}

}  // namespace larp::shader::emit::lower
