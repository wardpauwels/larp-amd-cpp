// Clean-up of a finished module before it is written (the Rust
// `emit::bitcode::opt`). Every pass is exact: the module computes the same
// values and has the same effects for every input. See the Rust module for what
// each pass does and why.
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <unordered_map>

#include "emit/bitcode.hpp"
#include "emit/slots.hpp"

namespace larp::shader::emit::bitcode {

namespace {

using Op = Module::Op;
using OK = Module::Op::Kind;
using Const = Module::Const;
using TypeDef = Module::TypeDef;

// What makes two instructions without an effect the same value.
struct Key {
    std::uint8_t kind = 0;
    std::uint8_t code = 0;
    Ty ty;
    V a, b, c;
    std::uint32_t n = 0;
    std::vector<V> list;
    friend bool operator==(const Key&, const Key&) = default;
};

struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept {
        std::size_t h = std::size_t{k.kind} * 131 + k.code;
        auto add = [&](std::uint64_t x) { h = (h ^ x) * 0x100000001B3ull + (h >> 29); };
        add(k.ty.id);
        for (V v : {k.a, k.b, k.c}) add(std::uint64_t{static_cast<std::uint8_t>(v.kind)} << 32 | v.i);
        add(k.n);
        for (V v : k.list) add(std::uint64_t{static_cast<std::uint8_t>(v.kind)} << 32 | v.i);
        return h;
    }
};

struct CmpKey {
    std::uint8_t p;
    V a, b;
    friend bool operator==(const CmpKey&, const CmpKey&) = default;
};
struct CmpKeyHash {
    std::size_t operator()(const CmpKey& k) const noexcept {
        VHash vh;
        return (vh(k.a) * 31 + vh(k.b)) * 31 + k.p;
    }
};

// The blocks reached from the entry, each after the blocks that dominate it,
// and each block's children in the dominator tree.
struct Tree {
    std::vector<std::size_t> order;
    std::vector<std::vector<std::size_t>> children;
    std::vector<std::vector<std::size_t>> preds;
};

std::uint8_t opposite(std::uint8_t p) {
    if (p <= 15) return static_cast<std::uint8_t>(15 - p);
    switch (p) {
    case pred::EQ: return pred::NE;
    case pred::NE: return pred::EQ;
    case pred::IUGT: return pred::IULE;
    case pred::IULE: return pred::IUGT;
    case pred::IUGE: return pred::IULT;
    case pred::IULT: return pred::IUGE;
    case pred::SGT: return pred::SLE;
    case pred::SLE: return pred::SGT;
    case pred::SGE: return pred::SLT;
    default: return pred::SGE;
    }
}

struct Facts {
    std::unordered_map<V, bool, VHash> bits;
    std::unordered_map<CmpKey, bool, CmpKeyHash> compares;
};

struct Learned {
    std::vector<V> bits;
    std::vector<CmpKey> compares;
};

std::uint64_t mask(std::uint32_t bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

std::int64_t signed_of(std::uint32_t bits, std::uint64_t x) {
    if (bits < 64 && (x >> (bits - 1) & 1) != 0) return static_cast<std::int64_t>(x | ~mask(bits));
    return static_cast<std::int64_t>(x);
}

V resolve(const std::vector<std::optional<V>>& repl, V v) {
    while (v.is_inst()) {
        const auto& r = repl[v.i];
        if (!r) break;
        v = *r;
    }
    return v;
}

std::string_view strip_dx(const std::string& name) {
    std::string_view n = name;
    if (n.starts_with("dx.op.")) n.remove_prefix(6);
    return n;
}

}  // namespace

Effect effect(const Module::Func& f) {
    std::string_view name = strip_dx(f.name);
    if (f.attr == Attr::ReadNone) return Effect::Pure;
    if (f.attr == Attr::ReadOnly) {
        if (name.starts_with("cbufferLoadLegacy") || name.starts_with("getDimensions")) return Effect::Pure;
        if (name.starts_with("wave")) return Effect::Lanes;
        return Effect::Reads;
    }
    if (name.starts_with("wave") || name.starts_with("quad")) return Effect::Lanes;
    return Effect::Writes;
}

std::vector<bool> Module::reached() const {
    std::vector<bool> seen(blocks.size(), false);
    if (blocks.empty()) return seen;
    std::vector<std::size_t> stack{0};
    seen[0] = true;
    while (!stack.empty()) {
        std::size_t b = stack.back();
        stack.pop_back();
        for (std::size_t s : successors(blocks[b].term)) {
            if (!seen[s]) {
                seen[s] = true;
                stack.push_back(s);
            }
        }
    }
    return seen;
}

struct OptPass {
    Module& m;

