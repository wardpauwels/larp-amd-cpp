// One-to-one SSA form of a native program (the Rust module `ir`).
#include "larp/shader/ir.hpp"

#include "emit/sites.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace larp::shader::ir {

using gfx10::Instruction;
using gfx10::Operand;
namespace f = gfx10::fields;
using gfx10::Fields;

namespace {

constexpr std::size_t NO = std::numeric_limits<std::size_t>::max();

// Scalar codes 0-255 (from PARKED up: parked scalars), SCC, VGPRs 0-255.
constexpr std::size_t REGS = 256 + 1 + 256;
constexpr std::size_t WORDS = (REGS + 63) / 64;
using RegSet = std::array<std::uint64_t, WORDS>;

Reg reg_at(std::size_t i) {
    if (i < 256) return Reg::s(static_cast<std::uint8_t>(i));
    if (i == 256) return Reg::scc();
    return Reg::v(static_cast<std::uint8_t>(i - 257));
}

void insert(RegSet& set, Reg reg) {
    std::size_t i = reg.index();
    set[i / 64] |= std::uint64_t{1} << (i % 64);
}

bool contains(const RegSet& set, Reg reg) {
    std::size_t i = reg.index();
    return (set[i / 64] >> (i % 64) & 1) != 0;
}

// In Reg order, which is also index order.
std::vector<Reg> members(const RegSet& set) {
    std::vector<Reg> out;
    for (std::size_t w = 0; w < WORDS; ++w) {
        for (std::uint64_t bits = set[w]; bits != 0; bits &= bits - 1) {
            out.push_back(reg_at(w * 64 + static_cast<std::size_t>(std::countr_zero(bits))));
        }
    }
    return out;
}

// `outs` is sorted by register, and holds every register live out.
Value lookup(const std::vector<std::pair<Reg, Value>>& outs, Reg reg) {
    auto it = std::lower_bound(outs.begin(), outs.end(), reg, [](const auto& o, Reg r) { return o.first < r; });
    return it != outs.end() && it->first == reg ? it->second : NONE;
}

bool has(const auto& list, const auto& x) { return std::find(std::begin(list), std::end(list), x) != std::end(list); }

template <class T>
bool is(const Fields& fields) {
    return std::holds_alternative<T>(fields);
}

// Recomputes every block's predecessors from the exits.
void link(std::vector<Block>& blocks) {
    for (auto& block : blocks) block.preds.clear();
    for (std::size_t b = 0; b < blocks.size(); ++b) {
        for (std::size_t s : blocks[b].exit.successors()) blocks[s].preds.push_back(b);
    }
}

// Registers live into and out of each block.
std::pair<std::vector<RegSet>, std::vector<RegSet>> liveness(const std::vector<Block>& blocks,
                                                             const std::vector<std::size_t>& order) {
    RegSet empty{};
    std::vector<RegSet> uses(blocks.size(), empty), defs(blocks.size(), empty);
    for (std::size_t b = 0; b < blocks.size(); ++b) {
        for (const Inst& inst : blocks[b].insts) {
            for (const auto& [reg, _] : inst.reads) {
                if (!contains(defs[b], reg)) insert(uses[b], reg);
            }
            for (const auto& [reg, _] : inst.writes) insert(defs[b], reg);
        }
    }
    std::vector<RegSet> live_in(blocks.size(), empty), live_out(blocks.size(), empty);
    bool changed = true;
    while (changed) {
        changed = false;
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            std::size_t b = *it;
            RegSet out = empty;
            for (std::size_t s : blocks[b].exit.successors()) {
                for (std::size_t w = 0; w < WORDS; ++w) out[w] |= live_in[s][w];
            }
            RegSet inn = empty;
            for (std::size_t w = 0; w < WORDS; ++w) inn[w] = uses[b][w] | (out[w] & ~defs[b][w]);
            if (inn != live_in[b] || out != live_out[b]) {
                live_in[b] = inn;
                live_out[b] = out;
                changed = true;
            }
        }
    }
    return {std::move(live_in), std::move(live_out)};
}

// Phis are placed for every live register at every join; those whose
// arguments are all one value (or the phi itself) are replaced by it.
void remove_trivial_phis(std::vector<Block>& blocks, std::uint32_t values) {
    std::vector<Value> replaced(values);
    for (std::uint32_t i = 0; i < values; ++i) replaced[i] = Value{i};
    auto find = [&](Value v) {
        // (an unset value, read in a block no path reaches, stays as it is)
        while (v.id < replaced.size() && replaced[v.id] != v) v = replaced[v.id];
        return v;
    };
    bool changed = true;
    while (changed) {
        changed = false;
        for (Block& block : blocks) {
            std::erase_if(block.phis, [&](const Phi& phi) {
                std::optional<Value> only;
                for (Value a : phi.args) {
                    a = find(a);
                    if (a == phi.value || only == a) continue;
                    if (only) return false;
                    only = a;
                }
                if (!only) return false;
                replaced[phi.value.id] = *only;
                changed = true;
                return true;
            });
        }
    }
    for (Block& block : blocks) {
        for (Phi& phi : block.phis) {
            for (Value& a : phi.args) a = find(a);
        }
        for (Inst& inst : block.insts) {
            for (auto& [_, v] : inst.reads) v = find(v);
        }
    }
}

// Rename register reads and writes after changing edges in a reducible graph.
Program rename(std::vector<Block> blocks, bool wave64, std::uint16_t vgprs) {
    auto order = reverse_postorder(blocks);
    auto [live_in, live_out] = liveness(blocks, order);
    std::uint32_t values = 0;
    auto new_value = [&] { return Value{values++}; };
    std::vector<std::pair<Reg, Value>> inputs;
    std::vector<std::vector<std::pair<Reg, Value>>> outs(blocks.size());
    std::vector<Value> current(REGS, NONE);
    // (`current` is not cleared between blocks: a block reads only registers
    // live into it, set below, or written in it before.)
    for (std::size_t b : order) {
        Block& block = blocks[b];
        for (Reg reg : members(live_in[b])) {
            Value v;
            if (block.preds.empty()) {
                v = new_value();
                inputs.emplace_back(reg, v);
            } else if (block.preds.size() == 1) {
                // A single predecessor comes earlier in reverse postorder.
                v = lookup(outs[block.preds[0]], reg);
            } else {
                v = new_value();
                block.phis.push_back(Phi{reg, v, {}});
            }
            current[reg.index()] = v;
        }
        for (Inst& inst : block.insts) {
            for (auto& [reg, v] : inst.reads) v = current[reg.index()];
            for (auto& [reg, v] : inst.writes) {
                v = new_value();
                current[reg.index()] = v;
            }
        }
        for (Reg reg : members(live_out[b])) outs[b].emplace_back(reg, current[reg.index()]);
    }
    // The phis are in register order, as is each predecessor's `outs`: one
    // merge per predecessor finds every argument (what `lookup` would).
    for (Block& block : blocks) {
        if (block.phis.empty()) continue;
        for (Phi& phi : block.phis) phi.args.assign(block.preds.size(), NONE);
        for (std::size_t k = 0; k < block.preds.size(); ++k) {
            const auto& out = outs[block.preds[k]];
            std::size_t j = 0;
            for (Phi& phi : block.phis) {
                while (j < out.size() && out[j].first < phi.reg) ++j;
                if (j < out.size() && out[j].first == phi.reg) phi.args[k] = out[j].second;
            }
        }
    }
    remove_trivial_phis(blocks, values);
    return Program{wave64, vgprs, std::move(blocks), std::move(inputs)};
}

// A loop among the `inside` blocks entered at more than one block, with its
// entries. Loops nested in a single-entry loop are searched with its header
// removed, so one is found whenever the control flow is irreducible.
std::optional<std::pair<std::vector<bool>, std::vector<std::size_t>>> multi_entry_loop(
    const std::vector<Block>& blocks, const std::vector<bool>& inside) {
    std::size_t n = blocks.size();
    auto reach = [&](std::size_t from, bool forward) {
        std::vector<bool> seen(n, false);
        std::vector<std::size_t> stack{from};
        while (!stack.empty()) {
            std::size_t b = stack.back();
            stack.pop_back();
            auto visit = [&](std::size_t x) {
                if (inside[x] && !seen[x]) {
                    seen[x] = true;
                    stack.push_back(x);
                }
            };
            if (forward) {
                for (std::size_t x : blocks[b].exit.successors()) visit(x);
            } else {
                for (std::size_t x : blocks[b].preds) visit(x);
            }
        }
        return seen;
    };
    std::vector<bool> done(n, false);
    for (std::size_t v = 0; v < n; ++v) {
        if (!inside[v] || done[v]) continue;
        // Blocks on a cycle through `v`; `v` itself only if there is one.
        auto ahead = reach(v, true);
        auto behind = reach(v, false);
        std::vector<bool> region(n);
        for (std::size_t i = 0; i < n; ++i) region[i] = ahead[i] && behind[i];
        if (!region[v]) continue;
        std::vector<std::size_t> entries;
        for (std::size_t b = 0; b < n; ++b) {
            if (!region[b]) continue;
            done[b] = true;
        }
        for (std::size_t b = 0; b < n; ++b) {
            if (region[b] && std::any_of(blocks[b].preds.begin(), blocks[b].preds.end(),
                                         [&](std::size_t p) { return !region[p]; })) {
                entries.push_back(b);
            }
        }
        if (entries.empty()) continue;
        if (entries.size() == 1) {
            auto nested = region;
            nested[entries[0]] = false;
            if (auto found = multi_entry_loop(blocks, nested)) return found;
            continue;
        }
        return std::pair{std::move(region), std::move(entries)};
    }
    return std::nullopt;
}

