// The checks of `plan` (the Rust `emit::sites`, from `plan` to `unknown_bits`):
// what proves that a listed walk may be replaced by a host query. Every comment
// of the Rust crate holds here; this keeps only those that say how the code is
// laid out.
#include <algorithm>
#include <format>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "emit/sites.hpp"
#include "emit/made.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/resource.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::emit::sites {

namespace {

using gfx10::Operand;
using gfx10::Valu;
namespace gf = gfx10::fields;
using ir::Block;
using ir::Exit;
using ir::Inst;
using ir::Program;
using ir::Reg;
using ir::Value;
using structure::Atom;
using structure::Bool;
using structure::Bools;
using structure::Structured;

using Error = std::string;
template <class T>
using Checked = std::expected<T, Error>;
using Fail = std::unexpected<Error>;

constexpr const char* TOO_LARGE = "lane conditions too large";
constexpr std::size_t ANYWHERE = SIZE_MAX;
constexpr std::size_t UNREACHED = SIZE_MAX;

using Reads = std::map<std::size_t, Bool>;
using Live = std::map<Reg, Reads>;
using Of = std::unordered_map<Value, Bool>;
using Values = std::unordered_set<Value>;

template <class T>
bool is(const gfx10::Fields& f) {
    return std::holds_alternative<T>(f);
}

bool contains(const std::vector<Reg>& v, Reg r) { return std::find(v.begin(), v.end(), r) != v.end(); }

// ---- Program helpers ----

// The one block at `offset` (copies of blocks share an offset: then none).
std::optional<std::size_t> block_at(const Program& p, std::size_t offset) {
    std::optional<std::size_t> found;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (p.blocks[b].offset != offset) continue;
        if (found) return std::nullopt;
        found = b;
    }
    return found;
}

// The instruction at `offset`, if exactly one has it: (block, index).
std::optional<std::pair<std::size_t, std::size_t>> unique_inst(const Program& p, std::size_t offset) {
    std::optional<std::pair<std::size_t, std::size_t>> found;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        for (std::size_t i = 0; i < p.blocks[b].insts.size(); ++i) {
            if (p.blocks[b].insts[i].machine.offset != offset) continue;
            if (found) return std::nullopt;
            found = {b, i};
        }
    }
    return found;
}

// The instruction at `offset`, with its block.
std::optional<std::pair<std::size_t, const Inst*>> inst_at(const Program& p, std::size_t offset) {
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        for (const Inst& i : p.blocks[b].insts) {
            if (i.machine.offset == offset) return std::pair{b, &i};
        }
    }
    return std::nullopt;
}

// The registers of an operand (scalars and VGPRs only).
std::vector<Reg> regs_of(const Operand& op) {
    std::vector<Reg> out;
    if (op.kind == Operand::Kind::Scalar) {
        for (std::uint8_t k = 0; k < op.dwords; ++k) out.push_back(Reg::s(static_cast<std::uint8_t>(op.code + k)));
    } else if (op.kind == Operand::Kind::Vector) {
        for (std::uint8_t k = 0; k < op.dwords; ++k) out.push_back(Reg::v(static_cast<std::uint8_t>(op.code + k)));
    }
    return out;
}

// The highest VGPR any instruction names.
std::optional<std::uint8_t> highest_vgpr(const Program& p) {
    std::optional<std::uint8_t> high;
    for (const Block& b : p.blocks) {
        for (const Inst& i : b.insts) {
            for (const auto* list : {&i.reads, &i.writes}) {
                for (auto [r, v] : *list) {
                    if (r.is_v() && (!high || r.n > *high)) high = r.n;
                }
            }
        }
    }
    return high;
}

// The VGPRs whose old value `inst` reads in the lanes it writes.
std::vector<Reg> old_reads(const Inst& inst) {
    std::string_view name = inst.name();
    bool keeps = false;
    if (const auto* v = std::get_if<Valu>(&inst.fields)) {
        keeps = name.find("mac_") != std::string_view::npos ||
                (name.starts_with("v_dot") && name.find("c_") != std::string_view::npos) ||
                name == "v_writelane_b32" ||
                (v->sdwa ? v->sdwa->dst_sel < 6 && v->sdwa->dst_unused == 2 : partial(name));
    } else {
        keeps = (name.find("load") != std::string_view::npos || name.find("read") != std::string_view::npos) &&
                (name.ends_with("_d16") || name.ends_with("_d16_hi"));
    }
    std::vector<Reg> out;
    if (!keeps) return out;
    for (auto [r, v] : inst.writes) {
        if (r.is_v()) out.push_back(r);
    }
    return out;
}

// The registers `inst` reads as operands, with the old values of `old_reads`.
std::vector<Reg> reads_of(const Program& p, const Inst& inst) {
    std::vector<Reg> regs = ir::operand_reads(p, inst);
    for (Reg r : old_reads(inst)) {
        if (!contains(regs, r)) regs.push_back(r);
    }
    return regs;
}

// The value of an integer constant operand.
std::optional<std::uint32_t> constant(const Operand& op) {
    if (op.kind == Operand::Kind::Const) {
        if (op.code >= 128 && op.code <= 192) return std::uint32_t{op.code} - 128u;
        if (op.code >= 193 && op.code <= 208) return static_cast<std::uint32_t>(192 - static_cast<int>(op.code));
        return std::nullopt;
    }
    if (op.kind == Operand::Kind::Literal) return op.value;
    return std::nullopt;
}

bool plain_valu(const Valu& v) {
    return v.abs == 0 && v.neg == 0 && v.opsel == 0 && !v.clamp && v.omod == 0 && !v.sdwa && !v.dpp;
}

// Whether `inst` reads `r` only as the committed-status test reads a node pointer.
bool status_test(const Inst& inst, Reg r) {
    if (!r.is_v()) return false;
    const auto* v = std::get_if<Valu>(&inst.fields);
    if (!v || !plain_valu(*v)) return false;
    std::string_view name = inst.name();
    std::uint8_t code = 0;
    if (name == "v_cmp_eq_u32" || name == "v_cmp_ne_u32" || name == "v_cmpx_eq_u32" || name == "v_cmpx_ne_u32" ||
        name == "v_cmp_eq_i32" || name == "v_cmp_ne_i32" || name == "v_cmpx_eq_i32" || name == "v_cmpx_ne_i32") {
        code = 128;
    } else if (name == "v_and_b32") {
        code = 132;
    } else {
        return false;
    }
    Operand self = Operand::vector(r.n, 1);
    Operand c = Operand::constant(code);
    return v->src.size() == 2 && ((v->src[0] == c && v->src[1] == self) || (v->src[0] == self && v->src[1] == c));
}

// Whether `inst` makes a lane's value from other lanes'.
bool across_lanes(const Inst& inst) {
    std::string_view name = inst.name();
    auto starts = [&](std::initializer_list<std::string_view> list) {
        return std::any_of(list.begin(), list.end(), [&](std::string_view p) { return name.starts_with(p); });
    };
    if (const auto* v = std::get_if<Valu>(&inst.fields)) {
        return v->dpp.has_value() || starts({"v_readlane", "v_readfirstlane", "v_writelane", "v_permlane", "v_mbcnt"});
    }
    if (is<gf::Sop>(inst.fields)) {
        return starts({"s_bcnt", "s_ff0", "s_ff1", "s_flbit", "s_quadmask", "s_wqm", "s_bitreplicate"});
    }
    if (is<gf::Image>(inst.fields)) {
        if (!(name.starts_with("image_sample") || name.starts_with("image_gather4"))) return false;
        std::size_t at = 0;
        while (at <= name.size()) {
            std::size_t end = name.find('_', at);
            if (end == std::string_view::npos) end = name.size();
            std::string_view t = name.substr(at, end - at);
            if (t == "l" || t == "lz" || t == "d" || t == "cd") return false;
            at = end + 1;
        }
        return true;
    }
    return false;
}

// Whether `inst` reads other lanes' registers.
bool other_lanes(const Inst& inst, const Values& own) {
    std::string_view name = inst.name();
    if (const auto* v = std::get_if<Valu>(&inst.fields)) {
        if (v->dpp || name.starts_with("v_readlane") || name.starts_with("v_permlane")) return true;
        if (name.starts_with("v_readfirstlane")) {
            return !std::any_of(inst.writes.begin(), inst.writes.end(), [&](const auto& w) { return own.contains(w.second); });
        }
        return false;
    }
    if (is<gf::Ds>(inst.fields)) return name == "ds_swizzle_b32" || name == "ds_permute_b32" || name == "ds_bpermute_b32";
    return false;
}

// The registers whose values an ALU instruction's results carry as data.
std::optional<std::vector<Reg>> data_sources(const Inst& inst) {
    std::string_view name = inst.name();
    const std::vector<Operand>* src = nullptr;
    std::size_t take = SIZE_MAX;
    if (const auto* v = std::get_if<Valu>(&inst.fields)) {
        if (name.starts_with("v_cmp")) return std::vector<Reg>{};
        src = &v->src;
        if (name == "v_cndmask_b32") take = 2;
    } else if (const auto* s = std::get_if<gf::Sop>(&inst.fields)) {
        if (name.starts_with("s_cmp") || name.starts_with("s_bitcmp")) return std::vector<Reg>{};
        src = &s->src;
    } else {
        return std::nullopt;
    }
    std::vector<Reg> out;
    for (std::size_t k = 0; k < src->size() && k < take; ++k) {
        for (Reg r : regs_of((*src)[k])) out.push_back(r);
    }
    return out;
}

// One step of following `tainted` forward through `block`; whether anything was added.
bool follow(const Block& block, Values& tainted) {
    bool changed = false;
    for (const ir::Phi& ph : block.phis) {
        if (!tainted.contains(ph.value) &&
            std::any_of(ph.args.begin(), ph.args.end(), [&](Value a) { return tainted.contains(a); })) {
            tainted.insert(ph.value);
            changed = true;
        }
    }
    for (const Inst& inst : block.insts) {
        auto data = data_sources(inst);
        if (!data) continue;
        bool reads = std::any_of(inst.reads.begin(), inst.reads.end(),
                                 [&](const auto& rv) { return contains(*data, rv.first) && tainted.contains(rv.second); });
        if (reads) {
            for (const auto& w : inst.writes) changed |= tainted.insert(w.second).second;
        }
    }
    return changed;
}

// The body's instructions.
template <class F>
void each_range_inst(const Program& p, const Range& range, F&& f) {
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        for (std::size_t i = 0; i < p.blocks[b].insts.size(); ++i) {
            if (range.contains(b, i)) {
                if (f(p.blocks[b].insts[i])) return;
            }
        }
    }
}

template <class F>
bool any_range_inst(const Program& p, const Range& range, F&& pred) {
    bool found = false;
    each_range_inst(p, range, [&](const Inst& i) { return found = pred(i); });
    return found;
}

