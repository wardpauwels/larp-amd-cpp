// IR to DXIL, one machine instruction at a time (the Rust `emit::lower` and its
// child modules `intersect`, `rayquery` and `halves`; decision 0003).
//
// Every register dword is an `i32` (SCC an `i1`); float operations bitcast
// their operands. Lane masks exist only as the per-lane booleans of
// structurisation; branches and guards are built from them. A value the
// emitter cannot express is Missing with a reason, and only fails the program
// when something with an effect (an export, a branch) needs it.
//
// Internal to the emitter: lower_*.cpp, intersect.cpp, rayquery.cpp and
// halves.cpp implement it.
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "emit/alike.hpp"
#include "emit/by_hash.hpp"
#include "emit/host_shader.hpp"
#include "emit/made.hpp"
#include "emit/own_bits.hpp"
#include "emit/shader.hpp"
#include "emit/sites.hpp"
#include "emit/wave.hpp"
#include "larp/shader/error.hpp"
#include "larp/shader/io.hpp"
#include "larp/shader/ir.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/resource.hpp"
#include "larp/shader/structure.hpp"

// Rust names locals after the fields and methods they hold; so does this port.
#pragma warning(disable : 4458)

namespace larp::shader::emit::lower {

using bitcode::Bin;
using bitcode::Cast;
using bitcode::Rmw;
using bitcode::Term;
namespace pred = bitcode::pred;
using gfx10::Dpp;
using gfx10::Operand;
using io::Barycentric;
using io::Export;
using io::Input;
using io::Interp;
using ir::EXEC;
using ir::Inst;
using ir::Program;
using ir::Reg;
using ir::Value;
using resource::Address;
using resource::Resources;
using resource::Role;
using resource::Site;
using resource::Source;
using structure::Atom;
using structure::Bool;
using structure::LaneExit;
using structure::Structured;

using Why = std::string_view;
template <class T>
using R = std::expected<T, Why>;
inline std::unexpected<Why> fail(Why w) { return std::unexpected<Why>(w); }

// `let x = expr?;` in a function returning std::expected<_, E> of the same E.
#define LTRY(var, expr)                                              \
    auto var##_tried = (expr);                                       \
    if (!var##_tried) return std::unexpected(var##_tried.error());  \
    auto var = std::move(*var##_tried)
// `expr?;` of an std::expected<void, E>, or with the value dropped.
#define LTRY_DO(expr)                                                         \
    do {                                                                      \
        auto tried_ = (expr);                                                 \
        if (!tried_) return std::unexpected(tried_.error());                  \
    } while (0)

// ---- hashing of the tuple keys ----

inline void hash_mix(std::size_t& h, std::size_t v) { h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2); }
struct KeyHash {
    using is_transparent = void;
    static std::size_t one(V v) { return bitcode::VHash{}(v); }
    static std::size_t one(Value v) { return std::hash<std::uint32_t>{}(v.id); }
    static std::size_t one(Bool b) { return std::hash<std::uint32_t>{}(b.id); }
    static std::size_t one(bool b) { return b ? 1 : 0; }
    static std::size_t one(const Atom& a) { return structure::AtomHash{}(a); }
    template <class T>
        requires std::is_integral_v<T>
    static std::size_t one(T v) {
        return std::hash<std::uint64_t>{}(static_cast<std::uint64_t>(v));
    }
    template <class A, class B>
    static std::size_t one(const std::pair<A, B>& p) {
        std::size_t h = one(p.first);
        hash_mix(h, one(p.second));
        return h;
    }
    template <class... T>
    static std::size_t one(const std::tuple<T...>& t) {
        std::size_t h = 0;
        std::apply([&](const auto&... x) { (hash_mix(h, one(x)), ...); }, t);
        return h;
    }
    template <class T>
    std::size_t operator()(const T& t) const {
        return one(t);
    }
};
template <class K, class T>
using Map = std::unordered_map<K, T, KeyHash>;
template <class K>
using Set = std::unordered_set<K, KeyHash>;

inline RootType root_other(std::uint32_t n) {
    RootType r;
    r.kind = RootType::Kind::Other;
    r.other = n;
    return r;
}
inline RootType root_of(RootType::Kind k) {
    RootType r;
    r.kind = k;
    return r;
}

// ---- what the lowering works with ----

// How an interpolation evaluates an input channel.
struct Eval {
    // Loaded with this DXIL interpolation mode (1: constant, P0).
    bool is_mode = true;
    std::uint8_t mode = 0;
    // From the vertex values of a constant element: P0 when `p0`, plus i (P1 - P0),
    // plus j (P2 - P0), weights as floats.
    bool p0 = false;
    std::optional<V> i, j;
    static Eval of_mode(std::uint8_t m) { return {true, m, false, {}, {}}; }
    static Eval weights(bool p0, std::optional<V> i, std::optional<V> j) { return {false, 0, p0, i, j}; }
};

struct Val {
    enum class Kind : std::uint8_t { I32, Bit, Missing };
    Kind kind = Kind::Missing;
    V v{};
    Why why{};
    static Val i32(V v) { return {Kind::I32, v, {}}; }
    static Val bit(V v) { return {Kind::Bit, v, {}}; }
    static Val missing(Why w) { return {Kind::Missing, {}, w}; }
};

struct Lowered {
    std::vector<std::uint8_t> dxil;
    // Bit n: immediate sampler n is used for comparisons.
    std::uint64_t cmp_samplers = 0;
    std::vector<std::uint8_t> root_cbvs;
    std::vector<std::uint8_t> root_srvs;
    std::vector<std::uint8_t> root_uavs;
    std::vector<std::pair<std::uint8_t, std::uint32_t>> half_views;
    std::uint32_t half_accesses = 0;
    std::vector<std::tuple<std::uint8_t, std::uint32_t, std::uint32_t, std::uint32_t>> constant_reads;
    std::vector<std::pair<std::uint8_t, std::uint32_t>> slot_views;
    std::array<std::uint32_t, 2> lds_meetings{};
    std::vector<UserData> user_data;
    std::vector<std::array<std::uint32_t, 4>> samplers;
    // The wave size the shader requires of the host, if any.
    std::optional<std::uint32_t> wave_size;
};

struct Parts {
    const NativeProgram* native = nullptr;
    const Program* p = nullptr;
    const Structured* st = nullptr;
    const io::Io* io = nullptr;
    const Resources* res = nullptr;
    std::vector<SigElement> inputs;
    std::vector<SigElement> outputs;
    std::vector<SigElement> prims;
    // Mesh: what the group id arrives multiplied by.
    std::uint32_t mesh_stride = 0;
};

// Why a lowering attempt stops.
struct Stop {
    enum class Kind : std::uint8_t {
        // A phi whose incoming value has no DXIL form was read: redo with it missing.
        Retry,
        // Branches a stripped form left out with a meeting of the group behind them,
        // those behind which lanes may not leave loops on their own, and those where
        // each console wave can answer for itself.
        Ask,
        Fail,
    };
    Kind kind = Kind::Fail;
    Value value{};
    Why why{};
    std::vector<std::size_t> sites, held, own;
    ShaderError error;
};
inline Stop unsupported(std::size_t offset, Why what) {
    Stop s;
    s.kind = Stop::Kind::Fail;
    s.error = ShaderError::unsupported(offset, what);
    return s;
}
template <class T>
using RS = std::expected<T, Stop>;

// Lowers a program.
Result<Lowered> lower(const Parts& parts);

inline constexpr float TWO_PI = 6.28318530717958647692f;
// `s_sendmsg` id of a mesh or NGG stage's output allocation request.
inline constexpr std::uint16_t GS_ALLOC_REQ = 9;
// A mesh group's shared memory, its outputs' included (D3D12: 28 KiB).
inline constexpr std::uint32_t MESH_GROUP_DWORDS = 28 * 1024 / 4;
// Iterations after which a loop is left (per entry into it).
inline constexpr std::uint32_t LOOP_LIMIT = 1u << 20;
// What a value holding a lane mask read as a number stops with.
inline constexpr Why LANE_MASK = "a lane mask read as data";
inline constexpr Why MASK_ELSEWHERE = "a lane mask holding lanes elsewhere read as data";
// The refusal of a descriptor load that no instruction uses.
inline constexpr Why ONLY_DATA = "a descriptor read only as data";
// The mode of a group barrier the translation adds: a wait for the group with a
// shared-memory fence.
inline constexpr std::uint32_t MEETING_MODE = 1 | 8;

// ---- free functions (lower_free.cpp) ----

enum class Numeric : std::uint8_t { Unorm, Snorm, Uscaled, Sscaled, Uint, Sint, Float };
std::uint32_t inline_f16(std::uint8_t c);
std::optional<std::pair<std::span<const std::uint32_t>, Numeric>> buffer_format(std::uint8_t format);
std::uint32_t half_shift(std::uint32_t width);

// Who reads each value of a program, and which descriptors each load's dwords make.
struct Readers {
    Map<Value, std::vector<Value>> phis;
    Map<Value, std::vector<Site>> insts;
    Map<Site, Set<Site>> taken;
    static Readers of(const Program& p, const Resources& res);
};

std::optional<std::uint8_t> round16_after(const Inst& inst, std::optional<std::uint8_t> mode);
std::vector<std::optional<std::uint8_t>> round16(const Program& p);

// What a thread knows behind a branch a stripped form left out.
struct Gone {
    V gone, live;
    V leaves, stays;
    bool ended = false;
};

// A run of memory loads in a region a stripped form's branch would have skipped.
struct Span {
    std::size_t head = 0;
    std::size_t join = 0;
    std::vector<std::pair<Value, V>> written;
};

// How lane masks become data.
enum class MaskData : std::uint8_t { Console, Host, None };

std::optional<std::vector<std::pair<std::size_t, std::size_t>>> scalar_escapes(const Program& p, const Structured& st);
std::optional<std::vector<std::size_t>> branches_around(const Structured& st, const std::vector<std::size_t>& needs);
std::optional<std::vector<std::size_t>> branches_around_of(const Program& p, const Structured& st, const Resources& res,
                                                           const std::vector<std::size_t>& needs);
bool needs_every_lane(std::string_view what);
std::vector<std::size_t> take_needs();
void need(std::size_t block);
std::array<std::uint32_t, 2> take_live_quads();
void add_live_quads(std::size_t k);
void reset_live_quads();
std::unordered_set<Value> lane_uniform(const Program& p, const Structured& st, const std::vector<bool>& all);

// VGPR values made of scalars (scalar_made).
struct MadeOf {
    std::unordered_set<Value> makes;
    Set<std::pair<std::size_t, std::size_t>> evals;
    Set<std::pair<std::size_t, std::size_t>> reads;
};
MadeOf scalar_made(const Program& p, const Structured& st, const std::vector<bool>& all, const std::vector<Value>& per_lane);

std::expected<void, std::pair<std::size_t, Why>> wave_local(const Program& p, const Structured& st);

// lds_meetings for one IR block that every lane runs.
struct Meetings {
    bool start = false;
    bool exit = false;
    bool exit_writes = false;
};
// The LDS meetings of a split program that are left out.
struct LdsLeft {
    Set<std::pair<std::size_t, std::size_t>> reads;
    std::vector<bool> start;
    std::vector<bool> exit;
};
std::optional<std::vector<Meetings>> lds_meetings(const Program& p, const Structured& st, const std::vector<bool>& all,
                                                  std::optional<Value> lane);
LdsLeft lds_left_out(const Program& p, const Structured& st, const std::vector<bool>& all,
                     const std::vector<Meetings>* meet);
enum class LdsUse : std::uint8_t { Read, Write, Barrier, None };
std::optional<Value> half_lane(const Program& p, const NativeProgram& native);
bool lane_constant_masks(const Structured& st);
bool implicit_derivatives(std::string_view name);
bool quad_swizzle(std::uint32_t offset);
std::array<std::size_t, 3> lane_reads(const Program& p, HwStage stage, bool wave64);

using PackedLayout = std::vector<std::pair<std::uint8_t, std::vector<std::tuple<std::uint8_t, std::uint8_t, std::uint8_t, std::uint8_t>>>>;
PackedLayout packed_layout(const std::vector<SigElement>& elements, const std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>>& packs);
std::optional<std::pair<std::uint8_t, std::uint8_t>> packed_half(const std::vector<SigElement>& elements,
                                                                 const std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>>& packs,
                                                                 std::uint8_t a, std::uint8_t h);
std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>> input_packs(const StageIo& io, const std::vector<SigElement>& inputs);
std::unordered_map<std::uint8_t, std::pair<bool, std::optional<std::uint8_t>>> half_outputs(const StageIo& io,
                                                                                         const std::vector<SigElement>& outputs);
std::unordered_map<std::uint8_t, std::uint8_t> half_input_partners(const StageIo& io, const std::vector<SigElement>& inputs);
bool early_depth(const StageIo& io, const std::vector<SigElement>& outputs);

// ---- ray queries (rayquery.cpp) ----

struct OpenQuery {
    V rq;
    // Whether the lane traced (in E's guard, with a valid ray).
    V traced;
    // The ray as traced, as dwords: origin, direction, t min, t max.
    std::array<V, 8> ray;
};

// ---- the lowering ----

class Lower {
public:
    Lower(const Parts& x, const Map<Value, Why>& bad, const std::unordered_set<std::size_t>& ask,
          const std::unordered_set<std::size_t>& together, const std::unordered_set<std::size_t>& wavewise);
    RS<Lowered> run();

    Shader s;
    const Parts* x;
    const Map<Value, Why>* bad;
    Map<Value, Why> lane_fail;
    Map<Value, Val> vals;
    Map<Value, V> floats;
    // DXIL block per IR block (unreachable: none).
    std::vector<std::optional<std::size_t>> block;
    std::size_t cur = 0;
    // The code of lane booleans by DXIL block, by node of `reordered` (true) or of
    // the structurisation's table.
    Map<std::tuple<std::size_t, bool, Bool>, V> bools;
    structure::Reordered reordered;
    Map<Value, V> lane_bits;
    Map<Value, std::pair<std::size_t, std::size_t>> phi_at;
    Readers readers;
    Set<Value> stale;
    Map<Value, V> mask_phis;
    std::vector<std::tuple<V, std::size_t, std::size_t>> pending_masks;
    std::vector<std::tuple<V, std::size_t, std::size_t>> data_phis;
    Set<Value> read_phis;
    Map<Value, std::pair<std::size_t, std::uint32_t>> params;
    std::optional<V> user_data;
    std::map<std::uint32_t, UserData> user_reads;
    std::set<std::pair<std::uint8_t, std::uint32_t>> half_views;
    std::uint32_t half_accesses = 0;
    std::map<std::pair<std::uint8_t, std::uint32_t>, std::pair<std::uint32_t, std::uint32_t>> constant_reads;
    std::set<std::pair<std::uint8_t, std::uint32_t>> slot_entries;
    std::set<std::pair<std::uint8_t, std::uint32_t>> halves_only;
    std::vector<std::array<std::uint32_t, 4>> samplers;
    Map<std::pair<Site, bool>, const Source*> descriptors;
    Map<Site, Address> scalar;
    Map<Site, const Export*> exports;
    Map<Site, const Interp*> interps;
    Map<std::tuple<std::size_t, Site, std::uint8_t, bool, std::pair<std::uint32_t, std::uint32_t>>, V> handles;
    Map<std::tuple<std::size_t, Site, std::uint8_t>, V> strides;
    Map<std::tuple<std::size_t, Site, std::uint8_t>, V> shifts;
    Map<std::tuple<std::size_t, Site, std::uint8_t>, std::pair<V, V>> constants;
    Map<std::pair<std::size_t, std::size_t>, std::size_t> edges;
    std::vector<bool> exported;
    std::vector<std::size_t> rpo;
    std::vector<std::optional<std::size_t>> tail;
    bool writes_uavs = false;
    std::optional<V> src0;
    bool console_lanes = false;
    std::optional<V> flat_;
    std::unordered_set<std::size_t> no_barrier;
    std::optional<std::pair<std::size_t, std::uint32_t>> mesh_counts;
    std::unordered_set<std::size_t> alloc_region;
    bool split_lds = false;
    std::optional<std::pair<std::vector<bool>, std::vector<Meetings>>> lds_meet;
    LdsLeft lds_left;
    std::array<std::uint32_t, 2> lds_counts{};
    std::optional<std::tuple<std::uint32_t, bool, std::vector<bool>>> exchange;
    bool local = false;
    bool local_ok = false;
    bool local_any = false;
    std::unordered_set<Value> uniform;
    std::optional<std::vector<bool>> whole_blocks;
    std::optional<Alike> alike;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> batch_slots;
    Map<std::pair<std::size_t, std::size_t>, V> lane_batch;
    OwnBits own_bits;
    std::optional<V> clane;
    std::optional<V> pair;
    std::optional<std::uint32_t> halves;
    std::optional<V> wave_base_;
    std::unordered_map<std::uint8_t, std::pair<bool, std::optional<std::uint8_t>>> half_outputs_;
    MaskData mask_data = MaskData::None;
    bool mask_ok = false;
    Map<Value, std::pair<V, V>> ballots;
    Set<Value> balloting;
    Map<Value, std::size_t> def_block;
    std::size_t cur_ir = 0;
    std::pair<std::size_t, std::size_t> cur_site{};
    MadeOf made_of;
    Map<Value, V> made;
    std::vector<std::tuple<V, std::size_t, std::size_t>> made_phis;
    bool unguarded = false;
    std::size_t cur_inst = 0;
    Made scalars;
    Map<Value, V> free;
    bool free_on = false;
    std::vector<std::tuple<V, std::size_t, std::size_t>> free_phis;
    Set<Value> free_bits;
    std::unordered_map<std::size_t, std::unordered_map<std::size_t, wave::Section>> sections;
    Set<Value> section_out;
    std::optional<std::tuple<V, std::uint32_t, std::uint32_t>> code_table;
    std::unordered_map<std::size_t, std::pair<V, std::vector<std::pair<V, std::size_t>>>> counters;
    std::optional<std::size_t> abort;
    by_hash::Rules rules;
    std::vector<std::size_t> meets;
    std::vector<ir::Left> left;
    std::vector<std::optional<std::size_t>> inner;
    std::vector<std::optional<ir::Way>> ways;
    std::unordered_map<std::size_t, Gone> gone_;
    const std::unordered_set<std::size_t>* ask;
    const std::unordered_set<std::size_t>* together;
    const std::unordered_set<std::size_t>* wavewise;
    std::optional<std::uint32_t> gone_slot;
    std::optional<V> gone_own;
    std::optional<std::vector<bool>> every;
    Map<Value, V> quad_live_;
    Set<Value> quad_live_on;
    std::optional<std::optional<std::vector<bool>>> quad_whole;
    std::optional<V> quad_pos;
    std::optional<std::optional<std::vector<bool>>> quad_every;
    std::optional<Span> span;
    Map<std::pair<std::size_t, V>, V> live_guards;
    std::vector<std::optional<std::uint8_t>> round16_;
    std::optional<std::uint8_t> mode16;
    std::unordered_map<std::uint32_t, OpenQuery> ray_queries;

    const Program& p() const { return *x->p; }
    const Structured& st() const { return *x->st; }

    // lower_run.cpp
    bool exported_out(std::size_t b) const;
    bool has_done_export(std::size_t b) const;
    // lower_a.cpp
    R<V> code_dword(V byte);
    R<void> flat(const Inst& inst, std::size_t b, std::size_t i);
    void find_sections();
    void section_inst(std::size_t b, std::size_t i, std::size_t start);
    R<V> shape(const wave::Shape& sh, bool own);
    R<V> active_f64_sum(Value lo, Value hi, Value mask, bool high);
    V add_halves(V a, V b);
    R<V> half_sum(V x);
    // lower_inputs.cpp
    RS<void> inputs();
    Val input(Input input);
    bool one_dimensional() const;
    Val compute_id(std::string_view name, std::uint32_t opcode, std::uint8_t c);
    std::optional<std::pair<std::size_t, std::uint8_t>> find_input(std::uint8_t row, std::uint8_t channel) const;
    Val load_input(std::size_t id, std::uint8_t col);
    Val load_any_input(std::size_t id, std::uint8_t col);
    R<Val> get(Value v);
    std::optional<R<void>> lazy_barycentric(Value v);
    Val barycentric(Barycentric kind, std::uint8_t index);
    R<V> i32_of(Value v);
    Val user(std::size_t param, std::uint32_t dword);
    std::uint32_t user_first() const;
    V host_word(RootType root, std::uint8_t slot, std::uint32_t dword);
    V user_at(std::uint32_t index);
    bool computed_with(Value v, std::uint32_t depth) const;
    std::optional<std::pair<V, V>> view_address(Site site);
    const UsedResource* counted_view(Site site, std::uint32_t count) const;
    std::pair<V, V> address_plus(V lo, V hi, std::int32_t off);
    std::pair<V, V> memory(V lo, V hi, std::optional<V> guard);
    R<void> memory_flat(const Inst& inst, std::size_t b, std::size_t i);
    R<void> memory_smem(const Inst& inst);
    R<V> mask_dword(Value v);
    // lower_ops.cpp
    R<V> operand(const Inst& inst, const Operand& op);
    R<V> f16_operand(const Inst& inst, const Operand& op);
    V as_float(V x);
    V as_int(V f);
    static std::optional<std::pair<std::uint8_t, bool>> sdwa_src(const Inst& inst, std::size_t k);
    V select_bits(V x, std::uint8_t sel, bool sext);
    R<V> fsrc(const Inst& inst, std::size_t k);
    bool same_fsrc(const Inst& inst, std::size_t j, std::size_t k) const;
    R<V> src(const Inst& inst, std::size_t k);
    V unary(std::uint32_t op, V f);
    V binary(std::uint32_t op, V a, V b);
    V max_min(bool max, V a, V b);
    V fmad(V a, V b, V c);
    V f16_narrow(V f);
    V f16_bits(V f, bool rtz);
    V bfe(V a, V off, V width, bool is_signed);
    V is_nan_f32(V f);
    V med3(V a, V b, V third);
    V fract(V a, float threshold, float below_one);
    V trig_turns(V x, bool cosine);
    V mul_hi(V a, V b, bool is_signed);
    V legacy_mul(const Inst& inst, V a, V b);
    // lower_lanes.cpp
    R<V> boolean(Bool b, std::size_t at);
    R<V> lowered(Bool b, bool reordered, std::size_t at);
    R<V> atom(const Atom& atom, std::size_t at);
    std::optional<V> wave_base();
    V console_thread();
    V console_lane();
    void group_sync(std::size_t block);
    std::size_t ir_block(std::size_t block) const;
    std::pair<V, V> exchange_halves(std::size_t at, V mine);
    V exchange_pair(std::uint32_t slot);
    R<V> scc_some(Value scc);
    R<V> wave_wide(std::size_t b, Bool when);
    bool all_lanes(std::size_t b) const;
    V lane_bit(std::size_t at, V lo, std::optional<V> hi);
    R<std::optional<V>> guard(std::size_t b, std::size_t i);
    R<std::optional<Gone>> gone(std::size_t b);
    R<std::optional<Gone>> gone_site(std::size_t k);
    void open_span(V live);
    void close_span();
    R<void> spanned(const Inst& inst, V live, const std::function<R<void>()>& lower);
    RS<void> settle_left();
    bool alone(std::size_t k) const;
    bool steady(std::size_t k, std::span<const std::size_t> more) const;
    // lower_write.cpp
    void set(std::optional<Value> v, Val val);
    void write(const Inst& inst, Reg reg, V x, std::optional<V> guard);
    void write_placed(const Inst& inst, Reg reg, V x, std::optional<V> guard);
    V kept(const Inst& inst, Reg reg, bool is_float);
    static std::optional<std::pair<std::uint8_t, std::uint8_t>> sdwa_dst(const Inst& inst);
    V place_bits(const Inst& inst, Reg reg, V x, std::uint8_t sel, std::uint8_t unused);
    R<void> write_f(const Inst& inst, V f, std::optional<V> guard);
    R<void> write_i(const Inst& inst, V x, std::optional<V> guard);
    std::optional<std::pair<std::size_t, std::size_t>> begin_guarded(std::optional<V> guard);
    std::vector<V> end_guarded(std::optional<std::pair<std::size_t, std::size_t>> at, std::span<const std::pair<V, V>> values);
    R<void> cross_lane(bool quad);
    Val thread_id(std::uint8_t c);
    R<void> mesh_prologue(Mesh mesh);
    R<void> mesh_request(const Inst& inst);
    void mesh_counts_now();
    V mesh_thread();
    std::uint32_t wave_lanes() const;
    V lane_index();
    V quad_pick(V x, V src);
    V quad_read(V x, std::array<std::uint32_t, 4> pick);
    std::array<V, 3> quad_lanes(Value v, V x);
    V quad_position();
    R<V> quad_live(Value v);
    V helper_reads_own(V own, V first);
    std::pair<V, V> first_lane(V x, std::optional<V> guard);
    V read_lane(V x, V lane);
    V lane_reads(const Inst& inst, V x, V lane);
    R<V> float_of(Value v);
    R<std::vector<V>> vgprs(const Inst& inst, const Operand& op, std::uint8_t n);
    std::optional<std::pair<V, std::vector<std::pair<std::uint32_t, std::uint32_t>>>> first_thread_init(
        std::size_t b, std::size_t i, const Operand* addr, std::span<const Operand> data,
        std::span<const std::pair<std::uint32_t, std::uint32_t>> elements);
    // lower_ds.cpp
    R<void> ds(const Inst& inst, std::size_t b, std::size_t i);
    V lds_exchanged_add(V p, V data);
    V lds_float_min_max(V p, V data, bool max);
    V lds_float_pick(V mem, V data, bool max);
    // lower_inst.cpp
    RS<void> inst(std::size_t b, std::size_t i);
    R<void> make(const Inst& inst, std::size_t b, std::size_t i);
    void lds_meeting();
    void memory_fence();
    bool dead(Value v, std::vector<Value>& seen) const;
    bool uniform_test(const Inst& inst) const;
    bool is_mask(std::optional<Value> v) const;
    // lower_sop.cpp
    R<void> sop(const Inst& inst);
    std::pair<V, V> add_sub_carry(std::size_t c, bool add, V a, V b, std::optional<V> cin);
    R<V> scc_in(const Inst& inst);
    // lower_smem.cpp
    R<void> smem(const Inst& inst, Site site);
    R<void> descriptor_data(const Inst& inst, Site site);
    R<void> code_smem(const Inst& inst, Address a);
    V cbuffer_dword(V h, V a);
    R<std::vector<V>> format_load(V h, V off, std::uint8_t format, std::uint32_t channels);
    V norm_quotient(V a, std::uint32_t w);
    V exact_norm(V a, std::uint32_t w);
    // lower_handle.cpp
    R<std::pair<std::uint32_t, std::optional<V>>> built_offset(const Source& src);
    std::optional<V> root_bias(std::size_t param);
    const UsedResource* used_kind(const Source& src) const;
    R<V> size_view_handle(Site site, std::uint8_t first, const Source& src, std::pair<std::uint32_t, std::uint32_t> props, bool buffer);
    R<V> handle(Site site, const Source& src, bool sampler, std::pair<std::uint32_t, std::uint32_t> props);
    R<bool> split_join(const Source& src) const;
    bool joined_alike(const Source& src) const;
    V listed(const Source& src, V index, bool sampler, std::pair<std::uint32_t, std::uint32_t> props);
    bool read_as_numbers(Site site, const Inst& inst) const;
    void note_slot(const Source& src);
    std::tuple<V, V, V> in_heap(V entry);
    bool through_tables(const Source& src, bool all) const;
    R<std::optional<std::pair<V, V>>> table_constants(const Source& src);
    V constants_row(V h, V at, std::uint32_t row);
    V constants_dword(V h, V at, V a);
    void note_constants(const Source& src, std::optional<std::uint32_t> end);
    R<V> select_index(Value scc, std::span<const Source> args, bool sampler);
    R<V> descriptor_phi(std::size_t block, std::span<const Source> args, bool sampler, std::uint32_t depth);
    R<std::optional<std::pair<std::vector<V>, V>>> chosen_samplers(Site site, const Source& src, std::pair<std::uint32_t, std::uint32_t> props);
    R<std::optional<V>> slot_stride(const Source& src);
    R<std::optional<std::pair<V, V>>> integer_view(const Source& src);
    R<std::optional<V>> slot_word(const Source& src);
    R<std::optional<V>> view_shift(const Source& src);
    V listed_shift(const Source& src, V index);
    V shift_at(V index);
    V shifted(V off, V shift);
    R<V> lane_heap_index(const Source& src, bool sampler);
    R<V> fetched_index(Site load, std::uint8_t first, bool sampler);
    R<V> heap_index(Site load, std::uint8_t first, bool sampler);
    V heap_slot(RootType root, V addr, bool sampler);
    // lower_valu.cpp
    R<void> valu(const Inst& inst, std::size_t b, std::size_t i);
    R<std::pair<V, std::optional<V>>> dpp(const Inst& inst, Dpp dpp);
    R<void> valu_op(const Inst& inst, std::optional<V> guard);
    R<V> src64(const Inst& inst, std::size_t k);
    R<std::pair<V, V>> f64_pair(const Inst& inst, std::size_t k);
    V f64_to_f32_bits(V lo, V hi);
    V join64(V lo, V hi);
    std::pair<V, V> split64(V x);
    R<V> half_src(const Inst& inst, std::size_t k);
    R<V> half_fsrc(const Inst& inst, std::size_t k);
    R<void> write_half(const Inst& inst, V x, std::optional<V> guard);
    std::optional<R<void>> valu16(const Inst& inst, std::string_view name, std::optional<V> guard);
    R<void> valu16_op(const Inst& inst, std::string_view name, std::optional<V> guard, std::span<const std::string_view> float1,
                      std::span<const std::string_view> float2, std::span<const std::string_view> float3);
    R<V> cvt_norm16(const Inst& inst, bool is_signed);
    R<V> packed_src(const Inst& inst, std::size_t k, bool high, bool is_float);
    R<void> packed16(const Inst& inst, std::string_view op, std::optional<V> guard);
    R<V> integer(const Inst& inst, std::string_view name);
    R<void> compare(const Inst& inst, std::string_view rest);
    void lane(const Inst& inst, std::optional<bool> value);
    void lane_bits_for(const Inst& inst, V r);
    // lower_interp.cpp
    R<void> interp(const Inst& inst, Site site);
    bool per_vertex(std::uint8_t row) const;
    bool interpolated(std::uint8_t row) const;
    R<V> eval_channel(std::uint8_t row, std::uint8_t ch, Eval eval);
    V vertex_input(std::size_t id, std::uint8_t col, std::uint8_t k);
    V low_half(const Inst& inst, std::uint8_t reg, V x);
    // lower_image.cpp
    R<void> image(const Inst& inst, std::size_t b, std::size_t i);
    std::array<V, 3> cube_direction(V s, V t, V face);
    V buffer_atomic(std::uint32_t op, V h, std::array<V, 3> coords, std::span<const V> vals);
    // lower_buffer.cpp
    R<void> buffer(const Inst& inst, std::size_t b, std::size_t i);
    // lower_export.cpp
    R<void> export_(std::size_t b, std::size_t i);
    R<void> emit_indices(const Export& e, std::optional<V> guard);
    std::optional<std::uint8_t> unnamed_row() const;
    // lower_exit.cpp
    RS<void> exit(std::size_t b);
    void enter_loop(std::size_t from, std::size_t to, std::size_t via);
    V count_iteration(std::size_t to, std::uint8_t p);
    std::size_t abort_block();
    std::size_t edge(std::size_t from, std::size_t to);
    Set<std::pair<Value, std::size_t>> live_edges() const;
    RS<void> fill_phis();
    RS<void> fill_round(std::vector<std::tuple<Value, std::size_t, Why>>& zeroed, std::optional<std::size_t>& marked);
    // halves.cpp
    std::optional<std::pair<std::uint8_t, std::uint32_t>> table_place(const Source& src) const;
    bool read_only_as_halves(Value value) const;
    bool format_load_read_as_halves(const Inst& inst) const;
    bool moves_halves(const Inst& inst) const;
    std::set<std::pair<std::uint8_t, std::uint32_t>> places_read_as_halves() const;
    std::optional<std::pair<std::uint8_t, std::uint32_t>> half_place(const Source& src, const Inst& inst) const;
    // rayquery / intersect
    R<void> synthetic(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn);
    struct Traced {
        V hit;
        std::optional<V> t;
    };
    struct Ray {
        V handle, tmax;
        std::array<V, 3> origin, direction;
        V tmin;
        std::array<V, 8> ray;
    };
    R<V> ray_output(const Inst& inst, std::uint8_t reg, sites::Meaning meaning, V hit, std::optional<V> t);
    R<Traced> ray_query(const Inst& inst, sites::Synthetic syn, const sites::Site& site, std::optional<V> guard);
    R<Ray> site_ray(const Inst& inst, sites::Synthetic syn, const sites::Site& site);
    V ray_valid(V tmin, V tmax, std::array<V, 3> origin, std::array<V, 3> direction);
    R<std::pair<std::uint8_t, std::uint32_t>> rtas_view(std::size_t offset);
    R<void> ray_trace(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site);
    R<OpenQuery> open_query(sites::Synthetic syn) const;
    R<void> ray_proceed(const Inst& inst, sites::Synthetic syn);
    std::vector<V> query_fields(std::size_t c, V rq, bool committed);
    std::array<V, 2> query_barycentrics(std::size_t c, V rq, bool committed);
    V hit_kind(std::size_t c, V front);
    R<void> ray_candidate(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site);
    R<void> ray_commit(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site);
    R<void> ray_committed(const Inst& inst, std::size_t b, std::size_t i, sites::Synthetic syn, const sites::Site& site);
    void body_count(std::size_t block, sites::Synthetic syn, std::uint32_t cell);
    void body_sample(sites::Synthetic syn, V hit, std::span<const V> record);
    R<void> bvh(const Inst& inst, std::size_t b, std::size_t i);
    // Where a node test's node is: a host buffer (handle, byte), or title memory
    // (the host copy's raw view and byte of the node's first 64 bytes, and the
    // node's address for the second half).
    struct NodeAt {
        bool memory = false;
        V handle, byte, low, high;
    };
    struct BvhRay {
        V extent;
        std::array<V, 3> origin, direction, inverse;
    };
    std::vector<V> bvh_node_words(const NodeAt& at, std::optional<V> base, std::uint32_t offset, std::uint32_t count);
    std::pair<V, V> bvh_address(V word0, V word1, V pointer, std::optional<V> pointer_high);
    std::array<V, 4> bvh_boxes(const NodeAt& at, V kind, const BvhRay& ray, bool sort);
    std::array<V, 4> bvh_triangle(const NodeAt& at, V kind, const BvhRay& ray);
    // @@methods
};

}  // namespace larp::shader::emit::lower
