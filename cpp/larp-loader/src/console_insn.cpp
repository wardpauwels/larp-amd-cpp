// Instructions of the console's processor that the host's may lack, done in
// software.
//
// The title was compiled for the console's processor (Zen 2) and uses some of
// its instructions that other processors do not have: `clzero`, `rdpru`,
// `monitorx` and `mwaitx`, SSE4a's `extrq` and `insertq`, and `rdpid` and
// `clwb`, which older processors lack. On a host without one, the instruction
// raises an illegal-instruction exception; `emulate`, called by the crate's
// vectored handler on the faulting thread, does its work on the thread's
// context and steps over it. Everything else is left to the caller (`ud2`, the
// title's own trap, among it).
//
// The handler runs very often: the title zeroes memory with a `clzero` loop
// all through a frame, one exception per 64-byte line. So that loop is
// recognised and done whole in one exception, and Windows is asked as little
// as possible. Whether memory may be written is asked once per region and
// remembered per thread (`Regions`): a `VirtualQuery` walks the pages of the
// region it answers for and takes milliseconds in the title's large heaps.
// Whether the page after the faulting instruction's may be read, once per
// instruction address (`Answers`). Nothing on the path of every exception
// allocates or blocks.
#include <atomic>
#include <bit>
#include <cstring>
#include <format>
#include <tuple>

#include "internal.hpp"
#include "larp/core/logging.hpp"
#include "x86.hpp"

