// Lower: exports (exp) and mesh indices.
#include <algorithm>
#include <set>
#include <string>

#include "emit/lower.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

using io::Target;

namespace {
std::uint32_t corner_index_mask() { return mesh_edge_flags() ? 0x1FF : 0x3FF; }
}  // namespace

R<void> Lower::export_(std::size_t b, std::size_t i) {
    auto ef = exports.find(Site{b, i});
    if (ef == exports.end()) return fail("an export I/O raising did not see");
    const Export& e = *ef->second;
    if (e.compressed) return fail("a compressed export");
    if (alloc_region.contains(b)) {
        if (e.target.kind == Target::Kind::Primitive && mesh_counts) {
            const std::uint32_t base = mesh_counts->second;
            V lds = s.lds();
            const std::size_t c = cur;
            V one = s.m.i32(1);
            V flag = s.m.i32(base + 1);
            flag = s.m.element(c, lds, flag);
            s.m.store(c, flag, one);
        }
        return {};
    }
    LTRY(guard, this->guard(b, i));
    const bool mesh = s.mesh.has_value();
    const std::size_t c = cur;
    if (guard && !mesh) {
        auto before_done = [&] {
            for (std::size_t k = i + 1; k < x->p->blocks[b].insts.size(); ++k) {
                auto d = exports.find(Site{b, k});
                if (d != exports.end() && d->second->done && x->st->guards[b][k] == x->st->guards[b][i]) return true;
            }
            return false;
        };
        if (!(s.pixel && (e.done || before_done()))) return fail("a conditional export");
        V t = s.m.boolean(true);
        V kill = s.m.bin(c, Bin::Xor, *guard, t);
        s.op(c, "discard", Attr::NoUnwind, s.t.void_, 82, std::array{kill});
    }
    if (mesh && e.target.kind == Target::Kind::Primitive) return emit_indices(e, guard);
    auto param_row = [&](Usage usage, std::uint8_t row) -> std::optional<std::uint8_t> {
        if (usage.raw == 0 && mesh) return unnamed_row();
        return row;
    };
    struct Store {
        std::size_t id;
        std::uint8_t col;
        Value value;
        std::optional<bool> half;
    };
    std::vector<Store> stores;
    const bool primitive = e.target.kind == Target::Kind::PrimitiveParam;
    std::vector<SigElement>& outputs = primitive ? s.prims : s.outputs;
    auto by_kind = [&](std::uint8_t kind) -> std::optional<std::size_t> {
        for (std::size_t k = 0; k < outputs.size(); ++k) {
            if (outputs[k].kind == kind) return k;
        }
        return std::nullopt;
    };
    std::optional<std::pair<std::uint8_t, std::pair<bool, std::optional<std::uint8_t>>>> halves;
    if (e.target.kind == Target::Kind::Param) {
        if (auto r = param_row(e.target.usage, e.target.row)) {
            auto h = half_outputs_.find(*r);
            if (h != half_outputs_.end()) halves = std::pair{*r, h->second};
        }
    }
    if (halves) {
        const std::uint8_t row = halves->first;
        const bool pack2 = halves->second.first;
        std::vector<std::pair<std::uint8_t, std::optional<std::uint8_t>>> packs;
        for (const auto& [r, h] : half_outputs_) {
            if (h.first) packs.emplace_back(r, h.second);
        }
        std::ranges::sort(packs);
        for (std::uint8_t ch = 0; ch < 4; ++ch) {
            const auto& value = e.values[ch];
            if (!value) continue;
            for (bool high : {false, true}) {
                const std::uint8_t h = static_cast<std::uint8_t>(2 * ch + (high ? 1 : 0));
                std::optional<std::pair<std::uint8_t, std::uint8_t>> srcp;
                if (pack2) srcp = packed_half(outputs, packs, row, h);
                else if (!high) srcp = std::pair{row, ch};
                if (!srcp) continue;
                for (std::size_t id = 0; id < outputs.size(); ++id) {
                    const auto& o = outputs[id];
                    if (o.row == std::uint32_t{srcp->first} && srcp->second >= o.col && srcp->second < o.col + o.cols) {
                        stores.push_back({id, static_cast<std::uint8_t>(srcp->second - o.col), *value, high});
                        break;
                    }
                }
            }
        }
    }
    for (std::uint8_t ch = 0; ch < 4; ++ch) {
        const auto& value = e.values[ch];
        if (!value) continue;
        if (halves) break;
        std::optional<std::pair<std::size_t, std::uint8_t>> found;
        auto with = [&](std::optional<std::size_t> id, std::uint8_t col) {
            if (id) found = std::pair{*id, col};
        };
        switch (e.target.kind) {
        case Target::Kind::Color:
            for (std::size_t k = 0; k < outputs.size(); ++k) {
                if (outputs[k].kind == 16 && outputs[k].row == std::uint32_t{e.target.index}) {
                    found = std::pair{k, ch};
                    break;
                }
            }
            break;
        case Target::Kind::Depth:
            if (ch == 0) {
                auto id = by_kind(17);
                if (!id) id = by_kind(18);
                if (!id) id = by_kind(19);
                with(id, 0);
            } else if (ch == 1) {
                with(by_kind(20), 0);
            } else if (ch == 2) {
                with(by_kind(14), 0);
            }
            break;
        case Target::Kind::Param:
        case Target::Kind::PrimitiveParam: {
            auto row = param_row(e.target.usage, e.target.row);
            for (std::size_t k = 0; k < outputs.size(); ++k) {
                const auto& o = outputs[k];
                if (row && o.row == std::uint32_t{*row} && ch >= o.col && ch < o.col + o.cols) {
                    found = std::pair{k, static_cast<std::uint8_t>(ch - o.col)};
                    break;
                }
            }
            break;
        }
        case Target::Kind::Null:
        case Target::Kind::Unread: break;
        case Target::Kind::Position: {
            const std::uint8_t n = e.target.index;
            if (n == 0) {
                with(by_kind(3), ch);
            } else if (n <= 2) {
                if (std::ranges::any_of(outputs, [](const SigElement& o) { return o.kind == 4 || o.kind == 5; })) {
                    return fail("render-target or viewport index exports");
                }
                std::vector<std::size_t> dists;
                for (std::size_t k = 0; k < outputs.size(); ++k) {
                    if (outputs[k].kind == 6 || outputs[k].kind == 7) dists.push_back(k);
                }
                std::ranges::stable_sort(dists, [&](std::size_t a, std::size_t bb) {
                    return std::pair{outputs[a].kind, outputs[a].index} < std::pair{outputs[bb].kind, outputs[bb].index};
                });
                std::vector<std::pair<std::size_t, std::uint8_t>> flat;
                for (std::size_t d : dists) {
                    for (std::uint8_t cc = 0; cc < outputs[d].cols; ++cc) flat.emplace_back(d, cc);
                }
                const std::size_t k = std::size_t{static_cast<std::uint8_t>(n - 1)} * 4 + ch;
                if (k < flat.size()) found = flat[k];
            } else {
                return fail("clip, cull or point-size exports");
            }
            break;
        }
        case Target::Kind::Primitive: return fail("a primitive export");
        }
        if (found) stores.push_back({found->first, found->second, *value, std::nullopt});
    }
    for (const Store& st : stores) {
        if (!st.half && outputs[st.id].half) return fail("a 16-bit output the stage data does not mark");
    }
    std::optional<std::pair<std::size_t, std::size_t>> at;
    if (mesh) {
        V flat = mesh_thread();
        std::uint32_t limit = 0;
        if (s.mesh) limit = primitive ? s.mesh->max_primitives : s.mesh->max_vertices;
        const std::uint32_t threads = s.threads ? (*s.threads)[0] : UINT32_MAX;
        std::optional<V> mesh_guard = guard;
        if (limit > 0 && threads > limit) {
            V lim = s.m.i32(limit);
            V in_bounds = s.m.cmp(cur, pred::IULT, flat, lim);
            mesh_guard = guard ? s.m.bin(cur, Bin::And, *guard, in_bounds) : in_bounds;
        }
        at = begin_guarded(mesh_guard);
    }
    std::string_view name;
    std::uint32_t opcode;
    if (!mesh) name = "storeOutput", opcode = 5;
    else if (!primitive) name = "storeVertexOutput", opcode = 171;
    else name = "storePrimitiveOutput", opcode = 172;
    for (const Store& st : stores) {
        LTRY(x0, i32_of(st.value));
        V xv = x0;
        if (st.half) {
            const std::size_t cc = cur;
            if (*st.half) {
                V k16 = s.m.i32(16);
                xv = s.m.bin(cc, Bin::LShr, xv, k16);
            }
            Ty f32t = s.t.f32;
            V f = s.op(cc, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{xv});
            xv = as_int(f);
        }
        SigElement& el = (primitive ? s.prims : s.outputs)[st.id];
        el.usage |= static_cast<std::uint8_t>(1u << st.col);
        std::string_view suffix = ".i32";
        if (el.comp == 9) {
            suffix = ".f32";
            if (st.half) {
                xv = as_float(xv);
            } else {
                auto fl = floats.find(st.value);
                xv = fl != floats.end() ? fl->second : as_float(xv);
            }
        }
        std::vector<V> args{s.m.i32(static_cast<std::uint32_t>(st.id))};
        args.push_back(s.m.i32(0));
        args.push_back(s.m.i8(st.col));
        args.push_back(xv);
        if (mesh) args.push_back(mesh_thread());
        Ty voidt = s.t.void_;
        s.op(cur, std::string(name) + std::string(suffix), Attr::NoUnwind, voidt, opcode, args);
    }
    end_guarded(at, {});
    return {};
}

