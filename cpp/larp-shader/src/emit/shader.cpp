// A DXIL shader under construction (the Rust `emit::shader`).
#include "emit/shader.hpp"

#include <algorithm>
#include <format>

#include "emit/sites.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit {

using bitcode::Bin;
using bitcode::Cast;
namespace pred = bitcode::pred;

Shader::Shader(bool pixel_) : pixel(pixel_) {
    Ty void_ = m.void_ty();
    Ty i1 = m.int_ty(1);
    Ty i8 = m.int_ty(8);
    Ty i32 = m.int_ty(32);
    Ty f32 = m.float_ty();
    Ty i8p = m.ptr(i8);
    Ty handle = m.named_struct("dx.types.Handle", {i8p});
    Ty props = m.named_struct("dx.types.ResourceProperties", {i32, i32});
    Ty bind = m.named_struct("dx.types.ResBind", {i32, i32, i32, i8});
    Ty cbuf_ret = m.named_struct("dx.types.CBufRet.i32", {i32, i32, i32, i32});
    Ty res_ret = m.named_struct("dx.types.ResRet.f32", {f32, f32, f32, f32, i32});
    Ty main_ty = m.func_ty(void_, {});
    m.ptr(main_ty);
    main_ = m.function("main", main_ty, std::nullopt, true);
    entry = m.new_block();
    t = Types{void_, i1, i32, f32, handle, props, bind, cbuf_ret, res_ret};
}

bool Shader::flat_group() const {
    if (threads && wave_size && !mesh) {
        const auto& t3 = *threads;
        std::uint32_t wave = *wave_size;
        return wave != 0 && t3[0] % wave != 0 && (t3[0] * t3[1] * t3[2]) % wave == 0;
    }
    return false;
}

std::optional<std::array<std::uint32_t, 3>> Shader::host_threads() const {
    if (!threads) return std::nullopt;
    const auto& t3 = *threads;
    if (flat_group()) return std::array<std::uint32_t, 3>{t3[0] * t3[1] * t3[2], 1, 1};
    return t3;
}

std::expected<void, std::string_view> Shader::pair_lanes(std::uint32_t mode) {
    std::optional<std::uint32_t> group;
    if (threads && wave_size == 64u && !mesh) {
        const auto& t3 = *threads;
        std::uint32_t g = t3[0] * t3[1] * t3[2];
        if (g % 64 == 0) group = g;
    }
    if (!group) return std::unexpected("lane pairs: not a compute program of whole 64-lane waves");
    std::optional<std::tuple<V, std::uint32_t, std::uint32_t>> counter;
    if (*group > 64) {
        if (lds_dwords == 0 && !lds_) {
            lds_dwords = 1;
            counter = std::tuple{lds(), 0u, mode};
        } else {
            Ty i32t = t.i32;
            Ty arr = m.array(1, i32t);
            V g = m.global("lds_pairs", arr, 3);
            counter = std::tuple{g, 0u, mode};
        }
    }
    if (auto r = m.pair_lanes(counter); !r) return std::unexpected(r.error());
    threads = std::array<std::uint32_t, 3>{*group / 2, 1, 1};
    wave_size = 32;
    flags |= flags::WAVE_OPS;
    return {};
}

V Shader::lds() {
    if (lds_) return *lds_;
    Ty arr = m.array(lds_dwords, t.i32);
    V g = m.global("lds", arr, 3);
    lds_ = g;
    return g;
}

V Shader::op(std::size_t block, std::string_view name, Attr attr, Ty ret, std::uint32_t opcode,
             std::span<const V> args_in) {
    std::vector<V> bounded;
    std::span<const V> args = args_in;
    switch (opcode) {
    case 139:
    case 140:
    case 68:
    case 69:
    case 79:
    case 78: {
        std::size_t at = opcode == 78 ? 2 : 1;
        std::uint32_t most = (opcode == 68 || opcode == 69) ? 0x07ff'ffffu : 0x7fff'ffc0u;
        Ty i32t = t.i32;
        if (args.size() > at && m.type_of(args[at]) == i32t) {
            V last = m.i32(most);
            V v = op(block, "binary.i32", Attr::ReadNone, i32t, 40, {args[at], last});
            bounded.assign(args.begin(), args.end());
            bounded[at] = v;
            args = bounded;
        }
        break;
    }
    default: break;
    }
    std::vector<Ty> params{t.i32};
    for (V a : args) params.push_back(m.type_of(a));
    Ty fty = m.func_ty(ret, std::move(params));
    m.ptr(fty);
    V f = m.function(std::format("dx.op.{}", name), fty, attr, false);
    std::vector<V> all{m.i32(opcode)};
    all.insert(all.end(), args.begin(), args.end());
    return m.call(block, f, std::move(all));
}

