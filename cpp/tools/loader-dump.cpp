// loader-dump: prints what larp-loader computes, in the same format as
// crates/larp-loader/examples/loader-dump.rs, so the two can be diffed.
//
//   loader-dump FILE...                     `prepare` on each file
//   loader-dump @LIST                       the files named in LIST, one per line
//   loader-dump --fuzz SEED COUNT FILE...   `prepare` on COUNT damaged copies of each file
//   loader-dump --map SEED COUNT DLL...     function_ends, the data search and move_data
//   loader-dump --emulate SEED COUNT [--full]
//   loader-dump --patch                     detour, replace, patch, call_site, call_stub
//   loader-dump --misc SEED COUNT           is_call_to
//   loader-dump --thunks                    linked and generated hooks
//   loader-dump --load TITLE CACHE          map, bind test imports and install replay
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <format>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <Zydis/Decoder.h>

#include "larp/loader/loader.hpp"

extern "C" void larp_replay_thunk();
extern "C" void larp_after_thunk();

namespace {
namespace loader = larp::loader;
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Bytes = std::vector<u8>;

// xorshift64*, the same sequence as pe-dump.
struct Rng {
    u64 s;
    u64 next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 2685821657736338717ull;
    }
};

u64 fnv_bytes(const u8* p, size_t n) {
    u64 h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; ++i) {
        h = (h ^ p[i]) * 0x100000001b3ull;
    }
    return h;
}
u64 fnv1a(const std::string& t) { return fnv_bytes(reinterpret_cast<const u8*>(t.data()), t.size()); }

std::string hex(const u8* p, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += std::format("{:02x}", p[i]);
    }
    return s;
}
std::string hex(const Bytes& b) { return hex(b.data(), b.size()); }

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    size_t at = 0;
    while ((at = s.find(from, at)) != std::string::npos) {
        s.replace(at, from.size(), to);
        at += to.size();
    }
    return s;
}

Bytes read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// ------------------------------------------------------------------ prepare

std::string summary(const Bytes& data) {
    auto prepared = loader::prepare(data);
    if (!prepared) {
        return "prepare error: " + prepared.error().message() + "\n";
    }
    const auto& p = *prepared;
    u64 changed = ~0ull;
    if (p.bytes.size() == data.size()) {
        changed = 0;
        for (size_t i = 0; i < data.size(); ++i) {
            changed += p.bytes[i] != data[i];
        }
    }
    return std::format("prepared {} hash {} out {} len {} changed {} imports {} delay {} tls {} entry {:x}\n",
                       p.file_name(), loader::hash_hex(p.original_hash), loader::hash_hex(loader::blake3_hash(p.bytes)),
                       p.bytes.size(), changed, p.info.imports.size(), p.info.delay_imports.size(),
                       p.info.tls.has_value(), p.info.entry_rva);
}

Bytes damage(const Bytes& original, Rng& rng) {
    Bytes d = original;
    if (d.empty()) {
        return d;
    }
    const u64 changes = 1 + rng.next() % 8;
    for (u64 c = 0; c < changes; ++c) {
        const u64 r = rng.next();
        const u64 window = (r & 1) ? d.size() : std::min<u64>(d.size(), 1024);
        const u64 at = (r >> 8) % window;
        d[at] = u8(rng.next());
    }
    if (rng.next() % 10 == 0) {
        d.resize(size_t(rng.next() % d.size()));
    }
    return d;
}

// ---------------------------------------------------------------------- map

u32 u32_at(const u8* b, size_t at) {
    u32 v;
    std::memcpy(&v, b + at, 4);
    return v;
}
unsigned u16_at(const u8* b, size_t at) {
    return b[at] | (b[at + 1] << 8);
}

struct Section {
    u32 rva, size;
    bool exec;
};

