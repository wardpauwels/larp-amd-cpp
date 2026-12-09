// Loops that count to a literal (see counted.hpp and the Rust `emit::counted`).
#include "emit/counted.hpp"

#include <algorithm>

#include "larp/shader/resource.hpp"

namespace larp::shader::emit {

namespace {

using gfx10::Operand;
using ir::Reg;
using ir::Value;

// The most passes a count is followed for.
constexpr std::uint32_t FOLLOWED = 1u << 20;

enum class Rel { Eq, Ne, Gt, Ge, Lt, Le };

bool holds(Rel rel, bool is_signed, std::uint32_t a, std::uint32_t b) {
    int order = 0;
    if (is_signed) {
        auto x = static_cast<std::int32_t>(a), y = static_cast<std::int32_t>(b);
        order = x < y ? -1 : x > y ? 1 : 0;
    } else {
        order = a < b ? -1 : a > b ? 1 : 0;
    }
    switch (rel) {
    case Rel::Eq: return order == 0;
    case Rel::Ne: return order != 0;
    case Rel::Gt: return order > 0;
    case Rel::Ge: return order >= 0;
    case Rel::Lt: return order < 0;
    case Rel::Le: return order <= 0;
    }
    return false;
}

std::optional<std::uint32_t> immediate(const Operand& op) {
    if (op.kind == Operand::Kind::Const && op.code >= 128 && op.code <= 208) return resource::inline_constant(op.code);
    if (op.kind == Operand::Kind::Literal) return op.value;
    return std::nullopt;
}

bool scalar1(const Operand& op) { return op.kind == Operand::Kind::Scalar && op.dwords == 1; }

std::uint32_t sext16(std::uint16_t k) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(k))); }

struct Compare {
    Rel rel;
    bool is_signed;
    std::uint32_t k;
    Value v;
};

std::optional<Compare> compare(const ir::Inst& inst) {
    std::string_view name = inst.name();
    bool immediate_form = false;
    std::string_view rest;
    if (name.starts_with("s_cmpk_")) {
        immediate_form = true;
        rest = name.substr(7);
    } else if (name.starts_with("s_cmp_")) {
        rest = name.substr(6);
    } else {
        return std::nullopt;
    }
    std::size_t us = rest.find('_');
    if (us == std::string_view::npos) return std::nullopt;
    std::string_view rel_s = rest.substr(0, us), ty = rest.substr(us + 1);
    bool is_signed = false;
    if (ty == "i32") {
        is_signed = true;
    } else if (ty != "u32") {
        return std::nullopt;
    }
    Rel rel;
    if (rel_s == "eq") {
        rel = Rel::Eq;
    } else if (rel_s == "lg") {
        rel = Rel::Ne;
    } else if (rel_s == "gt") {
        rel = Rel::Gt;
    } else if (rel_s == "ge") {
        rel = Rel::Ge;
    } else if (rel_s == "lt") {
        rel = Rel::Lt;
    } else if (rel_s == "le") {
        rel = Rel::Le;
    } else {
        return std::nullopt;
    }
    const auto* sop = std::get_if<gfx10::fields::Sop>(&inst.fields);
    if (!sop) return std::nullopt;
    std::uint32_t k = 0;
    if (immediate_form && sop->src.size() == 1 && scalar1(sop->src[0]) && sop->imm) {
        k = is_signed ? sext16(*sop->imm) : std::uint32_t{*sop->imm};
    } else if (!immediate_form && sop->src.size() == 2 && scalar1(sop->src[0])) {
        auto i = immediate(sop->src[1]);
        if (!i) return std::nullopt;
        k = *i;
    } else {
        return std::nullopt;
    }
    if (inst.reads.size() != 1 || !inst.reads[0].first.is_s()) return std::nullopt;
    return Compare{rel, is_signed, k, inst.reads[0].second};
}

std::optional<std::pair<Value, std::uint32_t>> stepped(const ir::Inst& inst) {
    const auto* sop = std::get_if<gfx10::fields::Sop>(&inst.fields);
    if (!sop) return std::nullopt;
    if (inst.reads.size() != 1 || !inst.reads[0].first.is_s()) return std::nullopt;
    Value from = inst.reads[0].second;
    std::string_view name = inst.name();
    const auto& src = sop->src;
    std::uint32_t step = 0;
    if ((name == "s_add_i32" || name == "s_add_u32") && src.size() == 2 && (scalar1(src[0]) || scalar1(src[1]))) {
        const Operand& k = scalar1(src[0]) ? src[1] : src[0];
        auto i = immediate(k);
        if (!i) return std::nullopt;
        step = *i;
    } else if ((name == "s_sub_i32" || name == "s_sub_u32") && src.size() == 2 && scalar1(src[0])) {
        auto i = immediate(src[1]);
        if (!i) return std::nullopt;
        step = 0u - *i;
    } else if (name == "s_addk_i32" && src.empty() && sop->imm) {
        step = sext16(*sop->imm);
    } else {
        return std::nullopt;
    }
    if (step == 0) return std::nullopt;
    return std::pair{from, step};
}

}  // namespace