void retarget(Exit& exit, const auto& to) {
    switch (exit.kind) {
    case Exit::Kind::Jump: exit.taken = to(exit.taken); break;
    case Exit::Kind::Branch:
        exit.taken = to(exit.taken);
        exit.not_taken = to(exit.not_taken);
        break;
    default: break;
    }
}

// Node splitting, before SSA. While a loop is entered at several blocks (a
// compiler-rotated loop whose peeled first test jumps into its body), the
// entry first in reverse postorder stays the header, and another entry's
// outside predecessors move to a copy of everything that entry reaches in the
// loop before the header. The copies run the same instructions, so behaviour
// is unchanged.
Result<void> split_irreducible(std::vector<Block>& blocks) {
    std::size_t limit = 4 * blocks.size() + 64;
    for (;;) {
        auto order = reverse_postorder(blocks);
        std::vector<std::size_t> index(blocks.size(), NO);
        for (std::size_t i = 0; i < order.size(); ++i) index[order[i]] = i;
        auto edge = irreducible_edge(blocks, order, index);
        if (!edge) return {};
        std::size_t from = edge->first;
        auto found = multi_entry_loop(blocks, std::vector<bool>(blocks.size(), true));
        if (!found || blocks.size() >= limit) {
            return std::unexpected(ShaderError::unsupported(blocks[from].offset, "irreducible control flow"));
        }
        auto& [region, entries] = *found;
        std::stable_sort(entries.begin(), entries.end(),
                         [&](std::size_t a, std::size_t b) { return index[a] < index[b]; });
        std::size_t header = entries[0], entry = entries[1];

        // What `entry` reaches in the loop before the header, and its copies.
        std::vector<std::size_t> copy(blocks.size(), NO);
        std::vector<std::size_t> copied;
        std::vector<std::size_t> stack{entry};
        while (!stack.empty()) {
            std::size_t b = stack.back();
            stack.pop_back();
            if (copy[b] != NO) continue;
            copy[b] = blocks.size() + copied.size();
            copied.push_back(b);
            for (std::size_t s : blocks[b].exit.successors()) {
                if (region[s] && s != header) stack.push_back(s);
            }
        }
        for (std::size_t b : copied) {
            Block block = blocks[b];
            retarget(block.exit, [&](std::size_t s) { return copy[s] == NO ? s : copy[s]; });
            blocks.push_back(std::move(block));
        }
        std::vector<std::size_t> outside;
        for (std::size_t p : blocks[entry].preds) {
            if (!region[p]) outside.push_back(p);
        }
        for (std::size_t p : outside) {
            retarget(blocks[p].exit, [&](std::size_t s) { return s == entry ? copy[entry] : s; });
        }
        link(blocks);
    }
}

// Scheduling hints, performance counters and tracing: no effect on results.
constexpr std::string_view DROPPED[] = {
    "s_nop",          "s_waitcnt",       "s_waitcnt_vscnt", "s_waitcnt_vmcnt", "s_waitcnt_expcnt",
    "s_waitcnt_lgkmcnt", "s_waitcnt_depctr", "s_wait_idle",  "s_inst_prefetch", "s_clause",
    "s_setprio",      "s_sleep",         "s_ttracedata",    "s_ttracedata_imm", "s_incperflevel",
    "s_decperflevel", "v_nop",           "v_pipeflush",     "v_clrexcp",
};

// Scalar ALU opcodes that set SCC (carry, overflow, comparison, or "result
// is not zero").
bool writes_scc(gfx10::Encoding encoding, std::string_view name) {
    using enum gfx10::Encoding;
    if (encoding == Sopc) return true;
    if (encoding == Sopk) return name.starts_with("s_cmpk_") || name == "s_addk_i32";
    std::string_view stem;
    if (auto a = name.find('_'); a != std::string_view::npos) {
        auto rest = name.substr(a + 1);
        stem = rest.substr(0, rest.find('_'));
    }
    static constexpr std::string_view STEMS[] = {
        "add",  "sub",  "addc", "subb", "min",   "max",   "and",   "or",    "xor",   "andn2",
        "orn2", "nand", "nor",  "xnor", "lshl",  "lshr",  "ashr",  "bfe",   "absdiff", "lshl1",
        "lshl2", "lshl3", "lshl4", "not", "wqm", "bcnt0", "bcnt1", "quadmask", "abs",
    };
    return name.find("saveexec") != std::string_view::npos || name.find("wrexec") != std::string_view::npos ||
           has(STEMS, stem);
}

// What an atomic with `glc` returns: the old value (for compare-and-swap,
// half the data operand).
Operand atomic_result(const Operand& data, std::string_view name) {
    if (data.kind == Operand::Kind::Vector && name.find("cmpswap") != std::string_view::npos) {
        return Operand::vector(data.code, static_cast<std::uint8_t>(data.dwords / 2));
    }
    return data;
}

// Appends the register dwords an operand names; reading `vccz`, `execz`,
// `scc` or `lds_direct` reads the register behind it.
bool add_regs(const Operand& op, std::uint8_t lanes, std::vector<Reg>& out) {
    switch (op.kind) {
    case Operand::Kind::Scalar: {
        if (op.code == gfx10::NULL_CODE) return true;
        unsigned end = unsigned{op.code} + op.dwords;
        // A machine operand ends within the machine's codes, a parked scalar
        // (`unspill`) within those past them.
        unsigned limit = op.code < PARKED ? 128 : 256;
        if (end > limit) return false;
        for (unsigned c = op.code; c < end; ++c) out.push_back(Reg::s(static_cast<std::uint8_t>(c)));
        return true;
    }
    case Operand::Kind::Vector:
        if (unsigned{op.code} + op.dwords > 256) return false;
        for (unsigned i = 0; i < op.dwords; ++i) out.push_back(Reg::v(static_cast<std::uint8_t>(op.code + i)));
        return true;
    case Operand::Kind::Const:
        switch (op.code) {
        case 251:
            for (unsigned i = 0; i < lanes; ++i) out.push_back(Reg::s(static_cast<std::uint8_t>(VCC + i)));
            break;
        case 252:
            for (unsigned i = 0; i < lanes; ++i) out.push_back(Reg::s(static_cast<std::uint8_t>(EXEC + i)));
            break;
        case 253: out.push_back(Reg::scc()); break;
        case 254: out.push_back(Reg::s(M0)); break;
        default: break;
        }
        return true;
    default: return true;
    }
}

bool contains_text(std::string_view s, std::string_view part) { return s.find(part) != std::string_view::npos; }

struct Park {
    bool save;
    std::uint8_t reg;
    std::uint8_t code;
    std::uint32_t lane;
    friend bool operator==(const Park&, const Park&) = default;
};

// `v_writelane_b32 vN, sX, K` / `v_readlane_b32 sX, vN, K`: (save, N, X, K).
std::optional<Park> parked(const Instruction& inst, const Fields& fields) {
    const auto* v = std::get_if<gfx10::Valu>(&fields);
    if (!v) return std::nullopt;
    if (v->abs != 0 || v->neg != 0 || v->opsel != 0 || v->clamp || v->omod != 0 || v->sdwa || v->dpp) {
        return std::nullopt;
    }
    auto lane = [](const Operand& op) -> std::optional<std::uint32_t> {
        if (op.kind == Operand::Kind::Const && op.code >= 128 && op.code <= 191) return op.code - 128u;
        return std::nullopt;
    };
    auto name = inst.name();
    if (!name || !v->dst || v->src.size() != 2) return std::nullopt;
    const Operand& dst = *v->dst;
    const Operand& s0 = v->src[0];
    if (*name == "v_writelane_b32" && dst.kind == Operand::Kind::Vector && s0.kind == Operand::Kind::Scalar &&
        s0.code < 105) {
        auto k = lane(v->src[1]);
        if (!k) return std::nullopt;
        return Park{true, dst.code, s0.code, *k};
    }
    if (*name == "v_readlane_b32" && dst.kind == Operand::Kind::Scalar && s0.kind == Operand::Kind::Vector &&
        dst.code < 105) {
        auto k = lane(v->src[1]);
        if (!k) return std::nullopt;
        return Park{false, s0.code, dst.code, *k};
    }
    return std::nullopt;
}

struct Move {
    std::size_t index;
    std::uint8_t dst;
    std::uint8_t src;
    friend auto operator<=>(const Move&, const Move&) = default;
};

