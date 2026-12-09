// I/O raising (see io.hpp).
#include "larp/shader/io.hpp"

#include <algorithm>
#include <expected>
#include <format>
#include <unordered_map>

#include "larp/tracy/tracy.hpp"

namespace larp::shader::io {

using gfx10::Operand;
using ir::Exit;
using ir::Inst;
using ir::Program;
using ir::Reg;
using ir::Value;
namespace f = gfx10::fields;

namespace {

struct PsVgpr {
    std::uint8_t count;
    std::optional<Barycentric> kind;
};

// The pixel input VGPRs in hardware order: one entry per SPI_PS_INPUT_ADDR bit.
const PsVgpr PS_VGPRS[16] = {
    {2, Barycentric::PerspectiveSample},
    {2, Barycentric::PerspectiveCenter},
    {2, Barycentric::PerspectiveCentroid},
    {3, Barycentric::PerspectivePullModel},
    {2, Barycentric::LinearSample},
    {2, Barycentric::LinearCenter},
    {2, Barycentric::LinearCentroid},
    {1, std::nullopt}, // line stipple
    {1, std::nullopt}, // position x
    {1, std::nullopt}, // y
    {1, std::nullopt}, // z
    {1, std::nullopt}, // w
    {1, std::nullopt}, // front face
    {1, std::nullopt}, // ancillary
    {1, std::nullopt}, // sample coverage
    {1, std::nullopt}, // fixed-point position
};

Input ps_system(std::size_t bit) {
    if (bit == 7) return Input::of(Input::Kind::LineStipple);
    if (bit >= 8 && bit <= 11) return Input::of(Input::Kind::Position, static_cast<std::uint8_t>(bit - 8));
    if (bit == 12) return Input::of(Input::Kind::FrontFace);
    if (bit == 13) return Input::of(Input::Kind::Ancillary);
    if (bit == 14) return Input::of(Input::Kind::SampleCoverage);
    return Input::of(Input::Kind::FixedPosition);
}

// The pixel input VGPRs that `addr` enables, with their meaning.
std::vector<std::pair<std::uint8_t, Input>> ps_vgprs(std::uint32_t addr) {
    std::vector<std::pair<std::uint8_t, Input>> out;
    std::uint8_t next = 0;
    for (std::size_t bit = 0; bit < 16; ++bit) {
        if ((addr >> bit & 1) == 0) continue;
        const auto& [count, kind] = PS_VGPRS[bit];
        for (std::uint8_t index = 0; index < count; ++index) {
            Input input;
            if (kind) {
                input.kind = Input::Kind::Barycentric;
                input.barycentric = *kind;
                input.index = index;
            } else {
                input = ps_system(bit);
            }
            out.emplace_back(static_cast<std::uint8_t>(next + index), input);
        }
        next = static_cast<std::uint8_t>(next + count);
    }
    return out;
}

std::string site_debug(Site s) { return std::format("({}, {})", s.first, s.second); }

// An interpolation before its attribute is known: `barycentric` none when i or
// j is computed.
struct Pair {
    std::optional<Barycentric> barycentric;
    std::vector<Site> first;

    Interp with(const Attribute& attribute) const {
        Interp i;
        i.attribute = attribute;
        if (barycentric) {
            i.kind = Interp::Kind::Interpolated;
            i.barycentric = *barycentric;
            i.first = first;
        } else {
            i.kind = Interp::Kind::Weighted;
        }
        return i;
    }
};

// Records interpolation `pair` at `site`, and its first halves too when they
// evaluate on their own (computed barycentrics).
void push_pair(Io& io, Site site, const Pair& pair, const Attribute& attribute) {
    if (!pair.barycentric) {
        for (Site fs : pair.first) {
            bool there = std::any_of(io.interps.begin(), io.interps.end(), [&](const auto& e) { return e.first == fs; });
            if (!there) {
                Interp w;
                w.kind = Interp::Kind::Weighted;
                w.attribute = attribute;
                io.interps.push_back({fs, w});
            }
        }
    }
    io.interps.push_back({site, pair.with(attribute)});
}

using BaryOf = std::optional<std::pair<Barycentric, std::uint8_t>>;

// Finds the first halves of interpolations.
struct Halves {
    const Program& p;
    const std::unordered_map<Value, Site>& defs;
    const std::unordered_map<Value, Site>& phis;