namespace larp::loader {
namespace {

// The host's page size: the faulting instruction's page is readable, the next
// one need not be.
constexpr std::uint64_t PAGE = 0x1000;
// The line `clzero` zeroes.
constexpr std::uint64_t LINE = 64;
// The bytes decoded at `Rip`: the zeroing loop's four instructions at their
// longest (15 bytes each).
constexpr std::size_t WINDOW = 64;
// The most bytes one exception zeroes in a loop; the loop resumes with the
// next exception.
constexpr std::uint64_t ZERO_BUDGET = std::uint64_t{1} << 30;
// The answers a remembered region gives before it is forgotten, so that a
// region freed or protected meanwhile does not stay writable for long.
constexpr std::uint32_t REGION_USES = 4096;
// The lengths a `clwb` with a memory operand can have.
constexpr std::uint64_t CLWB_LEN_MIN = 4, CLWB_LEN_MAX = 15;
// The bytes left in the faulting instruction's page from which the caller
// tells a `clwb` (it reads no further than the page).
constexpr std::uint64_t CALLER_READS = 15;
// The emulated count from which every power of two is reported.
constexpr std::uint64_t REPORT_FROM = std::uint64_t{1} << 16;

// The arithmetic flags in RFLAGS.
constexpr std::uint32_t CF = 1u << 0;
constexpr std::uint32_t PF = 1u << 2;
constexpr std::uint32_t AF = 1u << 4;
constexpr std::uint32_t ZF = 1u << 6;
constexpr std::uint32_t SF = 1u << 7;
constexpr std::uint32_t OF = 1u << 11;
constexpr std::uint32_t ARITHMETIC = CF | PF | AF | ZF | SF | OF;

// The instructions handled, by what they do.
enum class OpKind : std::uint8_t {
    Clzero,    // with an address-size prefix the address is EAX (`addr32`)
    ZeroLoop,  // the title's zeroing loop at `Rip`: `clzero` (64-bit address), `add rax, 40h`, `cmp rax, limit`,
               // `jb` back to the `clzero`; `a` is the limit register's number
    Rdpru,
    Rdpid,  // into the general register `a`
    Monitorx,
    Mwaitx,
    Clwb,  // `plain`: encoded as the caller's own handling knows it (`66`, a REX prefix or none, `0F AE`)
    Extrq,   // SSE4a `extrq` on XMM register `a`
    Insertq,  // SSE4a `insertq` of XMM register `b`'s low bits into `a`
    // A short jump where an instruction faulted: another thread put it over a
    // `clwb` (`jump_over`) after this one faulted on it, so the thread resumes
    // at the same address. Only the jump that function writes counts: two
    // bytes, to the end of an instruction a `clwb` can be.
    Replaced,
};

// Where an `extrq` or `insertq` takes its field's length and index from.
struct Field {
    // The two immediates, length first; or the source register `reg`: its low
    // quadword for `extrq`, its high one for `insertq`.
    bool immediate = true;
    std::uint8_t len = 0;
    std::uint8_t index = 0;
    std::size_t reg = 0;
};

struct Op {
    OpKind kind;
    bool flag = false;  // Clzero: addr32; Clwb: plain
    std::size_t a = 0;
    std::size_t b = 0;
    Field field{};
};

// The name in the log, and the bit that says it was logged once.
std::pair<const char*, std::uint32_t> op_name(OpKind kind) {
    switch (kind) {
        case OpKind::Clzero: return {"clzero", 1u << 0};
        case OpKind::ZeroLoop: return {"clzero loop", 1u << 1};
        case OpKind::Rdpru: return {"rdpru", 1u << 2};
        case OpKind::Rdpid: return {"rdpid", 1u << 3};
        case OpKind::Monitorx: return {"monitorx", 1u << 4};
        case OpKind::Mwaitx: return {"mwaitx", 1u << 5};
        case OpKind::Clwb: return {"clwb", 1u << 6};
        case OpKind::Extrq: return {"extrq", 1u << 7};
        case OpKind::Insertq: return {"insertq", 1u << 8};
        case OpKind::Replaced: return {"replaced clwb", 1u << 9};
    }
    return {"", 0};
}

// What the bytes at an address are.
struct Decoded {
    // Nothing of this module's when empty.
    std::optional<Op> op;
    // The address after the instruction, or after the loop's `jb`.
    std::uint64_t next = 0;
    // The bytes ended before the answer was certain: the instruction at the
    // address, or the loop that may follow a `clzero`, runs past them.
    bool short_ = false;
};

// A 64-bit general register's number in the encoding (RAX 0 to R15 15).
std::optional<std::size_t> gpr_number(ZydisRegister reg) {
    if (ZydisRegisterGetClass(reg) == ZYDIS_REGCLASS_GPR64) {
        return ZydisRegisterGetId(reg);
    }
    return std::nullopt;
}

// An XMM register's number, for the 16 a context holds.
std::optional<std::size_t> xmm_number(ZydisRegister reg) {
    if (ZydisRegisterGetClass(reg) == ZYDIS_REGCLASS_XMM && ZydisRegisterGetId(reg) < 16) {
        return ZydisRegisterGetId(reg);
    }
    return std::nullopt;
}

enum class TailKind : std::uint8_t { Loop, Not, Short };
struct Tail {
    TailKind kind;
    std::size_t limit = 0;
    std::uint64_t end = 0;
};

// Whether the instructions after the `clzero` at `at` (the decoder is past it)
// are the rest of the zeroing loop.
Tail zero_loop(x86::Decoder& decoder, std::uint64_t at) {
    // Each step decodes one instruction and checks it; the bytes running out
    // at any step leave the answer open. An instruction that is none counts
    // as one that does not fit (`valid` false).
    struct Step {
        bool short_;
        bool valid;
    };
    x86::Insn ins;
    auto next = [&]() {
        const bool ok = decoder.decode(ins);
        return Step{!ok && decoder.no_more_bytes(), ok};
    };
    Step step = next();
    if (step.short_) {
        return {TailKind::Short};
    }
    const bool adds = step.valid && ins.mnemonic() == ZYDIS_MNEMONIC_ADD && ins.op(0).type == ZYDIS_OPERAND_TYPE_REGISTER &&
                      ins.op(0).reg.value == ZYDIS_REGISTER_RAX && ins.op(0).size == 64 &&
                      ins.op(1).type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ins.op(1).imm.value.u == LINE;
    if (!adds) {
        return {TailKind::Not};
    }
    step = next();
    if (step.short_) {
        return {TailKind::Short};
    }
    std::optional<std::size_t> limit;
    if (step.valid && ins.mnemonic() == ZYDIS_MNEMONIC_CMP && ins.op(0).type == ZYDIS_OPERAND_TYPE_REGISTER &&
        ins.op(1).type == ZYDIS_OPERAND_TYPE_REGISTER && ins.op(0).reg.value == ZYDIS_REGISTER_RAX &&
        ins.op(1).reg.value != ZYDIS_REGISTER_RAX) {
        limit = gpr_number(ins.op(1).reg.value);
    }
    if (!limit) {
        return {TailKind::Not};
    }
    step = next();
    if (step.short_) {
        return {TailKind::Short};
    }
    if (step.valid && ins.mnemonic() == ZYDIS_MNEMONIC_JB && x86::branch_target(ins) == at) {
        return {TailKind::Loop, *limit, ins.next_ip()};
    }
    return {TailKind::Not};
}

// What the bytes at `ip` are, decoded in 64-bit mode.
Decoded classify(std::span<const std::uint8_t> bytes, std::uint64_t ip) {
    x86::Decoder decoder(bytes, ip);
    x86::Insn ins;
    const bool ok = decoder.decode(ins);
    Decoded out;
    out.short_ = !ok && decoder.no_more_bytes();
    if (!ok) {
        out.next = ip;
        return out;
    }
    out.next = ins.next_ip();
    auto xmm = [&](std::size_t i) { return xmm_number(ins.op(i).reg.value); };
    const auto& z = ins.ins;
    switch (ins.mnemonic()) {
        case ZYDIS_MNEMONIC_CLZERO: {
            if (z.address_width == 32) {
                out.op = Op{OpKind::Clzero, true};
                break;
            }
            if (z.address_width != 64) {
                break;
            }
            const Tail tail = zero_loop(decoder, ip);
            switch (tail.kind) {
                case TailKind::Loop:
                    out.op = Op{OpKind::ZeroLoop, false, tail.limit};
                    out.next = tail.end;
                    out.short_ = false;
                    return out;
                case TailKind::Not:
                    out.op = Op{OpKind::Clzero, false};
                    break;
                case TailKind::Short:
                    out.op = Op{OpKind::Clzero, false};
                    out.short_ = true;
                    return out;
            }
            break;
        }
        case ZYDIS_MNEMONIC_RDPRU:
            out.op = Op{OpKind::Rdpru};
            break;
        case ZYDIS_MNEMONIC_RDPID:
            if (ins.op(0).type == ZYDIS_OPERAND_TYPE_REGISTER) {
                if (auto reg = gpr_number(ins.op(0).reg.value)) {
                    out.op = Op{OpKind::Rdpid, false, *reg};
                }
            }
            break;
        case ZYDIS_MNEMONIC_MONITORX:
            out.op = Op{OpKind::Monitorx};
            break;
        case ZYDIS_MNEMONIC_MWAITX:
            out.op = Op{OpKind::Mwaitx};
            break;
        case ZYDIS_MNEMONIC_CLWB:
            if (ins.op(0).type == ZYDIS_OPERAND_TYPE_MEMORY) {
                const bool plain = (bytes.size() >= 3 && bytes[0] == 0x66 && bytes[1] == 0x0f && bytes[2] == 0xae) ||
                                   (bytes.size() >= 4 && bytes[0] == 0x66 && bytes[1] >= 0x40 && bytes[1] <= 0x4f &&
                                    bytes[2] == 0x0f && bytes[3] == 0xae);
                out.op = Op{OpKind::Clwb, plain};
            }
            break;
        case ZYDIS_MNEMONIC_EXTRQ:
            if (z.opcode == 0x78) {
                if (auto dst = xmm(0)) {
                    Op op{OpKind::Extrq, false, *dst};
                    op.field = {true, static_cast<std::uint8_t>(z.raw.imm[0].value.u),
                                static_cast<std::uint8_t>(z.raw.imm[1].value.u), 0};
                    out.op = op;
                }
            } else if (auto dst = xmm(0)) {
                if (auto src = xmm(1)) {
                    Op op{OpKind::Extrq, false, *dst};
                    op.field = {false, 0, 0, *src};
                    out.op = op;
                }
            }
            break;
        case ZYDIS_MNEMONIC_INSERTQ:
            if (auto dst = xmm(0)) {
                if (auto src = xmm(1)) {
                    Op op{OpKind::Insertq, false, *dst, *src};
                    if (z.opcode == 0x78) {
                        op.field = {true, static_cast<std::uint8_t>(z.raw.imm[0].value.u),
                                    static_cast<std::uint8_t>(z.raw.imm[1].value.u), 0};
                    } else {
                        op.field = {false, 0, 0, *src};
                    }
                    out.op = op;
                }
            }
            break;
        case ZYDIS_MNEMONIC_JMP:
            if (z.opcode == 0xEB && z.opcode_map == ZYDIS_OPCODE_MAP_DEFAULT && ins.length() == 2) {
                const std::uint64_t d = x86::branch_target(ins) - ip;
                if (d >= CLWB_LEN_MIN && d <= CLWB_LEN_MAX) {
                    out.op = Op{OpKind::Replaced};
                }
            }
            break;
        default:
            break;
    }
    return out;
}

// The mask of a field of this length (six bits; 0 means 64).
std::uint64_t field_mask(std::uint8_t len) {
    const unsigned n = len & 63;
    return n == 0 ? ~std::uint64_t{0} : (std::uint64_t{1} << n) - 1;
}

// `extrq`: the field of `value` at `index`, moved down to bit 0 and
// zero-extended. A field that runs past bit 63 gives the bits up to 63.
std::uint64_t extrq(std::uint64_t value, std::uint8_t len, std::uint8_t index) {
    return (value >> (index & 63)) & field_mask(len);
}

// `insertq`: `dst` with its field at `index` replaced by the low bits of
// `src`. The bits of a field that would run past bit 63 are dropped.
std::uint64_t insertq(std::uint64_t dst, std::uint64_t src, std::uint8_t len, std::uint8_t index) {
    const std::uint64_t mask = field_mask(len);
    const unsigned at = index & 63;
    return (dst & ~(mask << at)) | ((src & mask) << at);
}

// A field's length and index as a register holds them: bits 5:0 and 13:8 of
// the quadword (`extrq`'s source's low one, `insertq`'s source's high one).
std::pair<std::uint8_t, std::uint8_t> field_of(std::uint64_t control) {
    return {static_cast<std::uint8_t>(control & 63), static_cast<std::uint8_t>((control >> 8) & 63)};
}

// The arithmetic flags of `cmp a, b` (of `a - b`).
std::uint32_t cmp_flags(std::uint64_t a, std::uint64_t b) {
    const std::uint64_t r = a - b;
    std::uint32_t flags = 0;
    if (a < b) {
        flags |= CF;
    }
    if (std::popcount(static_cast<std::uint8_t>(r)) % 2 == 0) {
        flags |= PF;
    }
    if (((a ^ b ^ r) & 0x10) != 0) {
        flags |= AF;
    }
    if (r == 0) {
        flags |= ZF;
    }
    if ((r >> 63) != 0) {
        flags |= SF;
    }
    if ((((a ^ b) & (a ^ r)) >> 63) != 0) {
        flags |= OF;
    }
    return flags;
}

// A stretch of the zeroing loop's iterations.
struct Run {
    // Iterations run, 1 or more.
    std::uint64_t iterations;
    // RAX after them.
    std::uint64_t rax;
    // The arithmetic flags of the last one's `cmp`.
    std::uint32_t flags;
    // That `cmp` found RAX below the limit: the loop goes on.
    bool more;
};

// The loop's next iterations from `rax`, `max` (1 or more) at most, as the
// processor runs them: iteration k zeroes the line of `rax + 64k`, then
// compares `rax + 64(k + 1)` with `limit`, going on while it is below. The
// lines zeroed are the `iterations` lines from `rax`'s.
Run zero_loop_run(std::uint64_t rax, std::uint64_t limit, std::uint64_t max) {
    // The iteration whose `cmp` first finds RAX not below, counted without
    // wrapping. RAX cannot wrap before it (a wrap passes every limit), only at
    // it: then the wrapped value is compared, as the processor does, and the
    // loop may go on from there.
    const std::uint64_t gap = limit > rax ? limit - rax : 0;
    std::uint64_t until_end = (gap >> 6) + ((gap & (LINE - 1)) != 0 ? 1 : 0);
    if (until_end < 1) {
        until_end = 1;
    }
    const std::uint64_t cap = max < 1 ? 1 : max;
    const std::uint64_t iterations = until_end < cap ? until_end : cap;
    const std::uint64_t after = rax + LINE * iterations;
    return {iterations, after, cmp_flags(after, limit), after < limit};
}

// Writable regions Windows named, remembered by a thread.
struct Regions {
    // Start, end, answers left (0: the slot is empty).
    struct Slot {
        std::uint64_t start, end;
        std::uint32_t uses;
    };
    Slot slots[4] = {};
    // The slot the next region takes.
    std::size_t next = 0;