    std::vector<Effect> effects() const {
        std::vector<Effect> out;
        out.reserve(m.funcs.size());
        for (const auto& f : m.funcs) out.push_back(effect(f));
        return out;
    }

    Tree dominator_tree() const {
        Module::Analysis a = m.analyze();
        std::size_t n = m.blocks.size();
        Tree t;
        t.order = a.rpo;
        t.preds = a.preds;
        t.children.assign(n, {});
        for (std::size_t k = 1; k < t.order.size(); ++k) {
            std::size_t b = t.order[k];
            t.children[a.idom[b]].push_back(b);
        }
        return t;
    }

    std::optional<std::uint32_t> int_bits(Ty t) const {
        const TypeDef& d = m.types[t.id];
        if (d.kind == TypeDef::Kind::Int) return d.n;
        return std::nullopt;
    }

    std::optional<std::pair<std::uint32_t, std::uint64_t>> int_k(V v) const {
        if (!v.is_const()) return std::nullopt;
        const auto& [t, c] = m.consts[v.i];
        if (c.kind != Const::Kind::Int) return std::nullopt;
        auto bits = int_bits(t);
        if (!bits) return std::nullopt;
        return std::pair{*bits, static_cast<std::uint64_t>(c.i) & mask(*bits)};
    }

    V k(Ty t, std::uint32_t bits, std::uint64_t x) { return m.int_const(t, signed_of(bits, x & mask(bits))); }

    void learn(V v, bool holds, Facts& facts, Learned& learned, std::uint32_t depth) const {
        if (!v.is_inst()) return;
        if (facts.bits.contains(v)) return;
        facts.bits.emplace(v, holds);
        learned.bits.push_back(v);
        if (depth == 0) return;
        const Op& op = m.insts[v.i].op;
        if (op.kind == OK::Bin && op.code == static_cast<std::uint8_t>(Bin::And) && holds) {
            learn(op.a, true, facts, learned, depth - 1);
            learn(op.b, true, facts, learned, depth - 1);
        } else if (op.kind == OK::Bin && op.code == static_cast<std::uint8_t>(Bin::Or) && !holds) {
            learn(op.a, false, facts, learned, depth - 1);
            learn(op.b, false, facts, learned, depth - 1);
        } else if (op.kind == OK::Bin && op.code == static_cast<std::uint8_t>(Bin::Xor)) {
            auto ka = int_k(op.a), kb = int_k(op.b);
            V x;
            std::uint64_t kk = 0;
            if (!ka && kb && kb->first == 1) {
                x = op.a;
                kk = kb->second;
            } else if (ka && ka->first == 1 && !kb) {
                x = op.b;
                kk = ka->second;
            } else {
                return;
            }
            learn(x, holds != (kk != 0), facts, learned, depth - 1);
        } else if (op.kind == OK::Cmp) {
            CmpKey key{opposite(op.code), op.a, op.b};
            if (!facts.compares.contains(key)) {
                facts.compares.emplace(key, !holds);
                learned.compares.push_back(key);
            }
        }
    }