V Shader::user_data_handle() {
    std::vector<V> b{m.i32(0), m.i32(0), m.i32(USER_DATA_SPACE), m.i8(2)};
    V bind = m.aggregate(t.bind, b);
    std::size_t block = entry;
    V i = m.i32(0);
    V f = m.boolean(false);
    V h = op(block, "createHandleFromBinding", Attr::ReadNone, t.handle, 217, {bind, i, f});
    return annotate(block, h, 13, UINT32_MAX);
}

namespace {
std::optional<V> found(const std::vector<std::pair<std::uint8_t, V>>& list, std::uint8_t slot) {
    for (const auto& [s, h] : list) {
        if (s == slot) return h;
    }
    return std::nullopt;
}
}  // namespace

V Shader::root_cbv_handle(std::uint8_t slot) {
    if (auto h = found(root_cbvs, slot)) return *h;
    V r = m.i32(slot);
    std::vector<V> b{r, r, m.i32(ROOT_CBV_SPACE), m.i8(2)};
    V bind = m.aggregate(t.bind, b);
    V f = m.boolean(false);
    std::size_t block = entry;
    V h = op(block, "createHandleFromBinding", Attr::ReadNone, t.handle, 217, {bind, r, f});
    h = annotate(block, h, 13, 65536);
    root_cbvs.emplace_back(slot, h);
    return h;
}

V Shader::root_srv_handle(std::uint8_t slot) {
    if (auto h = found(root_srvs, slot)) return *h;
    V r = m.i32(slot);
    std::vector<V> b{r, r, m.i32(ROOT_CBV_SPACE), m.i8(0)};
    V bind = m.aggregate(t.bind, b);
    V f = m.boolean(false);
    std::size_t block = entry;
    V h = op(block, "createHandleFromBinding", Attr::ReadNone, t.handle, 217, {bind, r, f});
    h = annotate(block, h, 11, 0);
    flags |= flags::RAW_BUFFERS;
    root_srvs.emplace_back(slot, h);
    return h;
}

V Shader::rtas_handle(std::uint8_t slot) {
    if (auto h = found(root_srvs, slot)) return *h;
    V r = m.i32(slot);
    std::vector<V> b{r, r, m.i32(ROOT_CBV_SPACE), m.i8(0)};
    V bind = m.aggregate(t.bind, b);
    V f = m.boolean(false);
    std::size_t block = entry;
    V h = op(block, "createHandleFromBinding", Attr::ReadNone, t.handle, 217, {bind, r, f});
    h = annotate(block, h, 16, 0);
    flags |= flags::RAW_BUFFERS | flags::RAYTRACING_TIER_1_1;
    root_srvs.emplace_back(slot, h);
    return h;
}

V Shader::root_uav_handle(std::uint8_t slot) {
    if (auto h = found(root_uavs, slot)) return *h;
    V r = m.i32(slot);
    std::vector<V> b{r, r, m.i32(ROOT_CBV_SPACE), m.i8(1)};
    V bind = m.aggregate(t.bind, b);
    V f = m.boolean(false);
    std::size_t block = entry;
    V h = op(block, "createHandleFromBinding", Attr::ReadNone, t.handle, 217, {bind, r, f});
    h = annotate(block, h, 11 | 0x1000, 0);
    flags |= flags::RAW_BUFFERS;
    root_uavs.emplace_back(slot, h);
    return h;
}