void dump_map(std::string& out, const std::string& path, u64 seed, u64 count) {
    out += std::format("== {}\n", path);
    const std::wstring wide(path.begin(), path.end());
    const auto module = LoadLibraryExW(wide.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!module) {
        out += "not loaded\n";
        return;
    }
    const size_t base = reinterpret_cast<size_t>(module);
    const u8* head = reinterpret_cast<const u8*>(base);
    const size_t nt = u32_at(head, 0x3c);
    const size_t sections_n = u16_at(head, nt + 6);
    const size_t opt_size = u16_at(head, nt + 20);
    const size_t opt = nt + 24;
    const u32 image_size = u32_at(head, opt + 56);
    const u32 exc_rva = u32_at(head, opt + 112 + 3 * 8);
    const u32 exc_size = u32_at(head, opt + 112 + 3 * 8 + 4);
    std::vector<Section> sections;
    for (size_t i = 0; i < sections_n; ++i) {
        const size_t s = opt + opt_size + i * 40;
        if (s + 40 > 0x1000) {
            break;
        }
        const u32 vsize = u32_at(head, s + 8);
        const u32 rva = u32_at(head, s + 12);
        const u32 raw = u32_at(head, s + 16);
        const u32 flags = u32_at(head, s + 36);
        sections.push_back({rva, std::max(vsize, std::min(raw, vsize)), (flags & 0x20000000u) != 0});
    }
    out += std::format("sections {} size {:x} functions {}\n", sections.size(), image_size, exc_size / 12);

    std::vector<u32> starts;
    const u8* table = nullptr;
    size_t table_len = 0;
    if (exc_rva != 0 && exc_size >= 12) {
        table = reinterpret_cast<const u8*>(base + exc_rva);
        table_len = exc_size;
    }
    const size_t entries = table_len / 12;
    {
        const size_t step = std::max<size_t>(entries / 300, 1);
        size_t taken = 0;
        for (size_t i = 0; i < entries && taken < 300; i += step, ++taken) {
            starts.push_back(u32_at(table, i * 12));
        }
    }
    Rng rng{seed | 1};
    std::vector<const Section*> code;
    for (const auto& s : sections) {
        if (s.exec && s.size > 64) {
            code.push_back(&s);
        }
    }
    for (int i = 0; i < 100; ++i) {
        if (code.empty()) {
            break;
        }
        const Section* s = code[rng.next() % code.size()];
        starts.push_back(s->rva + u32(rng.next() % u64(s->size - 16)));
    }
    starts.push_back(0);
    starts.push_back(image_size - 1);
    const auto ends = loader::function_ends(base, starts);
    std::string text;
    for (size_t i = 0; i < starts.size(); ++i) {
        text += ends[i] ? std::format("{:x} {:x}\n", starts[i], *ends[i]) : std::format("{:x} -\n", starts[i]);
    }
    out += std::format("function_ends {} hash {:016x}\n", starts.size(), fnv1a(text));
    for (size_t i = 0; i < starts.size() && i < 8; ++i) {
        out += ends[i] ? std::format("  {:x} {:x}\n", starts[i], *ends[i]) : std::format("  {:x} -\n", starts[i]);
    }

    std::vector<u32> candidates;
    for (size_t k = 0; k < code.size() && k < 2; ++k) {
        const Section& s = *code[k];
        const u8* bytes = reinterpret_cast<const u8*>(base + s.rva);
        const size_t limit = std::min<size_t>(s.size, 1 << 22);
        for (size_t i = 0; i + 7 <= limit; ++i) {
            if ((bytes[i] == 0x48 || bytes[i] == 0x4C) && bytes[i + 1] == 0x8D && (bytes[i + 2] & 0xC7) == 0x05) {
                std::int32_t d;
                std::memcpy(&d, bytes + i + 3, 4);
                const std::int64_t to = std::int64_t(s.rva) + std::int64_t(i) + 7 + d;
                if (to >= 0 && std::uint64_t(to) < image_size) {
                    const u32 t = u32(to);
                    for (const auto& ds : sections) {
                        if (!ds.exec && t >= ds.rva && u32(t + 16) <= u32(ds.rva + ds.size)) {
                            candidates.push_back(t);
                            break;
                        }
                    }
                }
            }
        }
    }
    out += std::format("candidates {}\n", candidates.size());
    if (candidates.empty()) {
        return;
    }
    std::vector<u32> used;
    for (u64 n = 0; n < count; ++n) {
        const u32 rva = candidates[rng.next() % candidates.size()];
        if (std::any_of(used.begin(), used.end(), [&](u32 u) { return rva < u + 16 && u < rva + 16; })) {
            out += std::format("range {} {:x} overlaps\n", n, rva);
            continue;
        }
        loader::Moved moved;
        moved.rva = rva;
        moved.len = 1 + u32(rng.next() % 16);
        moved.room = moved.len + u32(rng.next() % 4);
        moved.sites = 0;
        const u32 len = moved.len;
        {
            auto probe = loader::detail::search(base, std::span(&moved, 1));
            if (!probe && probe.error().kind == loader::MoveError::Kind::Sites) {
                moved.sites = probe.error().found;
            }
        }
        auto searched = loader::detail::search(base, std::span(&moved, 1));
        if (!searched) {
            out += std::format("range {} {:x}+{:x} search error: {}\n", n, rva, len, searched.error().message());
            continue;
        }
        const auto& sr = *searched;
        std::string h;
        for (const auto& s : sr.sites) {
            h += std::format("{:x} {}\n", s.field, s.range);
        }
        for (const auto& r : sr.code) {
            h += std::format("{:x}-{:x}\n", r.first, r.second);
        }
        out += std::format("range {} {:x}+{:x} sites {} lowest {:x} highest {:x} code {} hash {:016x}\n", n, rva, len,
                           sr.sites.size(), sr.lowest, sr.highest, sr.code.size(), fnv1a(h));
        loader::Moved wrong = moved;
        wrong.sites = u32(sr.sites.size()) + 1;
        auto w = loader::move_data(base, std::span(&wrong, 1));
        out += w ? "  wrong count: moved\n" : std::format("  wrong count: {}\n", w.error().message());
        if (sr.sites.empty()) {
            continue;
        }
        loader::Moved right = moved;
        right.sites = u32(sr.sites.size());
        const auto* source = reinterpret_cast<const u8*>(base + rva);
        const Bytes original(source, source + len);
        auto m = loader::move_data(base, std::span(&right, 1));
        if (!m) {
            out += std::format("  move error: {}\n", m.error().message());
            continue;
        }
        used.push_back(rva);
        const size_t home = (*m)[0];
        std::string hh;
        for (const auto& s : sr.sites) {
            std::int32_t d;
            std::memcpy(&d, reinterpret_cast<const void*>(base + s.field), 4);
            const size_t aimed = base + s.field + 4 + size_t(std::int64_t(d));
            hh += std::format("{:x} {:x}\n", s.field, u64(aimed - home));
        }
        if (!std::equal(original.begin(), original.end(), reinterpret_cast<const u8*>(home))) {
            throw std::runtime_error("move_data changed the source bytes");
        }
        out += std::format("  moved homes {} hash {:016x} data preserved\n", m->size(), fnv1a(hh));
    }
}

