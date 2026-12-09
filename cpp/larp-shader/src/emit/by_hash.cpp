// Rules for single programs, keyed by hash (see by_hash.hpp).
#include "emit/by_hash.hpp"

#include <algorithm>
#include <cstring>

#include "emit/state.hpp"
#include "larp/shader/native.hpp"

namespace larp::shader::emit::by_hash {

namespace {

using ir::Reg;

// (code hash, the saved container and the program's name, what is overridden)
struct Row {
    std::uint64_t key = 0;
    std::string_view name;
    Rules rules;
};

// The replacement of CS_DefragHeap_ComputeRelocations' scan (0xcc..0x5dc), for
// the two builds of the program in CODE: see the comment of the first.
#include "emit/by_hash/defrag_scan.inc"

#include "emit/by_hash/code.inc"

constexpr std::uint32_t S_NOP = 0xBF800000;

#include "emit/by_hash/rules.inc"

#include "emit/by_hash/whole.inc"

// Programs whose LDS reads stay inside the group's memory in the lanes
// outside EXEC (`lower::with_idle_lds_reads`). The same holds for every
// program that reads LDS under a guard; the rule is by hash only so that the
// other programs' translations stay as they are.
#include "emit/by_hash/idle_lds_reads.inc"

// Programs that are one console wave per group and keep wave-uniform data in
// VGPRs: the lowering asks `alike` what every lane holds alike.
#include "emit/by_hash/alike.inc"

// Programs whose LDS is read and written in one lane-branch region that only
// lanes of one half of the console wave enter.
#include "emit/by_hash/half_wave_lds.inc"

// Programs whose lane reads that stand together in one block share their two
// group barriers.
#include "emit/by_hash/batched_lane_reads.inc"

// Programs that load a 4-dword buffer view only to read its record count.
#include "emit/by_hash/counted_views.inc"

// Programs whose immediate sampler is one of two constants by the branch the
// wave took.
#include "emit/by_hash/chosen_samplers.inc"

// Programs of several console waves per group whose LDS needs no barrier
// beyond the console's own when each host wave runs as a wave of its own; the
// number is the LDS the program's own arrays take, in dwords.
#include "emit/by_hash/own_barriers.inc"

// Pixel programs whose unordered views are all rasterizer ordered on the
// console.
#include "emit/by_hash/ordered_views.inc"

// Compute programs whose LDS atomic adds are emitted as a compare-exchange
// loop.
#include "emit/by_hash/exchanged_adds.inc"

// Programs whose stripped forms keep each `s_cbranch_execz` they leave out as
// a mark (`ir::gone_on`). Keyed by hash so that no other program reaches the
// code.
#include "emit/by_hash/stripped_gone.inc"

bool listed(const std::vector<std::uint64_t>& list, std::uint64_t h) {
    return std::find(list.begin(), list.end(), h) != list.end();
}

const Rules NONE_RULES{};

thread_local const Rules* CURRENT = &NONE_RULES;
thread_local std::uint64_t HASH = 0;
thread_local Lowering LOWERING{};

std::uint64_t first8_be(const std::uint8_t* h) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = v << 8 | h[i];
    return v;
}

std::uint64_t blake3_first8(Bytes data) {
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    blake3_hasher_update(&hasher, data.data(), data.size());
    std::uint8_t out[32];
    blake3_hasher_finalize(&hasher, out, sizeof out);
    return first8_be(out);
}

// The key of the program in `c`. None without a `DXIL` part.
std::optional<std::uint64_t> key(const Container& c) {
    const Part* dxil = c.part(FourCC::DXIL);
    if (!dxil) return std::nullopt;
    return blake3_first8(dxil->data);
}

} // namespace

std::vector<const Code*> code_rules(Bytes code) {
    std::size_t len = code.size();
    std::uint64_t fnv = code_key(code);
    std::vector<const Code*> out;
    for (const Code& r : CODE) {
        if ((r.every_host || host_uses_wave32()) && r.len == len && r.fnv == fnv) out.push_back(&r);
    }
    return out;
}

void replace_code(std::span<std::uint8_t> code) {
    for (const Code* rule : code_rules(code)) {
        std::size_t k = 0;
        for (std::size_t at = rule->from; at < rule->to; at += 4, ++k) {
            std::uint32_t word = k < rule->words.size() ? rule->words[k] : S_NOP;
            std::memcpy(code.data() + at, &word, 4);
        }
    }
}

