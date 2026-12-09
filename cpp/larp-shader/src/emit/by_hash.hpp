// Rules for single programs, keyed by hash (the Rust `emit::by_hash`): what
// the general forms cannot give a program, and what in its console code
// justifies the exception. The title is never updated, so a program's code
// never changes and a rule here is for good.
//
// Three kinds of rule, each with the key available where it is consulted:
//
// - Replaced code (CODE): a stretch of the program's GFX10 code is swapped for
//   other GFX10 code before the program is decoded, on a host of 32-lane waves
//   or on every host as the rule says (replace_code, consulted from
//   NativeProgram::patched_code). The key is the length and FNV-1a of the code.
// - Lowering rules (Rules, TABLE): what the lowering does differently for the
//   program (rules, entered in `emit` for every form tried). The key is the
//   first 8 bytes of the BLAKE3 of the container's `DXIL` part.
// - Rules by the program's own hash (Rule, WHOLE, IDLE_LDS_READS and the
//   lowering lists, STRIPPED_GONE): the key is the first 16 hex digits of the
//   BLAKE3 of its container (hash), which the saved shaders, the logs and the
//   crash reports name it with.
//
// The tables are in by_hash/*.inc, each with the comments that say why.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "blake3.h"
#include "larp/shader/dxbc.hpp"
#include "larp/shader/ir.hpp"

namespace larp::shader::emit::by_hash {

// A stretch of one program's code replaced by other code.
struct Code {
    // The key: the length in bytes and the FNV-1a of the code as stored.
    std::size_t len = 0;
    std::uint64_t fnv = 0;
    // The bytes replaced, `from..to`: `words`, then `s_nop` up to `to`.
    std::size_t from = 0;
    std::size_t to = 0;
    // On every host, or only on one of 32-lane waves.
    bool every_host = false;
    std::vector<std::uint32_t> words;
};

// `code` (a program's GFX10 code as stored) with what CODE replaces in that
// program on this host.
void replace_code(std::span<std::uint8_t> code);

// The FNV-1a (64-bit) of a program's code as stored.
std::uint64_t code_key(Bytes bytes);

// Registers no lane carries to a read over one edge into a join.
struct Unread {
    std::size_t join = 0;
    std::size_t from = 0;
    std::vector<ir::Reg> regs;
    friend bool operator==(const Unread&, const Unread&) = default;
};

// What is overridden for one program. The default overrides nothing.
struct Rules {
    bool swizzle_exec = false;
    std::vector<Unread> unread;
    friend bool operator==(const Rules&, const Rules&) = default;
};

// The rules of the program in `c`.
const Rules& rules(const Container& c);

// Makes `r` the current rules on this thread while the result lives.
class Entered {
public:
    explicit Entered(const Rules& r);
    ~Entered();
    Entered(const Entered&) = delete;
    Entered& operator=(const Entered&) = delete;

private:
    const Rules* before_;
};

// The rules of the program being emitted on this thread; none outside Entered.
const Rules& current();

class EnteredHash {
public:
    explicit EnteredHash(std::uint64_t hash);
    ~EnteredHash();
    EnteredHash(const EnteredHash&) = delete;
    EnteredHash& operator=(const EnteredHash&) = delete;

private:
    std::uint64_t before_;
};

// The hash of the program being emitted on this thread; 0 outside EnteredHash.
std::uint64_t current_hash();

// What is done differently for a program (see the Rust doc of each).
enum class Rule : std::uint8_t { WaveWide, LanePairs, ConsoleBranches, WaveWideMade, LocalWaves };

// Whether the program in `c` is one of IDLE_LDS_READS.
bool idle_lds_reads(const Container& c);

// The lowering details switched on for one program.
struct Lowering {
    bool alike = false;
    bool halves = false;
    bool batch = false;
    bool counted = false;
    bool chosen_samplers = false;
    std::optional<std::uint32_t> own_barriers;
    bool ordered_views = false;
    bool exchanged_adds = false;
    // Table view containing a scalar unsigned UAV: user-data index and table dword.
    std::optional<std::pair<std::uint8_t, std::uint32_t>> uint_buffer;
    friend bool operator==(const Lowering&, const Lowering&) = default;
};

Lowering lowering(const Container& c);

class EnteredLowering {
public:
    explicit EnteredLowering(const Lowering& l);
    ~EnteredLowering();
    EnteredLowering(const EnteredLowering&) = delete;
    EnteredLowering& operator=(const EnteredLowering&) = delete;

private:
    Lowering before_;
};

const Lowering& current_lowering();

// Whether the program in `c` is one of STRIPPED_GONE.
bool stripped_gone(const Container& c);

// The hash `c` is known by, as a number (its 16 hex digits).
std::uint64_t hash(const Container& c);

// The rule for the program in `c`, if it has one.
std::optional<Rule> rule(const Container& c);

// What each table gives a hash (for rules_for).
bool idle_lds_reads_of(std::uint64_t h);
Lowering lowering_of(std::uint64_t h);
bool stripped_gone_of(std::uint64_t h);
std::optional<Rule> rule_of(std::uint64_t h);
// The CODE rules for a program's code as stored, on this host, in table order.
std::vector<const Code*> code_rules(Bytes code);

// rules_for of a program no table names.
inline constexpr std::array<std::uint8_t, 32> NO_RULES{};

// The encoding rules_for digests: every number as 8 bytes little-endian, a
// list with its length first, a choice by a number of its own.
class Feed {
public:
    Feed();
    void u64(std::uint64_t v);
    void usize(std::size_t v) { u64(v); }
    void u32(std::uint32_t v) { u64(v); }
    void u8(std::uint8_t v) { u64(v); }
    void boolean(bool v) { u64(v ? 1 : 0); }
    void reg(ir::Reg r);
    template <class R, class F>
    void list(const R& items, F&& each) {
        usize(std::size(items));
        for (const auto& item : items) each(*this, item);
    }
    std::array<std::uint8_t, 32> finalize();

private:
    blake3_hasher hasher_;
};

} // namespace larp::shader::emit::by_hash