// ------------------------------------------------------------------ emulate

constexpr size_t SCRATCH = 0x5000;

std::string norm(size_t base, u64 v) {
    if (v >= base && v <= base + 0x8000) {
        return std::format("@{:x}", v - base);
    }
    return std::format("{:x}", v);
}

u64 pick_pointer(Rng& rng, size_t base) {
    switch (rng.next() % 6) {
    case 0: return rng.next();
    case 1: return u64(base) + rng.next() % SCRATCH;
    case 2: return u64(base) + (rng.next() % (SCRATCH / 64)) * 64;
    case 3: return u64(base) + SCRATCH - rng.next() % 256;
    case 4: return rng.next() & 0xffffffffull;
    default: return u64(base) + rng.next() % 0x8000;
    }
}

void push4(Bytes& b, u32 v) {
    for (int i = 0; i < 4; ++i) {
        b.push_back(u8(v >> (8 * i)));
    }
}

Bytes make_template(Rng& rng) {
    const u64 r = rng.next();
    Bytes b;
    switch (r % 16) {
    case 0:
    case 1:
        if (r & 0x100) {
            b.push_back(0x67);
        }
        b.insert(b.end(), {0x0F, 0x01, 0xFC});
        break;
    case 2:
    case 3:
    case 4: {
        b.insert(b.end(), {0x0F, 0x01, 0xFC, 0x48, 0x83, 0xC0, 0x40});
        const u8 reg = u8((r >> 12) % 8);
        const bool ext = ((r >> 16) & 1) != 0;
        b.push_back(ext ? 0x49 : 0x48);
        if ((r >> 20) & 1) {
            b.insert(b.end(), {0x3B, u8(0xC0 | reg)});
        } else {
            b.insert(b.end(), {0x39, u8(0xC0 | (reg << 3))});
        }
        const u8 back = (r >> 24) % 8 == 0 ? 0xF3 : 0xF4;
        b.insert(b.end(), {0x72, back});
        break;
    }
    case 5:
        b.insert(b.end(), {0x0F, 0x01, 0xFD});
        break;
    case 6:
    case 7:
        b.push_back(0xF3);
        if (r & 0x100) {
            b.push_back(0x41);
        }
        b.insert(b.end(), {0x0F, 0xC7, u8(0xF8 | ((r >> 12) & 7))});
        break;
    case 8:
        b.insert(b.end(), {0x0F, 0x01, 0xFA});
        break;
    case 9:
        b.insert(b.end(), {0x0F, 0x01, 0xFB});
        break;
    case 10:
    case 11: {
        if (r & 0x100) {
            b.push_back(0x66);
        }
        if (r & 0x200) {
            b.push_back(u8(0x40 | ((r >> 12) & 0xF)));
        }
        b.insert(b.end(), {0x0F, 0xAE});
        const u8 md = u8((r >> 20) % 3);
        const u8 rm = u8((r >> 24) % 8);
        b.push_back(u8((md << 6) | (6 << 3) | rm));
        if (rm == 4) {
            b.push_back(u8(r >> 28));
        }
        if (md == 0 && rm == 5) {
            push4(b, u32(r >> 32));
        } else if (md == 1) {
            b.push_back(u8(r >> 36));
        } else if (md == 2) {
            push4(b, u32(r >> 32));
        }
        break;
    }
    case 12:
    case 13:
    case 14: {
        b.push_back(r % 16 == 14 ? 0xF2 : 0x66);
        if (r & 0x100) {
            b.push_back(u8(0x40 | ((r >> 12) & 0xF)));
        }
        if (r & 0x200) {
            const u8 modrm = r % 16 == 14 ? u8(0xC0 | ((r >> 16) & 0x3F)) : u8(0xC0 | ((r >> 16) & 7));
            b.insert(b.end(), {0x0F, 0x78, modrm, u8(r >> 24), u8(r >> 32)});
        } else {
            b.insert(b.end(), {0x0F, 0x79, u8(0xC0 | ((r >> 16) & 0x3F))});
        }
        break;
    }
    default: {
        const u64 n = 1 + (r >> 8) % 15;
        for (u64 i = 0; i < n; ++i) {
            b.push_back(u8(rng.next()));
        }
        break;
    }
    }
    if (rng.next() % 8 == 0 && !b.empty()) {
        const size_t at = size_t(rng.next() % b.size());
        b[at] = u8(rng.next());
    }
    return b;
}