// Scalar registers the compiler parked in lanes of a VGPR, as scalar moves
// (the Rust `unspill`, which documents the method). Returns the moves (index
// in `list`, destination code, source code) in order.
std::vector<Move> unspill(std::vector<Instruction>& list, const std::vector<std::size_t>& leaders, bool wave64,
                          std::uint8_t lanes, std::uint16_t vgprs) {
    // VGPRs used by parking alone, the scalar codes the program uses, and per
    // instruction the scalar codes it writes.
    std::array<bool, 256> stores{}, other{};
    std::array<bool, 128> used{};
    std::vector<std::optional<Park>> parks;
    std::vector<std::vector<std::uint8_t>> written, read;
    parks.reserve(list.size());
    for (const Instruction& inst : list) {
        auto name = inst.name();
        if (!name) return {};
        Fields fields = inst.fields(wave64);
        auto park = parked(inst, fields);
        auto eff = effects(inst, fields, *name, lanes, vgprs);
        if (!eff) return {};
        std::vector<std::uint8_t> codes, from;
        if (*eff) {
            auto& [reads, writes] = **eff;
            for (Reg reg : writes) {
                if (reg.is_s()) codes.push_back(reg.n);
            }
            for (Reg reg : reads) {
                if (reg.is_s()) from.push_back(reg.n);
            }
            // An M0-relative read (`v_movrels_b32`) names every VGPR from its
            // base up; the compiler indexes a small array with it, never the
            // lanes it parks scalars in. (Relative writes still do.)
            bool relative = *name == "v_movrels_b32";
            std::size_t n_reads = reads.size();
            std::size_t k = 0;
            auto visit = [&](Reg reg) {
                if (relative && k < n_reads && reg.is_v()) {
                    ++k;
                    return;
                }
                ++k;
                if (reg.is_s()) {
                    used[reg.n] = true;
                } else if (reg.is_v()) {
                    if (park && park->reg == reg.n) {
                        stores[reg.n] = true;
                    } else {
                        other[reg.n] = true;
                    }
                }
            };
            for (Reg reg : reads) visit(reg);
            for (Reg reg : writes) visit(reg);
        }
        parks.push_back(park);
        written.push_back(std::move(codes));
        read.push_back(std::move(from));
    }
    for (auto& park : parks) {
        if (park && other[park->reg]) park.reset();
    }
    if (std::all_of(parks.begin(), parks.end(), [](const auto& p) { return !p; })) return {};
    auto leader = [&](std::size_t i) { return std::binary_search(leaders.begin(), leaders.end(), list[i].offset); };
    std::vector<std::pair<std::uint8_t, std::uint32_t>> slots;
    for (const auto& p : parks) {
        if (p) slots.emplace_back(p->reg, p->lane);
    }
    std::sort(slots.begin(), slots.end());
    slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
    // instruction -> the instruction that completes its pair
    auto partner = [&](std::size_t i) -> std::optional<std::size_t> {
        if (!parks[i]) return std::nullopt;
        auto [save, reg, code, lane] = *parks[i];
        auto writes_code = [&](std::size_t j, unsigned c) {
            return std::any_of(written[j].begin(), written[j].end(), [&](std::uint8_t w) { return w == c; });
        };
        auto reads_code = [&](std::size_t j, unsigned c) {
            return std::any_of(read[j].begin(), read[j].end(), [&](std::uint8_t w) { return w == c; });
        };
        Park want{save, reg, static_cast<std::uint8_t>(code + 1), lane + 1};
        for (std::size_t j = i + 1; j < list.size() && !leader(j); ++j) {
            if (parks[j] == want) return j;
            const auto& pj = parks[j];
            bool lanes_hit = pj && pj->reg == reg && (pj->lane == lane || pj->lane == lane + 1);
            if (save) {
                if (lanes_hit || writes_code(j, code) || writes_code(j, code + 1u)) return std::nullopt;
            } else {
                if ((lanes_hit && pj->save) || writes_code(j, code) || writes_code(j, code + 1u) ||
                    reads_code(j, code + 1u)) {
                    return std::nullopt;
                }
            }
        }
        return std::nullopt;
    };
    std::vector<std::pair<std::uint8_t, std::uint32_t>> pairs;
    for (auto [reg, lane] : slots) {
        if (!wave64 ||
            std::any_of(pairs.begin(), pairs.end(), [&](const auto& p) { return p.first == reg && p.second + 1 == lane; }) ||
            !has(slots, std::pair{reg, lane + 1})) {
            continue;
        }
        std::vector<std::size_t> lower;
        std::size_t upper = 0;
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (parks[i] && parks[i]->reg == reg && parks[i]->lane == lane) lower.push_back(i);
            if (parks[i] && parks[i]->reg == reg && parks[i]->lane == lane + 1) ++upper;
        }
        bool all = true;
        std::vector<std::size_t> distinct;
        for (std::size_t i : lower) {
            auto p = partner(i);
            if (!p) {
                all = false;
            } else {
                distinct.push_back(*p);
            }
        }
        std::sort(distinct.begin(), distinct.end());
        distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
        if (all && distinct.size() == lower.size() && upper == lower.size()) pairs.emplace_back(reg, lane);
    }
    // Codes for the parked scalars: the trap temporaries (108..=123), then
    // user SGPRs the program never names, from the top, then the codes past
    // the machine's (PARKED..=254; 255 stays unused so that the code after a
    // parked one always exists).
    constexpr std::size_t past = PARKED;
    std::array<bool, 256> free{};
    for (std::size_t c = 0; c < 105; ++c) free[c] = !used[c];
    for (std::size_t c = 108; c <= 123; ++c) free[c] = !used[c];
    for (std::size_t c = past; c < 255; ++c) free[c] = true;
    std::vector<std::pair<std::pair<std::uint8_t, std::uint32_t>, std::uint8_t>> codes;
    for (auto slot : pairs) {
        std::optional<std::size_t> at;
        auto try_code = [&](std::size_t c) {
            if (!at && free[c] && free[c + 1]) at = c;
        };
        for (std::size_t c = 108; c < 123; ++c) try_code(c);
        for (std::size_t c = 104; c-- > 0;) try_code(c);
        for (std::size_t c = past; c < 254; ++c) try_code(c);
        // Not enough spare codes: leave the program as it is.
        if (!at) return {};
        free[*at] = free[*at + 1] = false;
        codes.push_back({slot, static_cast<std::uint8_t>(*at)});
        codes.push_back({{slot.first, slot.second + 1}, static_cast<std::uint8_t>(*at + 1)});
    }
    for (auto slot : slots) {
        if (std::any_of(codes.begin(), codes.end(), [&](const auto& c) { return c.first == slot; })) continue;
        std::optional<std::size_t> at;
        auto try_code = [&](std::size_t c) {
            if (!at && free[c]) at = c;
        };
        for (std::size_t c = 108; c <= 123; ++c) try_code(c);
        for (std::size_t c = 105; c-- > 0;) try_code(c);
        for (std::size_t c = past; c < 255; ++c) try_code(c);
        if (!at) return {};
        free[*at] = false;
        codes.push_back({slot, static_cast<std::uint8_t>(*at)});
    }
    auto code_of = [&](std::uint8_t reg, std::uint32_t lane) -> std::optional<std::uint8_t> {
        for (const auto& c : codes) {
            if (c.first == std::pair{reg, lane}) return c.second;
        }
        return std::nullopt;
    };
    auto put = [&](std::size_t i, gfx10::Encoding encoding, std::uint16_t opcode, std::uint32_t word) {
        list[i] = Instruction{list[i].offset, encoding, opcode, {word}};
    };
    // `s_mov_b32` / `s_mov_b64 dst, src` (SOP1, opcodes 3 and 4); `s_nop`. A
    // code from PARKED up does not fit the word: s0 stands in for it there.
    auto field = [](std::uint8_t code) -> std::uint32_t { return code < PARKED ? code : 0; };
    auto mov = [&](bool wide, std::uint8_t dst, std::uint8_t src) {
        return 0xBE800000u | field(dst) << 16 | (3u + wide) << 8 | field(src);
    };
    constexpr std::uint32_t NOP = 0xBF800000;
    struct Edit {
        std::size_t at;
        std::optional<std::tuple<bool, std::uint8_t, std::uint8_t>> mov;
    };
    std::vector<Edit> edits;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (!parks[i]) continue;
        auto [save, reg, code, lane] = *parks[i];
        auto slot = code_of(reg, lane);
        if (!slot) return {};
        if (has(pairs, std::pair{reg, lane})) {
            auto j = partner(i);
            if (!j) return {};
            // A save moves the pair where its second half is saved; a restore
            // where its first half is restored.
            std::size_t at = save ? *j : i, gone = save ? i : *j;
            auto dst = save ? *slot : code, src = save ? code : *slot;
            edits.push_back({at, std::tuple{true, dst, src}});
            edits.push_back({gone, std::nullopt});
        } else if (lane > 0 && has(pairs, std::pair{reg, lane - 1})) {
            // the upper half of a pair: moved with the lower
        } else {
            auto dst = save ? *slot : code, src = save ? code : *slot;
            edits.push_back({i, std::tuple{false, dst, src}});
        }
    }
    std::vector<Move> moves;
    for (const Edit& edit : edits) {
        if (edit.mov) {
            auto [wide, dst, src] = *edit.mov;
            put(edit.at, gfx10::Encoding::Sop1, static_cast<std::uint16_t>(3 + wide), mov(wide, dst, src));
            moves.push_back({edit.at, dst, src});
        } else {
            put(edit.at, gfx10::Encoding::Sopp, 0, NOP);
        }
    }
    std::sort(moves.begin(), moves.end());
    return moves;
}

