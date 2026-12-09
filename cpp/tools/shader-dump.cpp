// Exercises the C++ larp-shader for a byte-for-byte comparison with the Rust
// crate (`crates/larp-shader/examples/shader-dump.rs`, same output):
//
//   shader-dump FILE... | @LIST           what the parsers make of each file
//   shader-dump --fuzz SEED COUNT FILE... COUNT damaged copies of each file,
//                                         one line each (a hash of the dump
//                                         and its last container line)
//   shader-dump --ir BUNDLE START COUNT VERBOSE  native programs and their
//                                         SSA forms of the containers of a
//                                         created-shaders.bin
//   shader-dump --constants               the bvh constants and shader kinds
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include <fcntl.h>
#include <io.h>

#include "larp/core/rust.hpp"
#include "larp/shader/bvh.hpp"
#include "larp/shader/dxbc.hpp"
#include "larp/shader/dxil.hpp"
#include "larp/shader/gfx10.hpp"
#include "larp/shader/ir.hpp"
#include "larp/shader/native.hpp"
#include "larp/shader/spill.hpp"
#include "larp/shader/resource.hpp"
#include "larp/shader/structure.hpp"
#include "emit/emit.hpp"
#include "emit/signature.hpp"
#include "emit/sites.hpp"

namespace {

using namespace larp::shader;
namespace rust = larp::core::rust;
using Buf = std::vector<std::uint8_t>;

std::uint64_t fnv1a(Bytes bytes) {
    std::uint64_t h = 0xcbf29ce484222325;
    for (std::uint8_t c : bytes) {
        h = (h ^ c) * 0x100000001b3;
    }
    return h;
}

std::uint64_t fnv1a(std::string_view s) {
    return fnv1a(Bytes(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
}

void container(std::string& out, Bytes data, std::size_t at) {
    auto parsed = Container::parse(data.subspan(at));
    if (!parsed) {
        out += std::format("container at {}: {} / {}\n", at, parsed.error().to_string(), parsed.error().debug());
        return;
    }
    const Container& c = *parsed;
    std::string digest;
    for (std::uint8_t b : c.digest) {
        digest += std::format("{:02x}", b);
    }
    out += std::format("container at {}: version {}.{} size {} digest {} parts {} raw {} {:016x}\n", at,
                       c.version.first, c.version.second, c.size, digest, c.parts.size(), c.raw.size(), fnv1a(c.raw));
    for (std::size_t i = 0; i < c.parts.size(); ++i) {
        const Part& p = c.parts[i];
        std::string tag = p.fourcc.to_string();
        out += std::format("  part {} {} {} at {} size {} {:016x}\n", i, tag, tag, p.offset, p.data.size(),
                           fnv1a(p.data));
        if (p.fourcc != FourCC::DXIL && p.fourcc != FourCC::STAT) {
            continue;
        }
        auto d = DxilProgram::parse(p.data);
        if (d) {
            XboxExtras x = d->xbox_extras();
            out += std::format("    program {} sm {}.{} dxil {:#x} bitcode {} {:016x} prefix {} {:016x} trailer {} "
                               "{:016x} standard {} xdat {} xbop {} {}\n",
                               d->kind.debug(), d->shader_model.first, d->shader_model.second, d->dxil_version,
                               d->bitcode.size(), fnv1a(d->bitcode), d->prefix.size(), fnv1a(d->prefix),
                               d->trailer.size(), fnv1a(d->trailer), d->is_standard_layout(), x.xdat, x.xbop,
                               x.debug());
        } else {
            out += std::format("    program: {} / {}\n", d.error().to_string(), d.error().debug());
        }
    }
    for (FourCC f : {FourCC::DXIL, FourCC::STAT, FourCC::RTS0, FourCC::PSV0, FourCC::HASH, FourCC::ILDB}) {
        if (const Part* p = c.part(f)) {
            out += std::format("  first {} at {}\n", f.to_string(), p->offset);
        }
    }
}

std::string dump(Bytes data) {
    std::string out = std::format("size {} {:016x}\n", data.size(), fnv1a(data));
    container(out, data, 0);
    for (std::size_t at = 1; at + 4 <= data.size(); ++at) {
        if (std::memcmp(data.data() + at, "DXBC", 4) == 0) {
            container(out, data, at);
            break;
        }
    }
    return out;
}

// xorshift64*, the same sequence as the Rust tool.
struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 2685821657736338717ull;
    }
};

// A copy with a few bytes changed (mostly in the headers) and sometimes cut short.
Buf damage(const Buf& original, Rng& rng) {
    Buf d = original;
    if (d.empty()) {
        return d;
    }
    const std::uint64_t changes = 1 + rng.next() % 8;
    for (std::uint64_t i = 0; i < changes; ++i) {
        const std::uint64_t r = rng.next();
        const std::uint64_t window = (r & 1) ? d.size() : std::min<std::uint64_t>(d.size(), 256);
        d[static_cast<std::size_t>((r >> 8) % window)] = static_cast<std::uint8_t>(rng.next());
    }
    if (rng.next() % 10 == 0) {
        d.resize(static_cast<std::size_t>(rng.next() % d.size()));
    }
    return d;
}

void constants(std::string& out) {
    std::string miss;
    for (float f : bvh::MISS) {
        miss += (miss.empty() ? "" : ", ") + rust::debug_f32(f);
    }
    out += std::format("bvh none {:#x} sort {:#x} barycentrics {:#x} type {} miss [{}]\n", bvh::NONE, bvh::BOX_SORT,
                       bvh::RETURN_BARYCENTRICS, bvh::DESCRIPTOR_TYPE, miss);
    for (std::uint32_t k = 0; k < 6; ++k) {
        out += std::format("bvh vertex_map {} {:#x}\n", k, bvh::vertex_map(k));
    }
    std::string kinds;
    for (std::uint32_t kind = 0; kind < 20; ++kind) {
        std::uint8_t part[40] = {};
        std::uint32_t words[6] = {kind << 16 | 0x66, 10, 0, 0, 16, 4};
        std::memcpy(part, words, sizeof words);
        std::memcpy(part + 8, "DXIL", 4);
        const std::uint8_t magic[4] = {0x42, 0x43, 0xC0, 0xDE};
        std::memcpy(part + 24, magic, 4);
        auto d = DxilProgram::parse(part);
        kinds += " " + (d ? d->kind.debug() : d.error().to_string());
    }
    out += std::format("kinds{}\n", kinds);
}

Buf read_file(const std::string& path) {
    std::ifstream f(std::filesystem::path(rust::to_utf16(path)), std::ios::binary);
    return Buf(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void put(const std::string& s) { std::fwrite(s.data(), 1, s.size(), stdout); }

// First-dword templates (mask, value): one per encoding, and one unknown.
constexpr std::pair<std::uint32_t, std::uint32_t> TEMPLATES[19] = {
    {0xC000'0000, 0x8000'0000}, {0xF000'0000, 0xB000'0000}, {0xFF80'0000, 0xBE80'0000}, {0xFF80'0000, 0xBF00'0000},
    {0xFF80'0000, 0xBF80'0000}, {0x8000'0000, 0},           {0xFE00'0000, 0x7E00'0000}, {0xFE00'0000, 0x7C00'0000},
    {0xFC00'0000, 0x32u << 26}, {0xFC00'0000, 0x33u << 26}, {0xFC00'0000, 0x35u << 26}, {0xFC00'0000, 0x36u << 26},
    {0xFC00'0000, 0x37u << 26}, {0xFC00'0000, 0x38u << 26}, {0xFC00'0000, 0x3Au << 26}, {0xFC00'0000, 0x3Cu << 26},
    {0xFC00'0000, 0x3Du << 26}, {0xFC00'0000, 0x3Eu << 26}, {0xFC00'0000, 0x39u << 26},
};
constexpr std::uint32_t S_ENDPGM = 0xBF81'0000;

// An instruction's first dword from template `t`, with a source field made a
// literal, SDWA or DPP form one time in four.
std::uint32_t first_word(std::size_t t, Rng& rng) {
    auto [mask, value] = TEMPLATES[t];
    std::uint32_t w = (static_cast<std::uint32_t>(rng.next()) & ~mask) | value;
    std::uint64_t r = rng.next();
    if (r % 4 == 0 && w >> 31 == 0) {
        static constexpr std::uint32_t SPECIAL[] = {0xFF, 0xF9, 0xFA, 0xE9, 0xEA};
        w = (w & ~0x1FFu) | SPECIAL[(r >> 8) % 5];
    }
    return w;
}

// Every decoded instruction with its fields and text in both wave sizes.
std::optional<std::vector<gfx10::Instruction>> decoded(std::string& out, const std::vector<std::uint32_t>& words) {
    Bytes bytes(reinterpret_cast<const std::uint8_t*>(words.data()), words.size() * 4);
    auto list = gfx10::decode(bytes);
    if (!list) {
        out += std::format("{} / {}\n", list.error().to_string(), list.error().debug());
        return std::nullopt;
    }
    for (const auto& i : *list) {
        out += std::format("{}\n{}\n{}\n{}\n{}\n", i.debug(), gfx10::debug(i.fields(false)),
                           gfx10::debug(i.fields(true)), i.text(false), i.text(true));
    }
    return std::move(*list);
}

void gfx10_mode(std::uint64_t seed, std::uint64_t count) {
    Rng rng{seed | 1};
    for (std::size_t t = 0; t < std::size(TEMPLATES); ++t) {
        for (std::uint64_t s = 0; s < count; ++s) {
            std::uint32_t words[5];
            words[0] = first_word(t, rng);
            for (std::size_t i = 1; i < 5; ++i) {
                words[i] = static_cast<std::uint32_t>(rng.next());
            }
            std::string all;
            std::string first = "none";
            for (std::size_t k = 1; k <= 5; ++k) {
                std::vector<std::uint32_t> buf(words, words + k);
                buf.push_back(S_ENDPGM);
                auto list = decoded(all, buf);
                if (list && first == "none" && list->size() == 2 && (*list)[0].words.size() == k) {
                    first = std::format("{} {} | {}", k, (*list)[0].text(false), (*list)[0].text(true));
                }
            }
            put(std::format("{} {} {:016x} {}\n", t, s, fnv1a(all), first));
        }
    }
    for (std::uint64_t s = 0; s < count; ++s) {
        std::vector<std::uint32_t> words;
        for (int i = 0; i < 24; ++i) {
            std::size_t t = static_cast<std::size_t>(rng.next() % std::size(TEMPLATES));
            words.push_back(first_word(t, rng));
        }
        if (rng.next() % 2 == 0) {
            std::uint32_t n = static_cast<std::uint32_t>(rng.next() % 50) * 2;
            std::uint32_t delta = static_cast<std::uint32_t>(rng.next() % 64) * 4;
            if (rng.next() % 2 != 0) {
                delta = 0u - delta;
            }
            std::size_t at = static_cast<std::size_t>(rng.next() % 20);
            std::uint32_t op = rng.next() % 2 == 0 ? 0x8000'0000u : 0x8080'0000u;
            std::uint32_t far[] = {0xBE80'1F00 | n << 16, op | n << 16 | 0xFFu << 8 | n, delta,
                                   0x8200'0000 | (n + 1) << 16 | 0x80u << 8 | (n + 1), 0xBE80'2000 | n};
            words.insert(words.begin() + static_cast<std::ptrdiff_t>(at), std::begin(far), std::end(far));
        }
        words.push_back(S_ENDPGM);
        std::string all;
        std::string summary;
        if (auto list = decoded(all, words)) {
            summary = std::format("{} instructions", list->size());
        } else {
            // The last line.
            std::string_view v = all;
            if (v.ends_with('\n')) {
                v.remove_suffix(1);
            }
            summary = std::string(v.substr(v.rfind('\n') == std::string_view::npos ? 0 : v.rfind('\n') + 1));
        }
        put(std::format("stream {} {:016x} {}\n", s, fnv1a(all), summary));
    }
}

std::string list_debug(const auto& list) {
    std::string out = "[";
    for (std::size_t i = 0; i < list.size(); ++i) {
        out += (i ? ", " : "") + list[i].debug();
    }
    return out + "]";
}

std::string form(const std::optional<ir::Program>& p, bool verbose) {
    if (!p) return "None";
    std::string text = p->debug();
    if (verbose) return text;
    return std::format("{} {:016x}", p->blocks.size(), fnv1a(text));
}

// `s` in a fixed order: every field, then the decision-diagram nodes they reach.
std::string structured(const structure::Structured& s) {
    using structure::Bool;
    std::string out;
    std::vector<Bool> roots;
    auto ob = [](const std::optional<Bool>& b) { return b ? b->debug() : std::string("-"); };
    for (const auto& e : s.exits) {
        out += e.debug() + ";";
        if (e.kind == structure::LaneExit::Kind::Branch) roots.push_back(e.when);
    }
    out += "\nguards";
    for (const auto& g : s.guards) {
        out += " [";
        for (const auto& x : g) {
            out += ob(x) + ",";
            if (x) roots.push_back(*x);
        }
        out += "]";
    }
    out += "\nreach";
    for (Bool r : s.reach) {
        out += " " + r.debug();
        roots.push_back(r);
    }
    std::vector<std::pair<ir::Value, Bool>> masks(s.masks.begin(), s.masks.end());
    std::sort(masks.begin(), masks.end());
    out += "\nmasks";
    for (const auto& [v, b] : masks) {
        out += std::format(" {}={}", v.debug(), b.debug());
        roots.push_back(b);
    }
    std::vector<std::pair<ir::Value, ir::Value>> highs(s.highs.begin(), s.highs.end());
    std::sort(highs.begin(), highs.end());
    out += "\nhighs";
    for (const auto& [a, b] : highs) out += std::format(" {}={}", a.debug(), b.debug());
    std::vector<ir::Value> active(s.active.begin(), s.active.end());
    std::sort(active.begin(), active.end());
    out += "\nactive";
    for (auto v : active) out += " " + v.debug();
    std::vector<std::pair<ir::Value, std::vector<Bool>>> phi_masks(s.phi_masks.begin(), s.phi_masks.end());
    std::sort(phi_masks.begin(), phi_masks.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    out += "\nphi_masks";
    for (const auto& [v, bs] : phi_masks) {
        out += " " + v.debug() + "=";
        for (Bool b : bs) {
            out += b.debug() + ",";
            roots.push_back(b);
        }
    }
    std::vector<std::size_t> wide(s.wide.begin(), s.wide.end());
    std::sort(wide.begin(), wide.end());
    out += "\nwide [";
    for (std::size_t i = 0; i < wide.size(); ++i) out += std::format("{}{}", i ? ", " : "", wide[i]);
    out += "]\nwave_any";
    for (const auto& w : s.wave_any) out += w ? (*w ? " 1" : " 0") : " -";
    std::vector<std::pair<ir::Value, Bool>> scc_some(s.scc_some.begin(), s.scc_some.end());
    std::sort(scc_some.begin(), scc_some.end());
    out += "\nscc_some";
    for (const auto& [v, b] : scc_some) {
        out += std::format(" {}={}", v.debug(), b.debug());
        roots.push_back(b);
    }
    std::vector<std::pair<std::size_t, Bool>> left(s.left.begin(), s.left.end());
    std::sort(left.begin(), left.end());
    out += "\nleft";
    for (const auto& [k, b] : left) {
        out += std::format(" {}={}", k, b.debug());
        roots.push_back(b);
    }
    std::vector<std::pair<std::size_t, std::size_t>> revived(s.revived.begin(), s.revived.end());
    std::sort(revived.begin(), revived.end());
    std::vector<std::size_t> leaks(s.leaks.begin(), s.leaks.end());
    std::sort(leaks.begin(), leaks.end());
    out += "\nrevived [";
    for (std::size_t i = 0; i < revived.size(); ++i) {
        out += std::format("{}({}, {})", i ? ", " : "", revived[i].first, revived[i].second);
    }
    out += "]\nleaks [";
    for (std::size_t i = 0; i < leaks.size(); ++i) out += std::format("{}{}", i ? ", " : "", leaks[i]);
    out += "]\nnodes";
    std::set<Bool> seen;
    while (!roots.empty()) {
        Bool b = roots.back();
        roots.pop_back();
        if (!seen.insert(b).second) continue;
        if (auto n = s.bools.node(b)) {
            roots.push_back(n->lo);
            roots.push_back(n->hi);
        }
    }
    for (Bool b : seen) {
        if (auto n = s.bools.node(b)) {
            out += std::format(" {}:{},{},{}", b.debug(), n->atom.debug(), n->lo.debug(), n->hi.debug());
        }
    }
    return out;
}

// `lanes` mode: each program as the translator builds it, structurised.
std::string lanes_line(Bytes container, const NativeProgram& p, bool verbose) {
    auto built = spill::build(p);
    if (!built) return std::format("build {} / {}", built.error().to_string(), built.error().debug());
    auto s = structure::structure(*built);
    if (!s) return std::format("lanes {} / {}", s.error().to_string(), s.error().debug());
    std::string text = structured(*s);
    std::string lanes = verbose ? "lanes " + text : std::format("lanes {:016x}", fnv1a(text));
    auto r = resource::track(*built, p.layout, p.stage, &*s);
    std::string res;
    if (!r) {
        res = std::format("res {} / {}", r.error().to_string(), r.error().debug());
    } else if (verbose) {
        res = "res " + r->debug();
    } else {
        res = std::format("res {:016x}", fnv1a(r->debug()));
    }
    // the ray-query sites: the program with its listed walks substituted
    std::string sites;
    if (auto c = Container::parse(container)) {
        sites = form(emit::sites::substituted(*c, p, *built), verbose);
    } else {
        sites = c.error().debug();
    }
    return lanes + " " + res + " sites " + sites;
}

// `rect` mode: the rectangle-list geometry shader of each container's own
// signatures (its outputs as the vertex side, its inputs as the pixel side).
void rect_mode(const std::string& path, std::size_t start, std::size_t count) {
    const Buf bundle = read_file(path);
    if (bundle.size() < 8 || std::memcmp(bundle.data(), "VICPSHD1", 8) != 0) {
        put("not a shader bundle\n");
        return;
    }
    std::size_t at = 8;
    std::size_t k = 0;
    while (at + 4 <= bundle.size() && k < start + count) {
        std::size_t len = std::size_t{bundle[at]} | std::size_t{bundle[at + 1]} << 8 | std::size_t{bundle[at + 2]} << 16 |
                          std::size_t{bundle[at + 3]} << 24;
        if (len > bundle.size() - at - 4) break;
        Bytes container(bundle.data() + at + 4, len);
        at += 4 + len;
        k += 1;
        if (k - 1 < start) continue;
        auto gs = emit::rect_list_gs(container, container);
        if (gs) {
            put(std::format("{} {} {:016x}\n", k - 1, gs->size(), fnv1a(Bytes(*gs))));
        } else {
            put(std::format("{} {}\n", k - 1, gs.error().debug()));
        }
    }
}

void translate_mode(const std::string& path, std::size_t start, std::size_t count) {
    const Buf bundle = read_file(path);
    if (bundle.size() < 8 || std::memcmp(bundle.data(), "VICPSHD1", 8) != 0) {
        put("not a shader bundle\n");
        return;
    }
    auto list = [](auto&& v, auto&& each) {
        std::string t = "[";
        bool first = true;
        for (const auto& x : v) {
            if (!first) t += ", ";
            first = false;
            t += each(x);
        }
        return t + "]";
    };
    auto num = [](auto x) { return std::format("{}", static_cast<std::uint64_t>(x)); };
    std::size_t at = 8;
    std::size_t k = 0;
    while (at + 4 <= bundle.size() && k < start + count) {
        std::size_t len = std::size_t{bundle[at]} | std::size_t{bundle[at + 1]} << 8 | std::size_t{bundle[at + 2]} << 16 |
                          std::size_t{bundle[at + 3]} << 24;
        if (len > bundle.size() - at - 4) break;
        Bytes container(bundle.data() + at + 4, len);
        at += 4 + len;
        k += 1;
        if (k - 1 < start) continue;
        auto h = emit::translate(container);
        if (!h) {
            put(std::format("{} {}\n", k - 1, h.error().debug()));
            continue;
        }
        std::string t(debug(h->stage));
        for (const auto& u : h->user_data) t += std::format(" u{},{},{},{}", u.index, u.slot, u.root.debug(), u.dword);
        for (const auto& w : h->samplers) t += std::format(" s{:x},{:x},{:x},{:x}", w[0], w[1], w[2], w[3]);
        for (const auto& s : h->static_samplers) {
            t += std::format(" ss{},{},{},{},{},{},{},{}", s.filter, list(s.address, num), std::bit_cast<std::uint32_t>(s.mip_lod_bias),
                             s.max_anisotropy, s.comparison, s.border, std::bit_cast<std::uint32_t>(s.min_lod),
                             std::bit_cast<std::uint32_t>(s.max_lod));
        }
        t += std::format(" c{} r{} w{}", list(h->root_cbvs, num), list(h->root_srvs, num), list(h->root_uavs, num));
        for (const auto& v : h->root_indexed_views) {
            t += std::format(" iv{},{},{},{},{}", v.table_slot, v.constant_slot, v.constant_dword, v.byte_offset, v.shift);
        }
        t += std::format(" h{} a{} l{} k{} v{}",
                         list(h->half_views, [&](const auto& p) { return std::format("({}, {})", p.first, p.second); }), h->half_accesses,
                         list(h->lds_meetings, num),
                         list(h->constant_reads, [&](const auto& p) {
                             return std::format("({}, {}, {}, {})", std::get<0>(p), std::get<1>(p), std::get<2>(p), std::get<3>(p));
                         }),
                         list(h->slot_views, [&](const auto& p) { return std::format("({}, {})", p.first, p.second); }));
        put(std::format("{} {} {:016x} {:016x}\n", k - 1, h->dxil.size(), fnv1a(Bytes(h->dxil)), fnv1a(std::string_view(t))));
    }
}

void ir_mode(const std::string& path, std::size_t start, std::size_t count, bool verbose, bool lanes) {
    const Buf bundle = read_file(path);
    if (bundle.size() < 8 || std::memcmp(bundle.data(), "VICPSHD1", 8) != 0) {
        put("not a shader bundle\n");
        return;
    }
    std::size_t at = 8;
    std::size_t k = 0;
    while (at + 4 <= bundle.size() && k < start + count) {
        std::size_t len = std::size_t{bundle[at]} | std::size_t{bundle[at + 1]} << 8 | std::size_t{bundle[at + 2]} << 16 |
                          std::size_t{bundle[at + 3]} << 24;
        if (len > bundle.size() - at - 4) break;
        Bytes container(bundle.data() + at + 4, len);
        at += 4 + len;
        k += 1;
        if (k - 1 < start) continue;
        std::size_t n = k - 1;
        auto programs = [&]() -> Result<std::vector<NativeProgram>> {
            auto c = Container::parse(container);
            if (!c) return std::unexpected(c.error());
            const Part* dxil = c->part(FourCC::DXIL);
            if (!dxil) return std::unexpected(ShaderError::malformed("no DXIL part"));
            return native_programs(dxil->data);
        }();
        if (!programs) {
            put(std::format("{} {} / {}\n", n, programs.error().to_string(), programs.error().debug()));
            continue;
        }
        std::string out = std::format("{} programs {}\n", n, programs->size());
        for (std::size_t i = 0; i < programs->size(); ++i) {
            const NativeProgram& p = (*programs)[i];
            std::string io = std::format("{} {} {}", list_debug(p.layout), list_debug(p.used), debug(p.io));
            if (!verbose) io = std::format("{:016x}", fnv1a(io));
            out += std::format("{}.{} {} {} {} io {} code {} {:016x}\n", n, i, debug(p.stage), p.wave64, p.vgprs, io,
                               p.code.size(), fnv1a(Bytes(p.code)));
            if (lanes) {
                out += std::format("{}.{} {}\n", n, i, lanes_line(container, p, verbose));
                continue;
            }
            // the program as the translator builds it, where that differs: patched code
            // (export patches, rules by hash) or a spilled user-data table
            if (spill::is_spilled(p) || p.patched_code() != p.code) {
                auto sp = spill::build(p);
                if (!sp) {
                    out += std::format("{}.{} spill {} / {}\n", n, i, sp.error().to_string(), sp.error().debug());
                } else {
                    out += std::format("{}.{} spill {}\n", n, i, form(std::move(*sp), verbose));
                }
            }
            auto built = ir::build(p.code, p.wave64, p.vgprs);
            if (!built) {
                out += std::format("{}.{} ir {} / {}\n", n, i, built.error().to_string(), built.error().debug());
            } else {
                // (the stripped forms are the crate's own: checked through `translate`)
                if (rust::env_var("LARP_DUMP_BUILD_ONLY")) {
                    out += std::format("{}.{} ir {}\n", n, i, built->blocks.size());
                } else {
                    out += std::format("{}.{} ir {}\n", n, i, form(std::move(*built), verbose));
                }
            }
        }
        put(out);
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.push_back(rust::from_utf16_lossy(argv[i]));
    }
    if (args.size() == 4 && args[0] == "--translate") {
        auto num = [&](std::size_t i) { return static_cast<std::size_t>(std::strtoull(args[i].c_str(), nullptr, 10)); };
        translate_mode(args[1], num(2), num(3));
        return 0;
    }
    if (args.size() == 4 && args[0] == "--rect") {
        auto num = [&](std::size_t i) { return static_cast<std::size_t>(std::strtoull(args[i].c_str(), nullptr, 10)); };
        rect_mode(args[1], num(2), num(3));
        return 0;
    }
    if (args.size() == 5 && (args[0] == "--ir" || args[0] == "--lanes")) {
        auto num = [&](std::size_t i) { return static_cast<std::size_t>(std::strtoull(args[i].c_str(), nullptr, 10)); };
        ir_mode(args[1], num(2), num(3), num(4) != 0, args[0] == "--lanes");
        return 0;
    }
    if (args.size() == 3 && args[0] == "--gfx10") {
        gfx10_mode(std::strtoull(args[1].c_str(), nullptr, 10), std::strtoull(args[2].c_str(), nullptr, 10));
        return 0;
    }
    if (!args.empty() && args[0] == "--constants") {
        std::string out;
        constants(out);
        put(out);
        return 0;
    }
    if (args.size() >= 3 && args[0] == "--fuzz") {
        Rng rng{std::strtoull(args[1].c_str(), nullptr, 10) | 1};
        const std::uint64_t count = std::strtoull(args[2].c_str(), nullptr, 10);
        for (std::size_t a = 3; a < args.size(); ++a) {
            const Buf original = read_file(args[a]);
            for (std::uint64_t n = 0; n < count; ++n) {
                const Buf copy = damage(original, rng);
                const std::string text = dump(copy);
                std::string last;
                for (std::size_t at = 0; at < text.size();) {
                    std::size_t end = text.find('\n', at);
                    std::string_view line(text.data() + at, (end == std::string::npos ? text.size() : end) - at);
                    if (line.starts_with("container")) {
                        last = line;
                    }
                    at = end == std::string::npos ? text.size() : end + 1;
                }
                put(std::format("{} {} {:016x} {}\n", args[a], n, fnv1a(text), last));
            }
        }
        return 0;
    }
    std::vector<std::string> files;
    for (const std::string& a : args) {
        if (a.starts_with('@')) {
            std::ifstream list(std::filesystem::path(rust::to_utf16(a.substr(1))));
            std::string line;
            while (std::getline(list, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                    line.pop_back();
                }
                if (!line.empty()) {
                    files.push_back(line);
                }
            }
        } else {
            files.push_back(a);
        }
    }
    for (const std::string& path : files) {
        const Buf data = read_file(path);
        put(std::format("== {}\n{}", path, dump(data)));
    }
    return 0;
}