void dump_emulate(std::string& out, u64 seed, u64 count, bool full) {
    SetThreadAffinityMask(GetCurrentThread(), 1);
    const size_t base =
        reinterpret_cast<size_t>(VirtualAlloc(nullptr, SCRATCH, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (base == 0) {
        out += "no memory\n";
        return;
    }
    // The third page is never accessible, and stays so: the emulation remembers what it learns of memory.
    DWORD old = 0;
    VirtualProtect(reinterpret_cast<void*>(base + 0x2000), 0x1000, PAGE_NOACCESS, &old);
    Rng rng{seed | 1};
    for (u64 n = 0; n < count; ++n) {
        u8* mem = reinterpret_cast<u8*>(base);
        for (size_t i = 0; i < SCRATCH; ++i) {
            if (i / 0x1000 != 2) {
                mem[i] = u8(0xA0 | (i & 0x0F));
            }
        }
        const Bytes code = make_template(rng);
        const u64 place = rng.next() % 5;
        size_t at;
        switch (place) {
        case 0: at = 0x100; break;
        case 1: at = 0x1000 - std::min<size_t>(code.size(), 0x1000) + size_t(rng.next() % (code.size() + 1)) % 4; break;
        case 2: at = 0x1000 - size_t(rng.next() % 16); break;
        case 3: at = 0x2000 - code.size() - size_t(rng.next() % 4); break;
        default: at = 0x200 + size_t(rng.next() % 0x100); break;
        }
        std::memcpy(mem + at, code.data(), code.size());
        for (size_t i = 0; i < 8; ++i) {
            const u8 value = u8(rng.next());
            if (at + code.size() + i < 0x2000) {
                mem[at + code.size() + i] = value;
            }
        }
        CONTEXT ctx;
        std::memset(&ctx, 0, sizeof ctx);
        ctx.Rip = base + at;
        ctx.EFlags = (u32(rng.next()) & 0x0CD5u) | 2;
        ctx.Rax = pick_pointer(rng, base);
        ctx.Rcx = pick_pointer(rng, base);
        ctx.Rdx = pick_pointer(rng, base);
        ctx.Rbx = pick_pointer(rng, base);
        ctx.Rsp = pick_pointer(rng, base);
        ctx.Rbp = pick_pointer(rng, base);
        ctx.Rsi = pick_pointer(rng, base);
        ctx.Rdi = pick_pointer(rng, base);
        ctx.R8 = pick_pointer(rng, base);
        ctx.R9 = pick_pointer(rng, base);
        ctx.R10 = pick_pointer(rng, base);
        ctx.R11 = pick_pointer(rng, base);
        ctx.R12 = pick_pointer(rng, base);
        ctx.R13 = pick_pointer(rng, base);
        ctx.R14 = pick_pointer(rng, base);
        ctx.R15 = pick_pointer(rng, base);
        if (rng.next() % 3 != 0) {
            const u64 limit = u64(base) + (rng.next() % (SCRATCH / 64) + 1) * 64;
            switch (rng.next() % 4) {
            case 0: ctx.Rcx = limit; break;
            case 1: ctx.Rdx = limit; break;
            case 2: ctx.R8 = limit; break;
            default: ctx.Rbx = limit; break;
            }
            if (rng.next() % 2 == 0) {
                ctx.Rax = u64(base) + (rng.next() % (SCRATCH / 64)) * 64;
            }
        }
        for (auto& x : ctx.FltSave.XmmRegisters) {
            x.Low = rng.next();
            x.High = std::int64_t(rng.next());
        }
        bool masked = false;
        const bool rdpru = code.size() >= 3 && code[0] == 0x0F && code[1] == 0x01 && code[2] == 0xFD;
        const int ret = loader::emulate(ctx);
        if (rdpru && u32(ctx.Rcx) <= 1) {
            masked = true;
            ctx.Rax = 0;
            ctx.Rdx = 0;
        }
        std::string text = std::format("ret {} rip {} flags {:x}\n", ret, norm(base, ctx.Rip), ctx.EFlags);
        const u64 regs[16] = {ctx.Rax, ctx.Rcx, ctx.Rdx, ctx.Rbx, ctx.Rsp, ctx.Rbp, ctx.Rsi, ctx.Rdi,
                              ctx.R8,  ctx.R9,  ctx.R10, ctx.R11, ctx.R12, ctx.R13, ctx.R14, ctx.R15};
        for (int i = 0; i < 16; ++i) {
            text += std::format(" r{}={}", i, norm(base, regs[i]));
        }
        text += "\n";
        for (int i = 0; i < 16; ++i) {
            text += std::format(" x{}={:x}:{:x}", i, u64(ctx.FltSave.XmmRegisters[i].Low),
                                u64(ctx.FltSave.XmmRegisters[i].High));
        }
        text += "\n";
        Bytes seen(mem, mem + 0x2000);
        seen.insert(seen.end(), mem + 0x3000, mem + SCRATCH);
        text += std::format("mem {:016x} masked {}\n", fnv_bytes(seen.data(), seen.size()), masked);
        if (full) {
            out += std::format("case {} bytes {} at {:x}\n", n, hex(code), at);
            out += text;
        } else {
            out += std::format("case {} bytes {} ret {} hash {:016x}\n", n, hex(code), ret, fnv1a(text));
        }
    }
}

// -------------------------------------------------------------------- patch

std::string result_text(const loader::DetourResult<void>& r) {
    return r ? "ok" : "error: " + r.error().message();
}

std::int32_t i32_at(size_t address) {
    std::int32_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(address), 4);
    return v;
}

void dump_patch(std::string& out) {
    const size_t base =
        reinterpret_cast<size_t>(VirtualAlloc(nullptr, 0x4000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    u8* mem = reinterpret_cast<u8*>(base);
    const u8 func[24] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D,
                         0x05, 0x10, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9, 0x90, 0x90, 0x90, 0xC3};
    for (size_t f = 0; f < 8; ++f) {
        std::memcpy(mem + f * 0x40, func, sizeof func);
    }
    const size_t hook = base + 0x800;
    std::atomic<size_t> original{0};
    auto span = [&](size_t n) { return std::span<const u8>(func, n); };
    auto no_rip = std::span<const size_t>();
    auto target_text = [](std::string s, size_t target) { return replace_all(std::move(s), std::format("{:#x}", target), "<target>"); };
    auto describe = [&](const char* what, size_t f, size_t len) {
        out += std::format("{} code {}\n", what, hex(mem + f * 0x40, len));
    };

    size_t target = base;
    auto r = loader::detour(target, span(10), no_rip, hook, original);
    out += std::format("detour 10: {}\n", result_text(r));
    if (r) {
        const size_t relay = (target + 5) + size_t(std::int64_t(i32_at(target + 1)));
        const size_t copy = original.load();
        out += std::format("  entry {} {}\n", hex(reinterpret_cast<const u8*>(target), 1), hex(reinterpret_cast<const u8*>(target) + 5, 5));
        out += std::format("  copy at relay+{}\n", copy - relay);
        const u8* slot = reinterpret_cast<const u8*>(relay);
        u64 hook_at;
        std::memcpy(&hook_at, slot + 6, 8);
        out += std::format("  relay {} hook+{:x} {} {}\n", hex(slot, 6), hook_at - u64(base), hex(slot + 14, 10), hex(slot + 24, 6));
        u64 back;
        std::memcpy(&back, slot + 14 + 10 + 6, 8);
        out += std::format("  back {:x}\n", back - u64(target));
    }
    target = base + 0x40;
    const size_t rip13[] = {13};
    r = loader::detour(target, span(17), rip13, hook, original);
    out += std::format("detour 17 rip: {}\n", result_text(r));
    if (r) {
        const size_t relay = (target + 5) + size_t(std::int64_t(i32_at(target + 1)));
        const size_t copy = original.load();
        out += std::format("  entry {} {}\n", hex(reinterpret_cast<const u8*>(target), 1), hex(reinterpret_cast<const u8*>(target) + 5, 12));
        out += std::format("  copy at relay+{}\n", copy - relay);
        const u8* slot = reinterpret_cast<const u8*>(relay);
        std::int32_t field;
        std::memcpy(&field, slot + 14 + 13, 4);
        const size_t aimed = (copy + 13 + 4) + size_t(std::int64_t(field));
        out += std::format("  aims at target+{}\n", aimed - target);
        u64 hook_at;
        std::memcpy(&hook_at, slot + 6, 8);
        out += std::format("  relay {} hook+{:x} {}\n", hex(slot, 6), hook_at - u64(base), hex(slot + 14, 13));
    }
    r = loader::detour(base + 0x80, span(4), no_rip, hook, original);
    out += std::format("detour 4: {}\n", result_text(r));
    r = loader::detour(base + 0x80, span(20), no_rip, hook, original);
    out += std::format("detour 20: {}\n", result_text(r));
    const size_t rip7[] = {7};
    r = loader::detour(base + 0x80, span(10), rip7, hook, original);
    out += std::format("detour rip at 7 of 10: {}\n", result_text(r));
    u8 other[24];
    std::memcpy(other, func, sizeof func);
    other[3] ^= 1;
    r = loader::detour(base + 0x80, std::span<const u8>(other, 10), no_rip, hook, original);
    out += std::format("detour other code: {}\n", target_text(result_text(r), base + 0x80));
    describe("after", 2, 10);

    r = loader::replace(base + 0xC0, span(10), hook);
    out += std::format("replace 10: {}\n", result_text(r));
    describe("  after", 3, 10);
    r = loader::replace(base + 0xC0, span(10), hook);
    out += std::format("replace again: {}\n", target_text(result_text(r), base + 0xC0));
    r = loader::replace(base + 0x100, span(3), hook);
    out += std::format("replace 3: {}\n", result_text(r));
    const size_t far_hook = 0x7FF012345678ull;
    r = loader::replace(base + 0x100, span(6), far_hook);
    out += std::format("replace far: {}\n", result_text(r));
    if (r) {
        const size_t relay = (base + 0x100 + 5) + size_t(std::int64_t(i32_at(base + 0x100 + 1)));
        out += std::format("  entry tail {}\n", hex(reinterpret_cast<const u8*>(base + 0x100 + 5), 1));
        out += std::format("  relay {}\n", hex(reinterpret_cast<const u8*>(relay), 14));
    }

    std::array<u8, 5> call = {0xE8, 0x10, 0x20, 0x30, 0x00};
    std::memcpy(mem + 0x180, call.data(), 5);
    r = loader::call_site(base + 0x180, call, hook);
    out += std::format("call_site: {}\n", result_text(r));
    out += std::format("  now {}\n", hex(mem + 0x180, 5));
    r = loader::call_site(base + 0x180, call, hook);
    out += std::format("call_site again: {}\n", target_text(result_text(r), base + 0x180));
    call[0] = 0xE9;
    std::memcpy(mem + 0x1C0, call.data(), 5);
    r = loader::call_site(base + 0x1C0, call, hook);
    out += std::format("call_site jmp: {}\n", target_text(result_text(r), base + 0x1C0));

    const u8 six[6] = {1, 2, 3, 4, 5, 6};
    std::memcpy(mem + 0x200, six, 6);
    const u8 o3[] = {1, 2, 3}, n3[] = {9, 8, 7}, o2[] = {9, 8}, n1[] = {9};
    r = loader::patch(base + 0x200, o3, n3);
    out += std::format("patch: {}\n", result_text(r));
    out += std::format("  now {}\n", hex(mem + 0x200, 6));
    r = loader::patch(base + 0x200, o3, n3);
    out += std::format("patch again: {}\n", target_text(result_text(r), base + 0x200));
    r = loader::patch(base + 0x200, o2, n1);
    out += std::format("patch length: {}\n", result_text(r));
    r = loader::patch(base + 0x200, std::span<const u8>(), std::span<const u8>());
    out += std::format("patch empty: {}\n", result_text(r));

    const u8 old7[7] = {0x48, 0x8D, 0x05, 1, 0, 0, 0};
    std::memcpy(mem + 0x240, old7, 7);
    const u8 stub[4] = {0x48, 0x31, 0xC0, 0xC3};
    r = loader::call_stub(base + 0x240, old7, stub);
    out += std::format("call_stub: {}\n", result_text(r));
    if (r) {
        const size_t at = (base + 0x240 + 5) + size_t(std::int64_t(i32_at(base + 0x240 + 1)));
        out += std::format("  now {} {}\n", hex(mem + 0x240, 1), hex(mem + 0x245, 2));
        out += std::format("  stub {}\n", hex(reinterpret_cast<const u8*>(at), sizeof stub));
    }
    r = loader::call_stub(base + 0x280, std::span<const u8>(old7, 4), stub);
    out += std::format("call_stub short: {}\n", result_text(r));
    const Bytes big(0x80, 0x90);
    r = loader::call_stub(base + 0x280, old7, big);
    out += std::format("call_stub big: {}\n", result_text(r));

    auto nd = loader::near_data(base + 0x300, 64);
    if (nd) {
        const u8* p = reinterpret_cast<const u8*>(*nd);
        bool zeroed = true;
        for (int i = 0; i < 64; ++i) {
            zeroed = zeroed && p[i] == 0;
        }
        const std::int64_t distance = std::int64_t(*nd) - std::int64_t(base);
        out += std::format("near_data: ok zeroed {} near {}\n", zeroed, (distance < 0 ? -distance : distance) < 0x70000000);
    } else {
        out += std::format("near_data: error {}\n", nd.error().message());
    }
}

// --------------------------------------------------------------------- misc

void dump_misc(std::string& out, u64 seed, u64 count) {
    Rng rng{seed | 1};
    for (u64 n = 0; n < count; ++n) {
        const size_t len = size_t(rng.next() % 24);
        Bytes code(len);
        for (auto& b : code) {
            b = u8(rng.next());
        }
        const size_t site = 0x1000 + size_t(rng.next() % 64);
        if (rng.next() % 2 == 0 && !code.empty()) {
            code[0] = 0xE8;
        }
        size_t to = site + size_t(rng.next() % 64);
        if (rng.next() % 2 == 0 && code.size() >= 5) {
            std::int32_t rel;
            std::memcpy(&rel, code.data() + 1, 4);
            to = size_t(std::int64_t(site) + 5 + rel);
        }
        const bool r = loader::callhook::is_call_to(code, site, to);
        out += std::format("is_call_to {} {} {} {:x} {}\n", n, hex(code), site, to, r);
    }
}

// --------------------------------------------------------------- decode, console

void dump_decode(std::string& out) {
    Bytes image(0x600, 0x90);
    std::fill_n(image.begin(), 0x200, u8{0});
    image[0] = 'M';
    image[1] = 'Z';
    image[0x3c] = 0x40;
    image[0x40] = 'P';
    image[0x41] = 'E';
    image[0x58] = 0x0b;
    image[0x59] = 0x02;
    const u32 starts[4] = {0x200, 0x300, 0x400, 0x500};
    const u8 leaf[] = {0x48, 0x8d, 0x05, 0xc3, 0, 0, 0, 0xc3};
    std::copy(std::begin(leaf), std::end(leaf), image.begin() + 0x200);
    image[0x300] = 0xc2;
    image[0x301] = 0x08;
    image[0x302] = 0;
    image[0x500] = 0x0f;
    image[0x501] = 0x0b;
    image[0x502] = 0xc3;
    const auto ends = loader::function_ends(reinterpret_cast<size_t>(image.data()), starts);
    for (size_t i = 0; i < 4; ++i) {
        out += std::format("leaf {:x} {}\n", starts[i], ends[i] ? std::format("{:x}", *ends[i]) : "-");
    }
}

void dump_console(std::string& out) {
    alignas(64) u8 code[64];
    const Bytes examples[5] = {
        {0x0f, 0x01, 0xfa}, {0x0f, 0x01, 0xfb}, {0x0f, 0x01, 0xfd}, {0x66, 0x0f, 0x78, 0xc0, 0x08, 4}, {0x0f, 0x0b}};
    for (size_t i = 0; i < 5; ++i) {
        std::memset(code, 0, sizeof code);
        std::memcpy(code, examples[i].data(), examples[i].size());
        CONTEXT ctx;
        std::memset(&ctx, 0, sizeof ctx);
        const u64 start = reinterpret_cast<u64>(code);
        ctx.Rip = start;
        ctx.Rax = 0xfedcb;
        ctx.Rcx = 2;
        ctx.Rdx = 0x1234;
        ctx.FltSave.XmmRegisters[0].Low = 0x76543210;
        ctx.FltSave.XmmRegisters[0].High = 1;
        const int handled = loader::emulate(ctx);
        const auto& xmm = ctx.FltSave.XmmRegisters[0];
        out += std::format("console {} {} {} {:x} {:x} {:x} {:x}\n", i, handled, ctx.Rip - start, ctx.Rax, ctx.Rdx,
                           u64(xmm.Low), u64(xmm.High));
    }
}

class ProbeResolver final : public loader::ImportResolver {
public:
    loader::Resolution resolve(std::string_view, const larp::pe::ImportSymbol&) const override {
        return loader::Resolution::missing();
    }
};

void dump_load(std::string& out, const std::string& file, const std::string& cache) {
    const auto prepared = loader::prepare(read_file(file));
    if (!prepared) {
        throw std::runtime_error(prepared.error().message());
    }
    const auto image = loader::load(*prepared, std::filesystem::path(cache));
    if (!image) {
        throw std::runtime_error(image.error().message());
    }
    const auto report = image->bind_imports(ProbeResolver{}, loader::UnimplementedPolicy::ReturnZero);
    if (!report || report->missing.empty()) {
        throw std::runtime_error("expected the title's imports to be bound to stubs");
    }
    for (const auto& entry : report->missing) {
        out += std::format("{} {}\n", entry.dll, entry.symbol);
    }
    out += std::format("bound {} {} {} {}\n", report->hle, report->host, report->title, report->missing.size());
    const auto base = image->base();
    const auto rva = image->info().entry_rva;
    const auto ends = loader::function_ends(base, std::span(&rva, 1));
    if (!ends[0] || *ends[0] <= rva) {
        throw std::runtime_error("cannot find the title entry function");
    }
    const size_t entry = base + rva;
    const loader::ReplayFunction function{entry, base + *ends[0], 0};
    if (!loader::replay_install(std::span(&function, 1)).empty()) {
        throw std::runtime_error("cannot install replay on the title entry function");
    }
    const size_t relay = entry + 5 + size_t(std::int64_t(i32_at(entry + 1)));
    const auto* relay_bytes = reinterpret_cast<const u8*>(relay);
    size_t stub;
    std::memcpy(&stub, relay_bytes + 6, sizeof stub);
    const auto* stub_bytes = reinterpret_cast<const u8*>(stub);
    Bytes code(stub_bytes, stub_bytes + 24);
    std::fill_n(code.begin() + 2, 8, u8{0});
    std::fill_n(code.begin() + 12, 8, u8{0});
    out += std::format("title replay {:x}..{:x} {} {}\n", rva, *ends[0], hex(relay_bytes, 6),
                       hex(code.data(), code.size()));

}


// Compare linked bytes, masking only displacements to external symbols.
void dump_asm(std::string& out, const char* name, const u8* code, bool replay) {
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    out += std::format("{}:\n", name);
    for (size_t offset = 0; offset < 512;) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, code + offset, 512 - offset, &ins, operands))) {
            throw std::runtime_error("cannot decode thunk");
        }
        Bytes bytes(code + offset, code + offset + ins.length);
        if (ins.mnemonic == ZYDIS_MNEMONIC_CALL && ins.raw.imm[0].is_relative) {
            std::fill_n(bytes.begin() + ins.raw.imm[0].offset, ins.raw.imm[0].size / 8, u8{0});
        }
        if (ins.mnemonic == ZYDIS_MNEMONIC_ADD && operands[1].type == ZYDIS_OPERAND_TYPE_MEMORY &&
            operands[1].mem.base == ZYDIS_REGISTER_RIP) {
            std::fill_n(bytes.begin() + ins.raw.disp.offset, ins.raw.disp.size / 8, u8{0});
        }
        out += hex(bytes.data(), bytes.size()) + "\n";
        if (replay ? ins.mnemonic == ZYDIS_MNEMONIC_RET :
                     ins.mnemonic == ZYDIS_MNEMONIC_JMP && operands[0].reg.value == ZYDIS_REGISTER_R11) {
            return;
        }
        offset += ins.length;
    }
    throw std::runtime_error("missing thunk terminator");
}

