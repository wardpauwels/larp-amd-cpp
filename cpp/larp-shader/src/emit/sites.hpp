// The ray-query sites (the Rust `emit::sites`): programs whose console code
// walks a ray-tracing structure by hand, with each walk replaced by a host query
// where the checks here prove the substitution keeps what the program does.
//
// A site is listed in sites/table.inc with what it gives: its walk from E to X,
// the node tests, the ray, the structure view, the outputs and their meanings,
// and for a site with a candidate body the title code the walk runs per
// candidate. `plan` checks a listed program against its table entry and `apply`
// makes the substitution, with synthetic instructions (`Synthetic`) in place of
// the walks.
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <string_view>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "larp/shader/error.hpp"
#include "larp/shader/gfx10.hpp"
#include "larp/shader/ir.hpp"

namespace larp::shader {
struct NativeProgram;
struct Container;
}  // namespace larp::shader

namespace larp::shader::emit::by_hash {
class Feed;
}

namespace larp::shader::emit::sites {

// Whether the sites with a candidate body count their lanes, candidates,
// commits and hits and keep samples of the hits (diagnostics builds).
#ifdef LARP_DIAGNOSTICS
inline constexpr bool counted() { return true; }
#else
inline constexpr bool counted() { return false; }
#endif

// D3D12 ray flags.
inline constexpr std::uint32_t FORCE_OPAQUE = 0x1;
inline constexpr std::uint32_t FORCE_NON_OPAQUE = 0x2;
inline constexpr std::uint32_t ACCEPT_FIRST_HIT_AND_END_SEARCH = 0x4;
inline constexpr std::uint32_t CULL_BACK_FACING_TRIANGLES = 0x10;
inline constexpr std::uint32_t CULL_FRONT_FACING_TRIANGLES = 0x20;

// What a register holds: after X, of the committed hit; at a candidate body's
// first instruction, of the candidate (see the Rust crate for each).
enum class Meaning : std::uint8_t { Hit, Instance, Zero, CommittedTOrEntry, T, HitKind, BaryI, BaryJ };
std::string_view debug(Meaning m);
// Whether the query reads the register's value at E (kept on a miss).
bool reads_entry(Meaning m);
// A node pointer: read only by the status test and address arithmetic.
bool pointer(Meaning m);

// A field of the console's structure a listed load reads.
enum class Field : std::uint8_t { InstanceId, Contribution, Base, InstanceIndex, Geometry, Primitive };
std::string_view debug(Field f);

// Field registers per query.
inline constexpr std::uint8_t FIELD_REGS = 5;
// Its register among a query's field registers; none: a constant.
std::optional<std::uint8_t> slot(Field f);
// The bits the query does not give, which no use of the load may keep.
std::uint32_t unknown(Field f);

// A register with its meaning.
struct Output {
    std::uint8_t reg = 0;
    Meaning meaning = Meaning::Hit;
};

// A listed load: its offset and the field it reads.
struct Load {
    std::size_t at = 0;
    Field field = Field::Base;
};

// Which values of a body's decision register commit the candidate: this value
// (`ne` false) or any value but it.
struct Commit {
    bool ne = false;
    std::uint32_t value = 0;
    friend bool operator==(const Commit&, const Commit&) = default;
    std::string debug() const;
};

// The query's t min: a constant, or a VGPR the walk does not write that the
// triangle test at `test` compares t against.
struct Tmin {
    bool is_reg = false;
    float value = 0.0f;
    std::uint8_t reg = 0;
    std::size_t test = 0;
};

// A candidate body.
struct Body {
    std::size_t c = 0;
    std::size_t j = 0;
    std::uint8_t decision = 0;
    Commit commit;
    std::vector<Output> candidates;
    std::vector<Load> loads;
};

// One query site of a program.
struct Site {
    std::size_t entry = 0;
    std::size_t exit = 0;
    std::size_t test = 0;
    std::optional<std::size_t> bottom;
    std::array<std::uint8_t, 7> ray{};
    std::size_t view = 0;
    std::vector<std::size_t> roots;
    std::uint32_t flags = 0;
    std::uint32_t mask = 0;
    Tmin tmin;
    std::vector<Output> outputs;
    std::vector<Load> loads;
    std::optional<Body> body;
    std::optional<std::size_t> pair;