    std::optional<V> simplify(std::uint32_t i, bool& changed) {
        Ty t = m.insts[i].ty;
        Op op = m.insts[i].op;
        switch (op.kind) {
        case OK::Bin: {
            auto bits = int_bits(t);
            if (!bits) return std::nullopt;
            auto ka_ = int_k(op.a), kb_ = int_k(op.b);
            std::optional<std::uint64_t> ka, kb;
            if (ka_) ka = ka_->second;
            if (kb_) kb = kb_->second;
            std::uint64_t all = mask(*bits);
            auto b = static_cast<Bin>(op.code);
            if (ka && kb) {
                std::uint64_t x = *ka, y = *kb;
                std::optional<std::uint32_t> amount;
                if (y < *bits) amount = static_cast<std::uint32_t>(y);
                std::uint64_t r = 0;
                switch (b) {
                case Bin::Add: r = x + y; break;
                case Bin::Sub: r = x - y; break;
                case Bin::Mul: r = x * y; break;
                case Bin::And: r = x & y; break;
                case Bin::Or: r = x | y; break;
                case Bin::Xor: r = x ^ y; break;
                case Bin::Shl:
                    if (!amount) return std::nullopt;
                    r = x << *amount;
                    break;
                case Bin::LShr:
                    if (!amount) return std::nullopt;
                    r = x >> *amount;
                    break;
                case Bin::AShr:
                    if (!amount) return std::nullopt;
                    r = static_cast<std::uint64_t>(signed_of(*bits, x) >> *amount);
                    break;
                case Bin::UDiv:
                    if (y == 0) return std::nullopt;
                    r = x / y;
                    break;
                case Bin::URem:
                    if (y == 0) return std::nullopt;
                    r = x % y;
                    break;
                default: return std::nullopt;
                }
                return k(t, *bits, r);
            }
            auto is = [&](std::initializer_list<Bin> list) { return std::find(list.begin(), list.end(), b) != list.end(); };
            if (is({Bin::Add, Bin::Sub, Bin::Or, Bin::Xor, Bin::Shl, Bin::LShr, Bin::AShr}) && kb == 0u) return op.a;
            if (is({Bin::Add, Bin::Or, Bin::Xor}) && ka == 0u) return op.b;
            if (is({Bin::Mul, Bin::UDiv}) && kb == 1u) return op.a;
            if (b == Bin::Mul && ka == 1u) return op.b;
            if (is({Bin::Mul, Bin::And}) && kb == 0u) return op.b;
            if (is({Bin::Mul, Bin::And}) && ka == 0u) return op.a;
            if (b == Bin::And && kb && *kb == all) return op.a;
            if (b == Bin::And && ka && *ka == all) return op.b;
            if (b == Bin::Or && kb && *kb == all) return op.b;
            if (b == Bin::Or && ka && *ka == all) return op.a;
            if (is({Bin::And, Bin::Or}) && op.a == op.b) return op.a;
            return std::nullopt;
        }
        case OK::Cmp: {
            std::uint8_t p = op.code;
            if (p <= pred::TRUE_) {
                if (!op.a.is_const() || !op.b.is_const()) return std::nullopt;
                const Const& cx = m.consts[op.a.i].second;
                const Const& cy = m.consts[op.b.i].second;
                if (cx.kind != Const::Kind::Float || cy.kind != Const::Kind::Float) return std::nullopt;
                float x = std::bit_cast<float>(cx.f), y = std::bit_cast<float>(cy.f);
                bool unordered = std::isnan(x) || std::isnan(y);
                bool holds = unordered ? (p & 8) != 0
                                       : ((p & 1) != 0 && x == y) || ((p & 2) != 0 && x > y) || ((p & 4) != 0 && x < y);
                return m.boolean(holds);
            }
            if (p < pred::EQ || p > pred::SLE) return std::nullopt;
            auto holds = [&](std::uint64_t x, std::uint64_t y, std::uint32_t bits) {
                std::int64_t sx = signed_of(bits, x), sy = signed_of(bits, y);
                switch (p) {
                case pred::EQ: return x == y;
                case pred::NE: return x != y;
                case pred::IUGT: return x > y;
                case pred::IUGE: return x >= y;
                case pred::IULT: return x < y;
                case pred::IULE: return x <= y;
                case pred::SGT: return sx > sy;
                case pred::SGE: return sx >= sy;
                case pred::SLT: return sx < sy;
                default: return sx <= sy;
                }
            };
            auto ka = int_k(op.a), kb = int_k(op.b);
            if (ka && kb) return m.boolean(holds(ka->second, kb->second, ka->first));
            if (op.a == op.b) return m.boolean(holds(0, 0, 32));
            if (p == pred::NE && kb && kb->second == 0 && op.a.is_inst()) {
                const Op& z = m.insts[op.a.i].op;
                if (z.kind == OK::Cast && z.code == static_cast<std::uint8_t>(Cast::ZExt) && m.type_of(z.a) == t) return z.a;
            }
            return std::nullopt;
        }
        case OK::Select: {
            V c = op.a, tv = op.b, fv = op.c;
            if (auto kc = int_k(c)) return kc->second != 0 ? tv : fv;
            bool inner = false;
            while (tv.is_inst()) {
                const Op& x = m.insts[tv.i].op;
                if (x.kind != OK::Select || x.a != c) break;
                tv = x.b;
                inner = true;
            }
            while (fv.is_inst()) {
                const Op& x = m.insts[fv.i].op;
                if (x.kind != OK::Select || x.a != c) break;
                fv = x.c;
                inner = true;
            }
            if (tv == fv) return tv;
            auto kt = int_k(tv), kf = int_k(fv);
            if (int_bits(t) == 1u && kt && kt->second == 1 && kf && kf->second == 0) return c;
            if (inner) {
                Op s = op;
                s.b = tv;
                s.c = fv;
                m.insts[i].op = std::move(s);
                changed = true;
            }
            return std::nullopt;
        }
        case OK::Cast: {
            V x = op.a;
            Ty from = m.type_of(x);
            std::optional<std::pair<std::uint8_t, V>> through;
            if (x.is_inst()) {
                const Op& y = m.insts[x.i].op;
                if (y.kind == OK::Cast) through = std::pair{y.code, y.a};
            }
            auto c = static_cast<Cast>(op.code);
            if (c == Cast::Bitcast) {
                if (from == t) return x;
                if (through && through->first == static_cast<std::uint8_t>(Cast::Bitcast) && m.type_of(through->second) == t) {
                    return through->second;
                }
                if (!x.is_const()) return std::nullopt;
                bool to_float = m.types[t.id].kind == TypeDef::Kind::Float;
                const Const kc = m.consts[x.i].second;
                if (kc.kind == Const::Kind::Int && to_float && int_bits(from) == 32u) {
                    return m.f32(static_cast<std::uint32_t>(kc.i));
                }
                if (kc.kind == Const::Kind::Float && int_bits(t) == 32u) {
                    return m.int_const(t, static_cast<std::int32_t>(kc.f));
                }
                return std::nullopt;
            }
            if (c == Cast::ZExt || c == Cast::SExt || c == Cast::Trunc) {
                auto to = int_bits(t);
                if (!to) return std::nullopt;
                if (auto kx = int_k(x)) {
                    std::uint64_t kv = c == Cast::SExt ? static_cast<std::uint64_t>(signed_of(kx->first, kx->second))
                                                       : kx->second;
                    return k(t, *to, kv);
                }
                if (c == Cast::Trunc && through &&
                    (through->first == static_cast<std::uint8_t>(Cast::ZExt) ||
                     through->first == static_cast<std::uint8_t>(Cast::SExt)) &&
                    m.type_of(through->second) == t) {
                    return through->second;
                }
                return std::nullopt;
            }
            return std::nullopt;
        }
        default: return std::nullopt;
        }
    }

