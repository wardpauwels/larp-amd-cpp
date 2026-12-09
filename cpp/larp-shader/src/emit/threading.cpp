// Jump threading for uniform diamonds (see threading.hpp).
#include "emit/threading.hpp"

#include <algorithm>
#include <unordered_map>

#include "larp/shader/resource.hpp"

namespace larp::shader::emit {

namespace {

using gfx10::Operand;
using structure::Atom;
using structure::Bool;
using structure::LaneExit;

bool plain(const gfx10::Valu& v) {
    return v.abs == 0 && v.neg == 0 && v.opsel == 0 && !v.clamp && v.omod == 0 && !v.sdwa && !v.dpp;
}

std::optional<std::uint32_t> immediate(const Operand& op) {
    if (op.kind == Operand::Kind::Const) return resource::inline_constant(op.code);
    if (op.kind == Operand::Kind::Literal) return op.value;
    return std::nullopt;
}

}  // namespace

std::vector<std::tuple<std::size_t, std::size_t, std::size_t>> constant_edges(const ir::Program& p,
                                                                             const structure::Structured& st) {
    std::unordered_map<ir::Value, std::uint32_t> constants;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const auto& inst = block.insts[i];
            if (inst.name() != "v_mov_b32" || st.guards[b][i].has_value()) continue;
            const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
            if (!v || !plain(*v) || v->src.size() != 1) continue;
            auto word = immediate(v->src[0]);
            if (!word || inst.writes.size() != 1) continue;
            constants.insert_or_assign(inst.writes[0].second, *word);
        }
    }
    std::vector<std::tuple<std::size_t, std::size_t, std::size_t>> edges;
    for (std::size_t join = 0; join < p.blocks.size(); ++join) {
        const auto& block = p.blocks[join];
        const LaneExit& ex = st.exits[join];
        if (ex.kind != LaneExit::Kind::Branch) continue;
        Bool when = ex.when;
        std::size_t taken = ex.taken, not_taken = ex.not_taken;
        if (when == Bool::TRUE || when == Bool::FALSE) continue;
        bool simple = std::all_of(block.insts.begin(), block.insts.end(), [](const ir::Inst& i) {
            if (std::holds_alternative<gfx10::fields::Sop>(i.fields)) return true;
            if (std::holds_alternative<gfx10::fields::Sopp>(i.fields)) return i.name().starts_with("s_cbranch_");
            if (std::holds_alternative<gfx10::Valu>(i.fields)) return i.name().starts_with("v_cmp_");
            return false;
        });
        if (!simple) continue;
        if (block.preds.size() != 2) continue;
        std::size_t a = block.preds[0], b = block.preds[1];
        auto arm_from = [&](std::size_t arm) -> std::optional<std::size_t> {
            const auto& ab = p.blocks[arm];
            if (ab.preds.size() == 1 && ab.exit == ir::Exit::jump(join)) return ab.preds[0];
            return std::nullopt;
        };
        auto fa = arm_from(a), fb = arm_from(b);
        std::size_t fork = 0;
        if (fa && fb && *fa == *fb) {
            fork = *fa;
        } else if (fb && *fb == a) {
            fork = *fb;
        } else if (fa && *fa == b) {
            fork = *fa;
        } else {
            continue;
        }
        if (fork == join || a == b) continue;
        const LaneExit& fx = st.exits[fork];
        if (fx.kind != LaneExit::Kind::Branch) continue;
        auto support = st.bools.support(fx.when);
        if (!std::all_of(support.begin(), support.end(), [](const Atom& at) { return at.kind == Atom::Kind::Uniform; })) {
            continue;
        }
        for (std::size_t edge = 0; edge < block.preds.size(); ++edge) {
            std::size_t pred = block.preds[edge];
            auto value = [&](ir::Value v) -> std::optional<std::uint32_t> {
                ir::Value input = v;
                for (const auto& ph : block.phis) {
                    if (ph.value == v) {
                        input = ph.args[edge];
                        break;
                    }
                }
                auto it = constants.find(input);
                if (it == constants.end()) return std::nullopt;
                return it->second;
            };
            Bool cond = when;
            for (;;) {
                auto node = st.bools.node(cond);
                if (!node || node->atom.kind != Atom::Kind::Lane) break;
                ir::Value id = node->atom.a;
                const ir::Inst* inst = nullptr;
                for (const auto& i : block.insts) {
                    if (std::any_of(i.writes.begin(), i.writes.end(), [&](const auto& w) { return w.second == id; })) {
                        inst = &i;
                        break;
                    }
                }
                if (!inst) break;
                const auto* v = std::get_if<gfx10::Valu>(&inst->fields);
                if (!v) break;
                if (v->src.size() != 2) break;
                auto operand = [&](const Operand& op) -> std::optional<std::uint32_t> {
                    if (op.kind == Operand::Kind::Vector && op.dwords == 1) {
                        auto r = inst->read(ir::Reg::v(op.code));
                        if (!r) return std::nullopt;
                        return value(*r);
                    }
                    return immediate(op);
                };
                auto x = operand(v->src[0]);
                auto y = operand(v->src[1]);
                if (!x || !y) break;
                if (!plain(*v)) break;
                std::string_view name = inst->name();
                bool yes = false;
                if (name == "v_cmp_eq_u32" || name == "v_cmp_eq_i32") {
                    yes = *x == *y;
                } else if (name == "v_cmp_ne_u32" || name == "v_cmp_ne_i32") {
                    yes = *x != *y;
                } else {
                    break;
                }
                cond = yes ? node->hi : node->lo;
            }
            if (cond == Bool::TRUE || cond == Bool::FALSE) {
                edges.emplace_back(pred, join, cond == Bool::TRUE ? taken : not_taken);
                break;
            }
        }
    }
    return edges;
}

}  // namespace larp::shader::emit