// The natural loops of a reducible graph: per header, the blocks of its loop.
std::vector<std::pair<std::size_t, std::vector<bool>>> loops(const std::vector<Block>& blocks) {
    std::size_t n = blocks.size();
    auto order = reverse_postorder(blocks);
    std::vector<std::size_t> index(n, NO);
    for (std::size_t i = 0; i < order.size(); ++i) index[order[i]] = i;
    std::vector<std::pair<std::size_t, std::vector<bool>>> out;
    for (std::size_t q : order) {
        for (std::size_t h : blocks[q].exit.successors()) {
            if (index[h] > index[q]) continue;
            std::size_t k = out.size();
            for (std::size_t l = 0; l < out.size(); ++l) {
                if (out[l].first == h) {
                    k = l;
                    break;
                }
            }
            if (k == out.size()) {
                std::vector<bool> body(n, false);
                body[h] = true;
                out.emplace_back(h, std::move(body));
            }
            auto& body = out[k].second;
            std::vector<std::size_t> stack{q};
            while (!stack.empty()) {
                std::size_t x = stack.back();
                stack.pop_back();
                if (body[x] || index[x] == NO) continue;
                body[x] = true;
                stack.insert(stack.end(), blocks[x].preds.begin(), blocks[x].preds.end());
            }
        }
    }
    return out;
}

// The branches a stripped form left out (by the offset of the instruction)
// that must stay branches after all (see the Rust `unfit`).
std::vector<std::size_t> unfit(const Program& p) {
    std::size_t n = p.blocks.size();
    auto sites = left(p);
    if (sites.empty()) return {};
    auto order = reverse_postorder(p.blocks);
    std::vector<std::size_t> index(n, NO);
    for (std::size_t i = 0; i < order.size(); ++i) index[order[i]] = i;
    auto idom = idoms(p.blocks, order, index);
    auto all_ways = ways(p);
    std::vector<std::size_t> bad;
    for (const Left& site : sites) {
        bool behind = true;
        for (std::size_t x = 0; x < n && behind; ++x) {
            if (!site.region[x]) continue;
            std::size_t y = x;
            for (;;) {
                if (y == site.block) break;
                if (idom[y] == y || idom[y] == NO) {
                    behind = false;
                    break;
                }
                y = idom[y];
            }
        }
        // the ways a wave with no lane left may go, inside the region: no cycle
        auto next = [&](std::size_t x) {
            std::vector<std::size_t> all;
            if (all_ways[x] && site.region[all_ways[x]->header]) {
                all = {all_ways[x]->to};
            } else {
                all = p.blocks[x].exit.successors().to_vec();
            }
            std::erase_if(all, [&](std::size_t t) { return !site.region[t]; });
            return all;
        };
        // (0 new, 1 on the stack, 2 done)
        std::vector<std::uint8_t> state(n, 0);
        bool round = false;
        for (std::size_t start = 0; start < n; ++start) {
            if (!site.region[start] || state[start] != 0) continue;
            std::vector<std::pair<std::size_t, std::size_t>> stack{{start, 0}};
            state[start] = 1;
            while (!stack.empty()) {
                auto [x, k] = stack.back();
                stack.back().second += 1;
                auto succ = next(x);
                if (k < succ.size()) {
                    std::size_t t = succ[k];
                    if (state[t] == 1) {
                        round = true;
                    } else if (state[t] == 0) {
                        state[t] = 1;
                        stack.emplace_back(t, 0);
                    }
                } else {
                    state[x] = 2;
                    stack.pop_back();
                }
            }
        }
        if ((!behind || round) && !p.blocks[site.block].insts.empty()) {
            bad.push_back(p.blocks[site.block].insts.back().machine.offset);
        }
    }
    return bad;
}

// `p` with the branches closing the blocks of `which` (all `s_cbranch_execz`)
// left out (see the Rust `strip`). Nothing if no branch is left out.
std::optional<Program> strip(const Program& p, std::vector<std::size_t> which) {
    for (;;) {
        if (which.empty()) return std::nullopt;
        auto blocks = p.blocks;
        for (std::size_t b : which) {
            if (blocks[b].exit.kind == Exit::Kind::Branch) {
                blocks[b].exit = Exit::jump(blocks[b].exit.not_taken);
                // (without the repair the instruction goes, as it always did)
                if (!gone_on()) blocks[b].insts.pop_back();
            }
        }
        for (Block& block : blocks) block.phis.clear();
        link(blocks);
        if (!split_irreducible(blocks)) return std::nullopt;
        Program stripped = rename(std::move(blocks), p.wave64, p.vgprs);
        if (!gone_on()) return stripped;
        auto bad = unfit(stripped);
        if (bad.empty()) return stripped;
        std::size_t before = which.size();
        std::erase_if(which, [&](std::size_t b) {
            if (p.blocks[b].insts.empty()) return false;
            return has(bad, p.blocks[b].insts.back().machine.offset);
        });
        if (which.size() == before) return std::nullopt;
    }
}

bool ends_program(const Program& p, std::size_t b) {
    const Block& block = p.blocks[b];
    return block.exit.kind == Exit::Kind::End &&
           std::all_of(block.insts.begin(), block.insts.end(), [](const Inst& i) { return is<f::Sopp>(i.fields); });
}

thread_local bool GONE = false;

std::string list_debug(const auto& list, const auto& one) {
    std::string out = "[";
    bool first = true;
    for (const auto& x : list) {
        out += first ? "" : ", ";
        first = false;
        out += one(x);
    }
    return out + "]";
}

std::string pairs_debug(const std::vector<std::pair<Reg, Value>>& list) {
    return list_debug(list, [](const auto& p) { return std::format("({}, {})", p.first.debug(), p.second.debug()); });
}

} // namespace

std::string Reg::debug() const {
    switch (kind) {
    case Kind::S: return std::format("S({})", n);
    case Kind::Scc: return "Scc";
    default: return std::format("V({})", n);
    }
}

std::string Value::debug() const { return std::format("Value({})", id); }

Succs Exit::successors() const {
    switch (kind) {
    case Kind::Jump: return {{taken, 0}, 1};
    case Kind::Branch: return {{taken, not_taken}, 2};
    default: return {};
    }
}

std::string Exit::debug() const {
    switch (kind) {
    case Kind::Jump: return std::format("Jump({})", taken);
    case Kind::Branch: return std::format("Branch {{ taken: {}, not_taken: {} }}", taken, not_taken);
    case Kind::End: return "End";
    default: return "Indirect";
    }
}

std::string Phi::debug() const {
    return std::format("Phi {{ reg: {}, value: {}, args: {} }}", reg.debug(), value.debug(),
                       list_debug(args, [](Value v) { return v.debug(); }));
}

std::optional<Value> Inst::read(Reg reg) const {
    for (const auto& r : reads) {
        if (r.first == reg) return r.second;
    }
    return std::nullopt;
}

std::optional<Value> Inst::write(Reg reg) const {
    for (const auto& w : writes) {
        if (w.first == reg) return w.second;
    }
    return std::nullopt;
}

std::string Inst::debug() const {
    return std::format("Inst {{ machine: {}, fields: {}, reads: {}, writes: {} }}", machine.debug(),
                       gfx10::debug(fields), pairs_debug(reads), pairs_debug(writes));
}

std::string Block::debug() const {
    return std::format("Block {{ offset: {}, preds: {}, phis: {}, insts: {}, exit: {} }}", offset,
                       list_debug(preds, [](std::size_t x) { return std::to_string(x); }),
                       list_debug(phis, [](const Phi& x) { return x.debug(); }),
                       list_debug(insts, [](const Inst& x) { return x.debug(); }), exit.debug());
}

std::string Program::debug() const {
    return std::format("Program {{ wave64: {}, vgprs: {}, blocks: {}, inputs: {} }}", wave64, vgprs,
                       list_debug(blocks, [](const Block& x) { return x.debug(); }), pairs_debug(inputs));
}

std::string Way::debug() const {
    return std::format("Way {{ to: {}, header: {}, against: {} }}", to, header, against);
}

std::string Left::debug() const {
    return std::format("Left {{ block: {}, region: {}, ends: {}, to: {} }}", block,
                       list_debug(region, [](bool b) { return std::string(b ? "true" : "false"); }), ends,
                       to ? std::format("Some({})", *to) : std::string("None"));
}

