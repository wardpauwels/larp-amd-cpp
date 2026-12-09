// Whole-wave sections (see wave.hpp and the Rust `emit::wave`).
#include "emit/wave.hpp"

#include <algorithm>
#include <bit>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

#include "larp/shader/resource.hpp"

namespace larp::shader::emit::wave {

namespace {

using gfx10::Dpp;
using gfx10::NULL_CODE;
using gfx10::Operand;
using ir::EXEC;
using ir::Reg;
using ir::Value;

std::optional<Op> op_of(std::string_view name) {
    if (name == "v_add_nc_u32" || name == "v_add_co_u32") return Op::AddU;
    if (name == "v_add_f32") return Op::AddF;
    if (name == "v_add_f16") return Op::AddH;
    if (name == "v_min_u32") return Op::MinU;
    if (name == "v_max_u32") return Op::MaxU;
    if (name == "v_min_i32") return Op::MinI;
    if (name == "v_max_i32") return Op::MaxI;
    if (name == "v_min_f32") return Op::MinF;
    if (name == "v_max_f32") return Op::MaxF;
    if (name == "v_or_b32") return Op::Or;
    if (name == "v_and_b32") return Op::And;
    if (name == "v_xor_b32") return Op::Xor;
    return std::nullopt;
}

bool identity(Op op, std::uint32_t k) {
    switch (op) {
    case Op::AddU:
    case Op::AddH:
    case Op::Or:
    case Op::Xor:
    case Op::MaxU: return k == 0;
    case Op::AddF: return k == 0 || k == 0x8000'0000u;
    case Op::MinU:
    case Op::And: return k == UINT32_MAX;
    case Op::MinI: return k == 0x7FFF'FFFFu;
    case Op::MaxI: return k == 0x8000'0000u;
    case Op::MinF: return k == 0x7F80'0000u;
    case Op::MaxF: return k == 0xFF80'0000u;
    }
    return false;
}

bool counts(Op op) { return op == Op::AddU || op == Op::AddF || op == Op::AddH || op == Op::Xor; }

bool buddies(std::uint64_t a, std::uint64_t b) {
    unsigned n = static_cast<unsigned>(std::popcount(a));
    if (n != static_cast<unsigned>(std::popcount(b)) || !std::has_single_bit(n) || n == 64) return false;
    auto run = [&](std::uint64_t s) -> std::optional<unsigned> {
        unsigned first = static_cast<unsigned>(std::countr_zero(s));
        if (first % n == 0 && s >> first == (std::uint64_t{1} << n) - 1) return first;
        return std::nullopt;
    };
    auto x = run(a), y = run(b);
    if (!x || !y) return false;
    unsigned diff = *x > *y ? *x - *y : *y - *x;
    return std::min(*x, *y) % (2 * n) == 0 && diff == n;
}

// A lane's value inside a section (the Rust enum `Sym`); unused fields stay zero.
struct Sym {
    enum class Kind : std::uint8_t { Unknown, K, Own, Uni, Red, Red64F };
    Kind kind = Kind::Unknown;
    std::uint32_t k = 0;  // K: the constant. Red: ident.
    bool has_op = false;  // Red
    Op op = Op::AddU;     // Red
    Value src{};          // Own/Uni: the value. Red: src. Red64F: lo.
    Value mask{};         // Red, Red64F
    Value hi{};           // Red64F
    std::uint64_t lanes = 0;
    bool high = false;  // Red64F