    Effect klass(const std::vector<Effect>& effects, std::uint32_t i) const {
        const Op& op = m.insts[i].op;
        switch (op.kind) {
        case OK::Bin:
        case OK::Cast:
        case OK::Cmp:
        case OK::Select:
        case OK::Extract:
        case OK::Gep: return Effect::Pure;
        case OK::Load: {
            V p = op.a;
            V base = p;
            if (p.is_inst() && m.insts[p.i].op.kind == OK::Gep) base = m.insts[p.i].op.a;
            if (base.kind == V::Kind::Global && m.globals[base.i].init) return Effect::Pure;
            return Effect::Reads;
        }
        case OK::Store:
        case OK::AtomicRmw:
        case OK::CmpXchg: return Effect::Writes;
        case OK::Phi: return Effect::Lanes;
        case OK::Call: return effects[op.n];
        }
        return Effect::Writes;
    }

    bool stores_to_buffers() const {
        for (const auto& blk : m.blocks) {
            for (std::uint32_t i : blk.body) {
                const Op& op = m.insts[i].op;
                if (op.kind != OK::Call) continue;
                std::string_view name = strip_dx(m.funcs[op.n].name);
                if (name.starts_with("bufferStore") || name.starts_with("rawBufferStore") || name.starts_with("atomic")) {
                    return true;
                }
            }
        }
        return false;
    }

    bool fixed_read(std::uint32_t i, bool every) const {
        auto call = [&](V v, std::string_view name) -> const std::vector<V>* {
            if (!v.is_inst()) return nullptr;
            const Op& op = m.insts[v.i].op;
            if (op.kind != OK::Call) return nullptr;
            if (m.funcs[op.n].name != name) return nullptr;
            return &op.args;
        };
        const Op& op = m.insts[i].op;
        if (op.kind != OK::Call) return false;
        std::string_view name = strip_dx(m.funcs[op.n].name);
        if (!(name.starts_with("rawBufferLoad") || name.starts_with("bufferLoad"))) return false;
        if (every) return true;
        auto binding = [&]() -> std::optional<bool> {
            if (op.args.size() < 2) return std::nullopt;
            const auto* annotated = call(op.args[1], "dx.op.annotateHandle");
            if (!annotated || annotated->size() < 2) return std::nullopt;
            const auto* made = call((*annotated)[1], "dx.op.createHandleFromBinding");
            if (!made || made->size() < 2) return std::nullopt;
            V bind = (*made)[1];
            if (!bind.is_const()) return std::nullopt;
            const Const& agg = m.consts[bind.i].second;
            if (agg.kind != Const::Kind::Aggregate) return std::nullopt;
            auto field = [&](std::size_t n) -> std::optional<std::uint64_t> {
                if (n >= agg.agg.size()) return std::nullopt;
                const Const& f = m.consts[agg.agg[n]].second;
                if (f.kind != Const::Kind::Int) return std::nullopt;
                return static_cast<std::uint64_t>(f.i) & 0xffff'ffffull;
            };
            auto f0 = field(0);
            if (!f0) return std::nullopt;
            auto f2 = field(2);
            if (!f2) return std::nullopt;
            auto f3 = field(3);
            if (!f3) return std::nullopt;
            bool table = *f0 == SLOT_TABLES || *f0 == SLOT_SHIFTS ||
                         *f0 == SLOT_STRIDES;
            return table && *f2 == ROOT_CBV_SPACE && *f3 == 0;
        };
        return binding().value_or(false);
    }