V Shader::sampler_handle(std::size_t block, std::uint32_t n) {
    std::vector<V> b{m.i32(n), m.i32(n), m.i32(SAMPLER_SPACE), m.i8(3)};
    V bind = m.aggregate(t.bind, b);
    V i = m.i32(n);
    V f = m.boolean(false);
    V h = op(block, "createHandleFromBinding", Attr::ReadNone, t.handle, 217, {bind, i, f});
    std::uint32_t cmp = (cmp_samplers >> n & 1) != 0 ? 0x8000 : 0;
    return annotate(block, h, 14 | cmp, 0);
}

V Shader::annotate(std::size_t block, V h, std::uint32_t props0, std::uint32_t props1) {
    std::vector<V> p{m.i32(props0), m.i32(props1)};
    V pa = m.aggregate(t.props, p);
    return op(block, "annotateHandle", Attr::ReadNone, t.handle, 216, {h, pa});
}

V Shader::heap_handle(std::size_t block, V index, bool sampler, bool nonuniform,
                      std::pair<std::uint32_t, std::uint32_t> props) {
    nonuniform = nonuniform || (!index.is_const() && heap_nonuniform_here());
    if (heap_first_lane() && pixel && !nonuniform && !index.is_const() && !in_lane_pairs()) {
        flags |= flags::WAVE_OPS;
        Ty i32t = t.i32;
        index = op(block, "waveReadLaneFirst.i32", Attr::NoUnwind, i32t, 118, {index});
    }
    std::uint32_t limit = view_heap_limit();
    if (!sampler && limit != 0) {
        V null = m.i32(limit);
        Ty i32t = t.i32;
        index = op(block, "binary.i32", Attr::ReadNone, i32t, 40, {index, null});
    } else if (sampler) {
        V last = m.i32(2047);
        Ty i32t = t.i32;
        index = op(block, "binary.i32", Attr::ReadNone, i32t, 40, {index, last});
    }
    flags |= sampler ? flags::SAMPLER_HEAP : flags::RESOURCE_HEAP;
    V s = m.boolean(sampler);
    V n = m.boolean(nonuniform);
    V h = op(block, "createHandleFromHeap", Attr::ReadNone, t.handle, 218, {index, s, n});
    std::uint32_t props0 = props.first;
    if (ordered_views && (props.first & 0x1000) != 0) {
        flags |= flags::ROVS;
        props0 = props.first | 0x2000;
    }
    return annotate(block, h, props0, props.second);
}

void Shader::report_loop(std::size_t block, std::uint64_t hash, std::uint32_t offset) {
    auto [entry_, d] = loop_report_entry(hash, offset);
    V slot = m.i32(loop_report_slot());
    V s = m.boolean(false);
    V n = m.boolean(false);
    V h = op(block, "createHandleFromHeap", Attr::ReadNone, t.handle, 218, {slot, s, n});
    h = annotate(block, h, 11 | 0x1000, 0);
    flags |= flags::RESOURCE_HEAP | flags::RAW_BUFFERS;
    V at = m.i32(entry_ * 16);
    V undef = m.undef(t.i32);
    V d0 = m.i32(d[0]);
    V d1 = m.i32(d[1]);
    V d2 = m.i32(d[2]);
    V d3 = m.i32(d[3]);
    V all = m.i8(15);
    V align = m.i32(4);
    Ty void_ = t.void_;
    op(block, "rawBufferStore.i32", Attr::NoUnwind, void_, 140, {h, at, undef, d0, d1, d2, d3, all, align});
}

void Shader::kill_by_quad_mask(std::size_t block, std::size_t position, V mask) {
    inputs[position].usage |= 0b11;
    V one = m.i32(1);
    auto parity = [&](std::uint8_t col) {
        std::vector<V> args{m.i32(static_cast<std::uint32_t>(position)), m.i32(0), m.i8(col), m.undef(t.i32)};
        V f = op(block, "loadInput.f32", Attr::ReadNone, t.f32, 4, args);
        V i = m.cast(block, Cast::FpToUi, f, t.i32);
        return m.bin(block, Bin::And, i, one);
    };
    V x = parity(0);
    V y = parity(1);
    y = m.bin(block, Bin::Shl, y, one);
    V bit = m.bin(block, Bin::Or, x, y);
    V shifted = m.bin(block, Bin::LShr, mask, bit);
    V keep = m.bin(block, Bin::And, shifted, one);
    V zero = m.i32(0);
    V kill = m.cmp(block, pred::EQ, keep, zero);
    op(block, "discard", Attr::NoUnwind, t.void_, 82, {kill});
}

