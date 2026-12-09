// The spilled user-data table of a compute program (see spill.hpp).
#include "larp/shader/spill.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "larp/tracy/tracy.hpp"

namespace larp::shader::spill {

using gfx10::Operand;
using ir::Program;
using ir::Reg;
using ir::Value;
namespace f = gfx10::fields;

namespace {

// The user-data index of the table's first dword.
constexpr std::uint32_t FIRST = 16;

bool has(const std::vector<Value>& list, Value v) { return std::find(list.begin(), list.end(), v) != list.end(); }

// The entries no register holds, as (first user-data index, dwords), if `native`
// is a compute program with a spilled table starting at index 16 and the two
// registers of its address.
std::optional<std::vector<std::pair<std::uint32_t, std::uint32_t>>> spilled(const NativeProgram& native) {
    const auto* cs = std::get_if<ComputeIo>(&native.io);
    if (!cs || native.stage != HwStage::Cs) return std::nullopt;
    std::uint32_t registers = cs->user_sgprs();
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    for (const RootParam& e : native.layout) {
        if (e.sgprs > 0 && e.user_data >= registers) out.emplace_back(e.user_data, e.sgprs);
    }
    // Only the one arrangement seen: the table starts at index 16.
    if (out.empty() || registers < 2) return std::nullopt;
    auto min = std::min_element(out.begin(), out.end(), [](auto& a, auto& b) { return a.first < b.first; })->first;
    if (min != FIRST) return std::nullopt;
    return out;
}

} // namespace

Result<Program> build(const NativeProgram& native) {
    tracy::Zone zone = LARP_TRACY_ZONE("shader: build IR");
    auto code = native.patched_code();
    auto p = ir::build(code, native.wave64, native.vgprs);
    if (!p) return p;
    user_data(*p, native);
    return p;
}

bool is_spilled(const NativeProgram& native) { return spilled(native).has_value(); }

std::size_t user_data(Program& p, const NativeProgram& native) {
    auto spilled_o = spilled(native);
    if (!spilled_o) return 0;
    const auto& spilled = *spilled_o;
    auto entry = [&](Reg reg) -> std::optional<Value> {
        for (const auto& i : p.inputs) {
            if (i.first == reg) return i.second;
        }
        return std::nullopt;
    };
    auto low = entry(Reg::s(0));
    auto high = entry(Reg::s(1));
    if (!low || !high) return 0;

    // The pointer's halves: `s0` and its copies, `s1 & 0xff` and its copies.
    std::vector<Value> lows{*low};
    std::vector<Value> highs;
    std::vector<Value> raw_highs{*high};
    // Instructions that only form the pointer: dropped when nothing reads them any more.
    std::vector<std::pair<std::size_t, std::size_t>> forming;
    for (;;) {
        bool changed = false;
        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
            const auto& block = p.blocks[b];
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                const ir::Inst& inst = block.insts[i];
                const auto* sop = std::get_if<f::Sop>(&inst.fields);
                if (!sop || !sop->dst || sop->dst->kind != Operand::Kind::Scalar) continue;
                auto out = inst.write(Reg::s(sop->dst->code));
                if (!out) continue;
                auto read = [&](const Operand& op) -> std::optional<Value> {
                    if (op.kind == Operand::Kind::Scalar && op.code != gfx10::NULL_CODE) {
                        return inst.read(Reg::s(op.code));
                    }
                    return std::nullopt;
                };
                std::vector<Value>* found = nullptr;
                auto name = inst.name();
                if (name == "s_mov_b32" && sop->src.size() == 1) {
                    auto v = read(sop->src[0]);
                    if (v && has(lows, *v)) {
                        found = &lows;
                    } else if (v && has(highs, *v)) {
                        found = &highs;
                    } else if (v && has(raw_highs, *v)) {
                        found = &raw_highs;
                    }
                } else if (name == "s_and_b32" && sop->src.size() == 2) {
                    auto masked = [&](const Operand& a, const Operand& m) {
                        if (!(m.kind == Operand::Kind::Literal && m.value == 0xff)) return false;
                        auto v = read(a);
                        return v && has(raw_highs, *v);
                    };
                    if (masked(sop->src[0], sop->src[1]) || masked(sop->src[1], sop->src[0])) found = &highs;
                }
                if (found && !has(*found, *out)) {
                    found->push_back(*out);
                    forming.emplace_back(b, i);
                    changed = true;
                }
            }
        }
        if (!changed) break;
    }
    if (highs.empty()) return 0;

    // Values some instruction or phi reads.
    std::unordered_set<std::uint32_t> read_somewhere;
    for (const auto& block : p.blocks) {
        for (const auto& phi : block.phis) {
            for (Value a : phi.args) read_somewhere.insert(a.id);
        }
        for (const auto& inst : block.insts) {
            for (const auto& r : inst.reads) read_somewhere.insert(r.second.id);
        }
    }
    std::uint32_t next = 0;
    auto bump = [&](Value v) { next = std::max(next, v.id + 1); };
    for (const auto& i : p.inputs) bump(i.second);
    for (const auto& block : p.blocks) {
        for (const auto& phi : block.phis) bump(phi.value);
        for (const auto& inst : block.insts) {
            for (const auto& w : inst.writes) bump(w.second);
        }
    }

    // Each load through the pointer: its dwords become entry values.
    std::unordered_map<std::uint32_t, Value> replaced;
    std::vector<std::pair<std::size_t, std::size_t>> gone;
    auto inputs = p.inputs;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const ir::Inst& inst = block.insts[i];
            const auto* smem = std::get_if<f::Smem>(&inst.fields);
            if (!smem || !smem->data || smem->data->kind != Operand::Kind::Scalar ||
                smem->base.kind != Operand::Kind::Scalar) {
                continue;
            }
            std::uint8_t first = smem->data->code;
            std::uint8_t base = smem->base.code;
            std::int32_t offset = smem->offset;
            const Operand& soffset = smem->soffset;
            bool null_offset = (soffset.kind == Operand::Kind::Scalar && soffset.code == gfx10::NULL_CODE) ||
                               (soffset.kind == Operand::Kind::Const && soffset.code == 128);
            auto lo = inst.read(Reg::s(base));
            auto hi = inst.read(Reg::s(static_cast<std::uint8_t>(base + 1)));
            if (!inst.name().starts_with("s_load_dword") || !null_offset || offset < 0 || offset % 4 != 0 ||
                !(lo && has(lows, *lo)) || !(hi && has(highs, *hi))) {
                continue;
            }
            std::vector<std::pair<Reg, Value>> dwords;
            bool skip = false;
            for (const auto& [reg, v] : inst.writes) {
                if (!reg.is_s() || reg.n < first) {
                    skip = true;
                    break;
                }
                std::uint32_t k = reg.n - first;
                std::uint32_t index = FIRST + static_cast<std::uint32_t>(offset) / 4 + k;
                bool declared = std::any_of(spilled.begin(), spilled.end(),
                                            [&](const auto& e) { return index >= e.first && index < e.first + e.second; });
                if (!declared) {
                    if (read_somewhere.contains(v.id)) {
                        skip = true;
                        break;
                    }
                    continue;
                }
                // SGPR codes end at 105; no root signature reaches there.
                if (index > 105) {
                    skip = true;
                    break;
                }
                dwords.emplace_back(Reg::s(static_cast<std::uint8_t>(index)), v);
            }
            if (skip) continue;
            for (const auto& [reg, v] : dwords) {
                Value value;
                auto it = std::find_if(inputs.begin(), inputs.end(), [&](const auto& e) { return e.first == reg; });
                if (it != inputs.end()) {
                    value = it->second;
                } else {
                    value = Value{next++};
                    inputs.emplace_back(reg, value);
                }
                replaced[v.id] = value;
            }
            gone.emplace_back(b, i);
        }
    }
    if (gone.empty()) return 0;
    p.inputs = inputs;
    auto renamed = [&](Value& v) {
        if (auto it = replaced.find(v.id); it != replaced.end()) v = it->second;
    };
    for (auto& block : p.blocks) {
        for (auto& phi : block.phis) {
            for (Value& a : phi.args) renamed(a);
        }
        for (auto& inst : block.insts) {
            for (auto& r : inst.reads) renamed(r.second);
        }
    }
    // The loads go, then what only formed the pointer (last first, so a copy
    // goes before what it copied).
    auto drop = gone;
    auto dropped = [&](std::pair<std::size_t, std::size_t> site) {
        return std::find(drop.begin(), drop.end(), site) != drop.end();
    };
    for (;;) {
        std::unordered_set<std::uint32_t> used;
        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
            const auto& block = p.blocks[b];
            for (const auto& phi : block.phis) {
                for (Value a : phi.args) used.insert(a.id);
            }
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                if (!dropped({b, i})) {
                    for (const auto& r : block.insts[i].reads) used.insert(r.second.id);
                }
            }
        }
        std::size_t before = drop.size();
        for (auto site : forming) {
            const auto& inst = p.blocks[site.first].insts[site.second];
            if (!dropped(site) && std::all_of(inst.writes.begin(), inst.writes.end(),
                                              [&](const auto& w) { return !used.contains(w.second.id); })) {
                drop.push_back(site);
            }
        }
        if (drop.size() == before) break;
    }
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        auto& insts = p.blocks[b].insts;
        std::vector<ir::Inst> kept;
        kept.reserve(insts.size());
        for (std::size_t i = 0; i < insts.size(); ++i) {
            if (!dropped({b, i})) kept.push_back(std::move(insts[i]));
        }
        insts = std::move(kept);
    }
    // The pointer's registers are no inputs once nothing reads them.
    std::unordered_set<std::uint32_t> read;
    for (const auto& block : p.blocks) {
        for (const auto& phi : block.phis) {
            for (Value a : phi.args) read.insert(a.id);
        }
        for (const auto& inst : block.insts) {
            for (const auto& r : inst.reads) read.insert(r.second.id);
        }
    }
    std::erase_if(p.inputs, [&](const auto& e) {
        bool pointer = e.first.is_s() && (e.first.n == 0 || e.first.n == 1);
        return pointer && !read.contains(e.second.id);
    });
    return gone.size();
}

} // namespace larp::shader::spill
