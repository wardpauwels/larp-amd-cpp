// A DXIL module and its LLVM 3.7 bitcode (the Rust `emit::bitcode`, with its
// `opt` and `pairs`), written with unabbreviated records only (the format DXIL
// fixes; codes from LLVM's `LLVMBitCodes.h`).
//
// Values are symbolic while the module is built (V) and numbered when it is
// written: functions, then constants (all at module level), then the
// instructions of `main` in block order.
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace larp::shader::emit::bitcode {

struct Ty {
    std::uint32_t id = 0;
    friend constexpr auto operator<=>(const Ty&, const Ty&) = default;
};

// A value: a global variable, a function, a module constant, or an
// instruction result. Ordered as the Rust enum: by kind, then number.
struct V {
    enum class Kind : std::uint8_t { Global, Func, Const, Inst };
    Kind kind = Kind::Global;
    std::uint32_t i = 0;
    static constexpr V global(std::uint32_t i) { return {Kind::Global, i}; }
    static constexpr V func(std::uint32_t i) { return {Kind::Func, i}; }
    static constexpr V constant(std::uint32_t i) { return {Kind::Const, i}; }
    static constexpr V inst(std::uint32_t i) { return {Kind::Inst, i}; }
    bool is_inst() const { return kind == Kind::Inst; }
    bool is_const() const { return kind == Kind::Const; }
    friend constexpr auto operator<=>(const V&, const V&) = default;
};

struct VHash {
    std::size_t operator()(V v) const noexcept {
        return std::hash<std::uint64_t>{}(std::uint64_t{static_cast<std::uint8_t>(v.kind)} << 32 | v.i);
    }
};

// LLVM binary opcodes (the same codes serve the float forms).
enum class Bin : std::uint8_t { Add = 0, Sub = 1, Mul = 2, UDiv = 3, SDiv = 4, URem = 5, Shl = 7, LShr = 8, AShr = 9,
                                And = 10, Or = 11, Xor = 12 };
// `atomicrmw` operations.
enum class Rmw : std::uint8_t { Xchg = 0, Add = 1, Sub = 2, And = 3, Or = 5, Xor = 6, Max = 7, Min = 8, UMax = 9,
                                UMin = 10 };
enum class Cast : std::uint8_t { Trunc = 0, ZExt = 1, SExt = 2, FpToUi = 3, FpToSi = 4, UiToFp = 5, SiToFp = 6,
                                 Bitcast = 11 };

// Compare predicates: floats 0-15, integers 32-41.
namespace pred {
inline constexpr std::uint8_t FALSE_ = 0;
inline constexpr std::uint8_t OEQ = 1;
inline constexpr std::uint8_t OGT = 2;
inline constexpr std::uint8_t OGE = 3;
inline constexpr std::uint8_t OLT = 4;
inline constexpr std::uint8_t OLE = 5;
inline constexpr std::uint8_t ONE = 6;
inline constexpr std::uint8_t ORD = 7;
inline constexpr std::uint8_t UNO = 8;
inline constexpr std::uint8_t UEQ = 9;
inline constexpr std::uint8_t UGT = 10;
inline constexpr std::uint8_t UGE = 11;
inline constexpr std::uint8_t ULT = 12;
inline constexpr std::uint8_t ULE = 13;
inline constexpr std::uint8_t UNE = 14;
inline constexpr std::uint8_t TRUE_ = 15;
inline constexpr std::uint8_t EQ = 32;
inline constexpr std::uint8_t NE = 33;
inline constexpr std::uint8_t IUGT = 34;
inline constexpr std::uint8_t IUGE = 35;
inline constexpr std::uint8_t IULT = 36;
inline constexpr std::uint8_t IULE = 37;
inline constexpr std::uint8_t SGT = 38;
inline constexpr std::uint8_t SGE = 39;
inline constexpr std::uint8_t SLT = 40;
inline constexpr std::uint8_t SLE = 41;
}  // namespace pred

// How a block ends.
struct Term {
    enum class Kind : std::uint8_t { Br, CondBr, Ret };
    Kind kind = Kind::Ret;
    V c;
    std::size_t t = 0;
    std::size_t f = 0;
    static Term br(std::size_t t) { return {Kind::Br, {}, t, 0}; }
    static Term cond_br(V c, std::size_t t, std::size_t f) { return {Kind::CondBr, c, t, f}; }
    static Term ret() { return {Kind::Ret, {}, 0, 0}; }
    bool is_br() const { return kind == Kind::Br; }
    bool is_cond() const { return kind == Kind::CondBr; }
    bool is_ret() const { return kind == Kind::Ret; }
};

// Function attributes of a `dx.op` declaration.
enum class Attr : std::uint8_t { ReadNone = 1, NoUnwind = 2, ReadOnly = 3, NoDuplicate = 4 };

// A metadata node operand.
struct Md {
    std::uint32_t id = 0;
    friend constexpr bool operator==(const Md&, const Md&) = default;
};

// Which passes `Module::optimise` runs (`emit::shader_opt()`).
namespace opt {
inline constexpr std::uint32_t DEAD = 1;
inline constexpr std::uint32_t FOLD = 2;
inline constexpr std::uint32_t REUSE = 4;
inline constexpr std::uint32_t FACTS = 8;
inline constexpr std::uint32_t LOADS = 16;
inline constexpr std::uint32_t FIXED = 64;
inline constexpr std::uint32_t FIRST = 32;
inline constexpr std::uint32_t MODULE = DEAD | FOLD | REUSE | FACTS | LOADS | FIXED;
inline constexpr std::uint32_t ALL = MODULE | FIRST;
}  // namespace opt

// What the instructions a module writes use, of the features a shader
// declares by flag.
struct Usage {
    bool wave_ops = false;
    bool int64 = false;
    bool typed_uav_loads = false;
    bool heap_views = false;
    bool heap_samplers = false;
    bool atomic64 = false;
    friend bool operator==(const Usage&, const Usage&) = default;
};

using Why = std::string_view;

class Module {
public:
    // ---- internal representation (public for the passes) ----
    struct TypeDef {
        enum class Kind : std::uint8_t { Void, Int, Float, Double, Ptr, Struct, Array, Func };
        Kind kind = Kind::Void;
        // Int: bits. Ptr: address space. Array: count.
        std::uint32_t n = 0;
        // Ptr: pointee. Array: element. Func: return.
        Ty t;
        // Struct: has a name.
        bool named = false;
        std::string name;
        // Struct: fields. Func: parameters.
        std::vector<Ty> list;
        friend bool operator==(const TypeDef&, const TypeDef&) = default;
    };
    struct TypeHash {
        std::size_t operator()(const TypeDef& t) const noexcept;
    };
    struct Const {
        enum class Kind : std::uint8_t { Int, Float, Undef, Aggregate };
        Kind kind = Kind::Undef;
        std::int64_t i = 0;
        std::uint32_t f = 0;
        std::vector<std::uint32_t> agg;
        friend bool operator==(const Const&, const Const&) = default;
    };
    struct ConstKeyHash {
        std::size_t operator()(const std::pair<Ty, Const>& k) const noexcept;
    };
    struct Global {
        std::string name;
        Ty ty;
        Ty ptr;
        std::uint32_t space = 0;
        std::optional<std::uint32_t> init;
    };
    struct Op {
        enum class Kind : std::uint8_t { Bin, Cast, Cmp, Select, Extract, Call, Phi, Gep, Load, Store, AtomicRmw,
                                         CmpXchg };
        Kind kind = Kind::Bin;
        // Bin, Cast, Cmp (predicate), AtomicRmw: the operation.
        std::uint8_t code = 0;
        // Gep: the pointee type.
        Ty ty;
        V a, b, c;
        // Extract: the index. Call: the function.
        std::uint32_t n = 0;
        // Call: the arguments. Gep: the indices.
        std::vector<V> args;
        // Phi: (value, block).
        std::vector<std::pair<V, std::size_t>> inc;
    };
    struct Inst {
        Ty ty;
        Op op;
    };
    struct Block {
        std::vector<std::uint32_t> phis;
        std::vector<std::uint32_t> body;
        std::optional<Term> term;
    };
    struct Func {
        std::string name;
        Ty ty;
        std::optional<Attr> attr;
        bool body = false;
    };
    struct MdDef {
        enum class Kind : std::uint8_t { Str, Value, Node };
        Kind kind = Kind::Str;
        std::string str;
        Ty ty;
        V v;
        std::vector<std::optional<Md>> ops;
    };

    std::vector<TypeDef> types;
    std::unordered_map<TypeDef, std::uint32_t, TypeHash> type_ids;
    std::vector<std::pair<Ty, Const>> consts;
    std::unordered_map<std::pair<Ty, Const>, std::uint32_t, ConstKeyHash> const_ids;
    std::vector<Global> globals;
    std::vector<Func> funcs;
    std::unordered_map<std::string, std::uint32_t> func_ids;
    std::vector<Inst> insts;
    std::vector<Block> blocks;
    std::vector<MdDef> mds;
    std::vector<std::pair<std::string, std::vector<Md>>> named;

    // ---- types ----
    Ty ty(const TypeDef& def);
    Ty void_ty();
    Ty int_ty(std::uint32_t bits);
    Ty float_ty();
    Ty double_ty();
    Ty ptr(Ty to);
    Ty ptr_in(Ty to, std::uint32_t space);
    Ty array(std::uint32_t n, Ty of);
    Ty named_struct(std::string_view name, std::vector<Ty> fields);
    Ty func_ty(Ty ret, std::vector<Ty> params);
    bool is_void(Ty t) const;

    // ---- constants ----
    V constant(Ty ty, const Const& c);
    V int_const(Ty ty, std::int64_t v);
    V i32(std::uint32_t v);
    V i8(std::uint8_t v);
    V boolean(bool v);
    V f32(std::uint32_t bits);
    V undef(Ty ty);
    V aggregate(Ty ty, const std::vector<V>& fields);
    std::optional<std::int64_t> int_value(V v) const;
    void replace_const(V old, V fresh);

    // ---- declarations ----
    V function(std::string_view name, Ty ty, std::optional<Attr> attr, bool body);
    V global(std::string_view name, Ty ty, std::uint32_t space);
    V constant_global(std::string_view name, V init);
    std::size_t new_block();
    Ty type_of(V v) const;

    // ---- instructions ----
    V push(std::size_t block, Ty ty, Op op);
    V bin(std::size_t block, Bin op, V a, V b);
    V cast(std::size_t block, Cast op, V v, Ty to);
    V cmp(std::size_t block, std::uint8_t pred, V a, V b);
    V select(std::size_t block, V c, V t, V f);
    V extract(std::size_t block, V agg, std::uint32_t index);
    V call(std::size_t block, V f, std::vector<V> args);
    V phi(std::size_t block, Ty ty);
    V element(std::size_t block, V ptr, V index);
    V load(std::size_t block, V ptr);
    void store(std::size_t block, V ptr, V value);
    V atomic(std::size_t block, Rmw op, V ptr, V value);
    V cmpxchg(std::size_t block, V ptr, V expected, V fresh);
    void set_phi(V phi, std::vector<std::pair<V, std::size_t>> incoming);
    void terminate(std::size_t block, Term t);
    std::optional<Term> term(std::size_t block) const;

    // ---- metadata ----
    Md md_str(std::string_view s);
    Md md_value(V v);
    Md md_node(std::vector<std::optional<Md>> ops);
    void named_md(std::string_view name, std::vector<Md> nodes);

    // ---- reshaping ----
    void single_latches();
    std::size_t unify_pixel_discards();

    // ---- opt ----
    void optimise(std::uint32_t passes);
    Usage usage() const;

    // ---- pairs ----
    std::optional<std::int64_t> dx_code(std::uint32_t i) const;
    // `counter`: (the group-memory array, the slot, the barrier mode).
    std::expected<void, Why> pair_lanes(std::optional<std::tuple<V, std::uint32_t, std::uint32_t>> counter);

    // The module as bitcode.
    std::vector<std::uint8_t> write() const;

    // ---- shared helpers ----
    struct Analysis {
        std::vector<std::size_t> rpo;
        std::vector<std::vector<std::size_t>> preds;
        std::vector<std::size_t> idom;
    };
    Analysis analyze() const;
    std::vector<bool> reached() const;

private:
    std::vector<bool> live() const;
    void split_shared_latches();
    void unify_latches();
    // opt internals
    friend struct OptPass;
    friend struct Pairing;
};

// Calls `f` with every value `op` reads, in operand order.
template <class F>
void for_each_operand(const Module::Op& op, F&& f) {
    using K = Module::Op::Kind;
    switch (op.kind) {
    case K::Bin:
    case K::Cmp:
    case K::Store:
    case K::AtomicRmw:
        f(op.a);
        f(op.b);
        break;
    case K::Cast:
    case K::Extract:
    case K::Load: f(op.a); break;
    case K::Select:
    case K::CmpXchg:
        f(op.a);
        f(op.b);
        f(op.c);
        break;
    case K::Call:
        for (V v : op.args) f(v);
        break;
    case K::Phi:
        for (const auto& x : op.inc) f(x.first);
        break;
    case K::Gep:
        f(op.a);
        for (V v : op.args) f(v);
        break;
    }
}

// Replaces every value `op` reads by `f` of it.
template <class F>
void map_operands(Module::Op& op, F&& f) {
    using K = Module::Op::Kind;
    switch (op.kind) {
    case K::Bin:
    case K::Cmp:
    case K::Store:
    case K::AtomicRmw:
        op.a = f(op.a);
        op.b = f(op.b);
        break;
    case K::Cast:
    case K::Extract:
    case K::Load: op.a = f(op.a); break;
    case K::Select:
    case K::CmpXchg:
        op.a = f(op.a);
        op.b = f(op.b);
        op.c = f(op.c);
        break;
    case K::Call:
        for (V& v : op.args) v = f(v);
        break;
    case K::Phi:
        for (auto& x : op.inc) x.first = f(x.first);
        break;
    case K::Gep:
        op.a = f(op.a);
        for (V& v : op.args) v = f(v);
        break;
    }
}

// A block's successors (at most two), without allocating.
struct Succs {
    std::array<std::size_t, 2> to{};
    std::size_t len = 0;
    const std::size_t* begin() const { return to.data(); }
    const std::size_t* end() const { return to.data() + len; }
    std::size_t size() const { return len; }
    bool empty() const { return len == 0; }
    std::size_t operator[](std::size_t k) const { return to[k]; }
    bool contains(std::size_t x) const {
        for (std::size_t k = 0; k < len; ++k) {
            if (to[k] == x) return true;
        }
        return false;
    }
};
Succs successors(const std::optional<Term>& term);

// What a call does besides returning its result.
enum class Effect : std::uint8_t { Pure, Reads, Lanes, Writes };
Effect effect(const Module::Func& f);

}  // namespace larp::shader::emit::bitcode