// The value register `r` holds at a body's J where the body wrote it on the way from C.
std::optional<Value> body_value_at_j(const Program& p, const Range& range, Reg r) {
    auto [b, end] = range.j;
    for (std::size_t step = 0; step < p.blocks.size(); ++step) {
        std::size_t from = b == range.c.first ? range.c.second : 0;
        std::size_t to = std::max(end, from);
        const auto& insts = p.blocks[b].insts;
        for (std::size_t k = to; k > from; --k) {
            if (auto v = insts[k - 1].write(r)) return v;
        }
        if (!range.phis(b)) return std::nullopt;
        for (const ir::Phi& ph : p.blocks[b].phis) {
            if (ph.reg == r) return ph.value;
        }
        if (p.blocks[b].preds.empty()) return std::nullopt;
        b = p.blocks[b].preds.front();
        end = p.blocks[b].insts.size();
    }
    return std::nullopt;
}

// The registers a walk's blocks `w` define.
std::unordered_set<Reg> walk_defs(const Program& p, const std::vector<bool>& w, const Range* body, bool vcc_kept) {
    std::unordered_set<Reg> defined;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (!w[b]) continue;
        const Block& block = p.blocks[b];
        if (!body) {
            for (const ir::Phi& ph : block.phis) defined.insert(ph.reg);
        }
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            if (!body || !body->contains(b, i)) {
                for (const auto& wr : block.insts[i].writes) defined.insert(wr.first);
            }
        }
    }
    if (body && !vcc_kept) defined.insert(Reg::s(ir::VCC));
    return defined;
}

// The values the part of a walk outside its body writes to the registers `regs`.
Values walk_values(const Program& p, const std::vector<bool>& w, const Range* body, const std::vector<std::uint8_t>& regs) {
    Values out;
    auto ours = [&](Reg r) { return r.is_v() && std::find(regs.begin(), regs.end(), r.n) != regs.end(); };
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (!w[b]) continue;
        const Block& block = p.blocks[b];
        if (!body || !body->phis(b)) {
            for (const ir::Phi& ph : block.phis) {
                if (ours(ph.reg)) out.insert(ph.value);
            }
        }
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            if (body && body->contains(b, i)) continue;
            for (const auto& wr : block.insts[i].writes) {
                if (ours(wr.first)) out.insert(wr.second);
            }
        }
    }
    return out;
}

// Whether `inst` reads one of `values` as an operand.
bool reads_any(const Program& p, const Inst& inst, const Values& values) {
    std::vector<Reg> operands = ir::operand_reads(p, inst);
    return std::any_of(inst.reads.begin(), inst.reads.end(),
                       [&](const auto& rv) { return values.contains(rv.second) && contains(operands, rv.first); });
}

// ---- Checks 1 to 3 ----

Checked<std::vector<bool>> check_site(const Site& site, const Program& p) {
    auto e = block_at(p, site.entry);
    if (!e) return Fail("entry: no single block at E");
    auto x = block_at(p, site.exit);
    if (!x) return Fail("exit: no single block at X");
    std::vector<bool> w(p.blocks.size(), false);
    std::vector<std::size_t> work{*e};
    w[*e] = true;
    bool reaches_x = false;
    while (!work.empty()) {
        std::size_t b = work.back();
        work.pop_back();
        for (std::size_t s : p.blocks[b].exit.successors()) {
            if (s == *x) {
                reaches_x = true;
                continue;
            }
            if (!w[s]) {
                w[s] = true;
                work.push_back(s);
            }
        }
    }
    if (!reaches_x) return Fail("exit: X is not reached from E");
    std::vector<bool> reached(p.blocks.size(), false);
    for (std::size_t b : ir::reverse_postorder(p.blocks)) reached[b] = true;
    if (!reached[*e]) return Fail("entry: E is not reached from the program's entry");
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (!w[b]) continue;
        const Block& block = p.blocks[b];
        if (b != *e && std::any_of(block.preds.begin(), block.preds.end(), [&](std::size_t q) { return !w[q] && reached[q]; })) {
            return Fail("one entry: an edge from outside enters the walk past E");
        }
        for (std::size_t s : block.exit.successors()) {
            if (!w[s] && s != *x) return Fail("one exit: an edge leaves the walk elsewhere than to X");
        }
    }
    bool outside = std::any_of(p.blocks[*e].preds.begin(), p.blocks[*e].preds.end(),
                               [&](std::size_t q) { return !w[q] && reached[q]; });
    if (!outside) return Fail("entry: E is not entered from outside the walk");
    std::vector<const Inst*> walk;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (!w[b]) continue;
        for (const Inst& i : p.blocks[b].insts) walk.push_back(&i);
    }
    // 2. The node tests.
    std::vector<const Inst*> tests;
    for (const Inst* i : walk) {
        if (i->name().starts_with("image_bvh")) tests.push_back(i);
    }
    std::string_view name = site.bottom ? "image_bvh_intersect_ray" : "image_bvh64_intersect_ray";
    std::size_t node_dwords = site.bottom ? 1 : 2;
    std::vector<std::size_t> listed{site.test};
    if (site.bottom) listed.push_back(*site.bottom);
    bool mismatch = tests.size() != listed.size() || std::any_of(listed.begin(), listed.end(), [&](std::size_t o) {
                        return !std::any_of(tests.begin(), tests.end(), [&](const Inst* t) {
                            return t->machine.offset == o && t->name() == name;
                        });
                    });
    if (mismatch) return Fail(std::format("node tests: not exactly the listed ones in the walk, as {}", name));
    const Inst* test = *std::find_if(tests.begin(), tests.end(), [&](const Inst* t) { return t->machine.offset == site.test; });
    const auto* image = std::get_if<gf::Image>(&test->fields);
    if (!image) return Fail("node tests: not an image instruction");
    std::vector<std::uint8_t> regs;
    for (const Operand& op : image->addr) {
        for (Reg r : regs_of(op)) {
            if (r.is_v()) regs.push_back(r.n);
        }
    }
    if (regs.size() != node_dwords + 10 || !std::equal(site.ray.begin(), site.ray.end(), regs.begin() + static_cast<std::ptrdiff_t>(node_dwords))) {
        return Fail("ray: the node test names other registers than the listed ones");
    }
    if (site.tmin.is_reg) {
        Reg reg = Reg::v(site.tmin.reg);
        if (std::any_of(walk.begin(), walk.end(), [&](const Inst* i) { return i->write(reg).has_value(); })) {
            return Fail("t min: the walk writes its register");
        }
        if (!std::any_of(walk.begin(), walk.end(), [&](const Inst* i) {
                return i->machine.offset == site.tmin.test && i->read(reg).has_value();
            })) {
            return Fail("t min: the listed triangle test is not in the walk or does not read it");
        }
    }
    // 3. No store, atomic or export in the walk.
    for (const Inst* inst : walk) {
        std::string_view n = inst->name();
        bool memory = is<gf::Smem>(inst->fields) || is<gf::Flat>(inst->fields) || is<gf::Buffer>(inst->fields) ||
                      is<gf::Image>(inst->fields);
        if (is<gf::Exp>(inst->fields) ||
            (memory && (n.find("store") != std::string_view::npos || n.find("atomic") != std::string_view::npos)) ||
            n == "s_sendmsg") {
            return Fail("side effects: the walk stores, exports or sends");
        }
        if (const auto* ds = std::get_if<gf::Ds>(&inst->fields)) {
            bool plain = n.starts_with("ds_read") || n.starts_with("ds_write") || n.starts_with("ds_swizzle") ||
                         n.starts_with("ds_permute") || n.starts_with("ds_bpermute");
            if (ds->gds || !(plain || n == "ds_wrxchg_rtn_b32")) {
                return Fail(std::format("side effects: the walk holds an LDS atomic ({})", n));
            }
        }
    }
    return w;
}

Checked<std::monostate> meanings_check(const Site& site) {
    std::optional<Meaning> bad;
    if (!site.body) {
        for (const Output& o : site.outputs) {
            if (!(o.meaning == Meaning::Hit || o.meaning == Meaning::Zero || o.meaning == Meaning::CommittedTOrEntry)) {
                bad = o.meaning;
                break;
            }
        }
    } else {
        for (const Output& o : site.outputs) {
            if (o.meaning == Meaning::T) {
                bad = o.meaning;
                break;
            }
        }
        if (!bad) {
            for (const Output& o : site.body->candidates) {
                if (o.meaning == Meaning::CommittedTOrEntry) {
                    bad = o.meaning;
                    break;
                }
            }
        }
    }
    if (bad) return Fail(std::format("meanings: {} where this site cannot give it", debug(*bad)));
    if (!site.body && !site.loads.empty()) return Fail("meanings: field loads at a site without a candidate body");
    auto twice = [](const std::vector<Output>& list) {
        for (std::size_t i = 0; i < list.size(); ++i) {
            for (std::size_t k = 0; k < i; ++k) {
                if (list[k].reg == list[i].reg) return true;
            }
        }
        return false;
    };
    if (twice(site.outputs)) return Fail("meanings: an output listed twice");
    if (site.body) {
        const Body& body = *site.body;
        if (twice(body.candidates)) return Fail("meanings: a candidate register listed twice");
        for (const Output& c : body.candidates) {
            if (site.output(Reg::v(c.reg))) {
                return Fail(std::format("meanings: v{} is both an output and a candidate register", c.reg));
            }
        }
        if (site.output(Reg::v(body.decision))) return Fail("meanings: the decision register is an output");
        auto hits = std::count_if(body.candidates.begin(), body.candidates.end(),
                                  [](const Output& c) { return c.meaning == Meaning::Hit; });
        if (hits != 1) return Fail("meanings: not exactly one candidate triangle pointer");
    }
    return std::monostate{};
}

