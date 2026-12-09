// The geometry shader that completes the console's rectangle lists (the Rust
// `emit::rect`; see it for how the fourth corner is found and why).
#include <algorithm>
#include <array>

#include "emit/shader.hpp"
#include "emit/signature.hpp"

namespace larp::shader::emit {

namespace {

using bitcode::Bin;
using bitcode::Term;
namespace pred = bitcode::pred;

// Vertices emitted per rectangle: two triangles.
constexpr std::uint32_t VERTICES = 6;
// The scalars a geometry shader may emit per invocation.
constexpr std::uint32_t MAX_SCALARS = 1024;

V load(Shader& s, std::size_t id, std::uint8_t col, std::uint32_t vertex) {
    bool is_float = s.inputs[id].comp == 9;
    std::string_view name = is_float ? "loadInput.f32" : "loadInput.i32";
    Ty ty = is_float ? s.t.f32 : s.t.i32;
    std::vector<V> args{s.m.i32(static_cast<std::uint32_t>(id)), s.m.i32(0), s.m.i8(col), s.m.i32(vertex)};
    return s.op(s.entry, name, Attr::ReadNone, ty, 4, args);
}

V same(Shader& s, V a, V b) { return s.m.cmp(s.entry, pred::OEQ, a, b); }
V both(Shader& s, V a, V b) { return s.m.bin(s.entry, Bin::And, a, b); }
V either(Shader& s, V a, V b) { return s.m.bin(s.entry, Bin::Or, a, b); }
V not_(Shader& s, V a) {
    std::size_t entry = s.entry;
    V on = s.m.boolean(true);
    return s.m.bin(entry, Bin::Xor, a, on);
}

Result<std::vector<std::uint8_t>> build(std::vector<SigElement> outputs, const std::vector<SigElement>& ps_inputs) {
    auto unsupported = [](std::string_view what) { return std::unexpected(ShaderError::unsupported(0, what)); };
    for (const SigElement& e : outputs) {
        if (!e.row) return unsupported("a rectangle list output without a register");
    }
    std::optional<std::size_t> position;
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        const SigElement& e = outputs[i];
        if (e.kind == 3 && e.comp == 9 && e.cols == 4) {
            position = i;
            break;
        }
    }
    if (!position) return unsupported("a rectangle list without a four-component position");
    for (SigElement& e : outputs) {
        if (e.kind == 3) {
            e.interp = 4;
        } else if ((e.kind == 0 || e.kind == 6 || e.kind == 7) && e.comp == 9) {
            e.interp = 2;
        } else if (e.kind == 0) {
            e.interp = 1;
        } else {
            e.interp = 0;
        }
        e.usage = static_cast<std::uint8_t>((1u << e.cols) - 1);
    }
    Shader s(false);
    s.geometry = Geometry{VERTICES};
    s.inputs = outputs;
    const SigElement* wanted = nullptr;
    for (const SigElement& e : ps_inputs) {
        if (e.kind == 10 && e.row) {
            wanted = &e;
            break;
        }
    }
    if (wanted && std::any_of(outputs.begin(), outputs.end(), [](const SigElement& o) { return o.kind == 10; })) {
        wanted = nullptr;
    }
    std::optional<std::size_t> primitive;
    if (wanted) {
        const SigElement& e = *wanted;
        bool clash = std::any_of(outputs.begin(), outputs.end(), [&](const SigElement& o) {
            bool overlap = o.col < e.col + e.cols && e.col < o.col + o.cols;
            return o.row == e.row && (o.interp != 1 || overlap);
        });
        if (clash) return unsupported("a rectangle list whose primitive id shares a register with a vertex output");
        SigElement p = e;
        p.interp = 1;
        p.usage = static_cast<std::uint8_t>((1u << e.cols) - 1);
        outputs.push_back(std::move(p));
        primitive = outputs.size() - 1;
    }
    std::uint32_t scalars = 0;
    for (const SigElement& e : outputs) scalars += e.cols;
    if (scalars * VERTICES > MAX_SCALARS) {
        return unsupported("a rectangle list with more output components than a geometry shader emits");
    }
    s.outputs = std::move(outputs);
    std::size_t b = s.entry;

    std::vector<std::vector<std::array<V, 3>>> corners;
    for (std::size_t id = 0; id < s.inputs.size(); ++id) {
        std::vector<std::array<V, 3>> columns;
        for (std::uint8_t col = 0; col < s.inputs[id].cols; ++col) {
            std::array<V, 3> c;
            for (std::uint32_t vertex = 0; vertex < 3; ++vertex) c[vertex] = load(s, id, col, vertex);
            columns.push_back(c);
        }
        corners.push_back(std::move(columns));
    }