std::size_t thunk_argument;
std::size_t thunk_cookie;

void record_before(loader::callhook::Regs* regs) { thunk_argument = regs->rcx; }
void record_after(std::size_t first, std::size_t cookie) {
    thunk_argument = first;
    thunk_cookie = cookie;
}
void return_after(std::uint64_t, std::uint64_t*) {}

void dump_generated_thunks(std::string& out) {
    auto* page = static_cast<u8*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) {
        throw std::runtime_error("cannot allocate thunk test page");
    }
    const std::array<u8, 5> call = {0xe8, 0x17, 0, 0, 0};
    const u8 caller[] = {0x48, 0x83, 0xec, 0x28, 0xe8, 0x17, 0, 0, 0, 0x48, 0x83, 0xc4, 0x28, 0xc3};
    const u8 callee[] = {0x48, 0x8d, 0x41, 0x01, 0xc3};
    std::memcpy(page, caller, sizeof caller);
    std::memcpy(page + 32, callee, sizeof callee);
    std::memcpy(page + 64, caller, sizeof caller);
    std::memcpy(page + 96, callee, sizeof callee);
    const auto base = reinterpret_cast<size_t>(page);
    if (!loader::callhook::redirect_call(base + 4, base + 32, record_before) ||
        !loader::call_after(base + 68, call, record_after, 29)) {
        throw std::runtime_error("cannot install synthetic hooks");
    }
    const auto before_address = base + 9 + size_t(std::int64_t(i32_at(base + 5)));
    const auto* before = reinterpret_cast<const u8*>(before_address);
    Bytes code(before, before + 144);
    std::fill_n(code.begin() + 65, 8, u8{0});
    std::fill_n(code.end() - 8, 8, u8{0});
    out += "callhook before " + hex(code.data(), code.size()) + "\n";
    const auto after = loader::callhook::after_stub(return_after);
    const auto reused = loader::callhook::after_stub(return_after);
    if (!after || !reused || *reused != *after) {
        throw std::runtime_error("cannot reuse return stub");
    }
    const auto* after_bytes = reinterpret_cast<const u8*>(*after);
    code.assign(after_bytes, after_bytes + 47);
    std::fill_n(code.begin() + 25, 8, u8{0});
    out += "callhook return " + hex(code.data(), code.size()) + "\n";
    using Caller = std::size_t (*)(std::size_t);
    const auto before_result = reinterpret_cast<Caller>(page)(17);
    if (before_result != 18 || thunk_argument != 17) {
        throw std::runtime_error("before hook changed the call");
    }
    const auto after_result = reinterpret_cast<Caller>(page + 64)(23);
    if (after_result != 24 || thunk_argument != 23 || thunk_cookie != 29) {
        throw std::runtime_error("after hook changed the call");
    }
    out += "synthetic before and after calls passed\n";
    VirtualFree(page, 0, MEM_RELEASE);
}