    // The end of a remembered region that holds `at`; each answer is one of
    // the region's `REGION_USES`.
    std::optional<std::uint64_t> find(std::uint64_t at) {
        for (auto& s : slots) {
            if (s.uses > 0 && s.start <= at && at < s.end) {
                --s.uses;
                return s.end;
            }
        }
        return std::nullopt;
    }

    void remember(std::uint64_t start, std::uint64_t end) {
        std::size_t i = next % 4;
        for (std::size_t k = 0; k < 4; ++k) {
            if (slots[k].uses == 0) {
                i = k;
                break;
            }
        }
        slots[i] = {start, end, REGION_USES};
        next = (i + 1) % 4;
    }
};

// Answers Windows gave a thread about the page after an instruction's: the
// instruction's address, and whether that page is readable.
struct Answers {
    struct Slot {
        bool used;
        std::uint64_t at;
        bool readable;
    };
    Slot slots[4] = {};
    std::size_t next = 0;

    std::optional<bool> get(std::uint64_t at) const {
        for (const auto& s : slots) {
            if (s.used && s.at == at) {
                return s.readable;
            }
        }
        return std::nullopt;
    }

    void put(std::uint64_t at, bool readable) {
        const std::size_t i = next % 4;
        slots[i] = {true, at, readable};
        next = (i + 1) % 4;
    }
};

thread_local Regions REGIONS;
thread_local Answers ANSWERS;

// Exceptions handled (diagnostics).
std::atomic<std::uint64_t> EMULATED{0};
// Questions to Windows about memory (diagnostics).
std::atomic<std::uint64_t> QUERIES{0};
// Bytes the zeroing loops zeroed (diagnostics).
std::atomic<std::uint64_t> ZEROED{0};
// The kinds of `Op` logged once, by `op_name`'s bits.
std::atomic<std::uint32_t> LOGGED{0};
// A thread is replacing a `clwb` (see `jump_over`).
std::atomic<bool> REPLACING{false};

// The general register of this number in `ctx`.
std::uint64_t* gpr(CONTEXT& ctx, std::size_t number) {
    switch (number) {
        case 0: return &ctx.Rax;
        case 1: return &ctx.Rcx;
        case 2: return &ctx.Rdx;
        case 3: return &ctx.Rbx;
        case 4: return &ctx.Rsp;
        case 5: return &ctx.Rbp;
        case 6: return &ctx.Rsi;
        case 7: return &ctx.Rdi;
        case 8: return &ctx.R8;
        case 9: return &ctx.R9;
        case 10: return &ctx.R10;
        case 11: return &ctx.R11;
        case 12: return &ctx.R12;
        case 13: return &ctx.R13;
        case 14: return &ctx.R14;
        case 15: return &ctx.R15;
        default: return nullptr;
    }
}

// What Windows says of the region that holds `at`.
std::optional<MEMORY_BASIC_INFORMATION> query(std::uint64_t at) {
    QUERIES.fetch_add(1, std::memory_order_relaxed);
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof info) != 0) {
        return info;
    }
    return std::nullopt;
}