Result<Program> build(Bytes code, bool wave64, std::uint16_t vgprs) {
    auto decoded = gfx10::decode(code);
    if (!decoded) return std::unexpected(decoded.error());
    std::vector<Instruction> list = std::move(*decoded);
    auto lanes = static_cast<std::uint8_t>(1 + wave64);

    std::vector<gfx10::Flow> flows;
    flows.reserve(list.size());
    std::vector<std::size_t> leaders{0};
    for (std::size_t i = 0; i < list.size(); ++i) {
        auto flow = gfx10::control(list[i], code.size(), [&](std::size_t at) -> const Instruction* {
            auto it = std::partition_point(list.begin(), list.end(), [&](const Instruction& x) { return x.offset < at; });
            return it == list.begin() ? nullptr : &*(it - 1);
        });
        if (!flow) return std::unexpected(flow.error());
        if (flow->kind == gfx10::Flow::Kind::Jump || flow->kind == gfx10::Flow::Kind::Branch) {
            leaders.push_back(flow->target);
        }
        if (flow->kind != gfx10::Flow::Kind::Next && i + 1 < list.size()) leaders.push_back(list[i + 1].offset);
        flows.push_back(*flow);
    }
    std::sort(leaders.begin(), leaders.end());
    leaders.erase(std::unique(leaders.begin(), leaders.end()), leaders.end());
    auto parked_moves = unspill(list, leaders, wave64, lanes, vgprs);
    auto block_at = [&](std::size_t offset) -> Result<std::size_t> {
        auto it = std::lower_bound(leaders.begin(), leaders.end(), offset);
        if (it == leaders.end() || *it != offset) return std::unexpected(ShaderError::isa(offset, "jump into a block"));
        return static_cast<std::size_t>(it - leaders.begin());
    };

    std::vector<Block> blocks;
    blocks.reserve(leaders.size());
    for (std::size_t offset : leaders) blocks.push_back(Block{offset, {}, {}, {}, Exit::end()});
    std::vector<std::optional<std::size_t>> next_offsets(list.size());
    for (std::size_t i = 0; i + 1 < list.size(); ++i) next_offsets[i] = list[i + 1].offset;
    for (std::size_t n = 0; n < list.size(); ++n) {
        Instruction& machine = list[n];
        gfx10::Flow flow = flows[n];
        auto next = next_offsets[n];
        std::size_t b = static_cast<std::size_t>(
            std::partition_point(leaders.begin(), leaders.end(), [&](std::size_t l) { return l <= machine.offset; }) -
            leaders.begin() - 1);
        auto name = machine.name();
        if (!name) return std::unexpected(ShaderError::unsupported(machine.offset, "unknown opcode"));
        Fields fields = machine.fields(wave64);
        // A move to or from a scalar parked in a VGPR lane (`unspill`): its
        // register codes may be ones the machine word cannot hold.
        auto pm = std::lower_bound(parked_moves.begin(), parked_moves.end(), n,
                                   [](const Move& m, std::size_t i) { return m.index < i; });
        if (pm != parked_moves.end() && pm->index == n) {
            if (auto* sop = std::get_if<f::Sop>(&fields);
                sop && sop->dst && sop->dst->kind == Operand::Kind::Scalar && !sop->src.empty() &&
                sop->src[0].kind == Operand::Kind::Scalar) {
                sop->dst->code = pm->dst;
                sop->src[0].code = pm->src;
            }
        }
        auto fallthrough = [&]() -> Result<std::size_t> {
            if (!next) return std::unexpected(ShaderError::isa(machine.offset, "falls off the code"));
            return block_at(*next);
        };
        bool ends = flow.kind != gfx10::Flow::Kind::Next || !next ||
                    std::binary_search(leaders.begin(), leaders.end(), *next);
        if (ends) {
            switch (flow.kind) {
            case gfx10::Flow::Kind::Next: {
                auto t = fallthrough();
                if (!t) return std::unexpected(t.error());
                blocks[b].exit = Exit::jump(*t);
                break;
            }
            case gfx10::Flow::Kind::Jump: {
                auto t = block_at(flow.target);
                if (!t) return std::unexpected(t.error());
                blocks[b].exit = Exit::jump(*t);
                break;
            }
            case gfx10::Flow::Kind::Branch: {
                auto t = block_at(flow.target);
                if (!t) return std::unexpected(t.error());
                auto nt = fallthrough();
                if (!nt) return std::unexpected(nt.error());
                blocks[b].exit = Exit::branch(*t, *nt);
                break;
            }
            case gfx10::Flow::Kind::Stop:
                blocks[b].exit = *name == "s_setpc_b64" ? Exit::indirect() : Exit::end();
                break;
            }
        }
        auto eff = effects(machine, fields, *name, lanes, vgprs);
        if (!eff) return std::unexpected(eff.error());
        if (*eff) {
            auto& [reads, writes] = **eff;
            // Lanes disabled in EXEC keep the old value.
            for (Reg w : writes) {
                if (w.is_v() && !has(reads, w)) reads.push_back(w);
            }
            Inst inst{std::move(machine), std::move(fields), {}, {}};
            for (Reg r : reads) inst.reads.emplace_back(r, NONE);
            for (Reg w : writes) inst.writes.emplace_back(w, NONE);
            blocks[b].insts.push_back(std::move(inst));
        }
    }
    link(blocks);
    if (!blocks[0].preds.empty()) {
        return std::unexpected(ShaderError::unsupported(0, "a branch to the program entry"));
    }
    if (auto s = split_irreducible(blocks); !s) return std::unexpected(s.error());
    return rename(std::move(blocks), wave64, vgprs);
}

Result<Program> rebuilt(const Program& p,
                        const std::function<std::optional<std::string_view>(std::vector<Block>&)>& edit) {
    auto blocks = p.blocks;
    for (Block& block : blocks) block.phis.clear();
    if (auto what = edit(blocks)) return std::unexpected(ShaderError::unsupported(0, *what));
    link(blocks);
    if (auto s = split_irreducible(blocks); !s) return std::unexpected(s.error());
    return rename(std::move(blocks), p.wave64, p.vgprs);
}

std::vector<Reg> operand_reads(const Program& p, const Inst& inst) {
    auto lanes = static_cast<std::uint8_t>(1 + (p.wave64 ? 1 : 0));
    if (auto s = emit::sites::Synthetic::of(inst.machine)) return s->operand_reads(lanes);
    auto eff = effects(inst.machine, inst.fields, inst.name(), lanes, p.vgprs);
    if (!eff || !*eff) return {};
    return std::move((*eff)->first);
}

Result<std::optional<Inst>> inst_of(Instruction machine, bool wave64, std::uint16_t vgprs) {
    auto lanes = static_cast<std::uint8_t>(1 + wave64);
    auto name = machine.name();
    if (!name) return std::unexpected(ShaderError::unsupported(machine.offset, "unknown opcode"));
    Fields fields = machine.fields(wave64);
    auto eff = effects(machine, fields, *name, lanes, vgprs);
    if (!eff) return std::unexpected(eff.error());
    if (!*eff) return std::optional<Inst>{};
    auto& [reads, writes] = **eff;
    for (Reg w : writes) {
        if (w.is_v() && !has(reads, w)) reads.push_back(w);
    }
    Inst inst{std::move(machine), std::move(fields), {}, {}};
    for (Reg r : reads) inst.reads.emplace_back(r, NONE);
    for (Reg w : writes) inst.writes.emplace_back(w, NONE);
    return std::optional<Inst>{std::move(inst)};
}

Result<Program> thread_edges(const Program& p, const std::vector<std::array<std::size_t, 3>>& edges) {
    auto blocks = p.blocks;
    for (Block& block : blocks) block.phis.clear();
    for (auto [pred, join, dest] : edges) {
        Block copy = blocks[join];
        copy.exit = Exit::jump(dest);
        std::size_t target = blocks.size();
        Exit& exit = blocks[pred].exit;
        if (exit.kind == Exit::Kind::Jump) {
            exit.taken = target;
        } else if (exit.kind == Exit::Kind::Branch) {
            if (exit.taken == join) exit.taken = target;
            if (exit.not_taken == join) exit.not_taken = target;
        }
        blocks.push_back(std::move(copy));
    }
    link(blocks);
    if (auto s = split_irreducible(blocks); !s) return std::unexpected(s.error());
    return rename(std::move(blocks), p.wave64, p.vgprs);
}

std::optional<Program> without_early_outs(const Program& p) {
    std::vector<std::size_t> which;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const Block& block = p.blocks[b];
        if (block.exit.kind == Exit::Kind::Branch && ends_program(p, block.exit.taken) && !block.insts.empty() &&
            block.insts.back().name() == "s_cbranch_execz") {
            which.push_back(b);
        }
    }
    return strip(p, std::move(which));
}

bool gone_on() { return GONE; }

bool gone_on_swap(bool on) {
    bool before = GONE;
    GONE = on;
    return before;
}

