// The DXIL module and its bitcode (the Rust `emit::bitcode`).
#include "emit/bitcode.hpp"

#include <algorithm>
#include <stdexcept>

namespace larp::shader::emit::bitcode {

namespace {

[[noreturn]] void bug(const char* what) { throw std::logic_error(what); }

std::size_t mix(std::size_t h, std::uint64_t v) {
    v += 0x9E37'79B9'7F4A'7C15ull + (h << 6) + (h >> 2);
    v ^= v >> 30;
    v *= 0xBF58'476D'1CE4'E5B9ull;
    v ^= v >> 27;
    return h ^ static_cast<std::size_t>(v);
}

constexpr std::uint64_t MODULE_BLOCK = 8;
constexpr std::uint64_t PARAMATTR_BLOCK = 9;
constexpr std::uint64_t PARAMATTR_GROUP_BLOCK = 10;
constexpr std::uint64_t CONSTANTS_BLOCK = 11;
constexpr std::uint64_t FUNCTION_BLOCK = 12;
constexpr std::uint64_t VALUE_SYMTAB_BLOCK = 14;
constexpr std::uint64_t METADATA_BLOCK = 15;
constexpr std::uint64_t TYPE_BLOCK = 17;

std::vector<std::uint64_t> chars(std::string_view s) {
    std::vector<std::uint64_t> out;
    out.reserve(s.size());
    for (char c : s) out.push_back(static_cast<std::uint8_t>(c));
    return out;
}

// LLVM's signed VBR operand: magnitude shifted left, sign in bit 0.
std::uint64_t signed_vbr(std::int64_t v) {
    if (v >= 0) return static_cast<std::uint64_t>(v) << 1;
    std::uint64_t mag = static_cast<std::uint64_t>(0) - static_cast<std::uint64_t>(v);
    return mag << 1 | 1;
}

// The bitstream: little-endian 32-bit words filled from bit 0.
struct Writer {
    std::vector<std::uint32_t> words;
    std::uint64_t cur = 0;
    std::uint32_t bits = 0;
    std::vector<std::pair<std::uint32_t, std::size_t>> stack;

    std::uint32_t width() const { return stack.empty() ? 2 : stack.back().first; }

    void emit(std::uint64_t v, std::uint32_t w) {
        cur |= v << bits;
        bits += w;
        while (bits >= 32) {
            words.push_back(static_cast<std::uint32_t>(cur));
            cur >>= 32;
            bits -= 32;
        }
    }

    void vbr(std::uint64_t v, std::uint32_t w) {
        std::uint64_t hi = 1ull << (w - 1);
        while (v >= hi) {
            emit((v & (hi - 1)) | hi, w);
            v >>= w - 1;
        }
        emit(v, w);
    }

    void align() {
        if (bits > 0) {
            words.push_back(static_cast<std::uint32_t>(cur));
            cur = 0;
            bits = 0;
        }
    }

    void bytes(std::string_view b) {
        for (char x : b) emit(static_cast<std::uint8_t>(x), 8);
    }

    void enter(std::uint64_t id, std::uint32_t w) {
        emit(1, width());
        vbr(id, 8);
        vbr(w, 4);
        align();
        words.push_back(0);
        stack.emplace_back(w, words.size());
    }

    void exit() {
        emit(0, width());
        align();
        std::size_t start = stack.back().second;
        stack.pop_back();
        words[start - 1] = static_cast<std::uint32_t>(words.size() - start);
    }

    void record(std::uint64_t code, const std::vector<std::uint64_t>& ops) {
        emit(3, width());
        vbr(code, 6);
        vbr(ops.size(), 6);
        for (std::uint64_t o : ops) vbr(o, 6);
    }