// The end of the writable region that holds `at`, or nothing if `at` may not
// be written. Writable: committed, read-write or execute-read-write (a caching
// modifier aside; a guard page is not). Asks Windows only when the thread
// remembers no such region.
std::optional<std::uint64_t> writable_end(std::uint64_t at) {
    if (auto remembered = REGIONS.find(at)) {
        return remembered;
    }
    auto info = query(at);
    if (!info) {
        return std::nullopt;
    }
    const DWORD protect = info->Protect & ~(PAGE_NOCACHE | PAGE_WRITECOMBINE);
    if (info->State != MEM_COMMIT || (protect != PAGE_READWRITE && protect != PAGE_EXECUTE_READWRITE)) {
        return std::nullopt;
    }
    const std::uint64_t start = reinterpret_cast<std::uint64_t>(info->BaseAddress);
    const std::uint64_t size = info->RegionSize;
    const std::uint64_t end = start > UINT64_MAX - size ? UINT64_MAX : start + size;
    REGIONS.remember(start, end);
    return end;
}

// Whether the page after the one holding `rip` is readable, asked once per
// address and thread.
bool next_page_readable(std::uint64_t rip) {
    if (auto readable = ANSWERS.get(rip)) {
        return *readable;
    }
    const std::uint64_t page = (rip & ~(PAGE - 1)) + PAGE;
    bool readable = false;
    if (auto info = query(page)) {
        const DWORD ok[] = {PAGE_READONLY, PAGE_READWRITE, PAGE_WRITECOPY, PAGE_EXECUTE_READ, PAGE_EXECUTE_READWRITE,
                            PAGE_EXECUTE_WRITECOPY};
        readable = info->State == MEM_COMMIT && (info->Protect & PAGE_GUARD) == 0;
        if (readable) {
            readable = false;
            for (DWORD p : ok) {
                if (p == (info->Protect & 0xff)) {
                    readable = true;
                }
            }
        }
    }
    ANSWERS.put(rip, readable);
    return readable;
}