R<void> Lower::emit_indices(const Export& e, std::optional<V> guard) {
    if (!e.values[0]) return fail("a primitive export without its indices");
    LTRY(xv, i32_of(*e.values[0]));
    V flat = mesh_thread();
    if (s.mesh) {
        const std::uint32_t threads = s.threads ? (*s.threads)[0] : UINT32_MAX;
        if (threads > s.mesh->max_primitives) {
            V p = s.m.i32(s.mesh->max_primitives);
            V in_bounds = s.m.cmp(cur, pred::IULT, flat, p);
            guard = guard ? s.m.bin(cur, Bin::And, *guard, in_bounds) : in_bounds;
        }
    }
    auto at = begin_guarded(guard);
    const std::size_t c = cur;
    V z = s.m.i32(0);
    V culled = s.m.cmp(c, pred::SLT, xv, z);
    std::optional<std::uint32_t> written;
    if (s.mesh) written = std::min(s.mesh->max_vertices, s.threads ? (*s.threads)[0] : UINT32_MAX);
    std::array<V, 3> indices{z, z, z};
    for (std::uint32_t k = 0; k < 3; ++k) {
        V shift = s.m.i32(10 * k);
        V mask = s.m.i32(corner_index_mask());
        V iv = s.m.bin(c, Bin::LShr, xv, shift);
        iv = s.m.bin(c, Bin::And, iv, mask);
        if (written) {
            V n = s.m.i32(*written);
            V past = s.m.cmp(c, pred::IUGE, iv, n);
            culled = s.m.bin(c, Bin::Or, culled, past);
        }
        indices[k] = iv;
    }
    std::vector<V> args{flat};
    for (V iv : indices) args.push_back(s.m.select(c, culled, z, iv));
    Ty voidt = s.t.void_;
    s.op(c, "emitIndices", Attr::NoUnwind, voidt, 169, args);
    end_guarded(at, {});
    return {};
}

std::optional<std::uint8_t> Lower::unnamed_row() const {
    const auto* ms = std::get_if<MeshIo>(&x->native->io);
    if (!ms) return std::nullopt;
    auto named = [&](std::uint32_t r) {
        return std::ranges::any_of(ms->outputs, [&](const VsOutput& o) {
            return (o.param & 0x80) == 0 && o.usage.raw != 0 && std::uint32_t{o.row} == r;
        });
    };
    std::set<std::uint32_t> free;
    for (const auto& o : s.outputs) {
        if (o.kind == 0 && o.row && !named(*o.row)) free.insert(*o.row);
    }
    if (free.size() == 1 && *free.begin() <= 0xFF) return static_cast<std::uint8_t>(*free.begin());
    return std::nullopt;
}

}  // namespace larp::shader::emit::lower