    template <class B>
    std::expected<Pair, std::string_view> pair(const Operand& attr, std::optional<Value> acc, std::optional<Value> j,
                                               const B& barycentric) const {
        std::vector<Site> first;
        if (!acc) return std::unexpected("an interpolation without its first half");
        std::vector<Value> seen;
        if (auto r = sites(*acc, seen, first); !r) return std::unexpected(r.error());
        std::optional<Barycentric> kind;
        if (auto bj = barycentric(j); bj && bj->second == 1) kind = bj->first;
        for (Site s : first) {
            const Inst& inst = p.blocks[s.first].insts[s.second];
            Operand a;
            std::optional<Value> i;
            const auto* vi = std::get_if<f::Vintrp>(&inst.fields);
            const auto* va = std::get_if<gfx10::Valu>(&inst.fields);
            if (vi && vi->src.kind == Operand::Kind::Vector && inst.name() == "v_interp_p1_f32") {
                a = vi->attr;
                i = inst.read(Reg::v(vi->src.code));
            } else if (va && inst.name() == "v_interp_p1ll_f16") {
                if (va->src.size() > 1 && va->src[1].kind == Operand::Kind::Vector) {
                    a = va->src[0];
                    i = inst.read(Reg::v(va->src[1].code));
                } else {
                    return std::unexpected("an interpolation without its first half");
                }
            } else {
                return std::unexpected("an interpolation without its first half");
            }
            if (!(a == attr)) return std::unexpected("interpolation halves of different attributes");
            if (kind && barycentric(i) != BaryOf(std::pair{*kind, std::uint8_t{0}})) kind.reset();
        }
        return Pair{kind, std::move(first)};
    }

    // The instructions `v` comes from, through phis.
    std::expected<void, std::string_view> sites(Value v, std::vector<Value>& seen, std::vector<Site>& out) const {
        if (auto it = defs.find(v); it != defs.end()) {
            if (std::find(out.begin(), out.end(), it->second) == out.end()) out.push_back(it->second);
            return {};
        }
        auto it = phis.find(v);
        if (it == phis.end()) return std::unexpected("an interpolation without its first half");
        auto [b, i] = it->second;
        if (std::find(seen.begin(), seen.end(), v) == seen.end()) {
            seen.push_back(v);
            for (Value a : p.blocks[b].phis[i].args) {
                if (auto r = sites(a, seen, out); !r) return r;
            }
        }
        return {};
    }
};

} // namespace

std::string_view debug(Barycentric b) {
    switch (b) {
    case Barycentric::PerspectiveSample: return "PerspectiveSample";
    case Barycentric::PerspectiveCenter: return "PerspectiveCenter";
    case Barycentric::PerspectiveCentroid: return "PerspectiveCentroid";
    case Barycentric::PerspectivePullModel: return "PerspectivePullModel";
    case Barycentric::LinearSample: return "LinearSample";
    case Barycentric::LinearCenter: return "LinearCenter";
    case Barycentric::LinearCentroid: return "LinearCentroid";
    }
    return {};
}

std::string Input::debug() const {
    switch (kind) {
    case Kind::VertexId: return "VertexId";
    case Kind::PrimitiveId: return "PrimitiveId";
    case Kind::InstanceId: return "InstanceId";
    case Kind::Attribute: return std::format("Attribute {{ row: {}, channel: {} }}", row, index);
    case Kind::Barycentric:
        return std::format("Barycentric {{ kind: {}, index: {} }}", io::debug(barycentric), index);
    case Kind::Position: return std::format("Position({})", index);
    case Kind::FrontFace: return "FrontFace";
    case Kind::Ancillary: return "Ancillary";
    case Kind::SampleCoverage: return "SampleCoverage";
    case Kind::FixedPosition: return "FixedPosition";
    case Kind::LineStipple: return "LineStipple";
    case Kind::GroupId: return std::format("GroupId({})", index);
    case Kind::ThreadIdInGroup: return std::format("ThreadIdInGroup({})", index);
    case Kind::GroupInfo: return "GroupInfo";
    case Kind::MeshGroup: return "MeshGroup";
    case Kind::MergedWaveInfo: return "MergedWaveInfo";
    }
    return {};
}

std::string Attribute::debug() const {
    return std::format("Attribute {{ usage: {}, row: {}, channel: {}, high: {} }}", usage.debug(), row, channel, high);
}

std::string Interp::debug() const {
    switch (kind) {
    case Kind::Interpolated: {
        std::string fs = "[";
        for (std::size_t i = 0; i < first.size(); ++i) fs += (i ? ", " : "") + site_debug(first[i]);
        fs += "]";
        return std::format("Interpolated {{ attribute: {}, barycentric: {}, first: {} }}", attribute.debug(),
                           io::debug(barycentric), fs);
    }
    case Kind::Vertex: return std::format("Vertex {{ attribute: {}, vertex: {} }}", attribute.debug(), vertex);
    case Kind::Weighted: return std::format("Weighted {{ attribute: {} }}", attribute.debug());
    }
    return {};
}

std::string Target::debug() const {
    switch (kind) {
    case Kind::Color: return std::format("Color({})", index);
    case Kind::Depth: return "Depth";
    case Kind::Null: return "Null";
    case Kind::Position: return std::format("Position({})", index);
    case Kind::Param: return std::format("Param {{ usage: {}, row: {} }}", usage.debug(), row);
    case Kind::Unread: return "Unread";
    case Kind::Primitive: return "Primitive";
    case Kind::PrimitiveParam: return std::format("PrimitiveParam {{ usage: {}, row: {} }}", usage.debug(), row);
    }
    return {};
}

std::string Export::debug() const {
    std::string vs = "[";
    for (std::size_t i = 0; i < 4; ++i) {
        if (i) vs += ", ";
        vs += values[i] ? std::format("Some({})", values[i]->debug()) : std::string("None");
    }
    vs += "]";
    return std::format("Export {{ site: {}, target: {}, values: {}, compressed: {}, done: {} }}", site_debug(site),
                       target.debug(), vs, compressed, done);
}

std::string Io::debug() const {
    std::string in = "[";
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        in += std::format("{}({}, {})", i ? ", " : "", inputs[i].first.debug(), inputs[i].second.debug());
    }
    in += "]";
    std::string is = "[";
    for (std::size_t i = 0; i < interps.size(); ++i) {
        is += std::format("{}({}, {})", i ? ", " : "", site_debug(interps[i].first), interps[i].second.debug());
    }
    is += "]";
    std::string ex = "[";
    for (std::size_t i = 0; i < exports.size(); ++i) ex += (i ? ", " : "") + exports[i].debug();
    ex += "]";
    std::string sg = initialized_sgprs ? std::format("Some({})", *initialized_sgprs) : std::string("None");
    return std::format("Io {{ inputs: {}, interps: {}, exports: {}, initialized_sgprs: {} }}", in, is, ex, sg);
}