// Puts a short jump to the next instruction over the first two bytes of the
// `len`-byte instruction at `at`, so that a `clwb` there does not fault again.
// Another thread may be running the same code, so the two bytes change in one
// atomic store, which it sees whole or not at all (one that faulted before it
// finds the jump and resumes: `Op::Replaced`); that needs them inside one
// aligned 8-byte word, as they are at seven addresses of eight. One thread
// replaces at a time, so that each gives the page back the protection it
// found. False where any of this cannot be had: the instruction is as it was.
bool jump_over(std::uint64_t at, std::size_t len) {
    const std::uint64_t word = at & ~std::uint64_t{7};
    const std::uint64_t shift = 8 * (at - word);
    // `EB rel8`: the displacement counts from the jump's end.
    if (len < 2 || len - 2 > 127) {
        return false;
    }
    const auto displacement = static_cast<std::uint8_t>(len - 2);
    if (shift > 48) {
        return false;
    }
    if (REPLACING.exchange(true, std::memory_order_acquire)) {
        return false;
    }
    const std::uint64_t jump = (std::uint64_t{0xeb} | (std::uint64_t{displacement} << 8)) << shift;
    const std::uint64_t mask = std::uint64_t{0xffff} << shift;
    DWORD old = 0;
    // An aligned word of code, made writable while it changes and given its
    // protection back; the store is atomic, so a thread running the code sees
    // the old instruction or the jump.
    const bool writable = VirtualProtect(reinterpret_cast<void*>(word), 8, PAGE_EXECUTE_READWRITE, &old) != 0;
    if (writable) {
        std::atomic_ref<std::uint64_t> cell(*reinterpret_cast<std::uint64_t*>(word));
        std::uint64_t v = cell.load(std::memory_order_relaxed);
        while (!cell.compare_exchange_weak(v, (v & ~mask) | jump, std::memory_order_relaxed, std::memory_order_relaxed)) {
        }
        VirtualProtect(reinterpret_cast<void*>(word), 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(at), 2);
    }
    REPLACING.store(false, std::memory_order_release);
    return writable;
}