std::vector<std::optional<Way>> ways(const Program& p) {
    std::size_t n = p.blocks.size();
    auto all = loops(p.blocks);
    auto order = reverse_postorder(p.blocks);
    std::vector<std::size_t> index(n, NO);
    for (std::size_t i = 0; i < order.size(); ++i) index[order[i]] = i;
    auto size = [](const std::pair<std::size_t, std::vector<bool>>& l) {
        return static_cast<std::size_t>(std::count(l.second.begin(), l.second.end(), true));
    };
    // per block: its innermost loop (the first of the smallest)
    std::vector<std::optional<std::size_t>> inner(n);
    for (std::size_t b = 0; b < n; ++b) {
        for (std::size_t l = 0; l < all.size(); ++l) {
            if (all[l].second[b] && (!inner[b] || size(all[l]) < size(all[*inner[b]]))) inner[b] = l;
        }
    }
    constexpr std::size_t NEVER = NO;
    std::vector<std::optional<Way>> out(n);
    for (std::size_t l = 0; l < all.size(); ++l) {
        std::size_t header = all[l].first;
        const auto& body = all[l].second;
        // blocks to the nearest block outside the loop, along edges that go on
        std::vector<std::size_t> far(n, NEVER);
        auto step = [&](std::size_t from, std::size_t to) -> std::size_t {
            if (!body[to]) return 0;
            if (index[to] <= index[from]) return NEVER;
            return far[to];
        };
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            std::size_t b = *it;
            if (!body[b]) continue;
            std::optional<std::size_t> nearest;
            for (std::size_t t : p.blocks[b].exit.successors()) {
                std::size_t d = step(b, t);
                if (!nearest || d < *nearest) nearest = d;
            }
            far[b] = !nearest ? NEVER : *nearest == NEVER ? NEVER : *nearest + 1;
        }
        for (std::size_t b = 0; b < n; ++b) {
            if (inner[b] != l) continue;
            const Exit& exit = p.blocks[b].exit;
            if (exit.kind != Exit::Kind::Branch) continue;
            std::size_t taken = exit.taken, not_taken = exit.not_taken;
            std::size_t t = step(b, taken), fl = step(b, not_taken);
            auto way = [&](std::size_t to, bool against) { return std::optional<Way>{Way{to, header, against}}; };
            // the way of a lane that is in no mask
            std::optional<std::array<std::size_t, 4>> masked;
            if (!p.blocks[b].insts.empty()) {
                auto last = p.blocks[b].insts.back().name();
                if (last == "s_cbranch_execz" || last == "s_cbranch_vccz") {
                    masked = std::array{taken, t, not_taken, fl};
                } else if (last == "s_cbranch_execnz" || last == "s_cbranch_vccnz") {
                    masked = std::array{not_taken, fl, taken, t};
                }
            }
            if (masked) {
                auto [own, d, other, d2] = *masked;
                if (d != NEVER) {
                    out[b] = way(own, false);
                } else if (d2 != NEVER) {
                    out[b] = way(other, true);
                } else {
                    out[b] = std::nullopt;
                }
            } else if (t < fl) {
                out[b] = way(taken, false);
            } else if (t > fl) {
                out[b] = way(not_taken, false);
            } else {
                out[b] = std::nullopt;
            }
        }
    }
    return out;
}

