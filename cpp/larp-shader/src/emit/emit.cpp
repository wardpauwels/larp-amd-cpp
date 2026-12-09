// Translation entry points (the Rust `emit/mod.rs`): the forms a program is tried in.
#include "emit/emit.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <mutex>
#include <unordered_set>

#include "emit/by_hash.hpp"
#include "emit/container.hpp"
#include "emit/lower.hpp"
#include "emit/shader.hpp"
#include "emit/signature.hpp"
#include "emit/sites.hpp"
#include "emit/slots.hpp"
#include "emit/state.hpp"
#include "emit/threading.hpp"
#include "larp/core/rust.hpp"
#include "larp/shader/spill.hpp"
#include "larp/tracy/tracy.hpp"

namespace larp::shader::emit {

namespace {

using Emitted = Result<std::pair<HostShader, std::optional<std::uint32_t>>>;

bool unsupported_what(const ShaderError& e, std::string_view what) {
    return e.kind == ShaderError::Kind::Unsupported && e.text == what;
}
bool is_unsupported(const ShaderError& e) { return e.kind == ShaderError::Kind::Unsupported; }

Result<NativeProgram> translated_program(const Container& c) {
    const Part* dxil = c.part(FourCC::DXIL);
    if (!dxil) return std::unexpected(ShaderError::malformed("no DXIL part"));
    auto programs = native_programs(dxil->data);
    if (!programs) return std::unexpected(programs.error());
    for (auto& p : *programs) {
        if (p.stage == HwStage::Vs || p.stage == HwStage::Ps || p.stage == HwStage::Cs || p.stage == HwStage::Ms) return std::move(p);
    }
    return std::unexpected(ShaderError::unsupported(0, "a container without a vertex, pixel, compute or mesh program"));
}

Result<std::vector<container::SigElement>> sig_of(const Container& c, FourCC fourcc) {
    const Part* part = c.part(fourcc);
    if (!part) return std::vector<container::SigElement>{};
    return signature(part->data);
}

// ---- LARP_NO_LIVE_QUADS ----

constexpr std::array<std::uint64_t, 5> DEFAULT_NO_LIVE_QUADS = {
    0x35dff73759428365ull, 0x43fc2af1f70920f1ull, 0x59b1ba494f18c894ull, 0xb37565055f2f7d3bull, 0xc10e7d95d8266d2aull,
};

std::once_flag learned_once;
std::vector<std::uint64_t> learned_list;
bool learned_set = false;

bool learned(std::uint64_t hash) { return learned_set && std::ranges::binary_search(learned_list, hash); }
bool in_defaults(std::uint64_t h) { return std::ranges::binary_search(DEFAULT_NO_LIVE_QUADS, h); }

struct NoLiveQuads {
    enum class Kind { ByHost, None, All, Named } kind = Kind::ByHost;
    std::vector<std::uint64_t> named;