    static Sym unknown() { return {}; }
    static Sym constant(std::uint32_t k) { return {Kind::K, k}; }
    static Sym own(Value v) { return {Kind::Own, 0, false, Op::AddU, v}; }
    static Sym uni(Value v) { return {Kind::Uni, 0, false, Op::AddU, v}; }
    static Sym red(std::optional<Op> op, Value src, Value mask, std::uint32_t ident, std::uint64_t lanes) {
        return {Kind::Red, ident, op.has_value(), op.value_or(Op::AddU), src, mask, {}, lanes, false};
    }
    static Sym red64(Value lo, Value hi, Value mask, std::uint64_t lanes, bool high) {
        return {Kind::Red64F, 0, false, Op::AddU, lo, mask, hi, lanes, high};
    }
    std::optional<Op> red_op() const { return has_op ? std::optional<Op>(op) : std::nullopt; }
    friend bool operator==(const Sym&, const Sym&) = default;
};

using Lanes = std::vector<Sym>;

std::optional<std::uint32_t> inline_of(std::uint8_t c) { return resource::inline_constant(c); }

Sym k_or_unknown(std::optional<std::uint32_t> k) { return k ? Sym::constant(*k) : Sym::unknown(); }

// The lane `l` reads with DPP, whether it reads 0 instead, and whether it writes.
std::optional<std::tuple<std::uint32_t, bool, bool>> dpp_lane(const Dpp& d, std::uint32_t l) {
    if (d.kind == Dpp::Kind::Lanes) return std::tuple{(l & ~7u) | (d.sel >> (3 * (l & 7)) & 7), false, true};
    std::uint32_t row = l & ~15u, pos = l & 15, n = d.ctrl & 15u;
    bool enabled = (d.row_mask >> (l >> 4 & 3) & 1) != 0 && (d.bank_mask >> (l >> 2 & 3) & 1) != 0;
    std::uint32_t src = 0;
    bool inside = true;
    std::uint16_t ctrl = d.ctrl;
    if (ctrl <= 0xFF) {
        src = (l & ~3u) | (std::uint32_t{ctrl} >> (2 * (l & 3)) & 3);
    } else if (ctrl >= 0x101 && ctrl <= 0x10F) {
        src = l + n;
        inside = pos + n < 16;
    } else if (ctrl >= 0x111 && ctrl <= 0x11F) {
        src = l - n;
        inside = pos >= n;
    } else if (ctrl >= 0x121 && ctrl <= 0x12F) {
        src = row | ((pos - n) & 15);
    } else if (ctrl == 0x140) {
        src = l ^ 15;
    } else if (ctrl == 0x141) {
        src = l ^ 7;
    } else if (ctrl >= 0x150 && ctrl <= 0x15F) {
        src = row | n;
    } else if (ctrl >= 0x160 && ctrl <= 0x16F) {
        src = l ^ n;
    } else {
        return std::nullopt;
    }
    if (inside) return std::tuple{src, false, enabled};
    if (d.bound_ctrl) return std::tuple{l, true, enabled};
    return std::tuple{l, false, false};
}

Sym combine(Op op, const Sym& a, const Sym& b) {
    if (a.kind == Sym::Kind::K && identity(op, a.k)) return b;
    if (b.kind == Sym::Kind::K && identity(op, b.k)) return a;
    if (a.kind == Sym::Kind::Red && b.kind == Sym::Kind::Red && a.src == b.src && a.mask == b.mask && a.k == b.k &&
        identity(op, a.k) && (!a.has_op || a.op == op) && (!b.has_op || b.op == op) &&
        (!counts(op) || (a.lanes & b.lanes) == 0) && (op != Op::AddH || buddies(a.lanes, b.lanes))) {
        return Sym::red(op, a.src, a.mask, a.k, a.lanes | b.lanes);
    }
    return Sym::unknown();
}

std::optional<std::uint64_t> constant(const ir::Inst& inst) {
    const auto* sop = std::get_if<gfx10::fields::Sop>(&inst.fields);
    if (!sop || sop->src.empty()) return std::nullopt;
    bool wide = inst.name() == "s_mov_b64";
    const Operand& o = sop->src[0];
    if (o.kind == Operand::Kind::Scalar && o.code == NULL_CODE) return 0;
    if (o.kind == Operand::Kind::Const && o.code >= 128 && o.code <= 208) {
        auto x = inline_of(o.code);
        if (!x) return std::nullopt;
        return wide ? static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(*x)))
                    : std::uint64_t{*x};
    }
    if (o.kind == Operand::Kind::Const && !wide) {
        auto x = inline_of(o.code);
        if (!x) return std::nullopt;
        return std::uint64_t{*x};
    }
    if (o.kind == Operand::Kind::Literal) return std::uint64_t{o.value};
    return std::nullopt;
}