Checked<std::monostate> commit_check(const Body& body, const Program& p, const Range& range) {
    auto cand_it = std::find_if(body.candidates.begin(), body.candidates.end(),
                                [](const Output& c) { return c.meaning == Meaning::Hit; });
    if (cand_it == body.candidates.end()) return Fail("commit: no candidate triangle pointer");
    std::uint8_t cand = cand_it->reg;
    auto [jb, ji] = range.j;
    const auto& insts = p.blocks[jb].insts;
    Operand self = Operand::vector(cand, 1);
    std::optional<std::size_t> k;
    for (std::size_t n = ji; n < insts.size(); ++n) {
        const Inst& inst = insts[n];
        if (inst.name() == "v_cndmask_b32") {
            if (const auto* v = std::get_if<Valu>(&inst.fields);
                v && (v->src.at(0) == self || v->src.at(1) == self)) {
                k = n;
                break;
            }
        }
        if (inst.write(Reg::v(cand)) || inst.write(Reg::s(ir::EXEC))) {
            return Fail(std::format("commit: J's block writes the candidate pointer or EXEC at {:#x} before its select",
                                    inst.machine.offset));
        }
    }
    if (!k) return Fail("commit: no select of the candidate's triangle pointer in J's block from J on");
    const Inst& select = insts[*k];
    const Valu& v = std::get<Valu>(select.fields);
    if (!plain_valu(v) || v.src[0] == v.src[1]) {
        return Fail(std::format("commit: the select at {:#x} is not a plain choice of the candidate's pointer",
                                select.machine.offset));
    }
    bool on_set = v.src[1] == self;
    Reg mask = v.src.size() > 2 && v.src[2].kind == Operand::Kind::Scalar ? Reg::s(v.src[2].code) : Reg::s(ir::VCC);
    auto m = select.read(mask);
    if (!m) return Fail("commit: the select's mask is not read");
    std::optional<std::tuple<std::size_t, std::size_t, const Inst*>> found;
    for (std::size_t b = 0; b < p.blocks.size() && !found; ++b) {
        for (std::size_t i = 0; i < p.blocks[b].insts.size(); ++i) {
            const Inst& inst = p.blocks[b].insts[i];
            if (std::any_of(inst.writes.begin(), inst.writes.end(), [&](const auto& w) { return w.second == *m; })) {
                found = std::tuple{b, i, &inst};
                break;
            }
        }
    }
    if (!found) {
        return Fail(std::format("commit: the mask of the select at {:#x} is not an instruction's", select.machine.offset));
    }
    auto [cb, ci, cmp] = *found;
    const auto* cv = std::get_if<Valu>(&cmp->fields);
    if (!cv) return Fail("commit: the select's mask is not a compare");
    std::string_view cname = cmp->name();
    bool eq = false;
    if (cname == "v_cmp_eq_u32" || cname == "v_cmp_eq_i32") {
        eq = true;
    } else if (cname == "v_cmp_ne_u32" || cname == "v_cmp_ne_i32") {
        eq = false;
    } else {
        return Fail(std::format("commit: the select's mask comes from {} at {:#x}, not an equality compare", cname,
                                cmp->machine.offset));
    }
    Operand d = Operand::vector(body.decision, 1);
    std::optional<std::uint32_t> value;
    if (cv->src.size() == 2) {
        if (cv->src[0] == d && plain_valu(*cv)) {
            value = constant(cv->src[1]);
        } else if (cv->src[1] == d && plain_valu(*cv)) {
            value = constant(cv->src[0]);
        }
    }
    if (!value) {
        return Fail(std::format("commit: the compare at {:#x} is not of the decision register with a constant",
                                cmp->machine.offset));
    }
    auto read = cmp->read(Reg::v(body.decision));
    if (!read) return Fail("commit: the compare does not read the decision register");
    bool at_j = false;
    if (std::pair{cb, ci} == range.j) {
        at_j = true;
    } else if (cb == jb && ci > ji && ci < *k) {
        at_j = !std::any_of(insts.begin() + static_cast<std::ptrdiff_t>(ji), insts.begin() + static_cast<std::ptrdiff_t>(ci),
                            [&](const Inst& i) { return i.write(Reg::v(body.decision)).has_value(); });
    } else {
        at_j = range.contains(cb, ci) && body_value_at_j(p, range, Reg::v(body.decision)) == read;
    }
    if (!at_j) {
        return Fail(std::format("commit: the compare at {:#x} does not read the decision register's value at J",
                                cmp->machine.offset));
    }
    if (any_range_inst(p, range, [&](const Inst& i) { return i.write(Reg::v(cand)).has_value(); })) {
        return Fail("commit: the body writes the candidate's triangle pointer");
    }
    Commit commit{eq != on_set, *value};
    if (commit != body.commit) {
        return Fail(std::format("commit: the walk commits where the decision register is {}, the table says {}",
                                commit.debug(), body.commit.debug()));
    }
    return std::monostate{};
}

Checked<Range> check_body(const Site& site, const Body& body, const Program& p, const std::vector<bool>& w) {
    auto at = [&](std::size_t o) -> std::optional<std::pair<std::size_t, std::size_t>> {
        if (auto u = unique_inst(p, o)) return u;
        if (auto b = block_at(p, o)) return std::pair{*b, std::size_t{0}};
        return std::nullopt;
    };
    auto c = at(body.c);
    if (!c) return Fail("body: no single instruction or block at C");
    auto j = at(body.j);
    if (!j) return Fail("body: no single instruction or block at J");
    if (!w[c->first] || !w[j->first]) return Fail("body: C or J outside the walk");
    if (auto e = block_at(p, site.entry); e && (*e == c->first || *e == j->first)) return Fail("body: C or J in E's block");
    std::vector<bool> blocks(p.blocks.size(), false);
    blocks[c->first] = true;
    if (c->first == j->first) {
        if (j->second <= c->second) return Fail("body: J before C in one block");
    } else {
        std::vector<std::size_t> work = p.blocks[c->first].exit.successors().to_vec();
        while (!work.empty()) {
            std::size_t b = work.back();
            work.pop_back();
            if (b == c->first) return Fail("body: a way back to C inside the body");
            if (!blocks[b]) {
                blocks[b] = true;
                if (b != j->first) {
                    for (std::size_t s : p.blocks[b].exit.successors()) work.push_back(s);
                }
            }
        }
        if (!blocks[j->first]) return Fail("body: J is not reached from C");
        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
            if (!blocks[b]) continue;
            if (!w[b]) return Fail("body: it leaves the walk");
            const auto& preds = p.blocks[b].preds;
            if (b != c->first && std::any_of(preds.begin(), preds.end(), [&](std::size_t q) { return !blocks[q]; })) {
                return Fail("body: entered other than at C");
            }
        }
    }
    Range range{*c, *j, std::move(blocks)};
    std::optional<Error> err;
    each_range_inst(p, range, [&](const Inst& inst) {
        std::size_t o = inst.machine.offset;
        if (inst.name().starts_with("image_bvh")) {
            err = std::format("body: a node test at {:#x}", o);
        } else if (is<gf::Ds>(inst.fields)) {
            err = std::format("body: an LDS access at {:#x}", o);
        } else if (is<gf::Smem>(inst.fields)) {
            err = std::format("body: a scalar load at {:#x}", o);
        } else if (across_lanes(inst)) {
            err = std::format("body: a cross-lane operation at {:#x} ({})", o, inst.name());
        } else {
            for (const auto& wr : inst.writes) {
                if (site.output(wr.first)) {
                    err = std::format("body: it writes the output {} at {:#x}", wr.first.debug(), o);
                    break;
                }
            }
        }
        return err.has_value();
    });
    if (err) return Fail(*err);
    if (!any_range_inst(p, range, [&](const Inst& i) { return i.write(Reg::v(body.decision)).has_value(); })) {
        return Fail("body: it does not write its decision register");
    }
    if (auto ok = commit_check(body, p, range); !ok) return Fail(ok.error());
    return range;
}

Checked<std::optional<std::uint8_t>> vcc_keeper(const Program& p, const std::vector<bool>& w, const Range& range) {
    std::uint8_t n = static_cast<std::uint8_t>(1 + (p.wave64 ? 1 : 0));
    std::vector<Reg> vcc;
    for (std::uint8_t i = 0; i < n; ++i) vcc.push_back(Reg::s(static_cast<std::uint8_t>(ir::VCC + i)));
    auto walk_any = [&](auto&& pred) {
        for (std::size_t b = 0; b < p.blocks.size(); ++b) {
            if (!w[b]) continue;
            for (std::size_t i = 0; i < p.blocks[b].insts.size(); ++i) {
                if (pred(b, i, p.blocks[b].insts[i])) return true;
            }
        }
        return false;
    };
    if (walk_any([&](std::size_t, std::size_t, const Inst& inst) {
            return std::any_of(vcc.begin(), vcc.end(), [&](Reg r) { return inst.write(r).has_value(); });
        })) {
        return std::optional<std::uint8_t>{};
    }
    if (any_range_inst(p, range, [&](const Inst& inst) {
            return std::any_of(vcc.begin(), vcc.end(), [&](Reg r) { return inst.read(r).has_value(); });
        })) {
        return Fail("VCC: the body reads VCC, which the substituted loop's test writes");
    }
    auto written = [&](Reg r) {
        return walk_any([&](std::size_t b, std::size_t i, const Inst& inst) {
            return !range.contains(b, i) && inst.write(r).has_value();
        });
    };
    auto in_body = [&](Reg r) {
        return any_range_inst(p, range, [&](const Inst& inst) { return inst.read(r) || inst.write(r); });
    };
    for (unsigned k = 0; k < ir::VCC; k += n) {
        bool all = true;
        for (unsigned r = k; r < k + n; ++r) {
            Reg reg = Reg::s(static_cast<std::uint8_t>(r));
            if (!(written(reg) && !in_body(reg))) {
                all = false;
                break;
            }
        }
        if (all) return std::optional<std::uint8_t>{static_cast<std::uint8_t>(k)};
    }
    return Fail("VCC: no scalar register the walk defines and the body leaves alone to keep VCC around the loop");
}

// Whether EXEC at X is EXEC at E, as the query leaves it.
bool exec_kept(const Program& p, const std::vector<bool>& w, std::size_t e, std::size_t x) {
    Reg exec = Reg::s(ir::EXEC);
    if (!p.blocks[x].insts.empty()) {
        const Inst& first = p.blocks[x].insts.front();
        if (first.name() == "s_mov_b32" && first.write(exec) && !first.read(exec)) return true;
    }
    auto transfer = [&](std::set<Reg>& held, const Inst& inst) {
        std::string_view name = inst.name();
        std::set<Reg> before = held;
        std::vector<std::vector<Reg>> src;
        std::optional<Reg> dst;
        if (const auto* sop = std::get_if<gf::Sop>(&inst.fields)) {
            for (const Operand& s : sop->src) src.push_back(regs_of(s));
            if (sop->dst) {
                auto d = regs_of(*sop->dst);
                if (d.size() == 1) dst = d[0];
            }
        }
        auto single = [&](std::size_t k) -> std::optional<Reg> {
            if (k < src.size() && src[k].size() == 1) return src[k][0];
            return std::nullopt;
        };
        auto held_by = [&](std::size_t k) {
            auto s = single(k);
            return s && before.contains(*s);
        };
        bool carried = false;
        if (name == "s_mov_b32") {
            carried = held_by(0);
        } else if (name == "s_and_b32" || name == "s_or_b32") {
            carried = held_by(0) && held_by(1);
        } else if (name.find("saveexec") != std::string_view::npos) {
            carried = before.contains(exec);
        }
        for (const auto& wr : inst.writes) held.erase(wr.first);
        if (carried && dst) held.insert(*dst);
    };
    auto order = ir::reverse_postorder(p.blocks);
    std::vector<std::optional<std::set<Reg>>> out(p.blocks.size());
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t b : order) {
            if (!w[b]) continue;
            std::optional<std::set<Reg>> held;
            if (b == e) held = std::set<Reg>{exec};
            for (std::size_t q : p.blocks[b].preds) {
                if (!w[q] || !out[q]) continue;
                if (!held) {
                    held = *out[q];
                } else {
                    std::set<Reg> both;
                    std::set_intersection(held->begin(), held->end(), out[q]->begin(), out[q]->end(),
                                          std::inserter(both, both.end()));
                    held = std::move(both);
                }
            }
            if (!held) continue;
            for (const Inst& inst : p.blocks[b].insts) transfer(*held, inst);
            if (out[b] != held) {
                out[b] = std::move(held);
                changed = true;
            }
        }
    }
    const auto& preds = p.blocks[x].preds;
    return std::all_of(preds.begin(), preds.end(), [&](std::size_t q) {
        return !w[q] || (out[q] && out[q]->contains(exec));
    });
}