    auto x = corners[*position][0], y = corners[*position][1], w = corners[*position][3];
    V zero = s.m.f32(0);
    V plain = s.m.cmp(b, pred::OGT, w[0], zero);
    for (std::size_t k = 1; k < 3; ++k) {
        V one_w = same(s, w[k], w[0]);
        plain = both(s, plain, one_w);
    }
    for (auto [i, j] : {std::pair{0, 1}, std::pair{0, 2}, std::pair{1, 2}}) {
        V same_x = same(s, x[i], x[j]);
        V same_y = same(s, y[i], y[j]);
        V together = both(s, same_x, same_y);
        V apart = not_(s, together);
        plain = both(s, plain, apart);
    }
    std::vector<V> corner;
    for (std::size_t i = 0; i < 3; ++i) {
        std::size_t a = (i + 1) % 3, c = (i + 2) % 3;
        V xa = same(s, x[i], x[a]);
        V yc = same(s, y[i], y[c]);
        V xc = same(s, x[i], x[c]);
        V ya = same(s, y[i], y[a]);
        V one = both(s, xa, yc);
        V other = both(s, xc, ya);
        V shares = either(s, one, other);
        V here = both(s, shares, plain);
        for (V found : std::vector<V>(corner)) {
            V earlier = not_(s, found);
            here = both(s, here, earlier);
        }
        corner.push_back(here);
    }

    std::vector<std::vector<std::array<V, 6>>> emitted;
    for (std::size_t id = 0; id < corners.size(); ++id) {
        bool is_float = s.inputs[id].comp == 9;
        std::vector<std::array<V, 6>> out;
        for (const auto& [p0, p1, p2] : corners[id]) {
            V fourth = p0;
            if (is_float) {
                const std::array<std::array<V, 3>, 3> sides{{{p1, p2, p0}, {p2, p0, p1}, {p0, p1, p2}}};
                for (std::size_t k = 0; k < 3; ++k) {
                    V sum = s.m.bin(b, Bin::Add, sides[k][0], sides[k][1]);
                    V opposite = s.m.bin(b, Bin::Sub, sum, sides[k][2]);
                    fourth = s.m.select(b, corner[k], opposite, fourth);
                }
            }
            V third = s.m.select(b, corner[0], fourth, p2);
            V fifth = s.m.select(b, corner[1], p2, fourth);
            V sixth = s.m.select(b, corner[0], p2, p1);
            sixth = s.m.select(b, corner[1], fourth, sixth);
            out.push_back({p0, p1, third, p0, fifth, sixth});
        }
        emitted.push_back(std::move(out));
    }

    std::optional<std::pair<std::size_t, V>> number;
    if (primitive) {
        V n = s.op(b, "primitiveID.i32", Attr::ReadNone, s.t.i32, 108, std::span<const V>{});
        number = std::pair{*primitive, n};
    }
    V stream = s.m.i8(0);
    for (std::size_t vertex = 0; vertex < VERTICES; ++vertex) {
        for (std::size_t id = 0; id < emitted.size(); ++id) {
            std::string_view name = s.outputs[id].comp == 9 ? "storeOutput.f32" : "storeOutput.i32";
            for (std::size_t col = 0; col < emitted[id].size(); ++col) {
                std::vector<V> args{s.m.i32(static_cast<std::uint32_t>(id)), s.m.i32(0),
                                    s.m.i8(static_cast<std::uint8_t>(col)), emitted[id][col][vertex]};
                s.op(b, name, Attr::NoUnwind, s.t.void_, 5, args);
            }
        }
        if (number) {
            std::vector<V> args{s.m.i32(static_cast<std::uint32_t>(number->first)), s.m.i32(0), s.m.i8(0), number->second};
            s.op(b, "storeOutput.i32", Attr::NoUnwind, s.t.void_, 5, args);
        }
        s.op(b, "emitStream", Attr::NoUnwind, s.t.void_, 97, {stream});
        if (vertex == 2) s.op(b, "cutStream", Attr::NoUnwind, s.t.void_, 98, {stream});
    }
    s.m.terminate(b, Term::ret());
    return std::move(s).finish();
}

}  // namespace

Result<std::vector<std::uint8_t>> rect_list_gs(Bytes vs, std::optional<Bytes> ps) {
    auto sig = [](Bytes dxil, FourCC fourcc) -> Result<std::vector<SigElement>> {
        auto c = Container::parse(dxil);
        if (!c) return std::unexpected(c.error());
        if (const Part* part = c->part(fourcc)) return signature(part->data);
        return std::vector<SigElement>{};
    };
    auto outputs = sig(vs, FourCC::OSG1);
    if (!outputs) return std::unexpected(outputs.error());
    std::vector<SigElement> wanted;
    if (ps) {
        auto w = sig(*ps, FourCC::ISG1);
        if (!w) return std::unexpected(w.error());
        wanted = std::move(*w);
    }
    return build(std::move(*outputs), wanted);
}

}  // namespace larp::shader::emit