// The zeroing loop at `ctx.Rip`, `end` the address after its `jb`: runs it to
// its end, region by region, or until a line that may not be written or
// `ZERO_BUDGET`; then `Rip` stays at the `clzero` and the loop goes on from
// there (with a fault of the processor's own at a line it may not write).
// False when not even the first line may be written.
bool zero(CONTEXT& ctx, std::uint64_t limit, std::uint64_t end) {
    std::uint64_t rax = ctx.Rax;
    std::optional<std::uint32_t> flags;
    std::uint64_t zeroed = 0;
    bool done = false;
    while (zeroed < ZERO_BUDGET) {
        const std::uint64_t line = rax & ~(LINE - 1);
        auto region_end = writable_end(line);
        if (!region_end) {
            break;
        }
        const std::uint64_t fits = (*region_end > line ? *region_end - line : 0) / LINE;
        const Run run = zero_loop_run(rax, limit, std::min(fits, (ZERO_BUDGET - zeroed) / LINE));
        const std::uint64_t bytes = run.iterations * LINE;
        // `run.iterations` lines from `line`'s, which fit in the writable
        // region that holds it.
        std::memset(reinterpret_cast<void*>(line), 0, bytes);
        zeroed += bytes;
        rax = run.rax;
        flags = run.flags;
        if (!run.more) {
            done = true;
            break;
        }
    }
    if (!flags) {
        return false;
    }
    ZEROED.fetch_add(zeroed, std::memory_order_relaxed);
    ctx.Rax = rax;
    ctx.EFlags = (ctx.EFlags & ~ARITHMETIC) | *flags;
    if (done) {
        ctx.Rip = end;
    }
    return true;
}