void dump_thunks(std::string& out) {
    dump_generated_thunks(out);
    dump_asm(out, "replay", reinterpret_cast<const u8*>(&larp_replay_thunk), true);
    dump_asm(out, "after", reinterpret_cast<const u8*>(&larp_after_thunk), false);
}

}  // namespace

int main(int argc, char** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    std::vector<std::string> args(argv + 1, argv + argc);
    std::string out;
    auto num = [&](size_t i) { return i < args.size() ? std::strtoull(args[i].c_str(), nullptr, 10) : 0ull; };
    if (args.size() == 1 && args[0] == "--thunks") {
        dump_thunks(out);
    } else if (args.size() == 3 && args[0] == "--load") {
        dump_load(out, args[1], args[2]);
    } else if (args.size() == 1 && args[0] == "--decode") {
        dump_decode(out);
    } else if (args.size() == 1 && args[0] == "--console") {
        dump_console(out);
    } else if (args.size() >= 3 && args[0] == "--fuzz") {
        Rng rng{num(1) | 1};
        const u64 count = num(2);
        for (size_t f = 3; f < args.size(); ++f) {
            const Bytes original = read_file(args[f]);
            for (u64 n = 0; n < count; ++n) {
                const Bytes copy = damage(original, rng);
                const std::string text = summary(copy);
                out += std::format("{} {} {:016x} {}\n", args[f], n, fnv1a(text), text.substr(0, text.find('\n')));
            }
        }
    } else if (args.size() >= 3 && args[0] == "--map") {
        for (size_t f = 3; f < args.size(); ++f) {
            dump_map(out, args[f], num(1), num(2));
        }
    } else if (args.size() >= 3 && args[0] == "--emulate") {
        dump_emulate(out, num(1), num(2), args.size() > 3 && args[3] == "--full");
    } else if (!args.empty() && args[0] == "--patch") {
        dump_patch(out);
    } else if (args.size() >= 3 && args[0] == "--misc") {
        dump_misc(out, num(1), num(2));
    } else {
        std::vector<std::string> files;
        for (const auto& a : args) {
            if (!a.empty() && a[0] == '@') {
                std::ifstream list(a.substr(1));
                for (std::string line; std::getline(list, line);) {
                    if (!line.empty() && line.back() == '\r') {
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
        for (const auto& path : files) {
            const Bytes data = read_file(path);
            out += std::format("== {} ({} bytes)\n", path, data.size());
            out += summary(data);
        }
    }
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