// ---- Lane conditions ----

class Lanes {
public:
    const Program* p = nullptr;
    Bools b;
    std::vector<std::size_t> index;
    std::vector<std::vector<std::pair<std::size_t, bool>>> incoming;
    std::unordered_map<std::size_t, std::vector<bool>> loops;
    std::vector<std::vector<std::size_t>> within;
    std::vector<std::vector<std::pair<Bool, std::vector<Bool>>>> joins;
    std::vector<std::vector<std::optional<Bool>>> guards;
    std::vector<Bool> reach;
    std::vector<std::optional<Bool>> when;
    std::unordered_map<Value, std::size_t> defs;
    Values own;
    std::vector<std::optional<std::size_t>> walk_of;
    std::vector<std::vector<bool>> walk_sets;

    static Checked<Lanes> make(const Program& p, const Structured& st, const resource::Resources* res) {
        Lanes l;
        l.p = &p;
        l.b = st.bools;
        Bools& b = l.b;
        std::vector<Bool> proven;
        if (res) {
            for (Value v : res->waterfall.reads) l.own.insert(v);
            for (auto [blk, i] : res->waterfall.compares) {
                const Inst& inst = p.blocks[blk].insts[i];
                std::optional<Value> mask;
                if (inst.name().starts_with("v_cmpx")) {
                    mask = inst.write(Reg::s(ir::EXEC));
                } else {
                    for (const auto& wr : inst.writes) {
                        if (wr.first.is_s()) {
                            mask = wr.second;
                            break;
                        }
                    }
                }
                if (mask) {
                    if (auto var = b.var(Atom::lane(*mask))) proven.push_back(*var);
                }
            }
        }
        auto lowered = [&](Bool x) {
            for (Bool v : proven) x = b.compose(x, v, Bool::TRUE);
            return x;
        };
        for (const auto& block : st.guards) {
            std::vector<std::optional<Bool>> gs;
            gs.reserve(block.size());
            for (const auto& g : block) gs.push_back(g ? std::optional<Bool>{lowered(*g)} : std::nullopt);
            l.guards.push_back(std::move(gs));
        }
        for (Bool r : st.reach) l.reach.push_back(lowered(r));
        for (const auto& e : st.exits) {
            l.when.push_back(e.kind == structure::LaneExit::Kind::Branch ? std::optional<Bool>{lowered(e.when)}
                                                                          : std::nullopt);
        }
        std::size_t n = p.blocks.size();
        for (std::size_t blk = 0; blk < n; ++blk) {
            const Block& block = p.blocks[blk];
            for (const ir::Phi& ph : block.phis) l.defs.insert_or_assign(ph.value, blk);
            for (const Inst& i : block.insts) {
                for (const auto& wr : i.writes) l.defs.insert_or_assign(wr.second, blk);
            }
        }
        std::vector<std::pair<Value, const std::vector<Bool>*>> masks;
        for (const auto& [id, brought] : st.phi_masks) masks.emplace_back(id, &brought);
        std::sort(masks.begin(), masks.end(), [](const auto& a, const auto& c) { return a.first < c.first; });
        l.joins.assign(n, {});
        for (const auto& [id, brought] : masks) {
            auto d = l.defs.find(id);
            auto var = b.var(Atom::phi(id));
            if (d != l.defs.end() && var) {
                std::vector<Bool> lb;
                for (Bool m : *brought) lb.push_back(lowered(m));
                l.joins[d->second].emplace_back(*var, std::move(lb));
            }
        }
        auto order = ir::reverse_postorder(p.blocks);
        l.index.assign(n, UNREACHED);
        for (std::size_t i = 0; i < order.size(); ++i) l.index[order[i]] = i;
        l.incoming.assign(n, {});
        for (std::size_t q = 0; q < n; ++q) {
            auto succ = p.blocks[q].exit.successors();
            for (std::size_t k = 0; k < succ.size(); ++k) l.incoming[succ[k]].emplace_back(q, k == 0);
        }
        for (std::size_t q : order) {
            for (std::size_t s : p.blocks[q].exit.successors()) {
                if (l.index[s] > l.index[q]) continue;
                auto& set = l.loops.try_emplace(s, std::vector<bool>(order.size(), false)).first->second;
                set[l.index[s]] = true;
                std::vector<std::size_t> work{q};
                while (!work.empty()) {
                    std::size_t x = work.back();
                    work.pop_back();
                    if (l.index[x] == UNREACHED || set[l.index[x]]) continue;
                    set[l.index[x]] = true;
                    for (std::size_t pr : p.blocks[x].preds) work.push_back(pr);
                }
            }
        }
        l.within.resize(n);
        for (std::size_t blk = 0; blk < n; ++blk) {
            std::vector<std::size_t> hs;
            if (l.index[blk] != UNREACHED) {
                for (const auto& [h, set] : l.loops) {
                    if (set[l.index[blk]]) hs.push_back(h);
                }
            }
            std::sort(hs.begin(), hs.end());
            l.within[blk] = std::move(hs);
        }
        if (b.overflowed()) return Fail("lane conditions too large");
        l.walk_of.assign(n, std::nullopt);
        return l;
    }

    void set_walks(const std::vector<std::vector<bool>>& walks) {
        std::size_t reached = static_cast<std::size_t>(
            std::count_if(index.begin(), index.end(), [](std::size_t i) { return i != UNREACHED; }));
        walk_sets.clear();
        for (const auto& w : walks) {
            std::vector<bool> set(reached, false);
            for (std::size_t blk = 0; blk < w.size(); ++blk) {
                if (w[blk] && index[blk] != UNREACHED) set[index[blk]] = true;
            }
            walk_sets.push_back(std::move(set));
        }
        for (std::size_t k = 0; k < walks.size(); ++k) {
            for (std::size_t blk = 0; blk < walks[k].size(); ++blk) {
                if (walks[k][blk]) walk_of[blk] = k;
            }
        }
        for (std::size_t blk = 0; blk < reach.size(); ++blk) {
            if (!walk_of[blk]) reach[blk] = forget_walks(reach[blk]);
        }
    }

    static bool in(const std::vector<bool>& set, std::size_t i) { return i < set.size() && set[i]; }

    Bool forget_walks(Bool c) {
        if (c == Bool::FALSE || c == Bool::TRUE) return c;
        const auto& walks = walk_sets;
        return b.forget_where(c, [&](std::size_t i) {
            return std::any_of(walks.begin(), walks.end(), [&](const std::vector<bool>& w) { return in(w, i); });
        });
    }

    Bool or_(Bool a, Bool c) { return b.or_(a, c); }
    Bool and_(Bool a, Bool c) { return b.and_(a, c); }
    Bool not_(Bool a) { return b.not_(a); }

    Bool edge(std::size_t q, bool taken) {
        const Exit& ex = p->blocks[q].exit;
        if (when[q] && ex.kind == Exit::Kind::Branch && ex.taken != ex.not_taken) {
            return taken ? *when[q] : b.not_(*when[q]);
        }
        return Bool::TRUE;
    }

    bool inside_loop(std::size_t h, std::size_t i) const {
        auto it = loops.find(h);
        return it != loops.end() && in(it->second, i);
    }

    Bool forget_loops(Bool c, const std::vector<std::size_t>& headers) {
        if (headers.empty() || c == Bool::FALSE || c == Bool::TRUE) return c;
        return b.forget_where(c, [&](std::size_t i) {
            return std::any_of(headers.begin(), headers.end(), [&](std::size_t h) { return inside_loop(h, i); });
        });
    }

    Bool forget_walk(Bool c, std::size_t k, const std::vector<std::size_t>& headers) {
        if (c == Bool::FALSE || c == Bool::TRUE) return c;
        const auto& walk = walk_sets[k];
        return b.forget_where(c, [&](std::size_t i) {
            return in(walk, i) ||
                   std::any_of(headers.begin(), headers.end(), [&](std::size_t h) { return inside_loop(h, i); });
        });
    }

    std::vector<std::size_t> left(std::size_t from, std::optional<std::size_t> also, std::size_t to) const {
        std::vector<std::size_t> hs = within[from];
        if (also) hs.insert(hs.end(), within[*also].begin(), within[*also].end());
        const auto& keep = within[to];
        std::erase_if(hs, [&](std::size_t h) { return std::find(keep.begin(), keep.end(), h) != keep.end(); });
        std::sort(hs.begin(), hs.end());
        hs.erase(std::unique(hs.begin(), hs.end()), hs.end());
        return hs;
    }

    Bool carry_back(Bool c, std::size_t s, std::size_t n) {
        if (c == Bool::FALSE) return c;
        auto [q, taken] = incoming[s][n];
        if (index[s] <= index[q]) {
            c = forget_loops(c, {s});
        } else {
            for (std::size_t k = 0; k < joins[s].size(); ++k) {
                Bool var = joins[s][k].first, f = joins[s][k].second[n];
                c = b.compose(c, var, f);
            }
            if (loops.contains(s)) c = forget_loops(c, {s});
        }
        Bool e = edge(q, taken);
        return b.and_(c, e);
    }

    Bool carry_fwd(Bool c, std::size_t s, std::size_t n, std::optional<std::size_t> d) {
        if (c == Bool::FALSE) return c;
        auto [q, taken] = incoming[s][n];
        if (walk_of[q] && walk_of[s] != walk_of[q]) {
            std::size_t k = *walk_of[q];
            auto out = left(q, d, s);
            return forget_walk(c, k, out);
        }
        Bool e = edge(q, taken);
        c = b.and_(c, e);
        Bool r = reach[q];
        c = b.and_(c, r);
        if (index[s] <= index[q]) return forget_loops(c, {s});
        auto out = left(q, d, s);
        c = forget_loops(c, out);
        for (std::size_t k = 0; k < joins[s].size(); ++k) {
            Bool var = joins[s][k].first, f = joins[s][k].second[n];
            Bool differ = b.xor_(var, f);
            Bool same = b.not_(differ);
            c = b.and_(c, same);
        }
        return c;
    }

    Bool at_use(Bool c, Value v, std::size_t u) {
        auto it = defs.find(v);
        if (it != defs.end() && c != Bool::FALSE) {
            auto out = left(it->second, std::nullopt, u);
            return forget_loops(c, out);
        }
        return c;
    }