    std::optional<Key> key(std::uint32_t i) const {
        const auto& inst = m.insts[i];
        const Op& op = inst.op;
        Key k;
        k.kind = static_cast<std::uint8_t>(op.kind);
        switch (op.kind) {
        case OK::Bin: {
            auto b = static_cast<Bin>(op.code);
            bool commutes = (b == Bin::Add || b == Bin::Mul || b == Bin::And || b == Bin::Or || b == Bin::Xor) &&
                            int_bits(inst.ty).has_value();
            k.code = op.code;
            if (commutes && op.b < op.a) {
                k.a = op.b;
                k.b = op.a;
            } else {
                k.a = op.a;
                k.b = op.b;
            }
            return k;
        }
        case OK::Cast:
            k.code = op.code;
            k.ty = inst.ty;
            k.a = op.a;
            return k;
        case OK::Cmp:
            k.code = op.code;
            k.a = op.a;
            k.b = op.b;
            return k;
        case OK::Select:
            k.a = op.a;
            k.b = op.b;
            k.c = op.c;
            return k;
        case OK::Extract:
            k.a = op.a;
            k.n = op.n;
            return k;
        case OK::Call:
            k.n = op.n;
            k.list = op.args;
            return k;
        case OK::Gep:
            k.ty = op.ty;
            k.a = op.a;
            k.list = op.args;
            return k;
        case OK::Load:
            k.a = op.a;
            return k;
        default: return std::nullopt;
        }
    }