Result<Io> raise(const Program& p, const NativeProgram& native) {
    tracy::Zone zone = LARP_TRACY_ZONE("shader: I/O");
    auto unsupported = [](std::size_t offset, std::string_view what) { return ShaderError::unsupported(offset, what); };
    std::vector<std::pair<Reg, Input>> loaded;
    const std::vector<PsInput>* ps_inputs = nullptr;
    const std::vector<VsOutput>* params = nullptr;
    static const std::vector<PsInput> NO_PS;
    static const std::vector<VsOutput> NO_PARAMS;
    if (const auto* ps = std::get_if<stage_io::Ps>(&native.io); ps && native.stage == HwStage::Ps) {
        // A pixel shader exports no parameters; `[]` never reaches `Unread`.
        for (const auto& [r, i] : ps_vgprs(ps->input_addr)) loaded.push_back({Reg::v(r), i});
        ps_inputs = &ps->inputs;
        params = &NO_PARAMS;
    } else if (const auto* vs = std::get_if<stage_io::Vs>(&native.io); vs && native.stage == HwStage::Vs) {
        loaded = {{Reg::v(0), Input::of(Input::Kind::VertexId)},
                  {Reg::v(2), Input::of(Input::Kind::PrimitiveId)},
                  {Reg::v(3), Input::of(Input::Kind::InstanceId)}};
        for (const auto& i : vs->inputs) {
            for (std::uint8_t channel = 0; channel < 4; ++channel) {
                if ((i.mask >> channel & 1) == 0) continue;
                Input input;
                input.kind = Input::Kind::Attribute;
                input.row = i.row;
                input.index = channel;
                loaded.push_back({Reg::v(static_cast<std::uint8_t>(i.vgpr + channel)), input});
            }
        }
        ps_inputs = &NO_PS;
        params = &vs->outputs;
    } else if (const auto* cs = std::get_if<ComputeIo>(&native.io); cs && native.stage == HwStage::Cs) {
        // Compute: thread ids in v0-v2, group ids and the group info in the
        // SGPRs after the user data.
        auto [ids, info] = cs->system_sgprs();
        for (std::uint8_t c = 0; c < cs->thread_id_vgprs(); ++c) {
            loaded.push_back({Reg::v(c), Input::of(Input::Kind::ThreadIdInGroup, c)});
        }
        for (std::size_t c = 0; c < ids.size(); ++c) {
            if (ids[c]) loaded.push_back({Reg::s(*ids[c]), Input::of(Input::Kind::GroupId, static_cast<std::uint8_t>(c))});
        }
        if (info) loaded.push_back({Reg::s(*info), Input::of(Input::Kind::GroupInfo)});
        ps_inputs = &NO_PS;
        params = &NO_PARAMS;
    } else if (const auto* ms = std::get_if<MeshIo>(&native.io); ms && native.stage == HwStage::Ms) {
        // The group input, and the phis that may carry it past a join.
        std::vector<Value> group;
        for (const auto& i : p.inputs) {
            if (i.first == Reg::v(5)) group.push_back(i.second);
        }
        // No lane is active over the EXEC-zero edge of s_cbranch_execz or _execnz.
        auto no_lanes = [&](std::size_t q, std::size_t b) {
            const auto& blk = p.blocks[q];
            if (blk.insts.empty() || blk.exit.kind != Exit::Kind::Branch) return false;
            std::string_view last = blk.insts.back().name();
            if (last == "s_cbranch_execz") return blk.exit.taken == b && blk.exit.not_taken != b;
            if (last == "s_cbranch_execnz") return blk.exit.not_taken == b && blk.exit.taken != b;
            return false;
        };
        auto has = [](const std::vector<Value>& xs, Value v) { return std::find(xs.begin(), xs.end(), v) != xs.end(); };
        for (;;) {
            std::optional<Value> next;
            for (std::size_t b = 0; b < p.blocks.size() && !next; ++b) {
                for (const auto& phi : p.blocks[b].phis) {
                    bool carried = false;
                    for (std::size_t n = 0; n < phi.args.size() && n < p.blocks[b].preds.size(); ++n) {
                        if (has(group, phi.args[n]) && !no_lanes(p.blocks[b].preds[n], b)) {
                            carried = true;
                            break;
                        }
                    }
                    if (carried && !has(group, phi.value)) {
                        next = phi.value;
                        break;
                    }
                }
            }
            if (!next) break;
            group.push_back(*next);
        }
        // The group input holds the same value in every lane only as the first
        // lane reads it.
        for (const auto& blk : p.blocks) {
            for (const auto& i : blk.insts) {
                auto r = i.read(Reg::v(5));
                if (!r || !has(group, *r) || i.name() == "v_readfirstlane_b32") continue;
                bool per_lane = !i.write(Reg::v(5)).has_value();
                if (!per_lane) {
                    auto ops = ir::operand_reads(p, i);
                    per_lane = std::find(ops.begin(), ops.end(), Reg::v(5)) != ops.end();
                }
                if (per_lane) return std::unexpected(unsupported(i.machine.offset, "the mesh group input read per lane"));
            }
        }
        loaded = {{Reg::v(5), Input::of(Input::Kind::MeshGroup)}, {Reg::s(3), Input::of(Input::Kind::MergedWaveInfo)}};
        ps_inputs = &NO_PS;
        params = &ms->outputs;
    } else {
        return std::unexpected(unsupported(0, "I/O of this stage"));
    }
    std::vector<std::pair<Value, Input>> inputs;
    for (const auto& [reg, v] : p.inputs) {
        for (const auto& l : loaded) {
            if (l.first == reg) {
                inputs.push_back({v, l.second});
                break;
            }
        }
    }
    auto input_of = [&](Value v) -> std::optional<Input> {
        for (const auto& i : inputs) {
            if (i.first == v) return i.second;
        }
        return std::nullopt;
    };
    auto attribute = [&](const Inst& inst, const Operand& attr) -> Result<Attribute> {
        if (attr.kind != Operand::Kind::Attr) {
            return std::unexpected(unsupported(inst.machine.offset, "an interpolation operand"));
        }
        for (const PsInput& i : *ps_inputs) {
            if (i.attr == attr.code) return Attribute{i.usage, i.row, attr.chan, attr.high};
        }
        return std::unexpected(
            unsupported(inst.machine.offset, "an interpolated attribute the stage data does not list"));
    };
    // A VGPR value's barycentric kind and index, if it is one as loaded.
    auto barycentric = [&](std::optional<Value> v) -> BaryOf {
        if (!v) return std::nullopt;
        auto i = input_of(*v);
        if (!i || i->kind != Input::Kind::Barycentric) return std::nullopt;
        return std::pair{i->barycentric, i->index};
    };

    Io io;
    io.inputs = inputs;
    if (const auto* cs = std::get_if<ComputeIo>(&native.io)) io.initialized_sgprs = cs->initialized_sgprs();
    std::unordered_map<Value, Site> defs;
    std::unordered_map<Value, Site> phis;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            for (const auto& w : block.insts[i].writes) defs.insert_or_assign(w.second, Site{b, i});
        }
        for (std::size_t i = 0; i < block.phis.size(); ++i) phis.insert_or_assign(block.phis[i].value, Site{b, i});
    }
    Halves halves{p, defs, phis};
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (std::size_t i = 0; i < block.insts.size(); ++i) {
            const Inst& inst = block.insts[i];
            Site site{b, i};
            std::size_t at = inst.machine.offset;
            std::string_view name = inst.name();
            if (const auto* vi = std::get_if<f::Vintrp>(&inst.fields)) {
                auto attr = attribute(inst, vi->attr);
                if (!attr) return std::unexpected(attr.error());
                if (name == "v_interp_mov_f32" && vi->src.kind == Operand::Kind::Const) {
                    Interp in;
                    in.kind = Interp::Kind::Vertex;
                    in.attribute = *attr;
                    in.vertex = vi->src.code;
                    io.interps.push_back({site, in});
                } else if (name == "v_interp_p1_f32") {
                } else if (name == "v_interp_p2_f32" && vi->src.kind == Operand::Kind::Vector) {
                    if (vi->dst.kind != Operand::Kind::Vector) {
                        return std::unexpected(unsupported(at, "an interpolation operand"));
                    }
                    // The first half's result is this one's old dst.
                    auto interp = halves.pair(vi->attr, inst.read(Reg::v(vi->dst.code)), inst.read(Reg::v(vi->src.code)),
                                              barycentric);
                    if (!interp) return std::unexpected(unsupported(at, interp.error()));
                    push_pair(io, site, *interp, *attr);
                } else {
                    return std::unexpected(unsupported(at, "an interpolation form"));
                }
            } else if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields); v && name.starts_with("v_interp_")) {
                if (name == "v_interp_p1ll_f16") {
                } else if (name == "v_interp_p2_f16") {
                    auto attr = attribute(inst, v->src[0]);
                    if (!attr) return std::unexpected(attr.error());
                    auto read = [&](std::size_t k) -> std::optional<Value> {
                        if (k < v->src.size() && v->src[k].kind == Operand::Kind::Vector) {
                            return inst.read(Reg::v(v->src[k].code));
                        }
                        return std::nullopt;
                    };
                    auto interp = halves.pair(v->src[0], read(2), read(1), barycentric);
                    if (!interp) return std::unexpected(unsupported(at, interp.error()));
                    push_pair(io, site, *interp, *attr);
                } else {
                    return std::unexpected(unsupported(at, "an interpolation form"));
                }
            } else if (const auto* e = std::get_if<f::Exp>(&inst.fields)) {
                Target target;
                std::uint8_t t = e->target;
                if (t <= 7) {
                    target.kind = Target::Kind::Color;
                    target.index = t;
                } else if (t == 8) {
                    target.kind = Target::Kind::Depth;
                } else if (t == 9) {
                    target.kind = Target::Kind::Null;
                } else if (t >= 12 && t <= 16) {
                    target.kind = Target::Kind::Position;
                    target.index = static_cast<std::uint8_t>(t - 12);
                } else if (t == 20) {
                    target.kind = Target::Kind::Primitive;
                } else if (t == 32 && params->empty()) {
                    target.kind = Target::Kind::Unread;
                } else if (t >= 32 && t <= 63) {
                    // Bit 7: a mesh program's per-primitive output.
                    const VsOutput* o = nullptr;
                    for (const auto& x : *params) {
                        if ((x.param & 0x7F) == t - 32) {
                            o = &x;
                            break;
                        }
                    }
                    if (!o) return std::unexpected(unsupported(at, "a parameter export the stage data does not list"));
                    target.kind = (o->param & 0x80) != 0 ? Target::Kind::PrimitiveParam : Target::Kind::Param;
                    target.usage = o->usage;
                    target.row = o->row;
                } else {
                    return std::unexpected(unsupported(at, "an export target"));
                }
                Export ex;
                ex.site = site;
                ex.target = target;
                for (std::size_t k = 0; k < 4; ++k) {
                    const auto& s = e->src[k];
                    if (s && s->kind == Operand::Kind::Vector) ex.values[k] = inst.read(Reg::v(s->code));
                }
                ex.compressed = e->compr;
                ex.done = e->done;
                io.exports.push_back(ex);
            }
        }
    }
    return io;
}

} // namespace larp::shader::io