    bool runs(std::size_t blk, std::size_t i, Bool c) {
        if (c == Bool::FALSE) return false;
        std::vector<std::pair<Bool, bool>> all{{reach[blk], true}, {c, true}};
        if (guards[blk][i]) all.emplace_back(*guards[blk][i], true);
        return b.meet(all);
    }

    Bool written(const Of& of, const Inst& inst, std::size_t blk, std::size_t i, Reg r, Bool fresh) {
        auto old = [&]() {
            auto v = inst.read(r);
            if (v) {
                auto it = of.find(*v);
                if (it != of.end()) return at_use(it->second, *v, blk);
            }
            return Bool::FALSE;
        };
        Bool c = fresh;
        auto g = guards[blk][i];
        if (contains(old_reads(inst), r)) {
            Bool o = old();
            c = b.or_(fresh, o);
        } else if (g && r.is_v()) {
            Bool o = old();
            Bool ran = b.and_(*g, fresh);
            Bool ng = b.not_(*g);
            Bool kept = b.and_(ng, o);
            c = b.or_(ran, kept);
        }
        Bool rc = reach[blk];
        return b.and_(c, rc);
    }

    Bool sources(const Of& of, const Inst& inst, std::size_t blk, const std::vector<Reg>& data) {
        Bool c = Bool::FALSE;
        for (const auto& [r, v] : inst.reads) {
            auto it = of.find(v);
            if (it != of.end() && contains(data, r)) {
                Bool x = at_use(it->second, v, blk);
                c = b.or_(c, x);
            }
        }
        if (c != Bool::FALSE && other_lanes(inst, own)) return Bool::TRUE;
        return c;
    }

    std::vector<std::pair<Reg, Bool>> used(const Of& of, const Inst& inst, std::size_t blk,
                                           const std::vector<Reg>& operands) {
        bool anywhere = other_lanes(inst, own);
        std::vector<std::pair<Reg, Bool>> out;
        for (const auto& [r, v] : inst.reads) {
            if (!contains(operands, r)) continue;
            auto it = of.find(v);
            if (it != of.end() && it->second != Bool::FALSE) {
                out.emplace_back(r, anywhere ? Bool::TRUE : at_use(it->second, v, blk));
            }
        }
        return out;
    }

    Bool phi(const Of& of, std::size_t blk, const ir::Phi& ph) {
        Bool c = Bool::FALSE;
        for (std::size_t n = 0; n < ph.args.size(); ++n) {
            Value a = ph.args[n];
            auto it = of.find(a);
            if (it == of.end()) continue;
            std::optional<std::size_t> d;
            if (auto dt = defs.find(a); dt != defs.end()) d = dt->second;
            Bool x = carry_fwd(it->second, blk, n, d);
            c = b.or_(c, x);
        }
        return c;
    }
};

bool raise(Lanes& lanes, Of& of, Value v, Bool c) {
    if (c == Bool::FALSE) return false;
    auto it = of.find(v);
    Bool old = it == of.end() ? Bool::FALSE : it->second;
    Bool fresh = lanes.or_(old, c);
    if (fresh == old) return false;
    of.insert_or_assign(v, fresh);
    return true;
}

void add_read(Lanes& lanes, Live& live, Reg r, std::size_t at, Bool c) {
    if (c == Bool::FALSE) return;
    Bool& e = live[r].try_emplace(at, Bool::FALSE).first->second;
    e = lanes.or_(e, c);
}

// A site in the program as built.
struct End {
    std::size_t e = 0;
    std::size_t x = 0;
    const Site* site = nullptr;
    std::optional<Range> body;
    bool vcc_kept = false;
};

using Skip = std::function<bool(const Inst&, Reg)>;

void backward(const Program& p, Lanes& lanes, std::size_t b, std::size_t from, std::size_t to, Live& now,
              const Skip& skip) {
    const Block& block = p.blocks[b];
    for (std::size_t k = to; k-- > from;) {
        const Inst& inst = block.insts[k];
        auto guard = lanes.guards[b][k];
        for (const auto& wr : inst.writes) {
            Reg r = wr.first;
            auto it = now.find(r);
            if (it == now.end()) continue;
            Reads& reads = it->second;
            if (guard && r.is_v()) {
                Bool ng = lanes.not_(*guard);
                for (auto& [at, c] : reads) {
                    if (at != ANYWHERE) c = lanes.and_(c, ng);
                }
                std::erase_if(reads, [](const auto& e) { return e.second == Bool::FALSE; });
            } else {
                std::erase_if(reads, [](const auto& e) { return e.first != ANYWHERE; });
            }
            if (reads.empty()) now.erase(it);
        }
        bool anywhere = other_lanes(inst, lanes.own);
        for (Reg r : reads_of(p, inst)) {
            if (skip(inst, r)) continue;
            if (anywhere && r.is_v()) {
                add_read(lanes, now, r, ANYWHERE, Bool::TRUE);
            } else {
                add_read(lanes, now, r, b, guard.value_or(Bool::TRUE));
            }
        }
    }
}

bool entry_guarded(const Program& p, const std::vector<std::vector<std::optional<Bool>>>& guards, std::size_t e) {
    const auto& insts = p.blocks[e].insts;
    for (std::size_t k = 0; k < insts.size(); ++k) {
        const Inst& inst = insts[k];
        if (inst.write(Reg::s(ir::EXEC)) || guards[e][k]) return true;
        if (!(is<gf::Sop>(inst.fields) || is<gf::Sopp>(inst.fields) || is<gf::Smem>(inst.fields))) return false;
    }
    return true;
}

Checked<std::pair<std::vector<Live>, std::vector<Live>>> lane_live_in(const Program& p, Lanes& lanes,
                                                                      const std::vector<End>& ends, const Skip& skip) {
    auto successors = [&](const std::vector<Live>& live, std::size_t b) -> Checked<Live> {
        std::vector<std::pair<std::size_t, bool>> edges;
        const Exit& ex = p.blocks[b].exit;
        switch (ex.kind) {
        case Exit::Kind::Jump: edges = {{ex.taken, true}}; break;
        case Exit::Kind::Branch: edges = {{ex.taken, true}, {ex.not_taken, false}}; break;
        case Exit::Kind::End: break;
        case Exit::Kind::Indirect: return Fail("live out: an indirect branch");
        }
        Live now;
        for (auto [s, taken] : edges) {
            const auto& inc = lanes.incoming[s];
            std::size_t n = static_cast<std::size_t>(
                std::find(inc.begin(), inc.end(), std::pair{b, taken}) - inc.begin());
            for (const auto& [r, reads] : live[s]) {
                for (const auto& [at, c] : reads) {
                    Bool cc = at == ANYWHERE ? Bool::TRUE : lanes.carry_back(c, s, n);
                    add_read(lanes, now, r, at, cc);
                }
            }
        }
        return now;
    };
    std::vector<bool> guarded;
    for (const End& end : ends) guarded.push_back(entry_guarded(p, lanes.guards, end.e));
    auto head = [&](const std::vector<Live>& live, const std::vector<Live>& at_c, std::size_t k) {
        const End& end = ends[k];
        Live now = live[end.x];
        if (!guarded[k]) std::erase_if(now, [&](const auto& e) { return end.site->output(e.first); });
        if (end.body) {
            for (const auto& [r, reads] : at_c[k]) {
                if (guarded[k] || !end.site->candidate(r)) {
                    for (const auto& [at, c] : reads) add_read(lanes, now, r, at, c);
                }
            }
        }
        for (auto& [r, reads] : now) {
            for (auto& [at, c] : reads) {
                if (at != ANYWHERE) c = lanes.forget_walk(c, k, {});
            }
        }
        return now;
    };
    std::vector<Live> live(p.blocks.size());
    std::vector<Live> at_c(ends.size());
    bool changed = true;
    while (changed) {
        if (lanes.b.overflowed()) return Fail(TOO_LARGE);
        changed = false;
        for (std::size_t b = p.blocks.size(); b-- > 0;) {
            auto ek = std::find_if(ends.begin(), ends.end(), [&](const End& end) { return end.e == b; });
            if (ek != ends.end()) {
                std::size_t k = static_cast<std::size_t>(ek - ends.begin());
                Live now = head(live, at_c, k);
                std::vector<Reg> in = ends[k].site->inputs();
                in.push_back(Reg::s(ir::EXEC));
                for (Reg r : in) add_read(lanes, now, r, b, Bool::TRUE);
                if (now != live[b]) {
                    live[b] = std::move(now);
                    changed = true;
                }
                continue;
            }
            std::optional<std::size_t> body_k;
            for (std::size_t k = 0; k < ends.size(); ++k) {
                if (ends[k].body && ends[k].body->blocks[b]) {
                    body_k = k;
                    break;
                }
            }
            if (body_k) {
                std::size_t k = *body_k;
                const Range& range = *ends[k].body;
                std::size_t from = b == range.c.first ? range.c.second : 0;
                std::size_t to = 0;
                Live now;
                if (b == range.j.first) {
                    now = head(live, at_c, k);
                    std::uint8_t decision = ends[k].site->body ? ends[k].site->body->decision : 0;
                    add_read(lanes, now, Reg::v(decision), b, Bool::TRUE);
                    to = range.j.second;
                } else {
                    auto s = successors(live, b);
                    if (!s) return Fail(s.error());
                    now = std::move(*s);
                    to = p.blocks[b].insts.size();
                }
                backward(p, lanes, b, from, to, now, skip);
                Live& into = b == range.c.first ? at_c[k] : live[b];
                if (now != into) {
                    into = std::move(now);
                    changed = true;
                }
                continue;
            }
            if (lanes.walk_of[b]) continue;
            auto s = successors(live, b);
            if (!s) return Fail(s.error());
            Live now = std::move(*s);
            backward(p, lanes, b, 0, p.blocks[b].insts.size(), now, skip);
            if (now != live[b]) {
                live[b] = std::move(now);
                changed = true;
            }
        }
    }
    return std::pair{std::move(live), std::move(at_c)};
}

bool may_read(Lanes& lanes, Bool x_reach, const Reads& reads) {
    for (const auto& [at, c] : reads) {
        if (at == ANYWHERE) return true;
        Bool r = lanes.reach[at];
        std::pair<Bool, bool> all[] = {{x_reach, true}, {r, true}, {c, true}};
        if (lanes.b.meet(all)) return true;
    }
    return false;
}

Bool x_reach(Lanes& lanes, std::size_t k, std::size_t x) {
    Bool r = lanes.reach[x];
    auto around = lanes.within[x];
    return lanes.forget_walk(r, k, around);
}

// ---- The structure's memory ----

Checked<Values> view_words(const Program& p, std::size_t offset) {
    auto at = inst_at(p, offset);
    if (!at) return Fail(std::format("no instruction at the view load {:#x}", offset));
    const Inst& view = *at->second;
    if (view.name() != "s_load_dwordx4") return Fail(std::format("the view load at {:#x} is not s_load_dwordx4", offset));
    Values out;
    for (const auto& w : view.writes) out.insert(w.second);
    return out;
}