std::uint64_t code_key(Bytes bytes) {
    std::uint64_t h = 0xcbf29ce484222325;
    for (std::uint8_t b : bytes) h = (h ^ b) * 0x100000001b3;
    return h;
}

const Rules& rules(const Container& c) {
    auto k = key(c);
    if (!k) return NONE_RULES;
    for (const Row& row : TABLE) {
        if (row.key == *k) return row.rules;
    }
    return NONE_RULES;
}

Entered::Entered(const Rules& r) : before_(CURRENT) { CURRENT = &r; }
Entered::~Entered() { CURRENT = before_; }
const Rules& current() { return *CURRENT; }

EnteredHash::EnteredHash(std::uint64_t hash) : before_(HASH) { HASH = hash; }
EnteredHash::~EnteredHash() { HASH = before_; }
std::uint64_t current_hash() { return HASH; }

bool idle_lds_reads(const Container& c) { return idle_lds_reads_of(hash(c)); }
bool idle_lds_reads_of(std::uint64_t h) { return listed(IDLE_LDS_READS, h); }

Lowering lowering(const Container& c) { return lowering_of(hash(c)); }

Lowering lowering_of(std::uint64_t h) {
    Lowering l;
    l.alike = listed(ALIKE, h);
    l.halves = listed(HALF_WAVE_LDS, h);
    l.batch = listed(BATCHED_LANE_READS, h);
    l.counted = listed(COUNTED_VIEWS, h);
    l.chosen_samplers = listed(CHOSEN_SAMPLERS, h);
    for (const auto& e : OWN_BARRIERS) {
        if (e.first == h) {
            l.own_barriers = e.second;
            break;
        }
    }
    l.ordered_views = listed(ORDERED_VIEWS, h);
    l.exchanged_adds = listed(EXCHANGED_ADDS, h);
    // The shadow and raster classifiers access packed tile flags through R32_UINT.
    if (h == 0x9991e29feaa26e3e || h == 0x67353810417f6c19 || h == 0x4e9b58cc637d9272) {
        l.uint_buffer = std::pair<std::uint8_t, std::uint32_t>{std::uint8_t{4}, 480u};
    }
    return l;
}

EnteredLowering::EnteredLowering(const Lowering& l) : before_(LOWERING) { LOWERING = l; }
EnteredLowering::~EnteredLowering() { LOWERING = before_; }
const Lowering& current_lowering() { return LOWERING; }

bool stripped_gone(const Container& c) { return stripped_gone_of(hash(c)); }
bool stripped_gone_of(std::uint64_t h) { return listed(STRIPPED_GONE, h); }

std::uint64_t hash(const Container& c) { return blake3_first8(c.raw); }

std::optional<Rule> rule(const Container& c) { return rule_of(hash(c)); }

std::optional<Rule> rule_of(std::uint64_t h) {
    for (const auto& e : WHOLE) {
        if (e.first == h) return e.second;
    }
    return std::nullopt;
}

Feed::Feed() { blake3_hasher_init(&hasher_); }

void Feed::u64(std::uint64_t v) {
    std::uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = static_cast<std::uint8_t>(v >> (8 * i));
    blake3_hasher_update(&hasher_, b, 8);
}

void Feed::reg(Reg r) {
    switch (r.kind) {
    case Reg::Kind::S:
        u64(0);
        u8(r.n);
        break;
    case Reg::Kind::Scc: u64(1); break;
    case Reg::Kind::V:
        u64(2);
        u8(r.n);
        break;
    }
}

std::array<std::uint8_t, 32> Feed::finalize() {
    std::array<std::uint8_t, 32> out{};
    blake3_hasher_finalize(&hasher_, out.data(), out.size());
    return out;
}

} // namespace larp::shader::emit::by_hash

namespace larp::shader {

std::vector<std::uint8_t> NativeProgram::patched_code() const {
    std::vector<std::uint8_t> out = code;
    emit::by_hash::replace_code(out);
    if (const auto* ps = std::get_if<stage_io::Ps>(&io)) {
        for (const ExportPatch& p : ps->patches) {
            std::size_t at = std::size_t{p.offset} * 4;
            for (std::size_t i = 0; i < p.code.size(); ++i) {
                std::memcpy(out.data() + at + 4 * i, &p.code[i], 4);
            }
        }
    }
    return out;
}

} // namespace larp::shader