std::optional<Shape> single(const Sym& s, std::uint64_t all) {
    switch (s.kind) {
    case Sym::Kind::K: return Shape::constant(s.k);
    case Sym::Kind::Own:
    case Sym::Kind::Uni: return Shape::value(s.src);
    case Sym::Kind::Red:
        if (s.has_op && s.lanes == all) return Shape::active(s.op, s.src, s.mask, s.k);
        return std::nullopt;
    case Sym::Kind::Red64F:
        if (s.lanes == all) return Shape::active_f64(s.src, s.hi, s.mask, s.high);
        return std::nullopt;
    default: return std::nullopt;
    }
}

std::optional<Shape> per_lane(const Lanes& lanes, std::uint64_t all) {
    const Sym& first = lanes[0];
    struct Own3 {
        Value src, mask;
        std::uint32_t ident;
        bool operator==(const Own3&) const = default;
    };
    auto own = [](std::size_t l, const Sym& s) -> std::optional<Own3> {
        if (s.kind == Sym::Kind::Red && !s.has_op && s.lanes == (std::uint64_t{1} << l)) return Own3{s.src, s.mask, s.k};
        return std::nullopt;
    };
    if (auto m = own(0, first)) {
        bool every = true;
        for (std::size_t l = 0; l < lanes.size(); ++l) {
            if (own(l, lanes[l]) != m) {
                every = false;
                break;
            }
        }
        if (every) return Shape::masked(m->src, m->mask, m->ident);
    }
    if (std::all_of(lanes.begin(), lanes.end(), [&](const Sym& s) { return s == first; })) return single(first, all);
    struct Meta {
        Value src, mask;
        std::uint32_t ident;
        bool inclusive;
        bool operator==(const Meta&) const = default;
    };
    std::optional<Meta> meta;
    std::optional<Op> op_found;
    for (std::size_t l = 0; l < lanes.size(); ++l) {
        const Sym& s = lanes[l];
        std::uint64_t below = (std::uint64_t{1} << l) - 1;
        if (s.kind != Sym::Kind::Red) {
            if (s.kind == Sym::Kind::K && l == 0) continue;
            return std::nullopt;
        }
        std::uint64_t set = s.lanes;
        bool inclusive = set == (below | (std::uint64_t{1} << l));
        if (!inclusive && set != below) return std::nullopt;
        if (l == 0 && !inclusive) return std::nullopt;
        if (!s.has_op && std::popcount(set) != 1) return std::nullopt;
        Meta lane_meta{s.src, s.mask, s.k, inclusive};
        if (!meta) {
            meta = lane_meta;
        } else if (!(*meta == lane_meta)) {
            return std::nullopt;
        }
        if (s.has_op) {
            if (!op_found) {
                op_found = s.op;
            } else if (*op_found != s.op) {
                return std::nullopt;
            }
        }
    }
    if (!meta || !op_found) return std::nullopt;
    if (!identity(*op_found, meta->ident)) return std::nullopt;
    const Sym& l0 = lanes[0];
    bool ok = (l0.kind == Sym::Kind::K && !meta->inclusive && l0.k == meta->ident) ||
              (l0.kind == Sym::Kind::Red && meta->inclusive);
    if (!ok) return std::nullopt;
    return Shape::prefix(*op_found, meta->src, meta->mask, meta->ident, meta->inclusive);
}

using VecMap = std::unordered_map<Value, Lanes>;
using UniMap = std::unordered_map<Value, Sym>;

std::unordered_map<Value, Shape> shapes(const VecMap& vec, const UniMap& uni, std::uint32_t wave) {
    std::uint64_t all = wave == 64 ? UINT64_MAX : std::uint64_t{UINT32_MAX};
    std::unordered_map<Value, Shape> out;
    for (const auto& [v, s] : uni) {
        if (auto sh = single(s, all)) out.insert_or_assign(v, *sh);
    }
    for (const auto& [v, lanes] : vec) {
        if (auto sh = per_lane(lanes, all)) out.insert_or_assign(v, *sh);
    }
    return out;
}