struct Listed {
    enum class Kind : std::uint8_t { Root, Committed, Candidate };
    Kind kind = Kind::Root;
    Field field = Field::Base;
    std::optional<Field> field_of() const {
        if (kind == Kind::Root) return std::nullopt;
        return field;
    }
    friend bool operator==(const Listed& a, const Listed& b) {
        return a.kind == b.kind && (a.kind == Kind::Root || a.field == b.field);
    }
};

std::vector<std::tuple<std::size_t, std::size_t, Listed>> listed_loads(const std::vector<Site>& sites) {
    std::vector<std::tuple<std::size_t, std::size_t, Listed>> out;
    for (std::size_t k = 0; k < sites.size(); ++k) {
        const Site& site = sites[k];
        for (std::size_t o : site.roots) out.emplace_back(o, k, Listed{Listed::Kind::Root});
        for (const Load& l : site.loads) out.emplace_back(l.at, k, Listed{Listed::Kind::Committed, l.field});
        if (site.body) {
            for (const Load& l : site.body->loads) out.emplace_back(l.at, k, Listed{Listed::Kind::Candidate, l.field});
        }
    }
    return out;
}

// The code a substitution keeps.
struct Kept {
    const Program* p = nullptr;
    const std::vector<Site>* sites = nullptr;
    const std::vector<std::vector<bool>>* walks = nullptr;
    const std::vector<std::optional<Range>>* ranges = nullptr;
    std::vector<std::size_t> order;

    bool inst(std::size_t b, std::size_t i) const {
        bool walked = std::any_of(walks->begin(), walks->end(), [&](const auto& w) { return w[b]; });
        if (!walked) return true;
        return std::any_of(ranges->begin(), ranges->end(), [&](const auto& r) { return r && r->contains(b, i); });
    }

    bool phis(std::size_t b) const {
        bool walked = std::any_of(walks->begin(), walks->end(), [&](const auto& w) { return w[b]; });
        if (!walked) return true;
        return std::any_of(ranges->begin(), ranges->end(), [&](const auto& r) { return r && r->phis(b); });
    }

    std::vector<std::pair<std::size_t, std::size_t>> insts() const {
        std::vector<std::pair<std::size_t, std::size_t>> out;
        for (std::size_t b : order) {
            for (std::size_t i = 0; i < p->blocks[b].insts.size(); ++i) {
                if (inst(b, i)) out.emplace_back(b, i);
            }
        }
        return out;
    }

    std::vector<std::pair<Value, Bool>> through(Lanes& lanes, const Of& of) const {
        std::vector<std::pair<Value, Bool>> out;
        for (std::size_t k = 0; k < sites->size(); ++k) {
            const Site& site = (*sites)[k];
            const auto& w = (*walks)[k];
            auto e = block_at(*p, site.entry);
            if (!e) continue;
            const Block& block = p->blocks[*e];
            for (const ir::Phi& ph : block.phis) {
                auto m = site.meaning(ph.reg);
                if ((m && !reads_entry(*m)) || site.candidate(ph.reg)) continue;
                Bool c = Bool::FALSE;
                for (std::size_t n = 0; n < block.preds.size() && n < ph.args.size(); ++n) {
                    std::size_t q = block.preds[n];
                    Value a = ph.args[n];
                    auto it = of.find(a);
                    if (it == of.end() || w[q]) continue;
                    std::optional<std::size_t> d;
                    if (auto dt = lanes.defs.find(a); dt != lanes.defs.end()) d = dt->second;
                    Bool x = lanes.carry_fwd(it->second, *e, n, d);
                    c = lanes.or_(c, x);
                }
                if (const auto& range = (*ranges)[k]) {
                    if (auto v = body_value_at_j(*p, *range, ph.reg)) {
                        if (auto it = of.find(*v); it != of.end()) {
                            Bool x = lanes.forget_walk(it->second, k, {});
                            c = lanes.or_(c, x);
                        }
                    }
                }
                if (c == Bool::FALSE) continue;
                for (std::size_t b = 0; b < p->blocks.size(); ++b) {
                    if (!w[b]) continue;
                    const Block& wb = p->blocks[b];
                    if (!phis(b)) {
                        for (const ir::Phi& q : wb.phis) {
                            if (q.reg == ph.reg) out.emplace_back(q.value, c);
                        }
                    }
                    for (std::size_t i = 0; i < wb.insts.size(); ++i) {
                        if (inst(b, i)) continue;
                        if (auto v = wb.insts[i].write(ph.reg)) out.emplace_back(*v, c);
                    }
                }
            }
        }
        return out;
    }

    Of derive(Lanes& lanes, const Values& seeds) const {
        Of of;
        for (Value v : seeds) of.emplace(v, Bool::TRUE);
        bool changed = true;
        while (changed && !lanes.b.overflowed()) {
            changed = false;
            for (std::size_t b : order) {
                const Block& block = p->blocks[b];
                if (phis(b)) {
                    for (const ir::Phi& ph : block.phis) {
                        Bool c = lanes.phi(of, b, ph);
                        changed |= raise(lanes, of, ph.value, c);
                    }
                }
                for (std::size_t i = 0; i < block.insts.size(); ++i) {
                    if (!inst(b, i)) continue;
                    const Inst& in = block.insts[i];
                    auto data = data_sources(in);
                    Bool fresh = data ? lanes.sources(of, in, b, *data) : Bool::FALSE;
                    for (const auto& [r, w] : in.writes) {
                        Bool c = lanes.written(of, in, b, i, r, fresh);
                        changed |= raise(lanes, of, w, c);
                    }
                }
            }
            for (auto [v, c] : through(lanes, of)) changed |= raise(lanes, of, v, c);
        }
        return of;
    }

    bool reads(Lanes& lanes, const Of& of, std::size_t b, std::size_t i) const {
        const Inst& in = p->blocks[b].insts[i];
        std::vector<Reg> operands = ir::operand_reads(*p, in);
        Bool c = Bool::FALSE;
        for (auto [r, u] : lanes.used(of, in, b, operands)) c = lanes.or_(c, u);
        return lanes.runs(b, i, c);
    }
};

using At = std::map<std::size_t, std::tuple<std::size_t, Listed, std::size_t, std::size_t>>;

Checked<std::monostate> pointer_uses(const Program& p, const Kept& kept, Lanes& lanes, const At& at,
                                     const std::vector<Values>& committed, const std::vector<Values>& candidate,
                                     const Values& bases) {
    Of made;
    for (const auto& set : committed) {
        for (Value v : set) made.emplace(v, Bool::TRUE);
    }
    for (const auto& set : candidate) {
        for (Value v : set) made.emplace(v, Bool::TRUE);
    }
    for (Value v : bases) made.emplace(v, Bool::TRUE);
    Of inexact;
    for (Value v : bases) inexact.emplace(v, Bool::TRUE);
    Of chooser;
    auto compare = [](const Inst& inst) {
        std::string_view n = inst.name();
        return n.starts_with("v_cmp") || n.starts_with("s_cmp") || n.starts_with("s_bitcmp");
    };
    auto select_condition = [](const Inst& inst, Reg r) {
        if (inst.name() != "v_cndmask_b32") return false;
        auto d = data_sources(inst);
        return d && !contains(*d, r);
    };
    auto unite = [&](const std::vector<std::pair<Reg, Bool>>& all) {
        Bool u = Bool::FALSE;
        for (const auto& [r, c] : all) u = lanes.or_(u, c);
        return u;
    };
    bool changed = true;
    while (changed && !lanes.b.overflowed()) {
        changed = false;
        for (std::size_t b : kept.order) {
            const Block& block = p.blocks[b];
            if (kept.phis(b)) {
                for (const ir::Phi& ph : block.phis) {
                    Bool c = lanes.phi(made, b, ph);
                    changed |= raise(lanes, made, ph.value, c);
                    c = lanes.phi(inexact, b, ph);
                    changed |= raise(lanes, inexact, ph.value, c);
                    c = lanes.phi(chooser, b, ph);
                    changed |= raise(lanes, chooser, ph.value, c);
                }
            }
            for (std::size_t i = 0; i < block.insts.size(); ++i) {
                if (!kept.inst(b, i)) continue;
                const Inst& inst = block.insts[i];
                std::vector<Reg> operands = reads_of(p, inst);
                auto read = lanes.used(made, inst, b, operands);
                std::vector<std::pair<Reg, Bool>> conditions;
                for (auto rc : lanes.used(chooser, inst, b, operands)) {
                    if (select_condition(inst, rc.first)) conditions.push_back(rc);
                }
                Bool chosen = unite(conditions);
                Bool new_made = Bool::FALSE, new_inexact = Bool::FALSE;
                bool all_status = std::all_of(read.begin(), read.end(), [&](const auto& rc) { return status_test(inst, rc.first); });
                if (!read.empty() && compare(inst) && !all_status) {
                    Bool c = unite(read);
                    if (auto g = lanes.guards[b][i]) c = lanes.and_(*g, c);
                    for (const auto& w : inst.writes) changed |= raise(lanes, chooser, w.second, c);
                } else {
                    bool any_other = std::any_of(read.begin(), read.end(), [&](const auto& rc) { return !status_test(inst, rc.first); });
                    auto data = data_sources(inst);
                    bool as_data = data && std::any_of(read.begin(), read.end(), [&](const auto& rc) { return contains(*data, rc.first); });
                    if ((any_other && as_data) || chosen != Bool::FALSE) {
                        const auto* v = std::get_if<Valu>(&inst.fields);
                        bool copy = inst.name() == "v_mov_b32" && v && !v->sdwa && !v->dpp;
                        Bool all = unite(read);
                        new_made = lanes.or_(all, chosen);
                        Bool not_itself = copy ? unite(lanes.used(inexact, inst, b, operands)) : all;
                        new_inexact = lanes.or_(not_itself, chosen);
                    }
                }
                for (const auto& [r, w] : inst.writes) {
                    Bool c = lanes.written(made, inst, b, i, r, new_made);
                    changed |= raise(lanes, made, w, c);
                    c = lanes.written(inexact, inst, b, i, r, new_inexact);
                    changed |= raise(lanes, inexact, w, c);
                }
            }
        }
        for (auto [v, c] : kept.through(lanes, made)) changed |= raise(lanes, made, v, c);
        for (auto [v, c] : kept.through(lanes, inexact)) changed |= raise(lanes, inexact, v, c);
        for (auto [v, c] : kept.through(lanes, chooser)) changed |= raise(lanes, chooser, v, c);
    }
    if (lanes.b.overflowed()) return Fail(TOO_LARGE);
    for (auto [b, i] : kept.insts()) {
        const Inst& inst = p.blocks[b].insts[i];
        std::vector<Reg> operands = reads_of(p, inst);
        std::size_t o = inst.machine.offset;
        for (auto [r, c] : lanes.used(chooser, inst, b, operands)) {
            if (!select_condition(inst, r) && lanes.runs(b, i, c)) {
                return Fail(std::format(
                    "a compare of a node pointer's value chooses other than between values: {} at {:#x} ({})",
                    r.debug(), o, inst.name()));
            }
        }
        for (auto [r, c] : lanes.used(made, inst, b, operands)) {
            if (!lanes.runs(b, i, c)) continue;
            bool ok = false;
            if (status_test(inst, r)) {
                auto u = lanes.used(inexact, inst, b, {r});
                Bool cc = u.empty() ? Bool::FALSE : u.front().second;
                ok = !lanes.runs(b, i, cc);
            } else {
                auto data = data_sources(inst);
                auto it = at.find(o);
                ok = compare(inst) || (data && contains(*data, r)) ||
                     (it != at.end() && std::get<1>(it->second).kind != Listed::Kind::Root);
            }
            if (!ok) {
                return Fail(std::format(
                    "a node pointer's value is used other than by the status test or as a listed load's address: {} at {:#x} ({})",
                    r.debug(), o, inst.name()));
            }
        }
    }
    return std::monostate{};
}

