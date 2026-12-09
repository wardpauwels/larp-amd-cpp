// The table of sites, the synthetic instructions, the cache key's share and the
// substitution (the Rust `emit::sites`; the checks are in sites_plan.cpp).
#include "emit/sites.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <format>
#include <set>

#include "emit/by_hash.hpp"
#include "larp/shader/dxbc.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/resource.hpp"
#include "larp/shader/structure.hpp"

namespace larp::shader::emit::sites {

using gfx10::Encoding;
using gfx10::Instruction;
using ir::Block;
using ir::Exit;
using ir::Inst;
using ir::Program;
using ir::Reg;

namespace {
#include "emit/sites/table.inc"
}  // namespace

const std::vector<Entry>& table() { return TABLE; }

std::string_view debug(Meaning m) {
    static constexpr std::string_view NAMES[] = {"Hit", "Instance", "Zero", "CommittedTOrEntry",
                                                 "T", "HitKind", "BaryI", "BaryJ"};
    return NAMES[static_cast<int>(m)];
}

bool reads_entry(Meaning m) {
    return m == Meaning::CommittedTOrEntry || m == Meaning::HitKind || m == Meaning::BaryI || m == Meaning::BaryJ;
}

bool pointer(Meaning m) { return m == Meaning::Hit || m == Meaning::Instance; }

std::string_view debug(Field f) {
    static constexpr std::string_view NAMES[] = {"InstanceId", "Contribution", "Base",
                                                 "InstanceIndex", "Geometry", "Primitive"};
    return NAMES[static_cast<int>(f)];
}

std::optional<std::uint8_t> slot(Field f) {
    switch (f) {
    case Field::InstanceId: return std::uint8_t{0};
    case Field::Contribution: return std::uint8_t{1};
    case Field::InstanceIndex: return std::uint8_t{2};
    case Field::Geometry: return std::uint8_t{3};
    case Field::Primitive: return std::uint8_t{4};
    case Field::Base: return std::nullopt;
    }
    return std::nullopt;
}

std::uint32_t unknown(Field f) {
    switch (f) {
    case Field::InstanceId:
    case Field::Contribution: return 0xFF00'0000u;
    case Field::Geometry: return 1;
    default: return 0;
    }
}

std::string Commit::debug() const { return std::format("{}({})", ne ? "Ne" : "Eq", value); }

std::string_view debug(Kind k) {
    static constexpr std::string_view NAMES[] = {"Query", "Init", "Trace", "Proceed",
                                                 "Candidate", "Commit", "Committed"};
    return NAMES[static_cast<int>(k)];
}

namespace {

// `regs` without repeats, in order.
std::vector<Reg> dedup(const std::vector<Reg>& regs) {
    std::vector<Reg> out;
    out.reserve(regs.size());
    for (Reg r : regs) {
        if (std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
    }
    return out;
}

}  // namespace

std::vector<std::size_t> program_views(const std::vector<Site>& sites) {
    std::vector<std::size_t> views;
    for (const Site& s : sites) {
        if (std::find(views.begin(), views.end(), s.view) == views.end()) views.push_back(s.view);
    }
    return views;
}

std::uint32_t first_ordinal(std::uint64_t hash) {
    std::uint32_t n = 0;
    for (const Entry& e : TABLE) {
        if (e.hash == hash) break;
        n += static_cast<std::uint32_t>(e.sites.size());
    }
    return n;
}

bool Site::output(Reg r) const { return meaning(r).has_value(); }

std::optional<Meaning> Site::meaning(Reg r) const {
    if (!r.is_v()) return std::nullopt;
    for (const Output& o : outputs) {
        if (o.reg == r.n) return o.meaning;
    }
    return std::nullopt;
}

bool Site::candidate(Reg r) const {
    if (!r.is_v() || !body) return false;
    return std::any_of(body->candidates.begin(), body->candidates.end(), [&](const Output& c) { return c.reg == r.n; });
}

std::vector<Reg> Site::ray_inputs() const {
    std::vector<Reg> regs;
    for (std::uint8_t r : ray) regs.push_back(Reg::v(r));
    if (tmin.is_reg) regs.push_back(Reg::v(tmin.reg));
    return dedup(regs);
}

std::vector<Reg> Site::entry_outputs() const {
    std::vector<Reg> regs;
    for (const Output& o : outputs) {
        if (reads_entry(o.meaning)) regs.push_back(Reg::v(o.reg));
    }
    return regs;
}

bool Site::needs_t() const {
    return std::any_of(outputs.begin(), outputs.end(),
                       [](const Output& o) { return o.meaning == Meaning::CommittedTOrEntry; });
}

std::vector<Reg> Site::inputs() const {
    std::vector<Reg> regs = ray_inputs();
    for (Reg r : entry_outputs()) regs.push_back(r);
    return dedup(regs);
}

std::size_t programs() { return TABLE.size(); }

std::optional<CounterSite> counter_site(std::size_t n) {
    for (const Entry& e : TABLE) {
        for (std::size_t k = 0; k < e.sites.size(); ++k) {
            if (n == 0) return CounterSite{e.hash, k, e.sites.size(), e.sites[k].entry};
            --n;
        }
    }
    return std::nullopt;
}

bool has_body(std::size_t n) {
    const Site* s = site(static_cast<std::uint32_t>(n));
    return s && s->body.has_value();
}

std::size_t sites_listed() {
    std::size_t n = 0;
    for (const Entry& e : TABLE) n += e.sites.size();
    return n;
}

bool listed(std::uint64_t hash) {
    return std::any_of(TABLE.begin(), TABLE.end(), [&](const Entry& e) { return e.hash == hash; });
}

bool has_bodies(std::uint64_t hash) {
    return std::any_of(TABLE.begin(), TABLE.end(), [&](const Entry& e) {
        return e.hash == hash &&
               std::any_of(e.sites.begin(), e.sites.end(), [](const Site& s) { return s.body.has_value(); });
    });
}

std::optional<std::size_t> program(std::uint64_t hash) {
    for (std::size_t k = 0; k < TABLE.size(); ++k) {
        if (TABLE[k].hash == hash) return k;
    }
    return std::nullopt;
}

std::optional<std::uint64_t> program_hash(std::size_t k) {
    if (k < TABLE.size()) return TABLE[k].hash;
    return std::nullopt;
}

const Site* site(std::uint32_t n) {
    std::size_t left = n;
    for (const Entry& e : TABLE) {
        if (left < e.sites.size()) return &e.sites[left];
        left -= e.sites.size();
    }
    return nullptr;
}

std::optional<std::uint32_t> view_slot(std::uint32_t n) {
    std::uint32_t first = 0;
    for (const Entry& e : TABLE) {
        auto len = static_cast<std::uint32_t>(e.sites.size());
        if (n < first + len) {
            auto views = program_views(e.sites);
            std::size_t view = e.sites[n - first].view;
            auto it = std::find(views.begin(), views.end(), view);
            if (it == views.end()) return std::nullopt;
            return static_cast<std::uint32_t>(it - views.begin());
        }
        first += len;
    }
    return std::nullopt;
}

bool is_rtas_slot(std::uint8_t slot) { return slot >= SLOT_RTAS && slot < SLOT_RTAS + RTAS_VIEWS; }

namespace {

std::uint64_t meaning_code(Meaning m) { return static_cast<std::uint64_t>(m); }
std::uint64_t field_code(Field x) { return static_cast<std::uint64_t>(x); }

void feed_site(by_hash::Feed& f, const Site& s) {
    auto at = [](by_hash::Feed& f, const std::optional<std::size_t>& at) {
        if (!at) {
            f.u64(0);
        } else {
            f.u64(1);
            f.usize(*at);
        }
    };
    f.usize(s.entry);
    f.usize(s.exit);
    f.usize(s.test);
    at(f, s.bottom);
    f.list(s.ray, [](by_hash::Feed& f, std::uint8_t r) { f.u8(r); });
    f.usize(s.view);
    f.list(s.roots, [](by_hash::Feed& f, std::size_t r) { f.usize(r); });
    f.u32(s.flags);
    f.u32(s.mask);
    if (!s.tmin.is_reg) {
        f.u64(0);
        f.u32(std::bit_cast<std::uint32_t>(s.tmin.value));
    } else {
        f.u64(1);
        f.u8(s.tmin.reg);
        f.usize(s.tmin.test);
    }
    auto output = [](by_hash::Feed& f, const Output& o) {
        f.u8(o.reg);
        f.u64(meaning_code(o.meaning));
    };
    auto load = [](by_hash::Feed& f, const Load& l) {
        f.usize(l.at);
        f.u64(field_code(l.field));
    };
    f.list(s.outputs, output);
    f.list(s.loads, load);
    if (!s.body) {
        f.u64(0);
    } else {
        const Body& b = *s.body;
        f.u64(1);
        f.usize(b.c);
        f.usize(b.j);
        f.u8(b.decision);
        f.u64(b.commit.ne ? 1 : 0);
        f.u32(b.commit.value);
        f.list(b.candidates, output);
        f.list(b.loads, load);
    }
    at(f, s.pair);
}

}  // namespace

bool feed(std::uint64_t hash, by_hash::Feed& f) {
    auto it = std::find_if(TABLE.begin(), TABLE.end(), [&](const Entry& e) { return e.hash == hash; });
    if (it == TABLE.end()) return false;
    f.u64(7);
    f.list(it->sites, feed_site);
    if (counted()) f.u32(first_ordinal(hash));
    return true;
}

// ---- Synthetic instructions ----

namespace {
// The `v_nop` word and the mark after it: an instruction of ours.
constexpr std::uint32_t VNOP = 0x7E00'0000;
constexpr std::uint32_t MARK = 0x5254'4851;
constexpr std::uint32_t KINDS = 7;
}  // namespace

std::optional<Synthetic> Synthetic::of(const Instruction& inst) {
    const auto& w = inst.words;
    if (w.size() != 6 || w[0] != VNOP || w[1] != MARK) return std::nullopt;
    if (w[2] >= KINDS) return std::nullopt;
    return Synthetic{static_cast<Kind>(w[2]), w[3], static_cast<std::uint8_t>(w[4]), static_cast<std::uint8_t>(w[5])};
}

Instruction Synthetic::machine(std::size_t offset) const {
    return Instruction{offset, Encoding::Vop1, 0,
                       {VNOP, MARK, static_cast<std::uint32_t>(kind), site, spare, fields}};
}

Reg Synthetic::proceed() const { return Reg::v(static_cast<std::uint8_t>(spare + PROCEED)); }

std::vector<Reg> Synthetic::candidate_fields() const {
    std::vector<Reg> out;
    for (std::uint8_t k = 0; k < FIELD_REGS; ++k) out.push_back(Reg::v(static_cast<std::uint8_t>(spare + CANDIDATE_FIELDS + k)));
    return out;
}

std::vector<Reg> Synthetic::committed_fields() const {
    std::vector<Reg> out;
    for (std::uint8_t k = 0; k < FIELD_REGS; ++k) out.push_back(Reg::v(static_cast<std::uint8_t>(fields + k)));
    return out;
}

std::vector<Reg> Synthetic::spares() const {
    std::vector<Reg> out;
    for (std::uint8_t k = 0; k < SPARES; ++k) out.push_back(Reg::v(static_cast<std::uint8_t>(spare + k)));
    return out;
}

std::pair<std::vector<Reg>, std::vector<Reg>> Synthetic::effects(std::uint8_t lanes) const {
    const Site* s = sites::site(site);
    if (!s) return {};
    std::vector<Reg> outputs;
    for (const Output& o : s->outputs) outputs.push_back(Reg::v(o.reg));
    std::vector<Reg> candidates;
    if (s->body) {
        for (const Output& c : s->body->candidates) candidates.push_back(Reg::v(c.reg));
    }
    for (Reg r : candidate_fields()) candidates.push_back(r);
    std::vector<Reg> committed = outputs;
    for (Reg r : committed_fields()) committed.push_back(r);
    auto reads_and = [&](const std::vector<Reg>& w) {
        std::vector<Reg> r = operand_reads(lanes);
        r.insert(r.end(), w.begin(), w.end());
        return r;
    };
    std::vector<Reg> reads, writes;
    switch (kind) {
    case Kind::Query:
        reads = reads_and(outputs);
        writes = outputs;
        break;
    case Kind::Init: writes = spares(); break;
    case Kind::Trace:
    case Kind::Commit: reads = operand_reads(lanes); break;
    case Kind::Proceed:
        reads = reads_and({proceed()});
        writes = {proceed()};
        break;
    case Kind::Candidate:
        reads = reads_and(candidates);
        writes = candidates;
        break;
    case Kind::Committed:
        reads = reads_and(committed);
        writes = committed;
        break;
    }
    return {dedup(reads), writes};
}

std::vector<Reg> Synthetic::operand_reads(std::uint8_t lanes) const {
    const Site* s = sites::site(site);
    if (!s) return {};
    auto with_exec = [&](std::vector<Reg> regs) {
        for (std::uint8_t i = 0; i < lanes; ++i) regs.push_back(Reg::s(static_cast<std::uint8_t>(ir::EXEC + i)));
        return regs;
    };
    switch (kind) {
    case Kind::Query: return dedup(with_exec(s->inputs()));
    case Kind::Init: return {};
    case Kind::Trace: return dedup(with_exec(s->ray_inputs()));
    case Kind::Proceed:
    case Kind::Candidate: return with_exec({});
    case Kind::Commit: {
        std::vector<Reg> regs;
        if (s->body) regs.push_back(Reg::v(s->body->decision));
        return dedup(with_exec(regs));
    }
    case Kind::Committed: return dedup(with_exec(s->entry_outputs()));
    }
    return {};
}

Inst Synthetic::inst(std::size_t offset, bool wave64) const {
    Inst out;
    out.machine = machine(offset);
    out.fields = out.machine.fields(wave64);
    auto [reads, writes] = effects(static_cast<std::uint8_t>(1 + (wave64 ? 1 : 0)));
    for (Reg r : reads) out.reads.emplace_back(r, ir::NONE);
    for (Reg r : writes) out.writes.emplace_back(r, ir::NONE);
    return out;
}

const char* Plan::mode() const {
    if (counted() && std::any_of(sites.begin(), sites.end(), [](const Planned& s) { return s.site->body.has_value(); })) {
        return "in place of the walks (with candidate bodies; counted)";
    }
    return "in place of the walks";
}

// ---- The substitution ----

namespace {

using Err = std::optional<std::string_view>;

// What a listed load becomes: a constant (`reg` false) or a VGPR.
struct Source {
    bool reg = false;
    std::uint8_t n = 0;
};

// The listed load at `offset` (in every block holding it) replaced by a copy of
// `from` into its destination: `v_mov_b32` or `s_mov_b32`.
Err replace_load(std::vector<Block>& blocks, std::size_t offset, Source from, bool wave64, std::uint16_t vgprs) {
    bool found = false;
    for (Block& block : blocks) {
        for (Inst& inst : block.insts) {
            if (inst.machine.offset != offset) continue;
            found = true;
            std::uint32_t src = 0;
            if (from.reg) {
                src = 256 + std::uint32_t{from.n};
            } else if (from.n <= 64) {
                // (inline constants 0 to 64 are codes 128 to 192)
                src = 128 + std::uint32_t{from.n};
            } else {
                return "listed load replacement";
            }
            std::optional<Reg> dst;
            if (!inst.writes.empty()) dst = inst.writes.front().first;
            Instruction machine;
            if (dst && dst->is_v()) {
                // v_mov_b32 v<dst>, src
                machine = Instruction{offset, Encoding::Vop1, 1,
                                      {0x7E00'0000u | std::uint32_t{dst->n} << 17 | 1u << 9 | src}};
            } else if (dst && dst->is_s() && !from.reg && dst->n < 106) {
                // s_mov_b32 s<dst>, constant
                machine = Instruction{offset, Encoding::Sop1, 3,
                                      {0xBE80'0000u | std::uint32_t{dst->n} << 16 | 3u << 8 | src}};
            } else {
                return "listed load destination";
            }
            auto made = ir::inst_of(std::move(machine), wave64, vgprs);
            if (!made || !*made) return "listed load replacement";
            inst = std::move(**made);
        }
    }
    if (found) return std::nullopt;
    return "listed load";
}

// An instruction we encode, checked to decode as `name`.
std::expected<Inst, std::string_view> encoded(std::vector<std::uint32_t> words, Encoding encoding, std::uint16_t opcode,
                                              std::string_view name, std::size_t offset, bool wave64,
                                              std::uint16_t vgprs) {
    Instruction machine{offset, encoding, opcode, std::move(words)};
    auto made = ir::inst_of(std::move(machine), wave64, vgprs);
    if (!made || !*made) return std::unexpected("an instruction the substitution encodes");
    if ((*made)->name() != name) return std::unexpected("an instruction the substitution encodes decodes otherwise");
    return std::move(**made);
}

// The spare registers of a site 0 at the program's start.
void init(const Planned& planned, std::vector<Block>& blocks, bool wave64) {
    Synthetic i = planned.synthetic(Kind::Init);
    std::size_t start = blocks[0].offset;
    blocks[0].insts.insert(blocks[0].insts.begin(), i.inst(start, wave64));
}

Block block_of(std::size_t offset, std::vector<Inst> insts, Exit exit) {
    Block b;
    b.offset = offset;
    b.insts = std::move(insts);
    b.exit = exit;
    return b;
}

// The substitution of a site with a candidate body (see the Rust `body_loop`).
Err body_loop(const Planned& planned, const Range& range, std::vector<Block>& blocks, bool wave64,
              std::uint16_t vgprs) {
    const Site& site = *planned.site;
    if (!site.body) return "body";
    const Body& body = *site.body;
    std::size_t e = planned.e, x = planned.x;
    Synthetic s = planned.synthetic(Kind::Candidate);
    for (const Load& l : site.loads) {
        auto k = slot(l.field);
        Source from = k ? Source{true, static_cast<std::uint8_t>(planned.fields + *k)} : Source{false, 0};
        if (auto err = replace_load(blocks, l.at, from, wave64, vgprs)) return err;
    }
    for (const Load& l : body.loads) {
        auto k = slot(l.field);
        Source from = k ? Source{true, static_cast<std::uint8_t>(s.spare + CANDIDATE_FIELDS + *k)} : Source{false, 0};
        if (auto err = replace_load(blocks, l.at, from, wave64, vgprs)) return err;
    }
    std::size_t n = blocks.size();
    std::size_t head = n, cand = n + 1, commit = n + 2, out = n + 3;
    auto c = range.c, j = range.j;
    std::size_t into = 0;
    if (c.second == 0) {
        into = c.first;
    } else {
        std::size_t end = c.first == j.first ? j.second : blocks[c.first].insts.size();
        std::vector<Inst> tail(blocks[c.first].insts.begin() + static_cast<std::ptrdiff_t>(c.second),
                               blocks[c.first].insts.begin() + static_cast<std::ptrdiff_t>(end));
        Exit exit = c.first == j.first ? Exit::jump(commit) : blocks[c.first].exit;
        blocks.push_back(block_of(body.c, std::move(tail), exit));
        into = n + 4;
    }
    if (c.second == 0 || c.first != j.first) {
        blocks[j.first].insts.resize(j.second);
        blocks[j.first].exit = Exit::jump(commit);
    }
    std::uint32_t op = wave64 ? 4 : 3;
    std::string_view name = wave64 ? "s_mov_b64" : "s_mov_b32";
    std::uint32_t vcc = ir::VCC;
    auto mov = [&](std::uint32_t dst, std::uint32_t src, std::size_t offset) {
        return encoded({0xBE80'0000u | dst << 16 | op << 8 | src}, Encoding::Sop1, static_cast<std::uint16_t>(op), name,
                       offset, wave64, vgprs);
    };
    std::vector<Inst> save, restore;
    if (planned.vcc) {
        auto a = mov(*planned.vcc, vcc, site.entry);
        if (!a) return a.error();
        auto b = mov(vcc, *planned.vcc, site.exit);
        if (!b) return b.error();
        save.push_back(std::move(*a));
        restore.push_back(std::move(*b));
    }
    blocks[e].insts = {planned.synthetic(Kind::Trace).inst(site.entry, wave64)};
    for (Inst& i : save) blocks[e].insts.push_back(std::move(i));
    blocks[e].exit = Exit::jump(head);
    std::uint32_t flag = static_cast<std::uint8_t>(planned.synthetic(Kind::Proceed).spare + PROCEED);
    // v_cmp_ne_u32_e32 vcc, 0, v<flag>; s_cbranch_vccz (to X')
    auto test = encoded({0x7C00'0000u | 0xC5u << 17 | flag << 9 | 128u}, Encoding::Vopc, 0xC5, "v_cmp_ne_u32",
                        site.entry, wave64, vgprs);
    if (!test) return test.error();
    auto branch = encoded({0xBF80'0000u | 6u << 16}, Encoding::Sopp, 6, "s_cbranch_vccz", site.entry, wave64, vgprs);
    if (!branch) return branch.error();
    Inst proceed = planned.synthetic(Kind::Proceed).inst(site.entry, wave64);
    std::vector<Block> added;
    added.push_back(block_of(site.entry, {proceed, std::move(*test), std::move(*branch)}, Exit::branch(out, cand)));
    added.push_back(block_of(body.c, {s.inst(body.c, wave64)}, Exit::jump(into)));
    added.push_back(block_of(body.j, {planned.synthetic(Kind::Commit).inst(body.j, wave64)}, Exit::jump(head)));
    std::vector<Inst> committed{planned.synthetic(Kind::Committed).inst(site.exit, wave64)};
    for (Inst& i : restore) committed.push_back(std::move(i));
    added.push_back(block_of(site.exit, std::move(committed), Exit::jump(x)));
    // (C's tail, if C was inside its block, after them)
    std::vector<Block> tail(std::make_move_iterator(blocks.begin() + static_cast<std::ptrdiff_t>(n)),
                            std::make_move_iterator(blocks.end()));
    blocks.resize(n);
    for (Block& b : added) blocks.push_back(std::move(b));
    for (Block& b : tail) blocks.push_back(std::move(b));
    return std::nullopt;
}

// Removes the blocks no longer reached from the entry, keeping the others in order.
void drop_unreachable(std::vector<Block>& blocks) {
    std::vector<bool> seen(blocks.size(), false);
    std::vector<std::size_t> work{0};
    seen[0] = true;
    while (!work.empty()) {
        std::size_t b = work.back();
        work.pop_back();
        for (std::size_t s : blocks[b].exit.successors()) {
            if (!seen[s]) {
                seen[s] = true;
                work.push_back(s);
            }
        }
    }
    std::vector<std::size_t> renum(blocks.size(), SIZE_MAX);
    std::size_t n = 0;
    for (std::size_t b = 0; b < seen.size(); ++b) {
        if (seen[b]) renum[b] = n++;
    }
    std::vector<Block> old = std::move(blocks);
    blocks.clear();
    for (std::size_t b = 0; b < old.size(); ++b) {
        if (!seen[b]) continue;
        Block block = std::move(old[b]);
        if (block.exit.kind == Exit::Kind::Jump) {
            block.exit = Exit::jump(renum[block.exit.taken]);
        } else if (block.exit.kind == Exit::Kind::Branch) {
            block.exit = Exit::branch(renum[block.exit.taken], renum[block.exit.not_taken]);
        }
        blocks.push_back(std::move(block));
    }
}

Err edit(const Plan& plan, std::vector<Block>& blocks, bool wave64, std::uint16_t vgprs) {
    auto find = [](const std::vector<Block>& blocks, std::size_t offset) -> std::optional<std::size_t> {
        for (std::size_t b = 0; b < blocks.size(); ++b) {
            if (blocks[b].offset == offset) return b;
        }
        return std::nullopt;
    };
    for (const Planned& planned : plan.sites) {
        const Site& site = *planned.site;
        auto e = find(blocks, site.entry);
        if (!e) return "E";
        auto x = find(blocks, site.exit);
        if (!x) return "X";
        if (planned.body) {
            for (std::size_t r : site.roots) {
                if (auto err = replace_load(blocks, r, Source{false, 1}, wave64, vgprs)) return err;
            }
            if (auto err = body_loop(planned, *planned.body, blocks, wave64, vgprs)) return err;
            init(planned, blocks, wave64);
        } else {
            Synthetic q = planned.synthetic(Kind::Query);
            blocks[*e].insts = {q.inst(site.entry, wave64)};
            blocks[*e].exit = Exit::jump(*x);
            for (std::size_t r : site.roots) {
                if (auto err = replace_load(blocks, r, Source{false, 1}, wave64, vgprs)) return err;
            }
        }
    }
    drop_unreachable(blocks);
    return std::nullopt;
}

// Whether every per-lane resource loop proven on `p` is proven on `q`.
bool loops_kept(const NativeProgram& native, const Program& p, const Program& q) {
    auto proven = [&](const Program& p) -> std::optional<std::set<std::pair<std::size_t, std::size_t>>> {
        auto st = structure::structure(p);
        if (!st) return std::nullopt;
        auto res = resource::track(p, native.layout, native.stage, &*st);
        if (!res) return std::nullopt;
        return std::set<std::pair<std::size_t, std::size_t>>(res->waterfall.compares.begin(),
                                                             res->waterfall.compares.end());
    };
    auto before = proven(p);
    if (!before) return true;
    std::set<std::size_t> offsets;
    for (auto [b, i] : *before) offsets.insert(p.blocks[b].insts[i].machine.offset);
    auto after = proven(q);
    if (!after) return offsets.empty();
    for (std::size_t b = 0; b < q.blocks.size(); ++b) {
        for (std::size_t i = 0; i < q.blocks[b].insts.size(); ++i) {
            if (offsets.contains(q.blocks[b].insts[i].machine.offset) && !after->contains({b, i})) return false;
        }
    }
    return true;
}

}  // namespace

Result<Program> apply(const Plan& plan, const Program& p) {
    return ir::rebuilt(p, [&](std::vector<Block>& blocks) { return edit(plan, blocks, p.wave64, p.vgprs); });
}

std::optional<Program> substituted(const Container& c, const NativeProgram& native, const Program& p) {
    std::uint64_t hash = by_hash::hash(c);
    auto planned = plan(hash, native, p);
    if (!planned) return std::nullopt;
    if (!*planned) {
        note(hash, std::format("translated with its walks: {}", planned->error()));
        return std::nullopt;
    }
    const Plan& pl = **planned;
    auto q = apply(pl, p);
    if (!q) {
        note(hash, std::format("translated with its walks: the substitution: {}", q.error().to_string()));
        return std::nullopt;
    }
    if (!loops_kept(native, p, *q)) {
        note(hash,
             "translated with its walks: a per-lane resource loop proven on the program is not proven with the queries");
        return std::nullopt;
    }
    note(hash, std::format("{} sites as host ray queries, {}", pl.len(), pl.mode()));
    return std::move(*q);
}

void note(std::uint64_t hash, std::string_view what) {
    std::fprintf(stderr, "RT-HOST %016llx: %.*s\n", static_cast<unsigned long long>(hash), static_cast<int>(what.size()),
                 what.data());
}

}  // namespace larp::shader::emit::sites