// Does `op`'s work on `ctx`, `next` the address after it. False when it cannot
// be done (memory that may not be written), `ctx` then unchanged.
bool apply(CONTEXT& ctx, const Op& op, std::uint64_t next) {
    switch (op.kind) {
        case OpKind::Clzero: {
            const std::uint64_t address = op.flag ? (ctx.Rax & 0xffff'ffff) : ctx.Rax;
            const std::uint64_t line = address & ~(LINE - 1);
            if (!writable_end(line)) {
                return false;
            }
            // The line lies in a region Windows said is writable (lines are
            // aligned, regions are whole pages).
            std::memset(reinterpret_cast<void*>(line), 0, LINE);
            break;
        }
        case OpKind::ZeroLoop: {
            std::uint64_t* limit = gpr(ctx, op.a);
            if (!limit) {
                return false;
            }
            return zero(ctx, *limit, next);
        }
        case OpKind::Rdpru: {
            // MPERF and APERF; any other register reads as zero.
            std::uint64_t value = 0;
            if (static_cast<std::uint32_t>(ctx.Rcx) <= 1) {
                LARGE_INTEGER count;
                QueryPerformanceCounter(&count);
                value = static_cast<std::uint64_t>(count.QuadPart);
            }
            ctx.Rax = value & 0xffff'ffff;
            ctx.Rdx = value >> 32;
            break;
        }
        case OpKind::Rdpid: {
            const DWORD processor = GetCurrentProcessorNumber();
            std::uint64_t* r = gpr(ctx, op.a);
            if (!r) {
                return false;
            }
            *r = processor;
            break;
        }
        case OpKind::Monitorx:
            break;
        case OpKind::Mwaitx:
            YieldProcessor();
            break;
        case OpKind::Clwb: {
            const std::size_t len = next > ctx.Rip ? static_cast<std::size_t>(next - ctx.Rip) : 0;
            const bool replaced = jump_over(ctx.Rip, len);
            // One that stays faults at every execution, and the title writes
            // back whole buffers with a loop of them: the caller does such a
            // loop in one exception, so it is left to the caller wherever the
            // caller knows it: in its plain encoding, with enough of the page
            // left for the caller to read.
            if (!replaced && op.flag && PAGE - (ctx.Rip & (PAGE - 1)) >= CALLER_READS) {
                return false;
            }
            break;
        }
        case OpKind::Extrq: {
            // An exception's context carries the XMM registers.
            M128A* xmm = ctx.FltSave.XmmRegisters;
            std::uint8_t len, index;
            if (op.field.immediate) {
                len = op.field.len;
                index = op.field.index;
            } else {
                std::tie(len, index) = field_of(xmm[op.field.reg].Low);
            }
            M128A& d = xmm[op.a];
            const std::uint64_t low = extrq(d.Low, len, index);
            d.Low = low;
            d.High = 0;
            break;
        }
        case OpKind::Insertq: {
            M128A* xmm = ctx.FltSave.XmmRegisters;
            const M128A s = xmm[op.b];
            std::uint8_t len, index;
            if (op.field.immediate) {
                len = op.field.len;
                index = op.field.index;
            } else {
                std::tie(len, index) = field_of(static_cast<std::uint64_t>(s.High));
            }
            M128A& d = xmm[op.a];
            const std::uint64_t low = insertq(d.Low, s.Low, len, index);
            d.Low = low;
            d.High = 0;
            break;
        }
        case OpKind::Replaced:
            return true;
    }
    ctx.Rip = next;
    return true;
}

}  // namespace