    bool merge(std::uint32_t passes) {
        if (m.blocks.empty()) return false;
        std::vector<Effect> effs = effects();
        Tree tree = dominator_tree();
        std::optional<bool> fixed;
        if (passes & opt::FIXED) fixed = !stores_to_buffers();
        std::vector<std::optional<V>> repl(m.insts.size());
        bool changed = false;
        if (passes & opt::FOLD) {
            bool again = true;
            while (again) {
                again = false;
                for (std::size_t b : tree.order) {
                    for (std::uint32_t p : m.blocks[b].phis) {
                        if (repl[p]) continue;
                        const Op& op = m.insts[p].op;
                        if (op.kind != OK::Phi) continue;
                        std::optional<V> one;
                        bool same = true;
                        for (const auto& [v0, blk] : op.inc) {
                            V v = resolve(repl, v0);
                            if (v == V::inst(p)) continue;
                            if (!one) {
                                one = v;
                            } else if (*one != v) {
                                same = false;
                            }
                        }
                        if (same && one) {
                            repl[p] = *one;
                            again = true;
                            changed = true;
                        }
                    }
                }
            }
        }
        std::unordered_map<Key, V, KeyHash> known;
        std::unordered_map<Key, V, KeyHash> read;
        Facts facts;
        V yes = m.boolean(true), no = m.boolean(false);
        struct Step {
            bool leave = false;
            std::size_t b = 0;
            std::vector<Key> keys;
            Learned learned;
        };
        std::vector<Step> steps;
        steps.push_back(Step{false, 0});
        while (!steps.empty()) {
            Step step = std::move(steps.back());
            steps.pop_back();
            if (step.leave) {
                for (const Key& k : step.keys) known.erase(k);
                for (V v : step.learned.bits) facts.bits.erase(v);
                for (const CmpKey& k : step.learned.compares) facts.compares.erase(k);
                continue;
            }
            std::size_t b = step.b;
            std::vector<Key> added;
            Learned learned;
            if ((passes & opt::FACTS) && tree.preds[b].size() == 1) {
                std::size_t p = tree.preds[b][0];
                const auto& tm = m.blocks[p].term;
                if (tm && tm->is_cond() && tm->t != tm->f) learn(resolve(repl, tm->c), b == tm->t, facts, learned, 8);
            }
            auto known_bit = [&](V v) {
                auto it = facts.bits.find(v);
                if (it == facts.bits.end()) return v;
                return it->second ? yes : no;
            };
            read.clear();
            if ((passes & opt::REUSE) && m.blocks[b].phis.size() > 1) {
                std::map<std::vector<std::pair<std::size_t, V>>, V> joins;
                for (std::uint32_t p : m.blocks[b].phis) {
                    if (repl[p]) continue;
                    Ty t = m.insts[p].ty;
                    const Op& op = m.insts[p].op;
                    if (op.kind != OK::Phi) continue;
                    std::vector<std::pair<std::size_t, V>> key;
                    for (const auto& [v, from] : op.inc) key.emplace_back(from, resolve(repl, v));
                    std::sort(key.begin(), key.end());
                    key.emplace_back(t.id, V::global(UINT32_MAX));
                    auto it = joins.find(key);
                    if (it != joins.end()) {
                        repl[p] = it->second;
                        changed = true;
                    } else {
                        joins.emplace(std::move(key), V::inst(p));
                    }
                }
            }
            std::vector<std::uint32_t> body = std::move(m.blocks[b].body);
            m.blocks[b].body.clear();
            std::vector<std::uint32_t> kept;
            kept.reserve(body.size());
            for (std::uint32_t i : body) {
                map_operands(m.insts[i].op, [&](V v) {
                    v = resolve(repl, v);
                    V bit = known_bit(v);
                    changed |= bit != v;
                    return bit;
                });
                const Op& op = m.insts[i].op;
                if (op.kind == OK::Cmp) {
                    auto it = facts.compares.find(CmpKey{op.code, op.a, op.b});
                    if (it != facts.compares.end()) {
                        repl[i] = it->second ? yes : no;
                        changed = true;
                        continue;
                    }
                }
                if (passes & opt::FOLD) {
                    if (auto v = simplify(i, changed)) {
                        repl[i] = *v;
                        changed = true;
                        continue;
                    }
                }
                Effect cls = klass(effs, i);
                bool unchanging = false;
                if (cls == Effect::Pure) {
                    unchanging = (passes & opt::REUSE) != 0;
                } else if (cls == Effect::Reads) {
                    unchanging = fixed && fixed_read(i, *fixed);
                }
                if (unchanging) {
                    if (auto k = key(i)) {
                        auto it = known.find(*k);
                        if (it != known.end()) {
                            repl[i] = it->second;
                            changed = true;
                            continue;
                        }
                        known.emplace(*k, V::inst(i));
                        added.push_back(std::move(*k));
                    }
                }
                if ((passes & opt::LOADS) && (cls == Effect::Reads || cls == Effect::Lanes)) {
                    if (auto k = key(i)) {
                        auto it = read.find(*k);
                        if (it != read.end()) {
                            repl[i] = it->second;
                            changed = true;
                            continue;
                        }
                        read.emplace(std::move(*k), V::inst(i));
                    }
                }
                if (cls == Effect::Writes) read.clear();
                kept.push_back(i);
            }
            m.blocks[b].body = std::move(kept);
            if (auto& tm = m.blocks[b].term; tm && tm->is_cond()) {
                V c = known_bit(resolve(repl, tm->c));
                tm = Term::cond_br(c, tm->t, tm->f);
            }
            Step leave;
            leave.leave = true;
            leave.keys = std::move(added);
            leave.learned = std::move(learned);
            steps.push_back(std::move(leave));
            const auto& ch = tree.children[b];
            for (auto it = ch.rbegin(); it != ch.rend(); ++it) steps.push_back(Step{false, *it});
        }
        if (!changed) return false;
        for (auto& blk : m.blocks) {
            std::erase_if(blk.phis, [&](std::uint32_t p) { return repl[p].has_value(); });
            if (blk.term && blk.term->is_cond()) blk.term = Term::cond_br(resolve(repl, blk.term->c), blk.term->t, blk.term->f);
        }
        for (const auto& blk : m.blocks) {
            for (std::uint32_t i : blk.phis) map_operands(m.insts[i].op, [&](V v) { return resolve(repl, v); });
            for (std::uint32_t i : blk.body) map_operands(m.insts[i].op, [&](V v) { return resolve(repl, v); });
        }
        return true;
    }