void Shader::fix_user_data_size(std::uint32_t size) {
    std::vector<V> o{m.i32(13), m.i32(UINT32_MAX)};
    V old = m.aggregate(t.props, o);
    std::vector<V> n{m.i32(13), m.i32(size)};
    V fresh = m.aggregate(t.props, n);
    m.replace_const(old, fresh);
}

std::optional<Md> Shader::signature_md(const std::vector<SigElement>& elements) {
    if (elements.empty()) return std::nullopt;
    std::vector<std::optional<Md>> list;
    auto c32 = [&](std::uint32_t v) -> std::optional<Md> {
        V c = m.i32(v);
        return m.md_value(c);
    };
    auto c8 = [&](std::uint8_t v) -> std::optional<Md> {
        V c = m.i8(v);
        return m.md_value(c);
    };
    for (std::size_t id = 0; id < elements.size(); ++id) {
        const SigElement& e = elements[id];
        auto idx = c32(e.index);
        std::optional<Md> indices = m.md_node({idx});
        std::optional<Md> usage;
        if (e.usage != 0) {
            auto tag = c32(3);
            auto mk = c32(e.usage);
            usage = m.md_node({tag, mk});
        }
        std::vector<std::optional<Md>> ops{
            c32(static_cast<std::uint32_t>(id)),
            m.md_str(e.name),
            c8(e.comp),
            c8(e.kind),
            indices,
            c8(e.interp),
            c32(1),
            c8(e.cols),
            c32(e.row.value_or(UINT32_MAX)),
            c8(e.row ? e.col : std::uint8_t{0xff}),
            usage,
        };
        list.emplace_back(m.md_node(std::move(ops)));
    }
    return m.md_node(std::move(list));
}