std::uint8_t saved_code(const ir::Inst& inst) {
    const auto* sop = std::get_if<gfx10::fields::Sop>(&inst.fields);
    if (sop && sop->dst && sop->dst->kind == Operand::Kind::Scalar) return sop->dst->code;
    return NULL_CODE;
}

std::unordered_map<Value, Shape> simulate(std::span<const ir::Inst> insts, std::uint32_t wave, Value saved) {
    std::uint64_t all = wave == 64 ? UINT64_MAX : std::uint64_t{UINT32_MAX};
    std::uint64_t exec = all;
    VecMap vec;
    UniMap uni;
    std::vector<Value> masked{saved};
    auto lanes_of = [&](const ir::Inst& inst, const Operand& op) -> Lanes {
        auto one = [&](Sym s) { return Lanes(wave, s); };
        switch (op.kind) {
        case Operand::Kind::Vector: {
            auto x = inst.read(Reg::v(op.code));
            if (!x) return one(Sym::unknown());
            if (auto it = vec.find(*x); it != vec.end()) return it->second;
            return Lanes(wave, Sym::own(*x));
        }
        case Operand::Kind::Scalar: {
            if (op.code == NULL_CODE) return one(Sym::unknown());
            auto x = inst.read(Reg::s(op.code));
            if (!x) return one(Sym::unknown());
            auto it = uni.find(*x);
            return one(it != uni.end() ? it->second : Sym::uni(*x));
        }
        case Operand::Kind::Const: return one(k_or_unknown(inline_of(op.code)));
        case Operand::Kind::Literal: return one(Sym::constant(op.value));
        default: return one(Sym::unknown());
        }
    };
    for (const ir::Inst& inst : insts) {
        std::string_view name = inst.name();
        if (inst.write(Reg::s(EXEC))) {
            std::optional<std::uint64_t> lo = name.starts_with("s_mov_b") ? constant(inst) : std::nullopt;
            if (!lo) return shapes(vec, uni, wave);
            exec = (name == "s_mov_b64" ? *lo : ((exec & ~std::uint64_t{0xFFFF'FFFF}) | (*lo & 0xFFFF'FFFF))) & all;
            continue;
        }
        if (inst.write(Reg::s(EXEC + 1))) {
            std::optional<std::uint64_t> k = name.starts_with("s_mov_b") ? constant(inst) : std::nullopt;
            if (!k) return shapes(vec, uni, wave);
            exec = ((exec & 0xFFFF'FFFF) | ((*k & 0xFFFF'FFFF) << 32)) & all;
            continue;
        }
        if (const auto* sop = std::get_if<gfx10::fields::Sop>(&inst.fields)) {
            if (name.starts_with("s_and_b")) {
                bool reads_masked = std::any_of(sop->src.begin(), sop->src.end(), [&](const Operand& o) {
                    if (o.kind != Operand::Kind::Scalar) return false;
                    auto v = inst.read(Reg::s(o.code));
                    return v && std::find(masked.begin(), masked.end(), *v) != masked.end();
                });
                if (reads_masked) {
                    auto w = std::find_if(inst.writes.begin(), inst.writes.end(), [](const auto& x) { return x.first.is_s(); });
                    if (w != inst.writes.end()) masked.push_back(w->second);
                }
            }
            if (name == "s_mov_b32" && sop->dst && sop->dst->kind == Operand::Kind::Scalar && !sop->src.empty() &&
                sop->dst->code != NULL_CODE) {
                if (auto w = inst.write(Reg::s(sop->dst->code))) {
                    const Operand& s0 = sop->src[0];
                    Sym sym = Sym::unknown();
                    if (s0.kind == Operand::Kind::Scalar && s0.code != NULL_CODE) {
                        if (auto x = inst.read(Reg::s(s0.code))) {
                            auto it = uni.find(*x);
                            sym = it != uni.end() ? it->second : Sym::uni(*x);
                        }
                    } else if (s0.kind == Operand::Kind::Const) {
                        sym = k_or_unknown(inline_of(s0.code));
                    } else if (s0.kind == Operand::Kind::Literal) {
                        sym = Sym::constant(s0.value);
                    }
                    uni.insert_or_assign(*w, sym);
                }
            }
            for (const auto& wr : inst.writes) uni.try_emplace(wr.second, Sym::unknown());
            continue;
        }
        const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
        if (!v) {
            for (const auto& wr : inst.writes) vec.insert_or_assign(wr.second, Lanes(wave, Sym::unknown()));
            continue;
        }
        bool modifiers = v->abs != 0 || v->neg != 0 || v->clamp || v->omod != 0 || v->sdwa.has_value();
        if (name == "v_readlane_b32") {
            if (!(v->dst && v->dst->kind == Operand::Kind::Scalar && v->src.size() >= 2)) continue;
            const Operand& lane = v->src[1];
            std::optional<std::uint32_t> l;
            if (lane.kind == Operand::Kind::Const) {
                l = inline_of(lane.code);
            } else if (lane.kind == Operand::Kind::Literal) {
                l = lane.value;
            }
            Lanes x = lanes_of(inst, v->src[0]);
            if (auto w = inst.write(Reg::s(v->dst->code))) {
                Sym s = (l && *l < x.size()) ? x[*l] : Sym::unknown();
                uni.insert_or_assign(*w, s);
            }
            continue;
        }
        if (name == "v_add_f64" && !modifiers && !v->dpp && v->dst && v->dst->kind == Operand::Kind::Vector) {
            std::uint8_t dreg = v->dst->code;
            auto dst_lo = inst.write(Reg::v(dreg));
            auto dst_hi = inst.write(Reg::v(static_cast<std::uint8_t>(dreg + 1)));
            if (dst_lo && dst_hi) {
                auto pair_lanes = [&](std::size_t k) -> std::optional<std::pair<Lanes, Lanes>> {
                    if (k >= v->src.size()) return std::nullopt;
                    const Operand& o = v->src[k];
                    if (o.kind == Operand::Kind::Vector) {
                        return std::pair{lanes_of(inst, Operand::vector(o.code, 1)),
                                         lanes_of(inst, Operand::vector(static_cast<std::uint8_t>(o.code + 1), 1))};
                    }
                    if (o.kind == Operand::Kind::Scalar && o.code != NULL_CODE) {
                        return std::pair{lanes_of(inst, Operand::scalar(o.code, 1)),
                                         lanes_of(inst, Operand::scalar(static_cast<std::uint8_t>(o.code + 1), 1))};
                    }
                    return std::nullopt;
                };
                Lanes old_lo = lanes_of(inst, Operand::vector(dreg, 1));
                Lanes old_hi = lanes_of(inst, Operand::vector(static_cast<std::uint8_t>(dreg + 1), 1));
                struct Term {
                    Value lo, hi, mask;
                    std::uint64_t lanes;
                };
                auto f64_term = [](const Sym& lo_s, const Sym& hi_s) -> std::optional<Term> {
                    if (lo_s.kind == Sym::Kind::Red && hi_s.kind == Sym::Kind::Red && !lo_s.has_op && !hi_s.has_op &&
                        lo_s.k == 0 && hi_s.k == 0 && lo_s.mask == hi_s.mask && lo_s.lanes == hi_s.lanes) {
                        return Term{lo_s.src, hi_s.src, lo_s.mask, lo_s.lanes};
                    }
                    if (lo_s.kind == Sym::Kind::Red64F && hi_s.kind == Sym::Kind::Red64F && !lo_s.high && hi_s.high &&
                        lo_s.src == hi_s.src && lo_s.hi == hi_s.hi && lo_s.mask == hi_s.mask && lo_s.lanes == hi_s.lanes) {
                        return Term{lo_s.src, lo_s.hi, lo_s.mask, lo_s.lanes};
                    }
                    return std::nullopt;
                };
                Lanes out_lo(wave, Sym::unknown()), out_hi(wave, Sym::unknown());
                auto a = pair_lanes(0);
                auto b = pair_lanes(1);
                if (a && b) {
                    for (std::size_t l = 0; l < wave; ++l) {
                        Sym rl = Sym::unknown(), rh = Sym::unknown();
                        auto ta = f64_term(a->first[l], a->second[l]);
                        auto tb = f64_term(b->first[l], b->second[l]);
                        if (ta && tb && ta->lo == tb->lo && ta->hi == tb->hi && ta->mask == tb->mask &&
                            (ta->lanes & tb->lanes) == 0) {
                            rl = Sym::red64(ta->lo, ta->hi, ta->mask, ta->lanes | tb->lanes, false);
                            rh = Sym::red64(ta->lo, ta->hi, ta->mask, ta->lanes | tb->lanes, true);
                        }
                        bool on = (exec >> l & 1) != 0;
                        out_lo[l] = on ? rl : old_lo[l];
                        out_hi[l] = on ? rh : old_hi[l];
                    }
                }
                vec.insert_or_assign(*dst_lo, std::move(out_lo));
                vec.insert_or_assign(*dst_hi, std::move(out_hi));
                continue;
            }
        }
        if (!(v->dst && v->dst->kind == Operand::Kind::Vector)) {
            for (const auto& wr : inst.writes) uni.insert_or_assign(wr.second, Sym::unknown());
            continue;
        }
        std::uint8_t dreg = v->dst->code;
        auto dst = inst.write(Reg::v(dreg));
        if (!dst) continue;
        Lanes old = lanes_of(inst, Operand::vector(dreg, 1));
        std::optional<Lanes> src0;
        if (!v->src.empty()) src0 = lanes_of(inst, v->src[0]);
        std::uint64_t writes = exec;
        std::optional<Lanes> fetched;
        if (v->dpp && src0) {
            if (exec != all) {
                vec.insert_or_assign(*dst, Lanes(wave, Sym::unknown()));
                continue;
            }
            Lanes f;
            f.reserve(wave);
            bool ok = true;
            for (std::uint32_t l = 0; l < wave; ++l) {
                auto d = dpp_lane(*v->dpp, l);
                if (d && std::get<0>(*d) < wave) {
                    auto [s, zero, on] = *d;
                    f.push_back(zero ? Sym::constant(0) : (*src0)[s]);
                    if (!on) writes &= ~(std::uint64_t{1} << l);
                } else {
                    ok = false;
                }
            }
            if (ok) fetched = std::move(f);
        } else if (!v->dpp && src0) {
            fetched = *src0;
        }
        auto src = [&](std::size_t k) -> std::optional<Lanes> {
            if (k >= v->src.size()) return std::nullopt;
            return lanes_of(inst, v->src[k]);
        };
        Lanes result;
        if (modifiers || !fetched) {
            result = Lanes(wave, Sym::unknown());
        } else if (name == "v_mov_b32") {
            result = std::move(*fetched);
        } else if (name == "v_bfrev_b32") {
            for (const Sym& s : *fetched) {
                if (s.kind == Sym::Kind::K) {
                    std::uint32_t x = s.k, r = 0;
                    for (int bit = 0; bit < 32; ++bit) r |= ((x >> bit) & 1u) << (31 - bit);
                    result.push_back(Sym::constant(r));
                } else {
                    result.push_back(Sym::unknown());
                }
            }
        } else if (name == "v_cndmask_b32") {
            std::optional<Value> mask;
            if (v->src.size() > 2 && v->src[2].kind == Operand::Kind::Scalar) mask = inst.read(Reg::s(v->src[2].code));
            Lanes b = src(1).value_or(Lanes{});
            const Lanes& a = *fetched;
            for (std::size_t l = 0; l < wave; ++l) {
                if (a[l].kind == Sym::Kind::K && l < b.size() && b[l].kind == Sym::Kind::Own && mask &&
                    std::find(masked.begin(), masked.end(), *mask) != masked.end()) {
                    result.push_back(Sym::red(std::nullopt, b[l].src, *mask, a[l].k, std::uint64_t{1} << l));
                } else {
                    result.push_back(Sym::unknown());
                }
            }
        } else if (name == "v_permlanex16_b32") {
            auto sel = [&](std::size_t k) -> std::optional<std::uint32_t> {
                if (k >= v->src.size()) return std::nullopt;
                const Operand& o = v->src[k];
                if (o.kind == Operand::Kind::Const) return inline_of(o.code);
                if (o.kind == Operand::Kind::Literal) return o.value;
                return std::nullopt;
            };
            auto s1 = sel(1), s2 = sel(2);
            if (s1 && s2) {
                std::uint64_t s = std::uint64_t{*s1} | std::uint64_t{*s2} << 32;
                for (std::uint32_t l = 0; l < wave; ++l) {
                    std::uint32_t other = (l & ~31u) | ((l & 16) ^ 16);
                    auto pick = static_cast<std::uint32_t>(s >> (4 * (l & 15)) & 15);
                    result.push_back((*fetched)[other | pick]);
                }
            } else {
                result = Lanes(wave, Sym::unknown());
            }
        } else if (name == "v_sub_nc_u32") {
            Lanes b = src(1).value_or(Lanes{});
            const Lanes& a = *fetched;
            auto add_like = [](const Sym& s) { return s.kind == Sym::Kind::Red && (!s.has_op || s.op == Op::AddU) && s.k == 0; };
            for (std::size_t l = 0; l < wave; ++l) {
                if (l < b.size() && add_like(a[l]) && add_like(b[l]) && a[l].src == b[l].src && a[l].mask == b[l].mask &&
                    (a[l].lanes & b[l].lanes) == b[l].lanes) {
                    std::uint64_t rest = a[l].lanes & ~b[l].lanes;
                    result.push_back(rest == 0 ? Sym::constant(0) : Sym::red(Op::AddU, a[l].src, a[l].mask, 0, rest));
                } else {
                    result.push_back(Sym::unknown());
                }
            }
        } else {
            auto op = op_of(name);
            auto b = src(1);
            if (op && b) {
                for (std::size_t l = 0; l < wave; ++l) result.push_back(combine(*op, (*fetched)[l], (*b)[l]));
            } else {
                result = Lanes(wave, Sym::unknown());
            }
        }
        Lanes merged(wave);
        for (std::size_t l = 0; l < wave; ++l) merged[l] = (writes >> l & 1) != 0 ? result[l] : old[l];
        vec.insert_or_assign(*dst, std::move(merged));
    }
    return shapes(vec, uni, wave);
}

}  // namespace