std::optional<Program> without_skips(const Program& p, bool deep) {
    std::size_t n = p.blocks.size();
    // Scalars moved from register to register are the value they copy.
    std::unordered_map<std::uint32_t, Value> copy;
    // Values something reads, directly or through joins.
    std::unordered_set<std::uint32_t> live;
    auto idle = [&](const Inst& inst) {
        auto name = inst.name();
        return is<f::Sop>(inst.fields) &&
               !(name.starts_with("s_setpc") || name.starts_with("s_swappc") || name.starts_with("s_call") ||
                 name.starts_with("s_rfe") || name.starts_with("s_movrel") || name.starts_with("s_subvector")) &&
               std::all_of(inst.writes.begin(), inst.writes.end(),
                           [&](const auto& w) { return !live.contains(w.second.id); });
    };
    auto scalar_move = [](const Inst& inst) {
        auto name = inst.name();
        if (!(name == "s_mov_b32" || name == "s_mov_b64") || inst.reads.size() != inst.writes.size()) return false;
        for (const auto& r : inst.reads) {
            if (!r.first.is_s()) return false;
        }
        for (const auto& w : inst.writes) {
            if (!w.first.is_s()) return false;
        }
        return true;
    };
    for (const Block& block : p.blocks) {
        for (const Inst& inst : block.insts) {
            if (scalar_move(inst)) {
                for (std::size_t i = 0; i < inst.writes.size(); ++i) {
                    copy[inst.writes[i].second.id] = inst.reads[i].second;
                }
            }
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (const Block& block : p.blocks) {
            for (const Inst& inst : block.insts) {
                if (!idle(inst)) {
                    for (const auto& r : inst.reads) changed |= live.insert(r.second.id).second;
                }
            }
            for (const Phi& phi : block.phis) {
                if (live.contains(phi.value.id)) {
                    for (Value a : phi.args) changed |= live.insert(a.id).second;
                }
            }
        }
    }
    auto root = [&](Value v) {
        while (deep) {
            auto it = copy.find(v.id);
            if (it == copy.end()) break;
            v = it->second;
        }
        return v;
    };
    // Port of Darner water mosaic fix (`water_shading:CS_TransmissionVolumetrics_Tiled`):
    // keep `s_cbranch_execz` skips whose skipped region contains a loop that
    // never ends when EXEC is empty (otherwise the watchdog aborts the tile and
    // leaves dark 8x8 mosaic slabs on the water surface, Issue #24).
    using Facts = std::pair<std::set<Value>, std::map<Value, bool>>;
    using State = std::tuple<std::size_t, std::size_t, Facts>;
    auto exec = [](const std::pair<Reg, Value>& r) { return r.first.is_s() && (r.first.n == EXEC || r.first.n == EXEC + 1); };
    auto empty_mask = [](const Inst& inst, const Facts& facts, std::uint8_t low) {
        bool any = false;
        for (const auto& r : inst.reads) {
            if (r.first.is_s() && (r.first.n == low || r.first.n == low + 1)) {
                any = true;
                if (!facts.first.contains(r.second)) return false;
            }
        }
        return any;
    };
    auto stalls = [&](std::size_t b, std::size_t target, std::size_t first, const std::vector<bool>& inside) -> bool {
        if (p.blocks[b].insts.empty()) return false;
        const Inst& branch = p.blocks[b].insts.back();
        Facts facts;
        for (const auto& r : branch.reads) {
            if (exec(r)) facts.first.insert(r.second);
        }
        if (facts.first.empty()) return false;
        auto set = [](Facts& facts, Value v, bool empty, std::optional<bool> scc) {
            if (empty) {
                facts.first.insert(v);
            } else {
                facts.first.erase(v);
            }
            if (scc) {
                facts.second[v] = *scc;
            } else {
                facts.second.erase(v);
            }
        };
        auto step = [&](State state) -> std::pair<bool, std::vector<State>> {
            auto& [x, from, facts] = state;
            const Block& block = p.blocks[x];
            std::optional<std::size_t> at;
            for (std::size_t i = 0; i < block.preds.size(); ++i) {
                if (block.preds[i] == from) {
                    at = i;
                    break;
                }
            }
            std::vector<std::tuple<Value, bool, std::optional<bool>>> merged;
            for (const Phi& phi : block.phis) {
                if (at && *at < phi.args.size()) {
                    Value a = phi.args[*at];
                    std::optional<bool> s;
                    if (auto it = facts.second.find(a); it != facts.second.end()) s = it->second;
                    merged.emplace_back(phi.value, facts.first.contains(a), s);
                } else {
                    merged.emplace_back(phi.value, false, std::nullopt);
                }
            }
            for (auto& [v, empty, scc] : merged) set(facts, v, empty, scc);
            for (const Inst& inst : block.insts) {
                auto name = inst.name();
                bool none = empty_mask(inst, facts, EXEC);
                std::vector<bool> empty(inst.writes.size(), false);
                std::optional<bool> scc;
                if (scalar_move(inst)) {
                    for (std::size_t i = 0; i < empty.size(); ++i) empty[i] = facts.first.contains(inst.reads[i].second);
                } else if (none && contains_text(name, "saveexec")) {
                    bool narrows = name.starts_with("s_and_saveexec") || name.starts_with("s_andn1_saveexec");
                    for (std::size_t i = 0; i < empty.size(); ++i) {
                        const auto& w = inst.writes[i];
                        empty[i] = w.first.is_s() ? (exec(w) ? narrows : true) : false;
                    }
                    if (narrows) scc = false;
                } else if (none && name.starts_with("v_cmp")) {
                    std::fill(empty.begin(), empty.end(), true);
                }
                for (std::size_t i = 0; i < empty.size(); ++i) {
                    const auto& w = inst.writes[i];
                    set(facts, w.second, empty[i], w.first.kind == Reg::Kind::Scc ? scc : std::nullopt);
                }
            }
            auto on = [&](std::size_t t, Facts fs, std::vector<State>& out) {
                if (t != target && inside[t]) out.emplace_back(t, x, std::move(fs));
            };
            std::vector<State> next;
            switch (block.exit.kind) {
            case Exit::Kind::Jump: on(block.exit.taken, std::move(facts), next); return {true, std::move(next)};
            case Exit::Kind::Branch: {
                std::size_t taken = block.exit.taken, not_taken = block.exit.not_taken;
                std::optional<std::size_t> decided;
                if (!block.insts.empty()) {
                    const Inst& last = block.insts.back();
                    auto name = last.name();
                    if (name == "s_cbranch_execz") {
                        if (empty_mask(last, facts, EXEC)) decided = taken;
                    } else if (name == "s_cbranch_execnz") {
                        if (empty_mask(last, facts, EXEC)) decided = not_taken;
                    } else if (name == "s_cbranch_vccz") {
                        if (empty_mask(last, facts, VCC)) decided = taken;
                    } else if (name == "s_cbranch_vccnz") {
                        if (empty_mask(last, facts, VCC)) decided = not_taken;
                    } else if (name == "s_cbranch_scc0" || name == "s_cbranch_scc1") {
                        if (auto v = last.read(Reg::scc())) {
                            if (auto it = facts.second.find(*v); it != facts.second.end()) {
                                decided = it->second == (name == "s_cbranch_scc1") ? taken : not_taken;
                            }
                        }
                    }
                }
                if (decided) {
                    on(*decided, std::move(facts), next);
                    return {true, std::move(next)};
                }
                on(taken, facts, next);
                on(not_taken, std::move(facts), next);
                return {false, std::move(next)};
            }
            default: return {false, {}};
            }
        };
        auto decided_cycle = [&](State start) {
            std::set<State> seen;
            std::vector<State> work{std::move(start)};
            std::uint32_t budget = 20000;
            while (!work.empty()) {
                State at = std::move(work.back());
                work.pop_back();
                if (!seen.insert(at).second) continue;
                std::vector<State> chain{at};
                for (;;) {
                    budget -= 1;
                    if (budget == 0) return false;
                    auto [decided, next] = step(at);
                    if (!decided) {
                        for (auto& s : next) work.push_back(std::move(s));
                        break;
                    }
                    if (next.empty()) break;
                    State nx = std::move(next[0]);
                    if (has(chain, nx)) return true;
                    if (!seen.insert(nx).second) break;
                    chain.push_back(nx);
                    at = std::move(nx);
                }
            }
            return false;
        };
        auto any_cycle = [&](State start) {
            std::set<State> visiting, finished;
            std::vector<std::pair<bool, State>> work;
            work.emplace_back(false, std::move(start));
            std::uint32_t budget = 20000;
            while (!work.empty()) {
                auto [leaving, state] = std::move(work.back());
                work.pop_back();
                if (leaving) {
                    visiting.erase(state);
                    finished.insert(std::move(state));
                    continue;
                }
                if (finished.contains(state)) continue;
                if (budget == 0 || !visiting.insert(state).second) return true;
                budget -= 1;
                auto [_, next] = step(state);
                work.emplace_back(true, std::move(state));
                for (auto& s : next) work.emplace_back(false, std::move(s));
            }
            return false;
        };
        bool reads_lanes = false;
        for (std::size_t x = 0; x < n && !reads_lanes; ++x) {
            if (!inside[x]) continue;
            for (const Inst& i : p.blocks[x].insts) {
                if (i.name().starts_with("v_readfirstlane") || i.name().starts_with("v_readlane")) {
                    reads_lanes = true;
                    break;
                }
            }
        }
        State start{first, b, std::move(facts)};
        return decided_cycle(start) || (reads_lanes && any_cycle(std::move(start)));
    };
    // The region a skip of `b` to `target` leaves out, if it is a pure skip.
    auto skipped = [&](std::size_t b, std::size_t target, std::size_t first) -> bool {
        std::vector<bool> inside(n, false);
        std::vector<std::size_t> stack{first};
        while (!stack.empty()) {
            std::size_t x = stack.back();
            stack.pop_back();
            if (x == target || inside[x]) continue;
            if (x == b) return false; // a loop back to the branch
            inside[x] = true;
            const Exit& exit = p.blocks[x].exit;
            if (exit.kind == Exit::Kind::End || exit.kind == Exit::Kind::Indirect) return false;
            for (std::size_t s : exit.successors()) stack.push_back(s);
        }
        // entered only through the branch
        for (std::size_t x = 0; x < n; ++x) {
            if (!inside[x]) continue;
            for (std::size_t q : p.blocks[x].preds) {
                if (q != b && !inside[q]) return false;
            }
        }
        // the join sees no scalar the region changed
        const Block& join = p.blocks[target];
        for (const Phi& phi : join.phis) {
            bool scalar = phi.reg.kind == Reg::Kind::S ? phi.reg.n != 126 && phi.reg.n != 127
                                                       : phi.reg.kind == Reg::Kind::Scc;
            // (a join nothing reads shows no one the difference)
            if (!scalar || (deep && !live.contains(phi.value.id))) continue;
            std::vector<Value> before;
            std::size_t m = std::min(join.preds.size(), phi.args.size());
            for (std::size_t i = 0; i < m; ++i) {
                if (join.preds[i] == b) before.push_back(root(phi.args[i]));
            }
            for (std::size_t i = 0; i < m; ++i) {
                if (inside[join.preds[i]] && !has(before, root(phi.args[i]))) return false;
            }
        }
        // Other ways into the join than the branch and the region change
        // nothing in that.
        if (!deep) {
            for (std::size_t q : join.preds) {
                if (q != b && !inside[q]) return false;
            }
        }
        if (stalls(b, target, first, inside)) return false;
        return true;
    };
    std::vector<std::size_t> which;
    for (std::size_t b = 0; b < n; ++b) {
        const Block& block = p.blocks[b];
        if (block.exit.kind != Exit::Kind::Branch) continue;
        if (!block.insts.empty() && block.insts.back().name() == "s_cbranch_execz" &&
            (ends_program(p, block.exit.taken) || skipped(b, block.exit.taken, block.exit.not_taken))) {
            which.push_back(b);
        }
    }
    return strip(p, std::move(which));
}

std::vector<Left> left(const Program& p) {
    std::size_t n = p.blocks.size();
    std::vector<Left> out;
    for (std::size_t b = 0; b < n; ++b) {
        const Block& block = p.blocks[b];
        if (block.exit.kind != Exit::Kind::Jump || block.insts.empty()) continue;
        std::size_t first = block.exit.taken;
        const Inst& last = block.insts.back();
        if (last.name() != "s_cbranch_execz") continue;
        auto next = static_cast<std::int64_t>(last.machine.offset) + 4 * static_cast<std::int64_t>(last.machine.words.size());
        auto target = next + 4 * std::int64_t{static_cast<std::int16_t>(static_cast<std::uint16_t>(last.machine.words[0]))};
        auto at_target = [&](std::size_t x) { return static_cast<std::int64_t>(p.blocks[x].offset) == target; };
        std::vector<bool> region(n, false);
        std::vector<std::size_t> stack{first};
        while (!stack.empty()) {
            std::size_t x = stack.back();
            stack.pop_back();
            if (at_target(x) || region[x]) continue;
            region[x] = true;
            for (std::size_t s : p.blocks[x].exit.successors()) stack.push_back(s);
        }
        bool ends = false;
        std::optional<std::size_t> to;
        for (std::size_t x = 0; x < n; ++x) {
            if (!at_target(x)) continue;
            if (p.blocks[x].exit.kind == Exit::Kind::End) ends = true;
            if (!to) to = x;
        }
        out.push_back(Left{b, std::move(region), ends, to});
    }
    return out;
}

std::vector<std::size_t> reverse_postorder(const std::vector<Block>& blocks) {
    std::vector<bool> seen(blocks.size(), false);
    std::vector<std::size_t> post;
    post.reserve(blocks.size());
    std::vector<std::pair<std::size_t, std::size_t>> stack{{0, 0}};
    seen[0] = true;
    while (!stack.empty()) {
        auto [b, i] = stack.back();
        stack.back().second += 1;
        auto succ = blocks[b].exit.successors();
        if (i < succ.size()) {
            std::size_t s = succ[i];
            if (!seen[s]) {
                seen[s] = true;
                stack.emplace_back(s, 0);
            }
        } else {
            post.push_back(b);
            stack.pop_back();
        }
    }
    std::reverse(post.begin(), post.end());
    return post;
}

std::optional<std::pair<std::size_t, std::size_t>> irreducible_edge(const std::vector<Block>& blocks,
                                                                     const std::vector<std::size_t>& order,
                                                                     const std::vector<std::size_t>& index) {
    if (order.empty()) return std::nullopt;
    std::size_t entry = order[0];
    auto idom = idoms(blocks, order, index);
    for (std::size_t b : order) {
        for (std::size_t s : blocks[b].exit.successors()) {
            if (index[s] > index[b]) continue;
            std::size_t d = b;
            while (d != s && d != entry) d = idom[d];
            if (d != s) return std::pair{b, s};
        }
    }
    return std::nullopt;
}

std::vector<std::size_t> idoms(const std::vector<Block>& blocks, const std::vector<std::size_t>& order,
                               const std::vector<std::size_t>& index) {
    std::vector<std::size_t> idom(blocks.size(), NO);
    if (order.empty()) return idom;
    std::size_t entry = order[0];
    idom[entry] = entry;
    auto intersect = [&](std::size_t a, std::size_t b) {
        while (a != b) {
            while (index[a] > index[b]) a = idom[a];
            while (index[b] > index[a]) b = idom[b];
        }
        return a;
    };
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t i = 1; i < order.size(); ++i) {
            std::size_t b = order[i];
            std::size_t fresh = NO;
            for (std::size_t q : blocks[b].preds) {
                if (idom[q] == NO) continue;
                fresh = fresh == NO ? q : intersect(q, fresh);
            }
            if (idom[b] != fresh) {
                idom[b] = fresh;
                changed = true;
            }
        }
    }
    return idom;
}