    bool takes(bool host_amd, std::uint64_t hash) const {
        switch (kind) {
        case Kind::ByHost: return host_amd && in_defaults(hash);
        case Kind::None: return false;
        case Kind::All: return true;
        case Kind::Named: return std::ranges::binary_search(named, hash);
        }
        return false;
    }
    static std::string list(std::span<const std::uint64_t> hs) {
        std::string s;
        for (std::size_t k = 0; k < hs.size(); ++k) {
            if (k) s += ',';
            s += std::format("{:016x}", hs[k]);
        }
        return s;
    }
    std::optional<std::string> key(bool host_amd) const {
        switch (kind) {
        case Kind::ByHost:
            if (!host_amd) return std::nullopt;
            return list(DEFAULT_NO_LIVE_QUADS);
        case Kind::None: return std::nullopt;
        case Kind::All: return std::string("all");
        case Kind::Named: return list(named);
        }
        return std::nullopt;
    }
};

NoLiveQuads parse_no_live_quads(std::optional<std::string_view> value) {
    std::string v;
    if (value) {
        std::string_view t = *value;
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.front()))) t.remove_prefix(1);
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.remove_suffix(1);
        for (char ch : t) v += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    NoLiveQuads r;
    if (v.empty()) return r;
    if (v == "0" || v == "off" || v == "none") return {NoLiveQuads::Kind::None, {}};
    if (v == "1" || v == "on" || v == "all") return {NoLiveQuads::Kind::All, {}};
    std::vector<std::uint64_t> named;
    std::string_view rest = v;
    for (;;) {
        const auto comma = rest.find(',');
        std::string_view h = rest.substr(0, comma);
        while (!h.empty() && std::isspace(static_cast<unsigned char>(h.front()))) h.remove_prefix(1);
        while (!h.empty() && std::isspace(static_cast<unsigned char>(h.back()))) h.remove_suffix(1);
        if (!h.empty()) {
            std::uint64_t x = 0;
            auto [p, ec] = std::from_chars(h.data(), h.data() + h.size(), x, 16);
            // (Rust's from_str_radix takes a leading '+'; from_chars does not: no such list is in use)
            if (h.size() != 16 || ec != std::errc{} || p != h.data() + h.size()) return r;
            named.push_back(x);
        }
        if (comma == std::string_view::npos) break;
        rest = rest.substr(comma + 1);
    }
    if (named.empty()) return r;
    std::ranges::sort(named);
    named.erase(std::unique(named.begin(), named.end()), named.end());
    return {NoLiveQuads::Kind::Named, std::move(named)};
}

const NoLiveQuads& no_live_quads() {
    static const NoLiveQuads asked = [] {
        auto v = core::rust::env_var("LARP_NO_LIVE_QUADS");
        return parse_no_live_quads(v ? std::optional<std::string_view>(*v) : std::nullopt);
    }();
    return asked;
}

thread_local std::optional<ShaderError> fell_back;

// ---- the forms ----

Emitted emit_program(const Container& c, const NativeProgram& native, const ir::Program& p, const structure::Structured& st,
                     const io::Io& io, const resource::Resources& res) {
    const bool pixel = native.stage == HwStage::Ps;
    auto inputs = sig_of(c, FourCC::ISG1);
    if (!inputs) return std::unexpected(inputs.error());
    auto outputs = sig_of(c, FourCC::OSG1);
    if (!outputs) return std::unexpected(outputs.error());
    std::optional<std::map<InterpKey, std::uint8_t>> psv_modes;
    if (const Part* psv = c.part(FourCC::PSV0)) psv_modes = psv_interps(psv->data, pixel);
    for (auto& e : pixel ? *inputs : *outputs) {
        std::optional<std::uint8_t> from_psv;
        if (psv_modes) {
            InterpKey key = e.row ? InterpKey{true, *e.row, e.col, 0} : InterpKey{false, 0, 0, e.kind};
            auto f = psv_modes->find(key);
            if (f != psv_modes->end() && f->second != 0) from_psv = f->second;
        }
        std::uint8_t dflt;
        if (e.kind == 3) dflt = 4;
        else if (e.kind == 13) dflt = 1;
        else if (e.kind == 28) dflt = 2;
        else if ((e.kind == 0 || e.kind == 6 || e.kind == 7) && e.comp == 9) dflt = 2;
        else if (e.kind == 0) dflt = 1;
        else dflt = 0;
        e.interp = from_psv.value_or(dflt);
    }
    if (pixel && std::ranges::any_of(*outputs, [](const auto& e) { return e.kind == 18 || e.kind == 19; })) {
        for (auto& e : *inputs) {
            if (e.kind == 3 && e.interp != 5 && e.interp != 7) e.interp = 5;
        }
    }
    auto prims = sig_of(c, FourCC::PSG1);
    if (!prims) return std::unexpected(prims.error());
    std::erase_if(*prims, [](const auto& e) { return e.kind == 10 || e.kind == 30; });
    for (auto& e : *prims) e.interp = 1;
    std::uint32_t mesh_stride = 0;
    if (const auto* ms = std::get_if<MeshIo>(&native.io)) {
        std::optional<std::uint32_t> threads;
        if (const Part* psv = c.part(FourCC::PSV0)) {
            auto n = u32_at(psv->data, 0);
            if (n && *n >= 48) {
                if (auto t = u32_at(psv->data, 4 + 36)) threads = *t;
            }
        }
        mesh_stride = threads ? std::max({*threads, ms->max_vertices, ms->max_primitives}) : ms->threads;
    }
    lower::Parts parts;
    parts.native = &native;
    parts.p = &p;
    parts.st = &st;
    parts.io = &io;
    parts.res = &res;
    parts.inputs = std::move(*inputs);
    parts.outputs = std::move(*outputs);
    parts.prims = std::move(*prims);
    parts.mesh_stride = mesh_stride;
    auto l = with_idle_lds_reads(by_hash::idle_lds_reads(c), [&] { return lower::lower(parts); });
    if (!l) return std::unexpected(l.error());
    HostShader shader;
    shader.stage = native.stage;
    shader.dxil = std::move(l->dxil);
    shader.user_data = std::move(l->user_data);
    for (std::size_t n = 0; n < l->samplers.size(); ++n) {
        StaticSampler s = StaticSampler::from_words(l->samplers[n]);
        if ((l->cmp_samplers >> n) & 1) s.filter |= 0x80;
        shader.static_samplers.push_back(s);
    }
    shader.samplers = std::move(l->samplers);
    shader.root_cbvs = std::move(l->root_cbvs);
    shader.root_srvs = std::move(l->root_srvs);
    shader.root_uavs = std::move(l->root_uavs);
    shader.root_indexed_views = res.root_indexed_views;
    shader.half_views = std::move(l->half_views);
    shader.half_accesses = l->half_accesses;
    shader.lds_meetings = l->lds_meetings;
    shader.constant_reads = std::move(l->constant_reads);
    shader.slot_views = std::move(l->slot_views);
    return std::pair{std::move(shader), l->wave_size};
}