std::vector<std::uint8_t> Shader::finish() && {
    std::uint32_t ud_size = (user_data * 4 + 15) / 16 * 16;
    fix_user_data_size(ud_size);
    std::uint32_t passes = shader_opt() & bitcode::opt::MODULE;
    if (passes != 0) {
        m.optimise(passes);
        bitcode::Usage used = m.usage();
        const std::pair<std::uint64_t, bool> checks[] = {
            {flags::WAVE_OPS, used.wave_ops},
            {flags::INT64, used.int64},
            {flags::TYPED_UAV_LOADS, used.typed_uav_loads},
            {flags::RESOURCE_HEAP, used.heap_views},
            {flags::SAMPLER_HEAP, used.heap_samplers},
            {flags::ATOMIC_TYPED64 | flags::ATOMIC_HEAP64, used.atomic64},
        };
        for (const auto& [flag, u] : checks) {
            if (!u) flags &= ~flag;
        }
    }
    std::optional<Md> resources;
    std::vector<container::Binding> bindings;
    auto i32c = [&](std::uint32_t v) {
        V c = m.i32(v);
        return m.md_value(c);
    };
    if (user_data > 0 || samplers > 0 || !root_cbvs.empty() || !root_srvs.empty() || !root_uavs.empty()) {
        Md empty = m.md_str("");
        std::optional<Md> cbvs;
        std::vector<std::optional<Md>> cbv_list;
        if (user_data > 0) {
            Ty arr = m.array((user_data + 3) / 4 * 4, t.i32);
            Ty ty = m.named_struct("UserData", {arr});
            Ty p = m.ptr(ty);
            V u = m.undef(p);
            std::vector<std::optional<Md>> ops{
                i32c(0), m.md_value(u), empty, i32c(USER_DATA_SPACE), i32c(0), i32c(1), i32c(ud_size), std::nullopt,
            };
            cbv_list.emplace_back(m.md_node(std::move(ops)));
            bindings.push_back(container::Binding{2, USER_DATA_SPACE, 0, 13});
        }
        Ty blob = m.array(16384, t.i32);
        Ty ty = m.named_struct("RootCbv", {blob});
        Ty p = m.ptr(ty);
        V u = m.undef(p);
        for (auto [slot, h] : std::vector(root_cbvs)) {
            std::vector<std::optional<Md>> ops{
                i32c(static_cast<std::uint32_t>(cbv_list.size())),
                m.md_value(u),
                empty,
                i32c(ROOT_CBV_SPACE),
                i32c(slot),
                i32c(1),
                i32c(65536),
                std::nullopt,
            };
            cbv_list.emplace_back(m.md_node(std::move(ops)));
            bindings.push_back(container::Binding{2, ROOT_CBV_SPACE, slot, 13});
        }
        if (!cbv_list.empty()) cbvs = m.md_node(std::move(cbv_list));
        std::optional<Md> srvs;
        if (!root_srvs.empty()) {
            Ty sty = m.named_struct("struct.ByteAddressBuffer", {t.i32});
            Ty sp = m.ptr(sty);
            V su = m.undef(sp);
            std::vector<std::optional<Md>> list;
            auto copy = root_srvs;
            for (std::size_t n = 0; n < copy.size(); ++n) {
                std::uint8_t slot = copy[n].first;
                bool rtas = sites::is_rtas_slot(slot);
                V uu = su;
                std::uint32_t shape = 11;
                std::optional<Md> extra;
                if (rtas) {
                    Ty rty = m.named_struct("struct.RaytracingAccelerationStructure", {t.i32});
                    Ty rp = m.ptr(rty);
                    std::vector<std::optional<Md>> ex{i32c(0), i32c(4)};
                    uu = m.undef(rp);
                    shape = 16;
                    extra = m.md_node(std::move(ex));
                }
                std::vector<std::optional<Md>> ops{
                    i32c(static_cast<std::uint32_t>(n)),
                    m.md_value(uu),
                    empty,
                    i32c(ROOT_CBV_SPACE),
                    i32c(slot),
                    i32c(1),
                    i32c(shape),
                    i32c(0),
                    extra,
                };
                list.emplace_back(m.md_node(std::move(ops)));
                bindings.push_back(container::Binding{4, ROOT_CBV_SPACE, slot, shape});
            }
            srvs = m.md_node(std::move(list));
        }
        std::optional<Md> uavs;
        if (!root_uavs.empty()) {
            Ty uty = m.named_struct("struct.RWByteAddressBuffer", {t.i32});
            Ty up = m.ptr(uty);
            V uu = m.undef(up);
            V nob = m.boolean(false);
            Md no = m.md_value(nob);
            std::vector<std::optional<Md>> list;
            auto copy = root_uavs;
            for (std::size_t n = 0; n < copy.size(); ++n) {
                std::uint8_t slot = copy[n].first;
                std::vector<std::optional<Md>> ops{
                    i32c(static_cast<std::uint32_t>(n)),
                    m.md_value(uu),
                    empty,
                    i32c(ROOT_CBV_SPACE),
                    i32c(slot),
                    i32c(1),
                    i32c(11),
                    no,
                    no,
                    no,
                    std::nullopt,
                };
                list.emplace_back(m.md_node(std::move(ops)));
                bindings.push_back(container::Binding{7, ROOT_CBV_SPACE, slot, 11});
            }
            uavs = m.md_node(std::move(list));
        }
        std::optional<Md> samp;
        if (samplers > 0) {
            Ty sty = m.named_struct("struct.SamplerState", {t.i32});
            Ty sp = m.ptr(sty);
            V su = m.undef(sp);
            std::vector<std::optional<Md>> list;
            for (std::uint32_t n = 0; n < samplers; ++n) {
                auto kind = static_cast<std::uint32_t>(cmp_samplers >> n & 1);
                std::vector<std::optional<Md>> ops{
                    i32c(n), m.md_value(su), empty, i32c(SAMPLER_SPACE), i32c(n), i32c(1), i32c(kind), std::nullopt,
                };
                list.emplace_back(m.md_node(std::move(ops)));
                bindings.push_back(container::Binding{1, SAMPLER_SPACE, n, 14});
            }
            samp = m.md_node(std::move(list));
        }
        resources = m.md_node({srvs, uavs, cbvs, samp});
        auto rank = [](const container::Binding& b) {
            switch (b.kind) {
            case 2: return 0;
            case 1: return 1;
            case 7: return 3;
            default: return 2;
            }
        };
        std::stable_sort(bindings.begin(), bindings.end(),
                         [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
    }
    if (resources) m.named_md("dx.resources", {*resources});

    bool graphics = !threads || mesh;
    if (graphics) {
        auto scalars = [](const std::vector<SigElement>& els) {
            std::uint32_t mx = 0;
            for (const SigElement& e : els) {
                if (e.row) mx = std::max(mx, *e.row * 4 + static_cast<std::uint32_t>(static_cast<std::uint8_t>(e.col + e.cols)));
            }
            return mx;
        };
        std::uint32_t ni = scalars(inputs), no = scalars(outputs);
        std::vector<std::uint32_t> view{ni, no};
        if (mesh) view.push_back(scalars(prims));
        for (std::uint32_t i = 0; i < ni; ++i) {
            for (std::uint32_t k = 0; k < (no + 31) / 32; ++k) {
                std::uint32_t bits = std::min(no - 32 * k, 32u);
                view.push_back(bits == 32 ? UINT32_MAX : (1u << bits) - 1);
            }
        }
        if (geometry) view.insert(view.end(), {0, 0, 0});
        Ty arr = m.array(static_cast<std::uint32_t>(view.size()), t.i32);
        std::vector<V> elems;
        for (std::uint32_t v : view) elems.push_back(m.i32(v));
        V a = m.aggregate(arr, elems);
        Md am = m.md_value(a);
        Md view_node = m.md_node({am});
        m.named_md("dx.viewIdState", {view_node});
    }

    std::optional<Md> sigs;
    if (graphics) {
        auto ins = signature_md(inputs);
        auto outs = signature_md(outputs);
        auto pr = signature_md(prims);
        sigs = m.md_node({ins, outs, pr});
    }
    if (pixel && std::any_of(outputs.begin(), outputs.end(), [](const SigElement& o) { return o.kind == 20; })) {
        flags |= flags::STENCIL_REF;
    }
    std::vector<Md> props;
    if (flags != 0) {
        props.push_back(i32c(0));
        Ty i64t = m.int_ty(64);
        V f = m.int_const(i64t, static_cast<std::int64_t>(flags));
        props.push_back(m.md_value(f));
    }
    if (geometry) {
        props.push_back(i32c(1));
        std::vector<std::optional<Md>> state;
        for (std::uint32_t n : {3u, geometry->max_vertices, 1u, 5u, 1u}) state.emplace_back(i32c(n));
        props.push_back(m.md_node(std::move(state)));
    }
    if (auto ht = host_threads()) {
        std::vector<std::optional<Md>> tl;
        for (std::uint32_t n : *ht) tl.emplace_back(i32c(n));
        Md tn = m.md_node(std::move(tl));
        if (mesh) {
            props.push_back(i32c(9));
            std::vector<std::optional<Md>> node{tn};
            for (std::uint32_t n : {mesh->max_vertices, mesh->max_primitives, std::uint32_t{mesh->topology}, 0u}) {
                node.emplace_back(i32c(n));
            }
            props.push_back(m.md_node(std::move(node)));
        } else {
            props.push_back(i32c(4));
            props.push_back(tn);
        }
    }
    if (wave_size) {
        props.push_back(i32c(11));
        std::optional<Md> n = i32c(*wave_size);
        props.push_back(m.md_node({n}));
    }
    std::optional<Md> props_node;
    if (!props.empty()) {
        std::vector<std::optional<Md>> ps(props.begin(), props.end());
        props_node = m.md_node(std::move(ps));
    }
    Md mainv = m.md_value(main_);
    Md name = m.md_str("main");
    Md entry_node = m.md_node({mainv, name, sigs, resources, props_node});

    Md ident = m.md_str("larp");
    Md ident_node = m.md_node({ident});
    m.named_md("llvm.ident", {ident_node});
    Md one = i32c(1);
    Md six = i32c(6);
    Md version = m.md_node({one, six});
    m.named_md("dx.version", {version});
    m.named_md("dx.valver", {version});
    std::string_view kind_name;
    std::uint32_t kind = 0;
    if (mesh) {
        kind_name = "ms";
        kind = 13;
    } else if (geometry) {
        kind_name = "gs";
        kind = 2;
    } else if (threads) {
        kind_name = "cs";
        kind = 5;
    } else if (pixel) {
        kind_name = "ps";
        kind = 0;
    } else {
        kind_name = "vs";
        kind = 1;
    }
    Md sm_name = m.md_str(kind_name);
    Md sm = m.md_node({sm_name, six, six});
    m.named_md("dx.shaderModel", {sm});
    m.named_md("dx.entryPoints", {entry_node});

    if (kind == 0 && defer_pixel_discards()) m.unify_pixel_discards();
    m.single_latches();
    std::vector<std::uint8_t> bc = m.write();
    std::vector<std::uint8_t> dxil;
    dxil.reserve(24 + bc.size());
    auto put32 = [](std::vector<std::uint8_t>& out, std::uint32_t v) {
        for (int k = 0; k < 4; ++k) out.push_back(static_cast<std::uint8_t>(v >> (8 * k)));
    };
    put32(dxil, kind << 16 | 0x66);
    put32(dxil, static_cast<std::uint32_t>((24 + bc.size()) / 4));
    dxil.insert(dxil.end(), {'D', 'X', 'I', 'L'});
    put32(dxil, 0x106);
    put32(dxil, 16);
    put32(dxil, static_cast<std::uint32_t>(bc.size()));
    dxil.insert(dxil.end(), bc.begin(), bc.end());

    std::uint64_t features = 0;
    const std::pair<std::uint64_t, std::uint64_t> feature_bits[] = {
        {flags::DOUBLES, 0x1},           {flags::STENCIL_REF, 0x200},       {flags::TYPED_UAV_LOADS, 0x800},
        {flags::ROVS, 0x1000},           {flags::WAVE_OPS, 0x4000},         {flags::INT64, 0x8000},
        {flags::BARYCENTRICS, 0x2'0000}, {flags::RESOURCE_HEAP, 0x200'0000}, {flags::SAMPLER_HEAP, 0x400'0000},
        {flags::ATOMIC_TYPED64, 0x40'0000}, {flags::ATOMIC_HEAP64, 0x1000'0000}, {flags::RAYTRACING_TIER_1_1, 0x10'0000},
    };
    for (const auto& [flag, bit] : feature_bits) {
        if ((flags & flag) != 0) features |= bit;
    }
    std::vector<std::uint8_t> sfi0;
    for (int k = 0; k < 8; ++k) sfi0.push_back(static_cast<std::uint8_t>(features >> (8 * k)));
    auto isg1 = container::signature(inputs, true);
    auto osg1 = container::signature(outputs, false);
    bool flag = pixel ? std::any_of(outputs.begin(), outputs.end(), [](const SigElement& o) { return o.kind >= 17 && o.kind <= 19; })
                      : std::any_of(outputs.begin(), outputs.end(), [](const SigElement& o) { return o.kind == 3; });
    container::Psv pv;
    pv.stage = static_cast<std::uint8_t>(kind);
    pv.flag = flag && !threads;
    pv.inputs = inputs;
    pv.outputs = outputs;
    pv.prims = prims;
    if (mesh) pv.mesh = std::pair{*mesh, lds_dwords * 4};
    if (geometry) pv.geometry = geometry->max_vertices;
    pv.bindings = bindings;
    pv.threads = host_threads().value_or(std::array<std::uint32_t, 3>{});
    pv.wave_size = wave_size;
    auto psv0 = container::psv(pv);
    std::vector<std::uint8_t> hash(20, 0);
    auto psg1 = container::signature(prims, false);
    std::vector<container::Part> parts{
        {{'S', 'F', 'I', '0'}, sfi0}, {{'I', 'S', 'G', '1'}, isg1}, {{'O', 'S', 'G', '1'}, osg1}};
    if (mesh) parts.push_back({{'P', 'S', 'G', '1'}, psg1});
    parts.push_back({{'P', 'S', 'V', '0'}, psv0});
    parts.push_back({{'H', 'A', 'S', 'H'}, hash});
    parts.push_back({{'D', 'X', 'I', 'L'}, dxil});
    return container::build(parts);
}

}  // namespace larp::shader::emit
