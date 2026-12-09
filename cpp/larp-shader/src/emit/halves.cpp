// Typed buffer accesses that move 16-bit halves (the Rust `emit::lower::halves`).
//
// On the console a typed buffer access converts by its view's format, and `_d16`
// only packs two 16-bit results a register: through a 16-bit integer view each
// channel's 16 bits move as they are. Such accesses are lowered as unsigned
// integer accesses through an unsigned handle, and the place their descriptor is
// loaded from is named for the host, which shows a 16-bit float or signed view
// there as its unsigned twin.
#include <algorithm>
#include <unordered_set>

#include "emit/lower.hpp"

namespace larp::shader::emit::lower {

std::optional<std::pair<std::uint8_t, std::uint32_t>> Lower::table_place(const Source& src) const {
    if (src.kind != Source::Kind::Loaded) return std::nullopt;
    auto a = scalar.find(src.load);
    if (a == scalar.end()) return std::nullopt;
    if (a->second.param >= x->native->layout.size()) return std::nullopt;
    const auto& rp = x->native->layout[a->second.param];
    if (rp.root.kind != RootType::Kind::Table || a->second.dynamic) return std::nullopt;
    return std::pair{rp.slot, a->second.offset / 4 + std::uint32_t{src.first}};
}

bool Lower::read_only_as_halves(Value value) const {
    const Program& p = *x->p;
    bool used = false;
    std::unordered_set<Value> seen{value};
    std::vector<Value> todo{value};
    while (!todo.empty()) {
        const Value cv = todo.back();
        todo.pop_back();
        for (const auto& b : p.blocks) {
            for (const auto& phi : b.phis) {
                if (std::ranges::find(phi.args, cv) != phi.args.end() && seen.insert(phi.value).second) todo.push_back(phi.value);
            }
            for (const auto& i : b.insts) {
                if (!std::ranges::any_of(i.reads, [&](const auto& r) { return r.second == cv; })) continue;
                const auto operands = ir::operand_reads(p, i);
                std::vector<Reg> regs;
                for (const auto& r : i.reads) {
                    if (r.second == cv && std::ranges::find(operands, r.first) != operands.end()) regs.push_back(r.first);
                }
                if (regs.empty()) continue;
                used = true;
                const auto* v = std::get_if<gfx10::Valu>(&i.fields);
                if (!v) return false;
                const std::string_view name = i.name();
                if (name == "v_cvt_f32_f16") {
                } else if (name == "v_fma_mix_f32" || name == "v_fma_mixlo_f16" || name == "v_fma_mixhi_f16") {
                    for (std::size_t k = 0; k < v->src.size(); ++k) {
                        const Operand& op = v->src[k];
                        if (op.kind == Operand::Kind::Vector && std::ranges::find(regs, Reg::v(op.code)) != regs.end() &&
                            ((v->opsel_hi >> k) & 1) == 0) {
                            return false;
                        }
                    }
                } else {
                    return false;
                }
            }
        }
    }
    return used;
}

bool Lower::format_load_read_as_halves(const Inst& inst) const {
    const auto* bf = std::get_if<gfx10::fields::Buffer>(&inst.fields);
    if (!bf || !bf->data || bf->data->kind != Operand::Kind::Vector) return false;
    const std::uint8_t reg = bf->data->code;
    const std::string_view name = inst.name();
    constexpr std::string_view PRE = "buffer_load_format_";
    if (!name.starts_with(PRE)) return false;
    const std::string_view rest = name.substr(PRE.size());
    std::uint8_t count;
    if (rest == "x") count = 1;
    else if (rest == "xy") count = 2;
    else if (rest == "xyz") count = 3;
    else if (rest == "xyzw") count = 4;
    else return false;
    for (std::uint8_t k = 0; k < count; ++k) {
        auto v = inst.write(Reg::v(static_cast<std::uint8_t>(reg + k)));
        if (!v || !read_only_as_halves(*v)) return false;
    }
    return true;
}

bool Lower::moves_halves(const Inst& inst) const {
    const std::string_view name = inst.name();
    return (name.starts_with("buffer_") && name.find("_format_d16_") != std::string_view::npos) || format_load_read_as_halves(inst);
}

std::set<std::pair<std::uint8_t, std::uint32_t>> Lower::places_read_as_halves() const {
    std::set<std::pair<std::uint8_t, std::uint32_t>> halves, other;
    std::unordered_set<std::uint8_t> picked;
    for (const auto& d : x->res->descriptors) {
        if (d.role == resource::Role::Sampler) continue;
        const Inst* inst = nullptr;
        if (d.site.first < x->p->blocks.size() && d.site.second < x->p->blocks[d.site.first].insts.size()) {
            inst = &x->p->blocks[d.site.first].insts[d.site.second];
        }
        const bool half = d.source.kind == Source::Kind::Loaded && inst && moves_halves(*inst);
        for (const Source* leaf : d.source.leaves()) {
            if (leaf->kind != Source::Kind::Loaded) continue;
            auto a = scalar.find(leaf->load);
            if (a == scalar.end()) continue;
            if (a->second.dynamic) {
                if (a->second.param < x->native->layout.size()) {
                    const auto& rp = x->native->layout[a->second.param];
                    if (rp.root.kind == RootType::Kind::Table) picked.insert(rp.slot);
                }
            } else if (auto place = table_place(*leaf)) {
                (half ? halves : other).insert(*place);
            }
        }
    }
    std::erase_if(halves, [&](const auto& pl) { return other.contains(pl) || picked.contains(pl.first); });
    return halves;
}

std::optional<std::pair<std::uint8_t, std::uint32_t>> Lower::half_place(const Source& src, const Inst& inst) const {
    auto p = table_place(src);
    if (p && halves_only.contains(*p) && moves_halves(inst)) return p;
    return std::nullopt;
}

}  // namespace larp::shader::emit::lower