Checked<std::monostate> unknown_bits(const Program& p, const Kept& kept, Lanes& lanes, const At& at) {
    std::vector<std::tuple<std::size_t, Listed, std::size_t, std::size_t>> loads;
    for (const auto& [o, v] : at) loads.emplace_back(o, std::get<1>(v), std::get<2>(v), std::get<3>(v));
    std::sort(loads.begin(), loads.end(), [](const auto& a, const auto& b) { return std::get<0>(a) < std::get<0>(b); });
    auto insts = kept.insts();
    for (const auto& [o, what, lb, li] : loads) {
        auto field = what.field_of();
        if (!field) continue;
        std::uint32_t unk = unknown(*field);
        if (unk == 0) continue;
        Of holds;
        bool changed = true;
        while (changed && !lanes.b.overflowed()) {
            changed = false;
            for (std::size_t blk : kept.order) {
                const Block& block = p.blocks[blk];
                if (kept.phis(blk)) {
                    for (const ir::Phi& ph : block.phis) {
                        Bool c = lanes.phi(holds, blk, ph);
                        changed |= raise(lanes, holds, ph.value, c);
                    }
                }
                for (std::size_t k = 0; k < block.insts.size(); ++k) {
                    if (!kept.inst(blk, k)) continue;
                    const Inst& inst = block.insts[k];
                    Bool fresh = blk == lb && k == li ? Bool::TRUE : Bool::FALSE;
                    for (const auto& [r, w] : inst.writes) {
                        Bool c = lanes.written(holds, inst, blk, k, r, fresh);
                        changed |= raise(lanes, holds, w, c);
                    }
                }
            }
            for (auto [v, c] : kept.through(lanes, holds)) changed |= raise(lanes, holds, v, c);
        }
        if (lanes.b.overflowed()) return Fail(TOO_LARGE);
        for (auto [blk, k] : insts) {
            const Inst& inst = p.blocks[blk].insts[k];
            std::vector<Reg> operands = reads_of(p, inst);
            std::vector<Reg> read;
            for (auto [r, c] : lanes.used(holds, inst, blk, operands)) {
                if (lanes.runs(blk, k, c)) read.push_back(r);
            }
            for (Reg r : read) {
                const auto* valu = std::get_if<Valu>(&inst.fields);
                if (!valu) {
                    return Fail(std::format("the field load at {:#x} ({}) is read at {:#x} other than by an ALU instruction",
                                            o, debug(*field), inst.machine.offset));
                }
                auto self = [&](const Operand& op) {
                    auto regs = regs_of(op);
                    return !regs.empty() && regs.front() == r;
                };
                bool plain = valu->abs == 0 && valu->neg == 0 && valu->opsel == 0 && !valu->sdwa && !valu->dpp;
                auto kc = [&](std::size_t n) -> std::optional<std::uint32_t> {
                    if (n < valu->src.size()) return constant(valu->src[n]);
                    return std::nullopt;
                };
                const auto& src = valu->src;
                std::string_view name = inst.name();
                bool drops = false;
                if (plain) {
                    if (name == "v_and_b32" && src.size() == 2 && self(src[0])) {
                        auto c = constant(src[1]);
                        drops = c && (*c & unk) == 0;
                    } else if (name == "v_and_b32" && src.size() == 2 && self(src[1])) {
                        auto c = constant(src[0]);
                        drops = c && (*c & unk) == 0;
                    } else if (name == "v_lshrrev_b32" && src.size() == 2 && self(src[1])) {
                        auto s = kc(0);
                        drops = s && *s < 32 && (unk >> *s) == 0;
                    } else if (name == "v_bfe_u32" && src.size() == 3 && self(src[0])) {
                        auto off = kc(1), width = kc(2);
                        drops = off && width && *off < 32 && *width < 32 && ((unk >> *off) & ((1u << *width) - 1)) == 0;
                    }
                }
                if (!drops) {
                    return Fail(std::format(
                        "the field load at {:#x} ({}): its use at {:#x} ({}) may keep bits the query does not give", o,
                        debug(*field), inst.machine.offset, name));
                }
            }
        }
    }
    return std::monostate{};
}

Checked<std::monostate> memory_check(const Entry& entry, const Program& p, Lanes& lanes,
                                     const std::vector<std::vector<bool>>& walks,
                                     const std::vector<std::optional<Range>>& ranges) {
    const auto& sites = entry.sites;
    auto inside = [&](std::size_t b) {
        return std::any_of(walks.begin(), walks.end(), [&](const auto& w) { return w[b]; });
    };
    auto order = ir::reverse_postorder(p.blocks);
    Kept kept{&p, &sites, &walks, &ranges, order};
    std::vector<Values> views;
    for (const Site& site : sites) {
        auto words = view_words(p, site.view);
        if (!words) return Fail(words.error());
        Values from = *words;
        for (;;) {
            bool c = false;
            for (std::size_t b : order) c = follow(p.blocks[b], from) | c;
            if (!c) break;
        }
        const Inst& test = *inst_at(p, site.test)->second;
        bool feeds = false;
        if (const auto* image = std::get_if<gf::Image>(&test.fields)) {
            auto fed = [&](Reg r) {
                auto v = test.read(r);
                return v && from.contains(*v);
            };
            if (!site.bottom) {
                std::vector<Reg> regs;
                for (const Operand& op : image->addr) {
                    for (Reg r : regs_of(op)) regs.push_back(r);
                }
                if (regs.size() > 2) regs.resize(2);
                feeds = std::any_of(regs.begin(), regs.end(), fed);
            } else {
                auto regs = regs_of(image->rsrc);
                feeds = !regs.empty() && fed(regs.front());
            }
        }
        if (!feeds) {
            return Fail(std::format("the node test at {:#x} does not take its nodes from the view loaded at {:#x}",
                                    site.test, site.view));
        }
        views.push_back(std::move(*words));
    }
    At at;
    for (const auto& [o, k, what] : listed_loads(sites)) {
        auto u = unique_inst(p, o);
        if (!u) return Fail(std::format("no single instruction at the listed load {:#x}", o));
        auto [b, i] = *u;
        const Inst& load = p.blocks[b].insts[i];
        std::string_view name = load.name();
        bool ok = false;
        switch (what.kind) {
        case Listed::Kind::Root: ok = !inside(b) && (name == "global_load_dword" || name == "s_load_dword"); break;
        case Listed::Kind::Committed: ok = !inside(b) && name == "global_load_dword"; break;
        case Listed::Kind::Candidate:
            ok = ranges[k] && ranges[k]->contains(b, i) && name == "global_load_dword";
            break;
        }
        if (!ok) {
            switch (what.kind) {
            case Listed::Kind::Root:
                return Fail(std::format("the root load at {:#x} is not a global_load_dword or s_load_dword outside the walk", o));
            case Listed::Kind::Committed:
                return Fail(std::format("the field load at {:#x} is not a global_load_dword outside the walks", o));
            case Listed::Kind::Candidate:
                return Fail(std::format("the candidate's field load at {:#x} is not a global_load_dword in its body", o));
            }
        }
        if (what.kind != Listed::Kind::Root && !(load.writes.size() == 1 && load.writes[0].first.is_v())) {
            return Fail(std::format("the field load at {:#x} writes other than one VGPR", o));
        }
        bool twice = at.contains(o);
        at.insert_or_assign(o, std::tuple{k, what, b, i});
        if (twice) return Fail(std::format("the load at {:#x} is listed twice", o));
    }
    auto loaded = [&](auto&& pick) {
        Values out;
        for (const auto& [o, v] : at) {
            auto [k, what, b, i] = v;
            if (pick(k, what)) out.insert(p.blocks[b].insts[i].writes[0].second);
        }
        return out;
    };
    auto pointer_regs = [](const std::vector<Output>& list) {
        std::vector<std::uint8_t> out;
        for (const Output& o : list) {
            if (pointer(o.meaning)) out.push_back(o.reg);
        }
        return out;
    };
    std::vector<Values> committed, candidate;
    for (std::size_t k = 0; k < sites.size(); ++k) {
        const Range* r = ranges[k] ? &*ranges[k] : nullptr;
        committed.push_back(walk_values(p, walks[k], r, pointer_regs(sites[k].outputs)));
    }
    for (std::size_t k = 0; k < sites.size(); ++k) {
        const Range* r = ranges[k] ? &*ranges[k] : nullptr;
        std::vector<std::uint8_t> regs = sites[k].body ? pointer_regs(sites[k].body->candidates) : std::vector<std::uint8_t>{};
        candidate.push_back(walk_values(p, walks[k], r, regs));
    }
    Values bases = loaded([](std::size_t, Listed what) { return what.field_of() == Field::Base; });
    Values seeds;
    for (const auto& v : views) seeds.insert(v.begin(), v.end());
    for (const auto& v : committed) seeds.insert(v.begin(), v.end());
    for (const auto& v : candidate) seeds.insert(v.begin(), v.end());
    seeds.insert(bases.begin(), bases.end());
    Of tainted = kept.derive(lanes, seeds);
    if (lanes.b.overflowed()) return Fail(TOO_LARGE);
    for (auto [b, i] : kept.insts()) {
        const Inst& inst = p.blocks[b].insts[i];
        if (!kept.reads(lanes, tainted, b, i)) continue;
        bool memory = is<gf::Smem>(inst.fields) || is<gf::Flat>(inst.fields) || is<gf::Buffer>(inst.fields) ||
                      is<gf::Image>(inst.fields) || is<gf::Ds>(inst.fields);
        if (memory && !at.contains(inst.machine.offset)) {
            return Fail(std::format(
                "an unlisted access at {:#x} ({}) through an address from a structure view or a node pointer",
                inst.machine.offset, inst.name()));
        }
        if (is<gf::Exp>(inst.fields)) {
            return Fail(std::format("an export at {:#x} of a structure address", inst.machine.offset));
        }
    }
    auto group = [&](std::size_t k) {
        std::vector<std::size_t> g{k};
        if (sites[k].pair) g.push_back(*sites[k].pair);
        return g;
    };
    for (const auto& [o, v] : at) {
        auto [k, what, b, i] = v;
        Values from;
        std::string_view whose;
        switch (what.kind) {
        case Listed::Kind::Root:
            from = views[k];
            whose = "view";
            break;
        case Listed::Kind::Committed: {
            auto g = group(k);
            for (std::size_t s : g) from.insert(committed[s].begin(), committed[s].end());
            auto more = loaded([&](std::size_t s, Listed w) {
                return std::find(g.begin(), g.end(), s) != g.end() && w == Listed{Listed::Kind::Committed, Field::Base};
            });
            from.insert(more.begin(), more.end());
            whose = "committed pointers";
            break;
        }
        case Listed::Kind::Candidate: {
            from = candidate[k];
            auto more = loaded([&](std::size_t s, Listed w) {
                return s == k && w == Listed{Listed::Kind::Candidate, Field::Base};
            });
            from.insert(more.begin(), more.end());
            whose = "candidate's pointers";
            break;
        }
        }
        bool derived = false;
        if (what.kind == Listed::Kind::Root) {
            for (;;) {
                bool c = false;
                for (std::size_t blk : order) {
                    if (!inside(blk)) c = follow(p.blocks[blk], from) | c;
                }
                if (!c) break;
            }
            derived = reads_any(p, p.blocks[b].insts[i], from);
        } else {
            Of d = kept.derive(lanes, from);
            derived = kept.reads(lanes, d, b, i);
        }
        if (!derived) {
            if (what.kind == Listed::Kind::Root) {
                return Fail(std::format("the root load at {:#x} does not take its address from its site's view", o));
            }
            return Fail(std::format("the load at {:#x} does not take its address from its site's {}", o, whose));
        }
    }
    if (auto ok = pointer_uses(p, kept, lanes, at, committed, candidate, bases); !ok) return ok;
    return unknown_bits(p, kept, lanes, at);
}