Counted::Counted(const ir::Program& p) : p_(&p) {
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            for (const auto& w : block.insts[i].writes) made_.insert_or_assign(w.second, std::pair{b, i});
        }
    }
}

const ir::Inst* Counted::inst(Value v) const {
    auto it = made_.find(v);
    if (it == made_.end()) return nullptr;
    return &p_->blocks[it->second.first].insts[it->second.second];
}

Value Counted::source(Value v) const {
    for (int n = 0; n < 8; ++n) {
        const ir::Inst* in = inst(v);
        if (!in) break;
        const auto* sop = std::get_if<gfx10::fields::Sop>(&in->fields);
        if (!sop) break;
        if (in->name() != "s_mov_b32" || sop->src.size() != 1 || !scalar1(sop->src[0]) || in->reads.size() != 1 ||
            !in->reads[0].first.is_s()) {
            break;
        }
        v = in->reads[0].second;
    }
    return v;
}

std::pair<Value, std::uint32_t> Counted::plus(Value v0) const {
    Value v = source(v0);
    std::uint32_t by = 0;
    for (int n = 0; n < 64; ++n) {
        const ir::Inst* in = inst(v);
        if (!in) break;
        auto s = stepped(*in);
        if (!s) break;
        by += s->second;
        v = source(s->first);
    }
    return {v, by};
}

std::optional<std::uint32_t> Counted::constant(Value v) const {
    const ir::Inst* in = inst(source(v));
    if (!in) return std::nullopt;
    const auto* sop = std::get_if<gfx10::fields::Sop>(&in->fields);
    if (!sop) return std::nullopt;
    std::string_view name = in->name();
    if (name == "s_mov_b32" && sop->src.size() == 1) return immediate(sop->src[0]);
    if (name == "s_movk_i32" && sop->src.empty() && sop->imm) return sext16(*sop->imm);
    return std::nullopt;
}

std::optional<std::uint32_t> Counted::passes(std::size_t header, const std::function<bool(std::size_t)>& back) const {
    const ir::Block& h = p_->blocks[header];
    std::optional<std::pair<std::size_t, std::size_t>> first;
    for (std::size_t k = 0; k < h.preds.size(); ++k) {
        if (!back(h.preds[k])) continue;
        if (first) return std::nullopt;
        first = std::pair{k, h.preds[k]};
    }
    if (!first) return std::nullopt;
    auto [at, latch] = *first;
    const ir::Block& l = p_->blocks[latch];
    if (l.exit.kind != ir::Exit::Kind::Branch) return std::nullopt;
    std::size_t taken = l.exit.taken, not_taken = l.exit.not_taken;
    if ((taken == header) == (not_taken == header)) return std::nullopt;
    if (l.insts.empty()) return std::nullopt;
    const ir::Inst& branch = l.insts.back();
    bool on = false;
    if (branch.name() == "s_cbranch_scc1") {
        on = true;
    } else if (branch.name() != "s_cbranch_scc0") {
        return std::nullopt;
    }
    bool stays = on == (taken == header);
    auto scc_it = std::find_if(branch.reads.begin(), branch.reads.end(), [](const auto& r) { return r.first == Reg::scc(); });
    if (scc_it == branch.reads.end()) return std::nullopt;
    const ir::Inst* cmp_inst = inst(scc_it->second);
    if (!cmp_inst) return std::nullopt;
    auto c = compare(*cmp_inst);
    if (!c) return std::nullopt;
    auto [join_v, ahead] = plus(c->v);
    auto join = std::find_if(h.phis.begin(), h.phis.end(), [&](const ir::Phi& f) { return f.value == join_v; });
    if (join == h.phis.end()) return std::nullopt;
    if (join->args.size() != h.preds.size()) return std::nullopt;
    std::optional<std::uint32_t> start;
    std::uint32_t step = 0;
    for (std::size_t i = 0; i < join->args.size(); ++i) {
        Value arg = join->args[i];
        if (i == at) {
            auto [from, by] = plus(arg);
            if (from != join->value || by == 0) return std::nullopt;
            step = by;
        } else {
            auto k = constant(arg);
            if (!k) return std::nullopt;
            if (start && *start != *k) return std::nullopt;
            start = *k;
        }
    }
    if (!start) return std::nullopt;
    std::uint32_t cur = *start;
    for (std::uint32_t n = 1; n <= FOLLOWED; ++n) {
        if (holds(c->rel, c->is_signed, cur + ahead, c->k) != stays) return n;
        cur += step;
    }
    return std::nullopt;
}

}  // namespace larp::shader::emit