Emitted lane_pairs(const Container& c, const NativeProgram& native, const ir::Program& p) {
    auto per_lane = structure::structure(p);
    if (!per_lane) return std::unexpected(per_lane.error());
    std::unordered_set<std::size_t> wide;
    for (std::size_t b = 0; b < p.blocks.size(); ++b) {
        if (b < per_lane->wave_any.size() && per_lane->wave_any[b].has_value()) wide.insert(b);
    }
    auto st = structure::structure_wide(p, wide);
    if (!st) return std::unexpected(st.error());
    auto io = io::raise(p, native);
    if (!io) return std::unexpected(io.error());
    auto res = resource::track(p, native.layout, native.stage, &*st);
    if (!res) return std::unexpected(res.error());
    lower::take_needs();
    auto r = with_lane_pairs([&] { return emit_program(c, native, p, *st, *io, *res); });
    lower::take_needs();
    return r;
}

Emitted widen(const Container& c, const NativeProgram& native, const ir::Program& p, bool per_lane_resources) {
    const ShaderError NOT = ShaderError::unsupported(0, "wave-wide branches in a thread group of several console waves");
    const auto* cs = std::get_if<ComputeIo>(&native.io);
    if (!cs) return std::unexpected(NOT);
    if (native.wave64 && host_uses_wave32() && cs->threads[0] * cs->threads[1] * cs->threads[2] != 64) return std::unexpected(NOT);
    std::unordered_set<std::size_t> wide;
    std::optional<resource::Resources> per_lane;
    if (per_lane_resources) {
        auto st = structure::structure(p);
        if (!st) return std::unexpected(st.error());
        auto res = resource::track(p, native.layout, native.stage, &*st);
        if (!res) return std::unexpected(res.error());
        per_lane = std::move(*res);
    }
    for (;;) {
        auto st = structure::structure_wide(p, wide);
        if (!st) return std::unexpected(st.error());
        auto io = io::raise(p, native);
        if (!io) return std::unexpected(io.error());
        std::optional<resource::Resources> tracked;
        const resource::Resources* res;
        if (per_lane) {
            res = &*per_lane;
        } else {
            auto t = resource::track(p, native.layout, native.stage, &*st);
            if (!t) return std::unexpected(t.error());
            tracked = std::move(*t);
            res = &*tracked;
        }
        lower::take_needs();
        auto r = emit_program(c, native, p, *st, *io, *res);
        const auto needs = lower::take_needs();
        const bool stuck =
            (!r && is_unsupported(r.error()) &&
             (lower::needs_every_lane(r.error().text) || (r.error().text == lower::LANE_MASK && !needs.empty()))) ||
            (r && r->second == 64u && !needs.empty());
        if (!stuck) {
            if (made_on() && r) {
                auto escapes = lower::scalar_escapes(p, *st);
                if (!escapes || !escapes->empty()) {
                    return std::unexpected(ShaderError::unsupported(0, "a scalar written where some lanes run, read where the others run"));
                }
            }
            return r;
        }
        std::vector<std::size_t> more;
        if (auto around = lower::branches_around_of(p, *st, *res, needs)) {
            for (std::size_t b : *around) {
                if (!wide.contains(b)) more.push_back(b);
            }
        }
        if (more.empty()) return r;
        wide.insert(more.begin(), more.end());
    }
}