Result<std::optional<Effects>> effects(const Instruction& inst, const Fields& fields, std::string_view name,
                                       std::uint8_t lanes, std::uint16_t vgprs) {
    if (has(DROPPED, name)) return std::optional<Effects>{};
    auto unsupported = [&] { return std::unexpected(ShaderError::unsupported(inst.offset, name)); };
    auto mask = [&](std::uint8_t code, std::vector<Reg>& out) {
        for (unsigned i = 0; i < lanes; ++i) out.push_back(Reg::s(static_cast<std::uint8_t>(code + i)));
    };
    std::vector<Reg> r, w;
    bool bad = false;
    auto regs = [&](const Operand& op, std::vector<Reg>& out) {
        if (!add_regs(op, lanes, out)) bad = true;
        return !bad;
    };
    auto out_of_bounds = [&] { return std::unexpected(ShaderError::isa(inst.offset, "register range out of bounds")); };
#define REGS(op, out)                                                                                                  \
    if (!regs(op, out)) return out_of_bounds()
    bool vector = !(is<f::Sop>(fields) || is<f::Sopp>(fields) || is<f::Smem>(fields));
    if (const auto* sop = std::get_if<f::Sop>(&fields)) {
        if (name.starts_with("s_movrel") || name.starts_with("s_subvector_loop") || name == "s_call_b64" ||
            name == "s_rfe_b64") {
            return unsupported();
        }
        for (const Operand& s : sop->src) {
            REGS(s, r);
        }
        if (sop->dst) {
            REGS(*sop->dst, w);
            // These change (or may keep) the destination's old value.
            if (name.starts_with("s_bitset") || name.starts_with("s_cmov") || name == "s_addk_i32" ||
                name == "s_mulk_i32") {
                REGS(*sop->dst, r);
            }
        }
        if (name == "s_addc_u32" || name == "s_subb_u32" || name == "s_cmovk_i32" || name.starts_with("s_cselect_") ||
            name.starts_with("s_cmov_")) {
            r.push_back(Reg::scc());
        }
        if (contains_text(name, "saveexec") || contains_text(name, "wrexec")) {
            mask(EXEC, r);
            mask(EXEC, w);
        }
        if (writes_scc(inst.encoding, name)) w.push_back(Reg::scc());
    } else if (is<f::Sopp>(fields)) {
        if (name == "s_cbranch_scc0" || name == "s_cbranch_scc1") {
            r.push_back(Reg::scc());
        } else if (name == "s_cbranch_vccz" || name == "s_cbranch_vccnz") {
            mask(VCC, r);
        } else if (name == "s_cbranch_execz" || name == "s_cbranch_execnz") {
            mask(EXEC, r);
        } else if (name == "s_sendmsg" || name == "s_sendmsghalt") {
            r.push_back(Reg::s(M0));
        } else {
            static constexpr std::string_view NOTHING[] = {
                "s_endpgm", "s_endpgm_saved", "s_endpgm_ordered_ps_done", "s_code_end", "s_branch",
                "s_barrier", "s_icache_inv", "s_wakeup", "s_round_mode", "s_denorm_mode",
            };
            if (!has(NOTHING, name)) return unsupported();
        }
    } else if (const auto* smem = std::get_if<f::Smem>(&fields)) {
        if (name == "s_memtime" || name == "s_memrealtime" || name == "s_get_waveid_in_workgroup") {
            if (!smem->data) return unsupported();
            REGS(*smem->data, w);
        } else if (name == "s_gl1_inv" || name == "s_dcache_inv" || name == "s_dcache_wb") {
        } else if (contains_text(name, "_load_") || contains_text(name, "_store_")) {
            REGS(smem->base, r);
            REGS(smem->soffset, r);
            if (!smem->data) return unsupported();
            if (contains_text(name, "_load_")) {
                REGS(*smem->data, w);
            } else {
                REGS(*smem->data, r);
            }
        } else {
            return unsupported();
        }
    } else if (const auto* v = std::get_if<gfx10::Valu>(&fields)) {
        bool src_indexed = false, dst_indexed = false;
        if (name == "v_movrels_b32") {
            src_indexed = true;
        } else if (name == "v_movreld_b32") {
            dst_indexed = true;
        } else if (name == "v_movrelsd_b32" || name == "v_movrelsd_2_b32" || name == "v_swaprel_b32") {
            src_indexed = dst_indexed = true;
        }
        // v[reg + M0] for any M0 that stays inside the program's VGPRs.
        auto indexed = [&](const Operand& op, std::vector<Reg>& out) {
            if (op.kind == Operand::Kind::Vector && op.code < vgprs) {
                for (unsigned x = op.code; x < vgprs; ++x) out.push_back(Reg::v(static_cast<std::uint8_t>(x)));
                return true;
            }
            return false;
        };
        auto relative_bad = [&] {
            return std::unexpected(ShaderError::isa(inst.offset, "relative VGPR base outside the program's VGPRs"));
        };
        for (std::size_t i = 0; i < v->src.size(); ++i) {
            if (i == 0 && src_indexed) {
                if (!indexed(v->src[i], r)) return relative_bad();
            } else {
                REGS(v->src[i], r);
            }
        }
        // GFX10 compares into EXEC write nothing else.
        if (name.starts_with("v_cmpx")) {
            mask(EXEC, w);
        } else if (v->dst) {
            if (dst_indexed) {
                if (!indexed(*v->dst, w)) return relative_bad();
            } else {
                REGS(*v->dst, w);
            }
        }
        if (v->carry) {
            REGS(*v->carry, w);
        }
        if (name == "v_swap_b32") {
            REGS(v->src.at(0), w);
            if (v->dst) {
                REGS(*v->dst, r);
            }
        } else if (name == "v_swaprel_b32") {
            if (!indexed(v->src.at(0), w)) return relative_bad();
            if (v->dst && !indexed(*v->dst, r)) return relative_bad();
        } else if (name == "v_div_fmas_f32" || name == "v_div_fmas_f64") {
            mask(VCC, r);
        }
        if (name.starts_with("v_interp_") || src_indexed || dst_indexed) r.push_back(Reg::s(M0));
    } else if (const auto* vi = std::get_if<f::Vintrp>(&fields)) {
        REGS(vi->src, r);
        r.push_back(Reg::s(M0));
        REGS(vi->dst, w);
    } else if (const auto* ds = std::get_if<f::Ds>(&fields)) {
        if (ds->addr) {
            REGS(*ds->addr, r);
        }
        for (const Operand& o : ds->data) {
            REGS(o, r);
        }
        if (ds->dst) {
            REGS(*ds->dst, w);
        }
        if (ds->gds || name.starts_with("ds_gws") || contains_text(name, "addtid") || name == "ds_ordered_count" ||
            name == "ds_append" || name == "ds_consume") {
            r.push_back(Reg::s(M0));
        }
    } else if (const auto* buf = std::get_if<f::Buffer>(&fields)) {
        if (buf->offen || buf->idxen) {
            REGS(buf->addr, r);
        }
        REGS(buf->rsrc, r);
        REGS(buf->soffset, r);
        if (buf->lds) r.push_back(Reg::s(M0));
        if (buf->data) {
            if (contains_text(name, "_load_")) {
                if (!buf->lds) {
                    REGS(*buf->data, w);
                }
            } else if (contains_text(name, "_store_")) {
                REGS(*buf->data, r);
            } else if (contains_text(name, "_atomic_")) {
                REGS(*buf->data, r);
                if (buf->cache.glc) {
                    REGS(atomic_result(*buf->data, name), w);
                }
            } else {
                return unsupported();
            }
        }
    } else if (const auto* img = std::get_if<f::Image>(&fields)) {
        for (const Operand& a : img->addr) {
            REGS(a, r);
        }
        REGS(img->rsrc, r);
        if (img->sampler) {
            REGS(*img->sampler, r);
        }
        if (contains_text(name, "_store")) {
            REGS(img->data, r);
        } else if (contains_text(name, "_atomic_")) {
            REGS(img->data, r);
            if (img->cache.glc) {
                REGS(atomic_result(img->data, name), w);
            }
        } else {
            REGS(img->data, w);
        }
    } else if (const auto* fl = std::get_if<f::Flat>(&fields)) {
        for (const auto* o : {&fl->addr, &fl->data, &fl->saddr}) {
            if (*o) {
                REGS(**o, r);
            }
        }
        if (fl->dst) {
            REGS(*fl->dst, w);
        }
    } else if (const auto* ex = std::get_if<f::Exp>(&fields)) {
        for (const auto& s : ex->src) {
            if (s) {
                REGS(*s, r);
            }
        }
    }
#undef REGS
    if (vector) mask(EXEC, r);
    std::vector<Reg> seen;
    seen.reserve(r.size());
    std::erase_if(r, [&](Reg reg) {
        bool fresh = !has(seen, reg);
        seen.push_back(reg);
        return !fresh;
    });
    return std::optional<Effects>{Effects{std::move(r), std::move(w)}};
}

} // namespace larp::shader::ir