int emulate(_CONTEXT& ctx_) {
    CONTEXT& ctx = ctx_;
    const std::uint64_t rip = ctx.Rip;
    std::uint8_t bytes[WINDOW] = {};
    const std::size_t room = static_cast<std::size_t>(std::min<std::uint64_t>(PAGE - (rip & (PAGE - 1)), WINDOW));
    // `room` bytes from `Rip` stay inside its page, which the processor
    // fetched the instruction from.
    std::memcpy(bytes, reinterpret_cast<const void*>(rip), room);
    Decoded decoded = classify(std::span<const std::uint8_t>(bytes, room), rip);
    if (decoded.short_ && room < WINDOW && next_page_readable(rip)) {
        // The rest of the window lies in the page after `Rip`'s, which
        // Windows said is readable.
        std::memcpy(bytes, reinterpret_cast<const void*>(rip), WINDOW);
        decoded = classify(std::span<const std::uint8_t>(bytes, WINDOW), rip);
    }
    if (!decoded.op) {
        return 0;
    }
    const Op op = *decoded.op;
    if (!apply(ctx, op, decoded.next)) {
        return 0;
    }
    const auto [name, bit] = op_name(op.kind);
    if ((LOGGED.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
        core::logging::debug("larp_loader::console_insn", {core::logging::debug_field("at", std::format("{:#x}", rip))},
                             "console instruction: emulating {}", name);
    }
    const std::uint64_t count = EMULATED.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count >= REPORT_FROM && std::has_single_bit(count)) {
        core::logging::debug("larp_loader::console_insn",
                             {core::logging::field("emulated", count),
                              core::logging::field("memory_queries", QUERIES.load(std::memory_order_relaxed)),
                              core::logging::field("zeroed_mib", ZEROED.load(std::memory_order_relaxed) >> 20)},
                             "console instructions");
    }
    return -1;
}

}  // namespace larp::loader