    bool prune() {
        bool changed = false;
        for (std::size_t b = 0; b < m.blocks.size(); ++b) {
            const auto& tm = m.blocks[b].term;
            if (!tm || !tm->is_cond()) continue;
            std::size_t t = tm->t, f = tm->f;
            if (t == f) continue;
            auto kc = int_k(tm->c);
            if (!kc) continue;
            std::size_t taken = kc->second != 0 ? t : f;
            std::size_t no = kc->second != 0 ? f : t;
            m.blocks[b].term = Term::br(taken);
            changed = true;
            for (std::size_t n = 0; n < m.blocks[no].phis.size(); ++n) {
                std::uint32_t p = m.blocks[no].phis[n];
                Op& op = m.insts[p].op;
                if (op.kind == OK::Phi) std::erase_if(op.inc, [&](const auto& x) { return x.second == b; });
            }
        }
        if (!changed) return false;
        std::vector<bool> r = m.reached();
        for (std::size_t b = 0; b < m.blocks.size(); ++b) {
            if (!r[b]) continue;
            for (std::uint32_t p : m.blocks[b].phis) {
                Op& op = m.insts[p].op;
                if (op.kind == OK::Phi) std::erase_if(op.inc, [&](const auto& x) { return !r[x.second]; });
            }
        }
        return true;
    }

    bool has_effect(const std::vector<Effect>& effs, std::uint32_t i) const {
        const Op& op = m.insts[i].op;
        switch (op.kind) {
        case OK::Store:
        case OK::AtomicRmw:
        case OK::CmpXchg: return true;
        case OK::Call: return effs[op.n] == Effect::Writes;
        default: return false;
        }
    }

    void drop_dead() {
        std::vector<Effect> effs = effects();
        std::vector<bool> r = m.reached();
        std::vector<bool> lv(m.insts.size(), false);
        std::vector<std::uint32_t> work;
        auto mark = [&](V v) {
            if (v.is_inst() && !lv[v.i]) {
                lv[v.i] = true;
                work.push_back(v.i);
            }
        };
        for (std::size_t b = 0; b < m.blocks.size(); ++b) {
            if (!r[b]) continue;
            const auto& blk = m.blocks[b];
            for (std::uint32_t i : blk.body) {
                if (has_effect(effs, i)) mark(V::inst(i));
            }
            if (blk.term && blk.term->is_cond()) mark(blk.term->c);
        }
        while (!work.empty()) {
            std::uint32_t i = work.back();
            work.pop_back();
            for_each_operand(m.insts[i].op, mark);
        }
        for (std::size_t b = 0; b < m.blocks.size(); ++b) {
            auto& blk = m.blocks[b];
            if (r[b]) {
                std::erase_if(blk.body, [&](std::uint32_t i) { return !lv[i]; });
                std::erase_if(blk.phis, [&](std::uint32_t i) { return !lv[i]; });
            } else {
                blk.body.clear();
                blk.phis.clear();
            }
        }
        drop_unused_functions();
        drop_unused_tables();
    }

    void drop_unused_tables() {
        std::vector<bool> used;
        for (const auto& g : m.globals) used.push_back(!g.init.has_value());
        if (std::all_of(used.begin(), used.end(), [](bool u) { return u; })) return;
        for (const auto& blk : m.blocks) {
            auto see = [&](std::uint32_t i) {
                for_each_operand(m.insts[i].op, [&](V v) {
                    if (v.kind == V::Kind::Global) used[v.i] = true;
                });
            };
            for (std::uint32_t i : blk.phis) see(i);
            for (std::uint32_t i : blk.body) see(i);
        }
        for (const auto& md : m.mds) {
            if (md.kind == Module::MdDef::Kind::Value && md.v.kind == V::Kind::Global) used[md.v.i] = true;
        }
        if (std::all_of(used.begin(), used.end(), [](bool u) { return u; })) return;
        std::vector<std::uint32_t> renum(used.size(), UINT32_MAX);
        std::uint32_t next = 0;
        for (std::size_t old = 0; old < used.size(); ++old) {
            if (used[old]) renum[old] = next++;
        }
        std::vector<Module::Global> kept;
        for (std::size_t old = 0; old < m.globals.size(); ++old) {
            if (used[old]) kept.push_back(std::move(m.globals[old]));
        }
        m.globals = std::move(kept);
        auto renumber = [&](V v) {
            if (v.kind == V::Kind::Global && used[v.i]) return V::global(renum[v.i]);
            return v;
        };
        for (auto& inst : m.insts) map_operands(inst.op, renumber);
        for (auto& md : m.mds) {
            if (md.kind == Module::MdDef::Kind::Value) md.v = renumber(md.v);
        }
    }