struct Form {
    ir::Program p;
    structure::Structured st;
    io::Io io;
    resource::Resources res;
};

std::optional<Form> form_of(const NativeProgram& native, std::optional<ir::Program> p) {
    if (!p) return std::nullopt;
    auto st = structure::structure(*p);
    if (!st) return std::nullopt;
    auto io = io::raise(*p, native);
    if (!io) return std::nullopt;
    auto res = resource::track(*p, native.layout, native.stage, &*st);
    if (!res) return std::nullopt;
    return Form{std::move(*p), std::move(*st), std::move(*io), std::move(*res)};
}

Result<HostShader> shader_of(Emitted r) {
    if (!r) return std::unexpected(r.error());
    return std::move(r->first);
}

Result<HostShader> emit_forms(const Container& c, const NativeProgram& native, const ir::Program& p, const structure::Structured& st,
                              const io::Io& io, const resource::Resources& res) {
    lower::take_needs();
    lower::take_live_quads();
    by_hash::Entered rules(by_hash::rules(c));
    by_hash::EnteredHash entered_hash(by_hash::hash(c));
    by_hash::EnteredLowering entered_lowering(by_hash::lowering(c));
    const auto rule = by_hash::rule(c);
    auto done = [](const Emitted& r) { return r && r->second != 64u; };
    if (rule == by_hash::Rule::LocalWaves && native.stage == HwStage::Cs && native.wave64 && host_uses_wave32() &&
        lower::wave_local(p, st).has_value()) {
        auto local = with_local_waves([&] { return emit_program(c, native, p, st, io, res); });
        if (done(local)) return shader_of(std::move(local));
    }
    Emitted original = emit_program(c, native, p, st, io, res);
    if (!host_uses_wave32() && native.stage == HwStage::Cs && native.wave64 && !original && is_unsupported(original.error()) &&
        lower::needs_every_lane(original.error().text)) {
        for (auto& f : {ir::without_early_outs(p), ir::without_skips(p, false), ir::without_skips(p, true)}) {
            if (!f) continue;
            auto st2 = structure::structure(*f);
            if (!st2) continue;
            auto io2 = io::raise(*f, native);
            if (!io2) continue;
            auto res2 = resource::track(*f, native.layout, native.stage, &*st2);
            if (!res2) continue;
            auto again = emit_program(c, native, *f, *st2, *io2, *res2);
            if (again) return shader_of(std::move(again));
        }
    }
    bool stuck = false;
    if (original) stuck = original->second == 64u;
    else if (is_unsupported(original.error())) stuck = lower::needs_every_lane(original.error().text);
    const bool exact_only = !original && unsupported_what(original.error(), lower::MASK_ELSEWHERE);
    if (stuck && native.stage == HwStage::Cs && native.wave64 && host_uses_wave32()) {
        if (rule == by_hash::Rule::LanePairs) {
            auto paired = lane_pairs(c, native, p);
            if (done(paired)) return shader_of(std::move(paired));
        }
        auto idiom = [](const ir::Program& pp, const structure::Structured& ss) { return lower::wave_local(pp, ss).has_value(); };
        if (rule == by_hash::Rule::WaveWide) {
            auto again = widen(c, native, p, false);
            if (done(again)) return shader_of(std::move(again));
        }
        if (rule == by_hash::Rule::WaveWideMade) {
            auto again = with_made([&] { return widen(c, native, p, false); });
            if (done(again)) return shader_of(std::move(again));
        }
        std::array<std::optional<Form>, 2> forms{form_of(native, ir::without_early_outs(p)), form_of(native, ir::without_skips(p, false))};
        for (const auto& f : forms) {
            if (!f) continue;
            auto again = emit_program(c, native, f->p, f->st, f->io, f->res);
            if (done(again)) return shader_of(std::move(again));
        }
        for (bool exact : {true, false}) {
            if (!exact) {
                auto deep = form_of(native, ir::without_skips(p, true));
                if (deep) {
                    auto again = emit_program(c, native, deep->p, deep->st, deep->io, deep->res);
                    if (done(again)) return shader_of(std::move(again));
                }
                if (rule == by_hash::Rule::ConsoleBranches) {
                    auto again = with_console_branches([&] { return widen(c, native, p, true); });
                    if (done(again)) return shader_of(std::move(again));
                }
            }
            if (exact_only) continue;
            if (idiom(p, st) == exact) {
                auto local = with_local_waves([&] { return emit_program(c, native, p, st, io, res); });
                if (done(local)) return shader_of(std::move(local));
            }
            for (const auto& f : forms) {
                if (f && idiom(f->p, f->st) == exact) {
                    auto local = with_local_waves([&] { return emit_program(c, native, f->p, f->st, f->io, f->res); });
                    if (done(local)) return shader_of(std::move(local));
                }
            }
        }
        if (!exact_only) {
            for (const auto& f : forms) {
                if (!f) continue;
                auto local = with_local_waves_any([&] { return emit_program(c, native, f->p, f->st, f->io, f->res); });
                if (done(local)) return shader_of(std::move(local));
            }
            auto local = with_local_waves_any([&] { return emit_program(c, native, p, st, io, res); });
            if (done(local)) return shader_of(std::move(local));
        }
        auto deep = form_of(native, ir::without_skips(p, true));
        const ir::Program* base = deep ? &deep->p : forms[1] ? &forms[1]->p : forms[0] ? &forms[0]->p : &p;
        auto again = widen(c, native, *base, false);
        if (done(again)) return shader_of(std::move(again));
    }
    if (!original && unsupported_what(original.error(), lower::LANE_MASK) && native.stage == HwStage::Cs) {
        auto again = widen(c, native, p, false);
        if (again) original = std::move(again);
        else original = with_split_joins([&] { return emit_program(c, native, p, st, io, res); });
    }
    Result<HostShader> result = shader_of(std::move(original));
    if (result || !is_unsupported(result.error())) return result;
    const auto edges = constant_edges(p, st);
    if (edges.empty()) return result;
    std::vector<std::array<std::size_t, 3>> as_arrays;
    for (const auto& [a, b, d] : edges) as_arrays.push_back({a, b, d});
    auto tp = ir::thread_edges(p, as_arrays);
    if (!tp) return std::unexpected(tp.error());
    auto tst = structure::structure(*tp);
    if (!tst) return std::unexpected(tst.error());
    auto tio = io::raise(*tp, native);
    if (!tio) return std::unexpected(tio.error());
    auto tres = resource::track(*tp, native.layout, native.stage, &*tst);
    if (!tres) return std::unexpected(tres.error());
    auto r = emit_program(c, native, *tp, *tst, *tio, *tres);
    if (!r && unsupported_what(r.error(), lower::LANE_MASK)) {
        r = with_split_joins([&] { return emit_program(c, native, *tp, *tst, *tio, *tres); });
    }
    return shader_of(std::move(r));
}