    std::vector<std::uint8_t> finish() {
        align();
        std::vector<std::uint8_t> out;
        out.reserve(words.size() * 4);
        for (std::uint32_t w : words) {
            for (int k = 0; k < 4; ++k) out.push_back(static_cast<std::uint8_t>(w >> (8 * k)));
        }
        return out;
    }
};

// Reverse postorder from block 0 over the blocks' terminators.
std::vector<std::size_t> rpo_of(const std::vector<Module::Block>& blocks) {
    std::size_t n = blocks.size();
    std::vector<bool> seen(n, false);
    std::vector<std::size_t> post;
    std::vector<std::pair<std::size_t, std::size_t>> stack{{0, 0}};
    seen[0] = true;
    while (!stack.empty()) {
        auto& top = stack.back();
        std::size_t b = top.first, k = top.second;
        top.second += 1;
        Succs s = successors(blocks[b].term);
        if (k < s.size()) {
            std::size_t x = s[k];
            if (!seen[x]) {
                seen[x] = true;
                stack.emplace_back(x, 0);
            }
        } else {
            post.push_back(b);
            stack.pop_back();
        }
    }
    std::reverse(post.begin(), post.end());
    return post;
}

}  // namespace

Succs successors(const std::optional<Term>& term) {
    if (!term) return {};
    switch (term->kind) {
    case Term::Kind::Br: return Succs{{term->t, 0}, 1};
    case Term::Kind::CondBr: return Succs{{term->t, term->f}, 2};
    default: return {};
    }
}

std::size_t Module::TypeHash::operator()(const TypeDef& t) const noexcept {
    std::size_t h = mix(0, static_cast<std::uint8_t>(t.kind));
    h = mix(h, t.n);
    h = mix(h, t.t.id);
    h = mix(h, t.named);
    h = mix(h, std::hash<std::string>{}(t.name));
    for (Ty x : t.list) h = mix(h, x.id);
    return h;
}

std::size_t Module::ConstKeyHash::operator()(const std::pair<Ty, Const>& k) const noexcept {
    std::size_t h = mix(0, k.first.id);
    h = mix(h, static_cast<std::uint8_t>(k.second.kind));
    h = mix(h, static_cast<std::uint64_t>(k.second.i));
    h = mix(h, k.second.f);
    for (std::uint32_t x : k.second.agg) h = mix(h, x);
    return h;
}

Ty Module::ty(const TypeDef& def) {
    if (auto it = type_ids.find(def); it != type_ids.end()) return Ty{it->second};
    auto t = static_cast<std::uint32_t>(types.size());
    types.push_back(def);
    type_ids.emplace(def, t);
    return Ty{t};
}

Ty Module::void_ty() { return ty(TypeDef{}); }
Ty Module::int_ty(std::uint32_t bits) { return ty(TypeDef{TypeDef::Kind::Int, bits}); }
Ty Module::float_ty() { return ty(TypeDef{TypeDef::Kind::Float}); }
Ty Module::double_ty() { return ty(TypeDef{TypeDef::Kind::Double}); }
Ty Module::ptr(Ty to) { return ty(TypeDef{TypeDef::Kind::Ptr, 0, to}); }
Ty Module::ptr_in(Ty to, std::uint32_t space) { return ty(TypeDef{TypeDef::Kind::Ptr, space, to}); }
Ty Module::array(std::uint32_t n, Ty of) { return ty(TypeDef{TypeDef::Kind::Array, n, of}); }
Ty Module::named_struct(std::string_view name, std::vector<Ty> fields) {
    return ty(TypeDef{TypeDef::Kind::Struct, 0, {}, true, std::string(name), std::move(fields)});
}
Ty Module::func_ty(Ty ret, std::vector<Ty> params) {
    return ty(TypeDef{TypeDef::Kind::Func, 0, ret, false, {}, std::move(params)});
}
bool Module::is_void(Ty t) const { return types[t.id].kind == TypeDef::Kind::Void; }

V Module::constant(Ty t, const Const& c) {
    auto key = std::pair{t, c};
    if (auto it = const_ids.find(key); it != const_ids.end()) return V::constant(it->second);
    auto i = static_cast<std::uint32_t>(consts.size());
    consts.push_back(key);
    const_ids.emplace(std::move(key), i);
    return V::constant(i);
}

V Module::int_const(Ty t, std::int64_t v) { return constant(t, Const{Const::Kind::Int, v}); }
V Module::i32(std::uint32_t v) { return int_const(int_ty(32), static_cast<std::int32_t>(v)); }
V Module::i8(std::uint8_t v) { return int_const(int_ty(8), static_cast<std::int8_t>(v)); }
V Module::boolean(bool v) { return int_const(int_ty(1), v ? -1 : 0); }
V Module::f32(std::uint32_t bits) { return constant(float_ty(), Const{Const::Kind::Float, 0, bits}); }
V Module::undef(Ty t) { return constant(t, Const{Const::Kind::Undef}); }

V Module::aggregate(Ty t, const std::vector<V>& fields) {
    std::vector<std::uint32_t> ids;
    ids.reserve(fields.size());
    for (V f : fields) {
        if (!f.is_const()) bug("aggregate of a non-constant");
        ids.push_back(f.i);
    }
    return constant(t, Const{Const::Kind::Aggregate, 0, 0, std::move(ids)});
}

std::optional<std::int64_t> Module::int_value(V v) const {
    if (!v.is_const()) return std::nullopt;
    const Const& c = consts[v.i].second;
    if (c.kind != Const::Kind::Int) return std::nullopt;
    return c.i;
}

void Module::replace_const(V old, V fresh) {
    if (old.is_const() && fresh.is_const()) consts[old.i] = consts[fresh.i];
}

V Module::function(std::string_view name, Ty t, std::optional<Attr> attr, bool body) {
    std::string key(name);
    if (auto it = func_ids.find(key); it != func_ids.end()) return V::func(it->second);
    auto i = static_cast<std::uint32_t>(funcs.size());
    funcs.push_back(Func{key, t, attr, body});
    func_ids.emplace(std::move(key), i);
    return V::func(i);
}

V Module::global(std::string_view name, Ty t, std::uint32_t space) {
    Ty p = ptr_in(t, space);
    globals.push_back(Global{std::string(name), t, p, space, std::nullopt});
    return V::global(static_cast<std::uint32_t>(globals.size() - 1));
}

V Module::constant_global(std::string_view name, V init) {
    if (!init.is_const()) bug("a global initialised with a non-constant");
    Ty t = consts[init.i].first;
    V g = global(name, t, 0);
    globals[g.i].init = init.i;
    return g;
}

std::size_t Module::new_block() {
    blocks.emplace_back();
    return blocks.size() - 1;
}

Ty Module::type_of(V v) const {
    switch (v.kind) {
    case V::Kind::Global: return globals[v.i].ptr;
    case V::Kind::Const: return consts[v.i].first;
    case V::Kind::Inst: return insts[v.i].ty;
    case V::Kind::Func: {
        Ty t = funcs[v.i].ty;
        auto it = type_ids.find(TypeDef{TypeDef::Kind::Ptr, 0, t});
        if (it == type_ids.end()) bug("function pointer type");
        return Ty{it->second};
    }
    }
    return {};
}

V Module::push(std::size_t block, Ty t, Op op) {
    auto i = static_cast<std::uint32_t>(insts.size());
    insts.push_back(Inst{t, std::move(op)});
    blocks[block].body.push_back(i);
    return V::inst(i);
}

namespace {
Module::Op make_op(Module::Op::Kind k, std::uint8_t code, V a = {}, V b = {}, V c = {}) {
    Module::Op op;
    op.kind = k;
    op.code = code;
    op.a = a;
    op.b = b;
    op.c = c;
    return op;
}
}  // namespace

V Module::bin(std::size_t block, Bin op, V a, V b) {
    Ty t = type_of(a);
    return push(block, t, make_op(Op::Kind::Bin, static_cast<std::uint8_t>(op), a, b));
}
V Module::cast(std::size_t block, Cast op, V v, Ty to) {
    return push(block, to, make_op(Op::Kind::Cast, static_cast<std::uint8_t>(op), v));
}
V Module::cmp(std::size_t block, std::uint8_t p, V a, V b) {
    Ty t = int_ty(1);
    return push(block, t, make_op(Op::Kind::Cmp, p, a, b));
}
V Module::select(std::size_t block, V c, V t, V f) {
    Ty ty_ = type_of(t);
    return push(block, ty_, make_op(Op::Kind::Select, 0, c, t, f));
}
V Module::extract(std::size_t block, V agg, std::uint32_t index) {
    const TypeDef& d = types[type_of(agg).id];
    Ty t;
    if (d.kind == TypeDef::Kind::Struct) {
        t = d.list[index];
    } else if (d.kind == TypeDef::Kind::Array) {
        t = d.t;
    } else {
        bug("extractvalue from a non-aggregate");
    }
    Op op = make_op(Op::Kind::Extract, 0, agg);
    op.n = index;
    return push(block, t, std::move(op));
}
V Module::call(std::size_t block, V f, std::vector<V> args) {
    if (f.kind != V::Kind::Func) bug("call of a non-function");
    const TypeDef& d = types[funcs[f.i].ty.id];
    Op op;
    op.kind = Op::Kind::Call;
    op.n = f.i;
    op.args = std::move(args);
    return push(block, d.t, std::move(op));
}
V Module::phi(std::size_t block, Ty t) {
    auto i = static_cast<std::uint32_t>(insts.size());
    Op op;
    op.kind = Op::Kind::Phi;
    insts.push_back(Inst{t, std::move(op)});
    blocks[block].phis.push_back(i);
    return V::inst(i);
}
V Module::element(std::size_t block, V p, V index) {
    const TypeDef pd = types[type_of(p).id];
    if (pd.kind != TypeDef::Kind::Ptr) bug("element of a non-pointer");
    const TypeDef ad = types[pd.t.id];
    if (ad.kind != TypeDef::Kind::Array) bug("element of a non-array");
    Ty t = ptr_in(ad.t, pd.n);
    V zero = i32(0);
    Op op;
    op.kind = Op::Kind::Gep;
    op.ty = pd.t;
    op.a = p;
    op.args = {zero, index};
    return push(block, t, std::move(op));
}
V Module::load(std::size_t block, V p) {
    const TypeDef& pd = types[type_of(p).id];
    if (pd.kind != TypeDef::Kind::Ptr) bug("load from a non-pointer");
    Ty t = pd.t;
    return push(block, t, make_op(Op::Kind::Load, 0, p));
}
void Module::store(std::size_t block, V p, V value) {
    Ty v = void_ty();
    push(block, v, make_op(Op::Kind::Store, 0, p, value));
}
V Module::atomic(std::size_t block, Rmw op, V p, V value) {
    Ty t = type_of(value);
    return push(block, t, make_op(Op::Kind::AtomicRmw, static_cast<std::uint8_t>(op), p, value));
}
V Module::cmpxchg(std::size_t block, V p, V expected, V fresh) {
    Ty i32t = type_of(fresh);
    Ty i1 = int_ty(1);
    Ty pair = ty(TypeDef{TypeDef::Kind::Struct, 0, {}, false, {}, {i32t, i1}});
    V r = push(block, pair, make_op(Op::Kind::CmpXchg, 0, p, expected, fresh));
    return extract(block, r, 0);
}
void Module::set_phi(V p, std::vector<std::pair<V, std::size_t>> incoming) {
    if (!p.is_inst()) bug("set_phi of a non-instruction");
    insts[p.i].op = Op{};
    insts[p.i].op.kind = Op::Kind::Phi;
    insts[p.i].op.inc = std::move(incoming);
}
void Module::terminate(std::size_t block, Term t) { blocks[block].term = t; }
std::optional<Term> Module::term(std::size_t block) const { return blocks[block].term; }

Md Module::md_str(std::string_view s) {
    MdDef d;
    d.kind = MdDef::Kind::Str;
    d.str = std::string(s);
    mds.push_back(std::move(d));
    return Md{static_cast<std::uint32_t>(mds.size() - 1)};
}
Md Module::md_value(V v) {
    MdDef d;
    d.kind = MdDef::Kind::Value;
    d.ty = type_of(v);
    d.v = v;
    mds.push_back(std::move(d));
    return Md{static_cast<std::uint32_t>(mds.size() - 1)};
}
Md Module::md_node(std::vector<std::optional<Md>> ops) {
    MdDef d;
    d.kind = MdDef::Kind::Node;
    d.ops = std::move(ops);
    mds.push_back(std::move(d));
    return Md{static_cast<std::uint32_t>(mds.size() - 1)};
}
void Module::named_md(std::string_view name, std::vector<Md> nodes) { named.emplace_back(std::string(name), std::move(nodes)); }

std::vector<bool> Module::live() const {
    std::vector<bool> lv(insts.size(), false);
    std::vector<std::uint32_t> work;
    auto mark = [&](V v) {
        if (v.is_inst() && !lv[v.i]) {
            lv[v.i] = true;
            work.push_back(v.i);
        }
    };
    for (const Block& b : blocks) {
        for (std::uint32_t i : b.body) mark(V::inst(i));
        if (b.term && b.term->is_cond()) mark(b.term->c);
    }
    while (!work.empty()) {
        std::uint32_t i = work.back();
        work.pop_back();
        for_each_operand(insts[i].op, mark);
    }
    return lv;
}

void Module::single_latches() {
    split_shared_latches();
    unify_latches();
}

std::size_t Module::unify_pixel_discards() {
    auto it = func_ids.find("dx.op.discard");
    if (it == func_ids.end()) return 0;
    std::uint32_t discard_fn = it->second;
    Analysis a = analyze();
    std::vector<std::size_t> rets;
    for (std::size_t b : a.rpo) {
        if (blocks[b].term && blocks[b].term->is_ret()) rets.push_back(b);
    }
    if (rets.size() < 2) return 0;
    struct Deferred {
        std::size_t block;
        bool always_true;
        std::vector<V> conds;
        std::size_t discards;
    };
    std::vector<Deferred> plan;
    std::size_t stripped = 0, active_stripped = 0;
    for (std::size_t b : rets) {
        bool saw_discard = false, blocked = false, always_true = false;
        std::vector<V> conds;
        std::size_t discards = 0, active_discards = 0;
        for (std::uint32_t id : blocks[b].body) {
            const Op& op = insts[id].op;
            if (op.kind == Op::Kind::Call && op.n == discard_fn && op.args.size() >= 2) {
                discards += 1;
                V c = op.args[1];
                auto k = int_value(c);
                if (k && *k == 0) {
                } else if (k) {
                    saw_discard = true;
                    active_discards += 1;
                    always_true = true;
                } else {
                    saw_discard = true;
                    active_discards += 1;
                    if (!always_true && std::find(conds.begin(), conds.end(), c) == conds.end()) conds.push_back(c);
                }
            } else if (saw_discard) {
                bool has_effect = false;
                if (op.kind == Op::Kind::Store || op.kind == Op::Kind::AtomicRmw || op.kind == Op::Kind::CmpXchg) {
                    has_effect = true;
                } else if (op.kind == Op::Kind::Call) {
                    const std::string& name = funcs[op.n].name;
                    for (const char* s : {"Store", "atomic", "Counter", "barrier", "wave", "quad", "isHelperLane"}) {
                        if (name.find(s) != std::string::npos) has_effect = true;
                    }
                }
                if (has_effect) {
                    blocked = true;
                    break;
                }
            }
        }
        if (blocked) continue;
        stripped += discards;
        active_stripped += active_discards;
        plan.push_back(Deferred{b, always_true, std::move(conds), discards});
    }
    if (active_stripped == 0 || plan.size() < 2) return 0;
    std::size_t exit = new_block();
    Ty i1t = int_ty(1);
    V killed = phi(exit, i1t);
    std::vector<std::pair<V, std::size_t>> incoming;
    for (Deferred& d : plan) {
        if (d.discards > 0) {
            std::erase_if(blocks[d.block].body, [&](std::uint32_t id) {
                const Op& op = insts[id].op;
                return op.kind == Op::Kind::Call && op.n == discard_fn;
            });
        }
        V cond;
        if (d.always_true) {
            cond = boolean(true);
        } else if (d.conds.empty()) {
            cond = boolean(false);
        } else {
            V acc = d.conds[0];
            for (std::size_t k = 1; k < d.conds.size(); ++k) acc = bin(d.block, Bin::Or, acc, d.conds[k]);
            cond = acc;
        }
        incoming.emplace_back(cond, d.block);
        terminate(d.block, Term::br(exit));
    }
    set_phi(killed, std::move(incoming));
    V opcode = i32(82);
    call(exit, V::func(discard_fn), {opcode, killed});
    terminate(exit, Term::ret());
    return stripped;
}

void Module::split_shared_latches() {
    Analysis a = analyze();
    const auto& idom = a.idom;
    auto dominates = [&](std::size_t x, std::size_t b) {
        for (;;) {
            if (x == b) return true;
            if (b == 0 || idom[b] == SIZE_MAX) return false;
            b = idom[b];
        }
    };
    for (std::size_t u : a.rpo) {
        if (!blocks[u].term || !blocks[u].term->is_cond()) continue;
        Term tm = *blocks[u].term;
        std::size_t t = tm.t, f = tm.f;
        if (t == f || !dominates(t, u) || !dominates(f, u)) continue;
        bool outer_is_t = dominates(t, f);
        std::size_t outer = outer_is_t ? t : f;
        std::size_t latch = new_block();
        terminate(latch, Term::br(outer));
        for (std::uint32_t p : std::vector<std::uint32_t>(blocks[outer].phis)) {
            Op& op = insts[p].op;
            if (op.kind == Op::Kind::Phi) {
                for (auto& x : op.inc) {
                    if (x.second == u) x.second = latch;
                }
            }
        }
        blocks[u].term = outer_is_t ? Term::cond_br(tm.c, latch, f) : Term::cond_br(tm.c, t, latch);
    }
}

void Module::unify_latches() {
    Analysis a = analyze();
    const auto& idom = a.idom;
    auto dominates = [&](std::size_t x, std::size_t b) {
        for (;;) {
            if (x == b) return true;
            if (b == 0 || idom[b] == SIZE_MAX) return false;
            b = idom[b];
        }
    };
    for (std::size_t h : a.rpo) {
        std::vector<std::size_t> back;
        for (std::size_t u : a.preds[h]) {
            if (dominates(h, u)) back.push_back(u);
        }
        std::sort(back.begin(), back.end());
        back.erase(std::unique(back.begin(), back.end()), back.end());
        if (back.size() < 2) continue;
        std::size_t latch = new_block();
        terminate(latch, Term::br(h));
        for (std::uint32_t p : std::vector<std::uint32_t>(blocks[h].phis)) {
            Ty t = insts[p].ty;
            if (insts[p].op.kind != Op::Kind::Phi) continue;
            auto incoming = insts[p].op.inc;
            std::vector<std::pair<V, std::size_t>> round, kept;
            for (const auto& x : incoming) {
                (std::find(back.begin(), back.end(), x.second) != back.end() ? round : kept).push_back(x);
            }
            if (round.empty()) continue;
            V first = round.front().first;
            V v = first;
            if (!std::all_of(round.begin(), round.end(), [&](const auto& x) { return x.first == first; })) {
                V q = phi(latch, t);
                set_phi(q, round);
                v = q;
            }
            kept.emplace_back(v, latch);
            set_phi(V::inst(p), std::move(kept));
        }
        auto to = [&](std::size_t b) { return b == h ? latch : b; };
        for (std::size_t u : back) {
            auto& tm = blocks[u].term;
            if (!tm) continue;
            if (tm->is_br()) {
                tm = Term::br(to(tm->t));
            } else if (tm->is_cond()) {
                tm = Term::cond_br(tm->c, to(tm->t), to(tm->f));
            }
        }
    }
}

Module::Analysis Module::analyze() const {
    std::size_t n = blocks.size();
    Analysis a;
    a.rpo = rpo_of(blocks);
    std::vector<std::size_t> order(n, SIZE_MAX);
    for (std::size_t i = 0; i < a.rpo.size(); ++i) order[a.rpo[i]] = i;
    a.preds.assign(n, {});
    for (std::size_t b : a.rpo) {
        for (std::size_t s : successors(blocks[b].term)) a.preds[s].push_back(b);
    }
    a.idom.assign(n, SIZE_MAX);
    a.idom[0] = 0;
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t k = 1; k < a.rpo.size(); ++k) {
            std::size_t b = a.rpo[k];
            std::size_t fresh = SIZE_MAX;
            for (std::size_t p : a.preds[b]) {
                if (a.idom[p] == SIZE_MAX) continue;
                if (fresh == SIZE_MAX) {
                    fresh = p;
                } else {
                    std::size_t x = p, y = fresh;
                    while (x != y) {
                        while (order[x] > order[y]) x = a.idom[x];
                        while (order[y] > order[x]) y = a.idom[y];
                    }
                    fresh = x;
                }
            }
            if (fresh != a.idom[b]) {
                a.idom[b] = fresh;
                changed = true;
            }
        }
    }
    return a;
}