    void drop_unused_functions() {
        std::vector<bool> used;
        for (const auto& f : m.funcs) used.push_back(f.body);
        for (const auto& blk : m.blocks) {
            for (std::uint32_t i : blk.phis) {
                if (m.insts[i].op.kind == OK::Call) used[m.insts[i].op.n] = true;
            }
            for (std::uint32_t i : blk.body) {
                if (m.insts[i].op.kind == OK::Call) used[m.insts[i].op.n] = true;
            }
        }
        for (const auto& md : m.mds) {
            if (md.kind == Module::MdDef::Kind::Value && md.v.kind == V::Kind::Func) used[md.v.i] = true;
        }
        if (std::all_of(used.begin(), used.end(), [](bool u) { return u; })) return;
        std::vector<std::uint32_t> renum(used.size(), UINT32_MAX);
        std::uint32_t next = 0;
        for (std::size_t old = 0; old < used.size(); ++old) {
            if (used[old]) renum[old] = next++;
        }
        std::vector<Module::Func> kept;
        for (std::size_t old = 0; old < m.funcs.size(); ++old) {
            if (used[old]) kept.push_back(std::move(m.funcs[old]));
        }
        m.funcs = std::move(kept);
        m.func_ids.clear();
        for (std::size_t i = 0; i < m.funcs.size(); ++i) m.func_ids.emplace(m.funcs[i].name, static_cast<std::uint32_t>(i));
        for (auto& inst : m.insts) {
            if (inst.op.kind == OK::Call && used[inst.op.n]) inst.op.n = renum[inst.op.n];
        }
        for (auto& md : m.mds) {
            if (md.kind == Module::MdDef::Kind::Value && md.v.kind == V::Kind::Func) md.v = V::func(renum[md.v.i]);
        }
    }
};

void Module::optimise(std::uint32_t passes) {
    OptPass o{*this};
    if (passes & (opt::FOLD | opt::REUSE | opt::FACTS | opt::LOADS | opt::FIXED)) {
        for (int round = 0; round < 4; ++round) {
            bool changed = o.merge(passes);
            if (passes & opt::FOLD) changed |= o.prune();
            if (!changed) break;
        }
    }
    if (passes & opt::DEAD) o.drop_dead();
}

Usage Module::usage() const {
    Usage u;
    std::vector<bool> r = reached();
    auto wide = [&](Ty t) {
        const TypeDef& d = types[t.id];
        return d.kind == TypeDef::Kind::Int && d.n == 64;
    };
    auto annotation = [&](V h) -> std::optional<std::pair<std::int64_t, std::int64_t>> {
        if (!h.is_inst()) return std::nullopt;
        const Op& op = insts[h.i].op;
        if (op.kind != OK::Call || funcs[op.n].name != "dx.op.annotateHandle") return std::nullopt;
        if (op.args.size() < 3 || !op.args[2].is_const()) return std::nullopt;
        const Const& props = consts[op.args[2].i].second;
        if (props.kind != Const::Kind::Aggregate) return std::nullopt;
        const Const& kind = consts[props.agg[0]].second;
        const Const& comps = consts[props.agg[1]].second;
        if (kind.kind != Const::Kind::Int || comps.kind != Const::Kind::Int) return std::nullopt;
        return std::pair{kind.i, comps.i};
    };
    OptPass o{const_cast<Module&>(*this)};
    for (std::size_t b = 0; b < blocks.size(); ++b) {
        if (!r[b]) continue;
        auto see = [&](std::uint32_t i) {
            const Inst& inst = insts[i];
            u.int64 |= wide(inst.ty);
            for_each_operand(inst.op, [&](V v) { u.int64 |= wide(type_of(v)); });
            if (inst.op.kind != OK::Call) return;
            std::string_view name = strip_dx(funcs[inst.op.n].name);
            const auto& args = inst.op.args;
            if (name.starts_with("wave") || name.starts_with("quad")) {
                u.wave_ops = true;
            } else if (name == "createHandleFromHeap") {
                std::optional<std::pair<std::uint32_t, std::uint64_t>> k;
                if (args.size() > 2) k = o.int_k(args[2]);
                if (k && k->second == 0) {
                    u.heap_views = true;
                } else {
                    u.heap_samplers = true;
                }
            } else if (name.starts_with("atomic") && name.ends_with(".i64")) {
                u.atomic64 = true;
            } else if (name.starts_with("textureLoad") || name.starts_with("bufferLoad")) {
                std::optional<std::pair<std::int64_t, std::int64_t>> a;
                if (args.size() > 1) a = annotation(args[1]);
                u.typed_uav_loads |= !a || ((a->first & 0x1000) != 0 && (a->second >> 8 & 0xff) > 1);
            }
        };
        for (std::uint32_t i : blocks[b].phis) see(i);
        for (std::uint32_t i : blocks[b].body) see(i);
    }
    return u;
}

}  // namespace larp::shader::emit::bitcode