Result<HostShader> translate_structured(const Container& c, const NativeProgram& native, const ir::Program& p) {
    auto st = structure::structure(p);
    auto res = resource::track(p, native.layout, native.stage, st ? &*st : nullptr);
    if (!res) return std::unexpected(res.error());
    auto io = io::raise(p, native);
    if (!io) return std::unexpected(io.error());
    if (!st) return std::unexpected(st.error());
    return emit(c, native, p, *st, *io, *res);
}

Result<HostShader> translate_built(const Container& c, const NativeProgram& native, const ir::Program& p) {
    fell_back.reset();
    if (native.stage != HwStage::Ps) return structure::without_live_quads([&] { return translate_structured(c, native, p); });
    const std::uint64_t h = by_hash::hash(c);
    const bool takes = no_live_quads().takes(host_is_amd(), h) ||
                       (no_live_quads().kind == NoLiveQuads::Kind::ByHost && host_is_amd() && learned(h));
    if (takes && !structure::live_quad_sources(p).empty()) {
        return structure::without_live_quads([&] { return translate_structured(c, native, p); });
    }
    auto r = translate_structured(c, native, p);
    if (!r && !structure::live_quad_sources(p).empty()) {
        fell_back = r.error();
        return structure::without_live_quads([&] { return translate_structured(c, native, p); });
    }
    return r;
}