std::vector<std::uint8_t> Module::write() const {
    Writer w;
    w.bytes("BC\xC0\xDE");
    w.enter(MODULE_BLOCK, 3);
    w.record(1, {1});

    w.enter(PARAMATTR_GROUP_BLOCK, 3);
    const std::vector<std::pair<std::uint64_t, std::vector<std::uint64_t>>> groups = {
        {1, {18, 20}}, {2, {18}}, {3, {18, 21}}, {4, {12, 18}}};
    for (const auto& [id, kinds] : groups) {
        std::vector<std::uint64_t> r{id, 0xFFFF'FFFFull};
        for (std::uint64_t k : kinds) {
            r.push_back(0);
            r.push_back(k);
        }
        w.record(3, r);
    }
    w.exit();
    w.enter(PARAMATTR_BLOCK, 3);
    for (std::uint64_t id = 1; id <= 4; ++id) w.record(2, {id});
    w.exit();

    w.enter(TYPE_BLOCK, 4);
    w.record(1, {types.size()});
    for (const TypeDef& t : types) {
        switch (t.kind) {
        case TypeDef::Kind::Void: w.record(2, {}); break;
        case TypeDef::Kind::Float: w.record(3, {}); break;
        case TypeDef::Kind::Double: w.record(4, {}); break;
        case TypeDef::Kind::Int: w.record(7, {t.n}); break;
        case TypeDef::Kind::Ptr: w.record(8, {t.t.id, t.n}); break;
        case TypeDef::Kind::Array: w.record(11, {t.n, t.t.id}); break;
        case TypeDef::Kind::Struct: {
            std::vector<std::uint64_t> r{0};
            for (Ty f : t.list) r.push_back(f.id);
            if (t.named) {
                w.record(19, chars(t.name));
                w.record(20, r);
            } else {
                w.record(18, r);
            }
            break;
        }
        case TypeDef::Kind::Func: {
            std::vector<std::uint64_t> r{0, t.t.id};
            for (Ty p : t.list) r.push_back(p.id);
            w.record(21, r);
            break;
        }
        }
    }
    w.exit();

    w.record(2, chars("dxil-ms-dx"));
    w.record(3, chars("e-m:e-p:32:32-i1:32-i8:32-i16:32-i32:32-i64:64-f16:32-f32:32-f64:64-n8:16:32:64"));
    std::uint64_t first_const = globals.size() + funcs.size();
    for (const Global& g : globals) {
        std::uint64_t constant_ = 0, init = 0, linkage = 0;
        if (g.init) {
            constant_ = 1;
            init = first_const + *g.init + 1;
            linkage = 3;
        }
        w.record(7, {g.ty.id, std::uint64_t{g.space} << 2 | 2 | constant_, init, linkage, 3, 0});
    }
    for (const Func& f : funcs) {
        std::uint64_t attr = f.attr ? static_cast<std::uint64_t>(*f.attr) : 0;
        w.record(8, {f.ty.id, 0, f.body ? 0u : 1u, 0, attr, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    }

    auto nglobals = static_cast<std::uint32_t>(globals.size());
    auto nfuncs = nglobals + static_cast<std::uint32_t>(funcs.size());
    auto const_id = [&](std::uint32_t i) { return std::uint64_t{nfuncs + i}; };
    w.enter(CONSTANTS_BLOCK, 4);
    std::optional<Ty> current;
    for (const auto& [t, c] : consts) {
        if (current != t) {
            w.record(1, {t.id});
            current = t;
        }
        switch (c.kind) {
        case Const::Kind::Undef: w.record(3, {}); break;
        case Const::Kind::Int: w.record(4, {signed_vbr(c.i)}); break;
        case Const::Kind::Float: w.record(6, {c.f}); break;
        case Const::Kind::Aggregate: {
            std::vector<std::uint64_t> r;
            for (std::uint32_t i : c.agg) r.push_back(const_id(i));
            w.record(7, r);
            break;
        }
        }
    }
    w.exit();

    std::vector<bool> lv = live();
    std::vector<std::size_t> post = rpo_of(blocks);
    std::vector<std::uint64_t> pos(blocks.size(), UINT64_MAX);
    for (std::size_t n = 0; n < post.size(); ++n) pos[post[n]] = n;
    std::vector<std::vector<std::size_t>> preds(blocks.size());
    for (std::size_t b : post) {
        for (std::size_t s : successors(blocks[b].term)) preds[s].push_back(b);
    }
    std::vector<std::optional<std::pair<std::size_t, std::size_t>>> fold(blocks.size());
    for (std::size_t b : post) {
        const Block& blk = blocks[b];
        if (!blk.term || !blk.term->is_br() || !blk.phis.empty() || !blk.body.empty() || preds[b].size() != 1) continue;
        std::size_t h = blk.term->t;
        std::size_t p = preds[b][0];
        Succs ps = successors(blocks[p].term);
        if (pos[h] < pos[b] && !ps.contains(h) &&
            !std::any_of(ps.begin(), ps.end(), [&](std::size_t s) { return s != b && pos[s] <= pos[p]; })) {
            fold[b] = std::pair{p, h};
        }
    }
    std::vector<std::size_t> layout;
    for (std::size_t b : post) {
        if (!fold[b]) layout.push_back(b);
    }
    pos.assign(blocks.size(), UINT64_MAX);
    for (std::size_t n = 0; n < layout.size(); ++n) pos[layout[n]] = n;
    auto target = [&](std::size_t t) { return fold[t] ? pos[fold[t]->second] : pos[t]; };
    auto from = [&](std::size_t b) { return fold[b] ? pos[fold[b]->first] : pos[b]; };

    auto base = nfuncs + static_cast<std::uint32_t>(consts.size());
    std::vector<std::uint32_t> ids(insts.size(), UINT32_MAX);
    std::uint32_t next = base;
    auto each_written = [&](const Block& b, auto&& f) {
        for (std::uint32_t i : b.phis) {
            if (lv[i]) f(i);
        }
        for (std::uint32_t i : b.body) f(i);
    };
    for (std::size_t bi : layout) {
        each_written(blocks[bi], [&](std::uint32_t i) {
            if (!is_void(insts[i].ty)) ids[i] = next++;
        });
    }
    auto abs = [&](V v) -> std::uint32_t {
        switch (v.kind) {
        case V::Kind::Global: return v.i;
        case V::Kind::Func: return nglobals + v.i;
        case V::Kind::Const: return nfuncs + v.i;
        case V::Kind::Inst: {
            std::uint32_t id = ids[v.i];
            if (id == UINT32_MAX) bug("use of a void value");
            return id;
        }
        }
        return 0;
    };

    w.enter(METADATA_BLOCK, 3);
    for (const MdDef& m : mds) {
        switch (m.kind) {
        case MdDef::Kind::Str: w.record(1, chars(m.str)); break;
        case MdDef::Kind::Value: w.record(2, {m.ty.id, abs(m.v)}); break;
        case MdDef::Kind::Node: {
            std::vector<std::uint64_t> r;
            for (const auto& o : m.ops) r.push_back(o ? std::uint64_t{o->id} + 1 : 0);
            w.record(3, r);
            break;
        }
        }
    }
    for (const auto& [name, nodes] : named) {
        w.record(4, chars(name));
        std::vector<std::uint64_t> r;
        for (Md m : nodes) r.push_back(m.id);
        w.record(10, r);
    }
    w.exit();
    w.enter(METADATA_BLOCK, 3);
    const char* kinds[] = {"dbg", "tbaa", "prof", "fpmath", "range", "tbaa.struct", "invariant.load", "alias.scope",
                           "noalias", "nontemporal", "llvm.mem.parallel_loop_access", "nonnull", "dereferenceable",
                           "dereferenceable_or_null"};
    for (std::size_t id = 0; id < std::size(kinds); ++id) {
        std::vector<std::uint64_t> r{id};
        for (std::uint64_t c : chars(kinds[id])) r.push_back(c);
        w.record(6, r);
    }
    w.exit();

    w.enter(VALUE_SYMTAB_BLOCK, 4);
    {
        std::uint64_t i = 0;
        auto sym = [&](const std::string& name) {
            std::vector<std::uint64_t> r{i++};
            for (std::uint64_t c : chars(name)) r.push_back(c);
            w.record(1, r);
        };
        for (const Global& g : globals) sym(g.name);
        for (const Func& f : funcs) sym(f.name);
    }
    w.exit();

    w.enter(FUNCTION_BLOCK, 4);
    w.record(1, {layout.size()});
    std::uint32_t inst_id = base;
    std::vector<std::uint64_t> r;
    for (std::size_t bi : layout) {
        const Block& b = blocks[bi];
        each_written(b, [&](std::uint32_t i) {
            const Inst& inst = insts[i];
            auto rel = [&](V v) -> std::uint64_t {
                std::uint32_t a = abs(v);
                if (a >= inst_id) bug("forward reference outside a phi");
                return inst_id - a;
            };
            const Op& op = inst.op;
            switch (op.kind) {
            case Op::Kind::Bin: w.record(2, {rel(op.a), rel(op.b), op.code}); break;
            case Op::Kind::Cast: w.record(3, {rel(op.a), inst.ty.id, op.code}); break;
            case Op::Kind::Cmp: w.record(28, {rel(op.a), rel(op.b), op.code}); break;
            case Op::Kind::Select: w.record(29, {rel(op.b), rel(op.c), rel(op.a)}); break;
            case Op::Kind::Extract: w.record(26, {rel(op.a), op.n}); break;
            case Op::Kind::Call:
                r.clear();
                r.push_back(0);
                r.push_back(1u << 15);
                r.push_back(funcs[op.n].ty.id);
                r.push_back(rel(V::func(op.n)));
                for (V a : op.args) r.push_back(rel(a));
                w.record(34, r);
                break;
            case Op::Kind::Phi:
                r.clear();
                r.push_back(inst.ty.id);
                for (const auto& [v, blk] : op.inc) {
                    r.push_back(signed_vbr(std::int64_t{inst_id} - std::int64_t{abs(v)}));
                    r.push_back(from(blk));
                }
                w.record(16, r);
                break;
            case Op::Kind::Gep:
                r.clear();
                r.push_back(0);
                r.push_back(op.ty.id);
                r.push_back(rel(op.a));
                for (V x : op.args) r.push_back(rel(x));
                w.record(43, r);
                break;
            case Op::Kind::Load: w.record(20, {rel(op.a), inst.ty.id, 3, 0}); break;
            case Op::Kind::Store: w.record(44, {rel(op.a), rel(op.b), 3, 0}); break;
            case Op::Kind::AtomicRmw: w.record(38, {rel(op.a), rel(op.b), op.code, 0, 6, 1}); break;
            case Op::Kind::CmpXchg: w.record(46, {rel(op.a), rel(op.b), rel(op.c), 0, 6, 1, 6, 0}); break;
            }
            if (!is_void(inst.ty)) inst_id += 1;
        });
        if (!b.term) bug("unterminated block");
        const Term& t = *b.term;
        switch (t.kind) {
        case Term::Kind::Ret: w.record(10, {}); break;
        case Term::Kind::Br: w.record(11, {target(t.t)}); break;
        case Term::Kind::CondBr: {
            std::uint32_t a = abs(t.c);
            if (a >= inst_id) bug("branch on a later value");
            w.record(11, {target(t.t), target(t.f), std::uint64_t{inst_id - a}});
            break;
        }
        }
    }
    w.exit();
    w.exit();
    return w.finish();
}

}  // namespace larp::shader::emit::bitcode