    bool output(ir::Reg r) const;
    std::optional<Meaning> meaning(ir::Reg r) const;
    bool candidate(ir::Reg r) const;
    std::vector<ir::Reg> ray_inputs() const;
    std::vector<ir::Reg> entry_outputs() const;
    bool needs_t() const;
    std::vector<ir::Reg> inputs() const;
};

struct Entry {
    std::uint64_t hash = 0;
    std::vector<Site> sites;
};

const std::vector<Entry>& table();

// Programs in the table.
std::size_t programs();
inline constexpr std::uint8_t RTAS_VIEWS = 4;
inline constexpr std::uint8_t SLOT_RTAS = 248;
inline constexpr std::uint8_t SLOT_RT_COUNTS = 252;
inline constexpr std::uint32_t RT_COUNTS = 4 * 64;
inline constexpr std::uint8_t SPARES = 16;
inline constexpr std::uint32_t SAMPLES_AT = RT_COUNTS + 4;
inline constexpr std::uint32_t SAMPLE_SITES = 16;
inline constexpr std::uint32_t SAMPLE_DWORDS = 16;
inline constexpr std::uint32_t SAMPLES_KEPT = 16;
inline constexpr std::uint32_t SITE_SAMPLES = 1 + SAMPLES_KEPT * SAMPLE_DWORDS;
inline constexpr std::uint32_t SAMPLES = SAMPLE_SITES * SITE_SAMPLES;
inline constexpr std::uint32_t USER_RTAS = 0x105;

struct CounterSite {
    std::uint64_t hash = 0;
    std::size_t place = 0;
    std::size_t count = 0;
    std::size_t entry = 0;
};
std::optional<CounterSite> counter_site(std::size_t n);
bool has_body(std::size_t n);
std::size_t sites_listed();
bool listed(std::uint64_t hash);
bool has_bodies(std::uint64_t hash);
std::optional<std::size_t> program(std::uint64_t hash);
std::optional<std::uint64_t> program_hash(std::size_t k);
const Site* site(std::uint32_t n);
std::optional<std::uint32_t> view_slot(std::uint32_t n);
bool is_rtas_slot(std::uint8_t slot);
// The ordinal of the first site of the program with this hash.
std::uint32_t first_ordinal(std::uint64_t hash);
// The distinct view loads of a program's sites, in table order.
std::vector<std::size_t> program_views(const std::vector<Site>& sites);

// Of `emit::rules_for`: the program's sites, every field; whether it is listed.
bool feed(std::uint64_t hash, by_hash::Feed& f);

// What a synthetic instruction does.
enum class Kind : std::uint8_t { Query, Init, Trace, Proceed, Candidate, Commit, Committed };
std::string_view debug(Kind k);

inline constexpr std::uint8_t PROCEED = 0;
inline constexpr std::uint8_t CANDIDATE_FIELDS = 1;
inline constexpr std::uint8_t COMMITTED_FIELDS = CANDIDATE_FIELDS + FIELD_REGS;

// A synthetic instruction of site `site` (ordinal), with the first of its spare
// registers and the first committed field register it writes.
struct Synthetic {
    Kind kind = Kind::Query;
    std::uint32_t site = 0;
    std::uint8_t spare = 0;
    std::uint8_t fields = 0;

    static std::optional<Synthetic> of(const gfx10::Instruction& inst);
    gfx10::Instruction machine(std::size_t offset) const;
    ir::Reg proceed() const;
    std::vector<ir::Reg> candidate_fields() const;
    std::vector<ir::Reg> committed_fields() const;
    std::vector<ir::Reg> spares() const;
    std::pair<std::vector<ir::Reg>, std::vector<ir::Reg>> effects(std::uint8_t lanes) const;
    std::vector<ir::Reg> operand_reads(std::uint8_t lanes) const;
    ir::Inst inst(std::size_t offset, bool wave64) const;
};

// A body's instructions in the program as built: from C (block, index) up to J.
struct Range {
    std::pair<std::size_t, std::size_t> c;
    std::pair<std::size_t, std::size_t> j;
    std::vector<bool> blocks;
    bool contains(std::size_t b, std::size_t i) const {
        return blocks[b] && (b != c.first || i >= c.second) && (b != j.first || i < j.second);
    }
    bool phis(std::size_t b) const { return blocks[b] && b != c.first; }
};

// One site as `plan` verified it.
struct Planned {
    std::uint32_t ordinal = 0;
    const Site* site = nullptr;
    std::uint8_t spare = 0;
    std::uint8_t fields = 0;
    std::size_t e = 0;
    std::size_t x = 0;
    std::optional<Range> body;
    std::optional<std::uint8_t> vcc;
    Synthetic synthetic(Kind kind) const { return Synthetic{kind, ordinal, spare, fields}; }
};

// What `plan` verified: the sites to substitute.
struct Plan {
    std::vector<Planned> sites;
    std::size_t len() const { return sites.size(); }
    const char* mode() const;
};

// The sites of the program with this hash checked against `p`: none when the
// program is not listed; otherwise the plan, or the first check that failed.
std::optional<std::expected<Plan, std::string>> plan(std::uint64_t hash, const NativeProgram& native,
                                                     const ir::Program& p);
// `p` with the substitution `plan` verified on it, in SSA form anew.
Result<ir::Program> apply(const Plan& plan, const ir::Program& p);
// The program with its listed walks substituted, if listed and every check passes.
std::optional<ir::Program> substituted(const Container& c, const NativeProgram& native, const ir::Program& p);
void note(std::uint64_t hash, std::string_view what);

}  // namespace larp::shader::emit::sites