Result<HostShader> translate_for_host(Bytes container) {
    tracy::Zone zone = LARP_TRACY_ZONE("shader: translate");
    auto c = Container::parse(container);
    if (!c) return std::unexpected(c.error());
    auto native = translated_program(*c);
    if (!native) return std::unexpected(native.error());
    auto p = spill::build(*native);
    if (!p) return std::unexpected(p.error());
    if (auto q = sites::substituted(*c, *native, *p)) {
        auto shader = translate_built(*c, *native, *q);
        if (shader) return shader;
        sites::note(by_hash::hash(*c), std::format("translated with its walks: {}", shader.error().to_string()));
    }
    return translate_built(*c, *native, *p);
}

}  // namespace

std::array<std::uint8_t, 16> container_digest(Bytes container) {
    return container::hash(container.size() > 20 ? container.subspan(20) : Bytes{});
}

Result<HostShader> translate(Bytes container) {
    auto first = translate_for_host(container);
    if (!first && is_unsupported(first.error()) && host_runs_wave64() && !host_uses_wave32()) {
        auto again = with_forced_wave32([&] { return translate_for_host(container); });
        if (again) return again;
    }
    return first;
}

Result<HostShader> translate_quad_masked(Bytes container) {
    return with_quad_mask([&] { return translate(container); });
}

Result<HostShader> quad_mask_ps(Bytes first) {
    auto c = Container::parse(first);
    if (!c) return std::unexpected(c.error());
    auto outputs = sig_of(*c, FourCC::OSG1);
    if (!outputs) return std::unexpected(outputs.error());
    auto pos = std::ranges::find_if(*outputs, [](const auto& e) { return e.kind == 3; });
    if (pos == outputs->end()) return std::unexpected(ShaderError::malformed("a first stage that writes no position"));
    container::SigElement position = *pos;
    position.interp = 4;
    position.usage = 0;
    Shader s(true);
    s.inputs = {position};
    const std::size_t b = s.entry;
    bitcode::V h = s.user_data_handle();
    s.user_data = 1;
    bitcode::V row = s.m.i32(0);
    bitcode::V r = s.op(b, "cbufferLoadLegacy.i32", bitcode::Attr::ReadOnly, s.t.cbuf_ret, 59, {h, row});
    bitcode::V mask = s.m.extract(b, r, 0);
    s.kill_by_quad_mask(b, 0, mask);
    s.m.terminate(b, bitcode::Term::ret());
    HostShader out;
    out.stage = HwStage::Ps;
    out.dxil = std::move(s).finish();
    RootType root;
    root.kind = RootType::Kind::Other;
    root.other = USER_QUAD_MASK;
    out.user_data = {UserData{0, 0, root, 0}};
    return out;
}

