// Lower::run (the Rust `Lower::run`).
#include <algorithm>

#include "emit/counted.hpp"
#include "emit/lower.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

RS<Lowered> Lower::run() {
    const Program& p = *x->p;
    halves_only = places_read_as_halves();
    auto order = ir::reverse_postorder(p.blocks);
    for (std::size_t n = 0; n < order.size(); ++n) rpo[order[n]] = n;
    for (std::size_t n = 0; n < order.size(); ++n) block[order[n]] = n == 0 ? s.entry : s.m.new_block();
    std::optional<Counted> counted;
    for (std::size_t b : order) {
        auto back = [&](std::size_t q) { return block[q].has_value() && rpo[b] <= rpo[q]; };
        bool header = std::ranges::any_of(p.blocks[b].preds, back);
        if (header) {
            if (!counted) counted.emplace(p);
            header = !counted->passes(b, back).has_value();
        }
        if (header) {
            std::size_t blk = *block[b];
            V phi = s.m.phi(blk, s.t.i32);
            counters[b] = {phi, {}};
        }
    }
    if (!left.empty()) {
        for (std::size_t k = 0; k < left.size(); ++k) {
            const ir::Left& site = left[k];
            for (std::size_t b = 0; b < p.blocks.size(); ++b) {
                if (!site.region[b]) continue;
                auto later = [&](std::size_t o) { return rpo[left[o].block] < rpo[site.block]; };
                if (rpo[site.block] != SIZE_MAX && (!inner[b] || later(*inner[b]))) inner[b] = k;
            }
        }
        ways = ir::ways(p);
    }
    cur = s.entry;
    find_sections();
    LTRY_DO(inputs());
    if (s.pixel && mode_on(Mode::QuadMask)) {
        std::size_t position = 0;
        for (std::size_t k = 0; k < s.inputs.size(); ++k) {
            if (s.inputs[k].kind == 3) {
                position = k;
                break;
            }
        }
        V mask = host_word(root_other(USER_QUAD_MASK), 0, 0);
        std::size_t entry = s.entry;
        s.kill_by_quad_mask(entry, position, mask);
    }
    if (s.mesh) {
        if (auto r = mesh_prologue(*s.mesh); !r) return std::unexpected(unsupported(0, r.error()));
        block[order[0]] = cur;
    }
    for (std::size_t b : order) {
        cur = *block[b];
        cur_ir = b;
        std::vector<std::size_t> preds;
        for (std::size_t q : p.blocks[b].preds) {
            if (block[q]) preds.push_back(q);
        }
        exported[b] = !preds.empty() && std::ranges::all_of(preds, [&](std::size_t q) { return exported_out(q); });
        for (std::size_t i = 0; i < p.blocks[b].phis.size(); ++i) {
            const auto& phi = p.blocks[b].phis[i];
            Val val;
            if (phi.reg.is_s() && (phi.reg.n == EXEC || phi.reg.n == EXEC + 1)) {
                val = Val::missing("a lane mask");
            } else if (auto it = bad->find(phi.value); it != bad->end()) {
                val = Val::missing(it->second);
            } else if (phi.reg.kind == Reg::Kind::Scc) {
                V v = s.m.phi(cur, s.t.i1);
                data_phis.push_back({v, b, i});
                val = Val::bit(v);
            } else {
                V v = s.m.phi(cur, s.t.i32);
                data_phis.push_back({v, b, i});
                val = Val::i32(v);
            }
            if (made_of.makes.contains(phi.value)) {
                V m = s.m.phi(cur, s.t.i32);
                made_phis.push_back({m, b, i});
                made[phi.value] = m;
            }
            vals[phi.value] = val;
            if (scalars.needed.contains(phi.value) && !bad->contains(phi.value)) {
                V v = s.m.phi(cur, s.t.i32);
                free_phis.push_back({v, b, i});
                free[phi.value] = v;
            }
        }
        if (lds_meet && lds_meet->second[b].start) {
            bool l = b < lds_left.start.size() && lds_left.start[b];
            lds_counts[l ? 1 : 0] += 1;
            if (!l) lds_meeting();
        }
        std::size_t i = 0;
        mode16 = round16_[b];
        while (i < p.blocks[b].insts.size()) {
            LTRY_DO(inst(b, i));
            mode16 = round16_after(p.blocks[b].insts[i], mode16);
            std::optional<std::size_t> end;
            if (auto sb = sections.find(b); sb != sections.end()) {
                if (auto si = sb->second.find(i); si != sb->second.end()) end = si->second.end;
            }
            if (end) {
                close_span();
                for (std::size_t j = i + 1; j < *end; ++j) {
                    section_inst(b, j, i);
                    mode16 = round16_after(p.blocks[b].insts[j], mode16);
                }
                i = *end;
                continue;
            }
            ++i;
        }
        close_span();
        mask_ok = mask_data == MaskData::Console;
        if (lds_meet && lds_meet->second[b].exit) {
            bool l = b < lds_left.exit.size() && lds_left.exit[b];
            lds_counts[l ? 1 : 0] += 1;
            if (!l) lds_meeting();
        }
        tail[b] = cur;
        LTRY_DO(exit(b));
    }
    LTRY_DO(fill_phis());
    LTRY_DO(settle_left());
    if (!(pending_masks.empty() && made_phis.empty() && data_phis.empty() && free_phis.empty())) {
        return std::unexpected(unsupported(0, "a join made after the joins were filled"));
    }
    if (mode_on(Mode::LanePairs)) {
        if (auto r = s.pair_lanes(MEETING_MODE); !r) return std::unexpected(unsupported(0, r.error()));
    }
    Lowered out;
    for (const auto& [_, u] : user_reads) out.user_data.push_back(u);
    s.samplers = static_cast<std::uint32_t>(samplers.size());
    for (const auto& r : s.root_cbvs) out.root_cbvs.push_back(r.first);
    for (const auto& r : s.root_srvs) out.root_srvs.push_back(r.first);
    for (const auto& r : s.root_uavs) out.root_uavs.push_back(r.first);
    out.cmp_samplers = s.cmp_samplers;
    out.wave_size = s.wave_size;
    out.dxil = std::move(s).finish();
    out.half_views.assign(half_views.begin(), half_views.end());
    half_views.clear();
    out.half_accesses = half_accesses;
    out.lds_meetings = lds_counts;
    for (const auto& [k, v] : constant_reads) out.constant_reads.push_back({k.first, k.second, v.first, v.second});
    out.slot_views.assign(slot_entries.begin(), slot_entries.end());
    slot_entries.clear();
    out.samplers = samplers;
    return out;
}

bool Lower::exported_out(std::size_t b) const { return exported[b] || has_done_export(b); }

bool Lower::has_done_export(std::size_t b) const {
    for (std::size_t i = 0; i < x->p->blocks[b].insts.size(); ++i) {
        auto e = exports.find(Site{b, i});
        if (e != exports.end() && e->second->done) return true;
    }
    return false;
}

}  // namespace larp::shader::emit::lower