std::unordered_map<std::size_t, Section> sections(const ir::Program& p, std::size_t block) {
    const auto& insts = p.blocks[block].insts;
    std::uint32_t wave = p.wave64 ? 64 : 32;
    std::unordered_map<std::size_t, Section> out;
    std::size_t i = 0;
    while (i < insts.size()) {
        const ir::Inst& inst = insts[i];
        std::string_view name = inst.name();
        std::optional<Operand> all;
        if (name == "s_or_saveexec_b64" || name == "s_or_saveexec_b32") {
            all = Operand::constant(193);
        } else if (name == "s_nand_saveexec_b64" || name == "s_nand_saveexec_b32") {
            all = Operand::constant(128);
        }
        const auto* sop = std::get_if<gfx10::fields::Sop>(&inst.fields);
        bool start = all && sop && !sop->src.empty() && sop->src[0] == *all;
        std::optional<Value> saved;
        if (start && sop->dst && sop->dst->kind == Operand::Kind::Scalar) saved = inst.write(Reg::s(sop->dst->code));
        if (!saved) {
            ++i;
            continue;
        }
        std::optional<std::size_t> end;
        for (std::size_t j = i + 1; j < insts.size(); ++j) {
            if (insts[j].write(Reg::s(EXEC)) && insts[j].read(Reg::s(saved_code(inst))) == saved) {
                end = j;
                break;
            }
        }
        if (!end) break;
        auto shapes_of = simulate(std::span<const ir::Inst>(insts.data() + i + 1, *end - (i + 1)), wave, *saved);
        out.insert_or_assign(i, Section{*end, std::move(shapes_of)});
        i = *end + 1;
    }
    return out;
}

}  // namespace larp::shader::emit::wave