bool differs_by_diagnostics(Bytes container) {
    if (!sites::counted()) return false;
    auto c = Container::parse(container);
    return c && sites::has_bodies(by_hash::hash(*c));
}

void set_learned_no_live_quads(std::vector<std::uint64_t> programs) {
    std::call_once(learned_once, [&] {
        std::ranges::sort(programs);
        programs.erase(std::unique(programs.begin(), programs.end()), programs.end());
        learned_list = std::move(programs);
        learned_set = true;
    });
}

bool host_is_amd_now() { return host_is_amd(); }

bool learned_takes(Bytes container) {
    if (no_live_quads().kind != NoLiveQuads::Kind::ByHost || !host_is_amd()) return false;
    auto c = Container::parse(container);
    if (!c) return false;
    const std::uint64_t h = by_hash::hash(*c);
    return learned(h) && !in_defaults(h);
}

std::optional<std::string> no_live_quads_key() { return no_live_quads().key(host_is_amd()); }
std::optional<std::string> no_live_quads_key_of(std::string_view value, bool host_amd) {
    return parse_no_live_quads(value).key(host_amd);
}
bool no_live_quads_takes(std::string_view value, bool host_amd, std::uint64_t hash) {
    return parse_no_live_quads(value).takes(host_amd, hash);
}

Result<HostShader> translate_leaving_at_kills(Bytes container) {
    auto c = Container::parse(container);
    if (!c) return std::unexpected(c.error());
    auto native = translated_program(*c);
    if (!native) return std::unexpected(native.error());
    auto p = spill::build(*native);
    if (!p) return std::unexpected(p.error());
    fell_back.reset();
    return structure::without_live_quads([&] { return translate_structured(*c, *native, *p); });
}

std::optional<ShaderError> live_quads_fell_back() { return std::exchange(fell_back, std::nullopt); }

std::array<std::uint32_t, 2> live_quads_lowered() { return lower::take_live_quads(); }

std::size_t live_quad_kills(Bytes container) {
    auto c = Container::parse(container);
    if (!c) return 0;
    auto native = translated_program(*c);
    if (!native || native->stage != HwStage::Ps) return 0;
    auto p = spill::build(*native);
    if (!p) return 0;
    const auto sources = structure::live_quad_sources(*p);
    std::unordered_set<ir::Value> read;
    for (const auto& b : p->blocks) {
        for (const auto& i : b.insts) {
            if (i.name().starts_with("s_cbranch_scc")) {
                if (auto v = i.read(ir::Reg::scc())) read.insert(*v);
            }
        }
    }
    std::size_t n = 0;
    for (const auto& b : p->blocks) {
        for (const auto& i : b.insts) {
            auto s = i.write(ir::Reg::scc());
            if (!s || !read.contains(*s)) continue;
            if (std::ranges::any_of(i.writes, [&](const auto& w) { return w.first.kind == ir::Reg::Kind::S && sources.contains(w.second); })) ++n;
        }
    }
    return n;
}

std::array<std::size_t, 3> lane_reads(Bytes container) {
    auto c = Container::parse(container);
    if (!c) return {};
    auto native = translated_program(*c);
    if (!native) return {};
    auto p = spill::build(*native);
    if (!p) return {};
    return lower::lane_reads(*p, native->stage, native->wave64);
}

Result<HostShader> emit(const Container& c, const NativeProgram& native, const ir::Program& p, const structure::Structured& st,
                        const io::Io& io, const resource::Resources& res) {
    tracy::Zone zone = LARP_TRACY_ZONE("shader: emit");
    return ir::with_gone(by_hash::stripped_gone(c), [&]() -> Result<HostShader> {
        auto r = emit_forms(c, native, p, st, io, res);
        if (!r && unsupported_what(r.error(), lower::ONLY_DATA)) {
            return with_measured_descriptors([&] { return emit_forms(c, native, p, st, io, res); });
        }
        return r;
    });
}

}  // namespace larp::shader::emit