// ---- Check 4 and the whole ----

Checked<std::monostate> lane_checks(const Entry& entry, const Program& p, Lanes& lanes,
                                    const std::vector<std::vector<bool>>& walks, const std::vector<End>& ends,
                                    const std::vector<std::optional<Range>>& ranges) {
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (lanes.walk_of[b] || lanes.index[b] == UNREACHED) continue;
        for (std::size_t i = 0; i < p.blocks[b].insts.size(); ++i) {
            if (auto g = lanes.guards[b][i]; g && lanes.forget_walks(*g) != *g) {
                return Fail(std::format("the code at {:#x} outside the walks runs under a condition a walk makes",
                                        p.blocks[b].insts[i].machine.offset));
            }
        }
    }
    auto none = [](const Inst&, Reg) { return false; };
    auto first = lane_live_in(p, lanes, ends, none);
    if (!first) return Fail(first.error());
    auto& [live, at_c] = *first;
    for (std::size_t k = 0; k < walks.size(); ++k) {
        const End& end = ends[k];
        const Range* body = end.body ? &*end.body : nullptr;
        auto defined = walk_defs(p, walks[k], body, end.vcc_kept);
        Bool x = x_reach(lanes, k, end.x);
        for (const auto& [r, reads] : live[end.x]) {
            if (r != Reg::s(ir::EXEC) && defined.contains(r) && !end.site->output(r) && may_read(lanes, x, reads)) {
                return Fail(std::format(
                    "site {} (E {:#x}): live out: {}, which the walk defines, may be read after X and is not listed", k,
                    end.site->entry, r.debug()));
            }
        }
        if (body) {
            for (const auto& [r, reads] : at_c[k]) {
                bool into = r != Reg::s(ir::EXEC) && defined.contains(r) && !end.site->candidate(r) &&
                            std::any_of(reads.begin(), reads.end(), [&](const auto& e) {
                                return e.first == ANYWHERE || body->blocks[e.first];
                            });
                if (into) {
                    return Fail(std::format(
                        "site {} (E {:#x}): live into the body: {}, which the walk defines, is read in the body and is not a candidate register",
                        k, end.site->entry, r.debug()));
                }
            }
        }
    }
    bool fields = std::any_of(entry.sites.begin(), entry.sites.end(),
                              [](const Site& s) { return !s.loads.empty() || s.body.has_value(); });
    std::unordered_set<Reg> pointers;
    for (const Site& s : entry.sites) {
        for (const Output& o : s.outputs) {
            if (pointer(o.meaning)) pointers.insert(Reg::v(o.reg));
        }
    }
    Skip skip = [&](const Inst& inst, Reg r) {
        if (!pointers.contains(r)) return false;
        if (status_test(inst, r)) return true;
        if (!fields) return false;
        auto d = data_sources(inst);
        return d && contains(*d, r);
    };
    auto second = lane_live_in(p, lanes, ends, skip);
    if (!second) return Fail(second.error());
    const auto& other = second->first;
    for (std::size_t k = 0; k < ends.size(); ++k) {
        const End& end = ends[k];
        const Site& site = *end.site;
        auto hits = std::count_if(site.outputs.begin(), site.outputs.end(), [](const Output& o) { return o.meaning == Meaning::Hit; });
        if (hits != 1) return Fail(std::format("site {} (E {:#x}): not exactly one hit output", k, site.entry));
        auto ts = std::count_if(site.outputs.begin(), site.outputs.end(),
                                [](const Output& o) { return o.meaning == Meaning::CommittedTOrEntry; });
        if (ts > 1) return Fail(std::format("site {} (E {:#x}): more than one committed-t output", k, site.entry));
        Bool x = x_reach(lanes, k, end.x);
        for (const Output& o : site.outputs) {
            if (!pointer(o.meaning)) continue;
            auto it = other[end.x].find(Reg::v(o.reg));
            if (it != other[end.x].end() && may_read(lanes, x, it->second)) {
                std::string_view what = o.meaning == Meaning::Hit ? "hit" : "instance";
                return Fail(std::format(
                    "site {} (E {:#x}): {} output {} may be read after X other than by the committed-status test", k,
                    site.entry, what, Reg::v(o.reg).debug()));
            }
        }
    }
    auto mem = memory_check(entry, p, lanes, walks, ranges);
    if (!mem) return Fail("structure memory: " + mem.error());
    return std::monostate{};
}

Checked<Plan> check_all(const Entry& entry, const NativeProgram& native, const Program& p) {
    if (p.wave64) return Fail("a wave64 program (the sites are read for wave32)");
    std::uint32_t first = first_ordinal(entry.hash);
    auto high = highest_vgpr(p);
    std::uint16_t spare = std::max<std::uint16_t>(p.vgprs, high ? static_cast<std::uint16_t>(*high + 1) : 0);
    auto st = structure::structure(p);
    if (!st) return Fail(std::format("structurisation: {}", st.error().to_string()));
    std::optional<resource::Resources> res;
    if (auto r = resource::track(p, native.layout, native.stage, &*st)) res = std::move(*r);
    std::vector<Planned> sites;
    std::vector<std::vector<bool>> walks;
    std::vector<std::optional<Range>> ranges;
    for (std::size_t k = 0; k < entry.sites.size(); ++k) {
        const Site& site = entry.sites[k];
        auto at = [&](const Error& why) { return Fail(std::format("site {} (E {:#x}): {}", k, site.entry, why)); };
        auto w = check_site(site, p);
        if (!w) return at(w.error());
        if (auto m = meanings_check(site); !m) return at(m.error());
        if (site.pair) {
            std::size_t m = *site.pair;
            if (m == k || m >= entry.sites.size() || entry.sites[m].pair != k) {
                return at("pair: the other site does not name this one");
            }
        }
        std::optional<Range> range;
        if (site.body) {
            auto r = check_body(site, *site.body, p, *w);
            if (!r) return at(r.error());
            range = std::move(*r);
        }
        std::optional<std::uint8_t> vcc;
        if (range) {
            auto v = vcc_keeper(p, *w, *range);
            if (!v) return at(v.error());
            vcc = *v;
        }
        walks.push_back(std::move(*w));
        ranges.push_back(range);
        if (site.body && spare + SPARES > 256) return Fail("no spare VGPR for the queries");
        std::uint8_t fields = site.pair && *site.pair < k ? sites[*site.pair].fields
                                                          : static_cast<std::uint8_t>(spare + COMMITTED_FIELDS);
        std::size_t e = block_at(p, site.entry).value_or(0), x = block_at(p, site.exit).value_or(0);
        sites.push_back(Planned{first + static_cast<std::uint32_t>(k), &site, static_cast<std::uint8_t>(spare), fields, e,
                                x, std::move(range), vcc});
        spare = static_cast<std::uint16_t>(spare + SPARES);
    }
    for (std::size_t a = 0; a < walks.size(); ++a) {
        for (std::size_t b = a + 1; b < walks.size(); ++b) {
            for (std::size_t i = 0; i < walks[a].size() && i < walks[b].size(); ++i) {
                if (walks[a][i] && walks[b][i]) return Fail(std::format("sites {} and {}: the walks overlap", a, b));
            }
        }
    }
    std::vector<End> ends;
    for (std::size_t k = 0; k < entry.sites.size(); ++k) {
        const Site& site = entry.sites[k];
        ends.push_back(End{block_at(p, site.entry).value_or(0), block_at(p, site.exit).value_or(0), &site, ranges[k],
                           sites[k].vcc.has_value()});
    }
    for (std::size_t k = 0; k < walks.size(); ++k) {
        if (!exec_kept(p, walks[k], ends[k].e, ends[k].x)) {
            return Fail(std::format(
                "site {} (E {:#x}): EXEC at X: X does not set it and the walk may leave it other than at E", k,
                ends[k].site->entry));
        }
    }
    if (program_views(entry.sites).size() > RTAS_VIEWS) {
        return Fail(std::format("more structure views than the {} structure slots", RTAS_VIEWS));
    }
    auto made = Lanes::make(p, *st, res ? &*res : nullptr);
    if (!made) return Fail(made.error());
    Lanes& lanes = *made;
    lanes.set_walks(walks);
    auto checked = lane_checks(entry, p, lanes, walks, ends, ranges);
    if (lanes.b.overflowed()) return Fail(TOO_LARGE);
    if (!checked) return Fail(checked.error());
    return Plan{std::move(sites)};
}

}  // namespace

std::optional<std::expected<Plan, std::string>> plan(std::uint64_t hash, const NativeProgram& native, const Program& p) {
    const auto& t = table();
    auto it = std::find_if(t.begin(), t.end(), [&](const Entry& e) { return e.hash == hash; });
    if (it == t.end()) return std::nullopt;
    return check_all(*it, native, p);
}

}  // namespace larp::shader::emit::sites
