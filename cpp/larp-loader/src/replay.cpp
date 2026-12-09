// A title function run again for threads the title was not built for.
//
// The title keeps a copy of its render state per recording thread ("slot") and
// its state setters have two ways through them: on a recording thread (a flag
// byte in the thread's TLS block is 1) a setter changes that thread's slot,
// found by an index byte beside the flag; on any other thread it changes
// every slot, with code written out for the slots the build has. Slots added
// behind the title's back are reached by the first way and not by the second.
//
// So each such function is detoured to a thunk. On a recording thread the
// thunk is a jump to the function. Elsewhere it first calls the function once
// for every added slot with the thread's TLS bytes saying "recording thread,
// that slot", so the function does for the added slot what it is about to do
// for the title's own, by its own code; then, with the bytes as they were, it
// calls it as the title did, last, so that what the function leaves in the
// calling thread's own state is what the title leaves there. Functions the
// function calls meanwhile see the same bytes and follow. A detoured function
// entered while another one's call is under way on the thread (flag 0) is not
// run again by itself: the outer one's added runs went through it, once per
// slot.
//
// Some setters store to the calling thread's slot only and mark every slot
// dirty. Those are not run again: the thunk sets their dirty bits in the added
// slots' words after the call.
//
// What must hold of a function for this to be the same as a longer loop in it
// is the caller's to know: that it does nothing else that a repeat with the
// same arguments would change.
//
// The thunk passes on rcx, rdx, r8, r9, r10, xmm0 to xmm3 and eight stack
// arguments, afresh for each run, and returns the last run's rax and xmm0.
// The thunk itself is in replay.asm.
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstring>

#include "internal.hpp"
#include "x86.hpp"

// What the thunk reads (replay.asm): the TLS array offset of the title's block
// and the offsets in the block of the flag and the index bytes.
extern "C" {
std::atomic<std::size_t> larp_replay_tls_slot{0};
std::atomic<std::size_t> larp_replay_flag_at{0};
void larp_replay_thunk();
}

namespace larp::loader {
namespace {

std::atomic<std::size_t>& TLS_SLOT = larp_replay_tls_slot;
std::atomic<std::size_t>& FLAG_AT = larp_replay_flag_at;
std::atomic<std::size_t> INDEX_AT{0};
// The index byte of each added slot's thread, and how many there are.
std::atomic<std::uint8_t> ADDED[MAX_ADDED];
std::atomic<std::size_t> ADDED_COUNT{0};
// Calls that were run again (diagnostics).
std::atomic<std::size_t> REPLAYED{0};

// Detoured functions under way on this thread with the flag 0, and the index
// byte the thread had before its first added run.
thread_local std::uint32_t DEPTH = 0;
thread_local std::uint8_t INDEX_WAS = 0;
// The thread's two bytes are an added slot's now.
thread_local bool FAKED = false;

// Where the three rows of the slots' dirty words are (a word per slot).
std::atomic<std::size_t> DIRTY_ROWS[3];

// A detoured function: what runs it as it was. The thunk reads this at +0.
struct Entry {
    std::atomic<std::size_t> original;
    // Not 0: the function is not run again; these bits are set in the added
    // slots' dirty words after it instead (off a recording thread it stores to
    // the first slot only and marks every slot).
    std::uint32_t dirty;
};

// The calling thread's block of the title's static TLS.
std::size_t block() {
    const std::size_t array = __readgsqword(0x58);
    return *reinterpret_cast<const std::size_t*>(array + TLS_SLOT.load(std::memory_order_relaxed));
}

// The first whole instructions of the function at `target`, five bytes or
// more, with the offsets of the 32-bit fields that are relative to the
// instruction's end (RIP-relative operands, direct calls): what a detour
// displaces. Nothing if they hold a branch, or if code of the function up to
// `end` branches into them.
struct Displaced {
    std::vector<std::uint8_t> bytes;
    std::vector<std::size_t> relative;
};

std::optional<Displaced> displaced(std::size_t target, std::size_t end) {
    std::span<const std::uint8_t> code(reinterpret_cast<const std::uint8_t*>(target), end - target);
    x86::Decoder decoder(code, target);
    std::size_t len = 0;
    std::vector<std::size_t> relative;
    x86::Insn ins;
    while (len < 5) {
        if (!decoder.decode(ins)) {
            return std::nullopt;
        }
        switch (x86::flow(ins)) {
            case x86::Flow::Next:
                if (x86::ip_relative_memory(ins)) {
                    if (ins.ins.raw.disp.size != 32) {
                        return std::nullopt;
                    }
                    relative.push_back(len + ins.ins.raw.disp.offset);
                }
                break;
            // `call rel32`: its field is aimed like a RIP-relative one.
            case x86::Flow::Call:
                if (ins.length() == 5 && code[len] == 0xE8) {
                    relative.push_back(len + 1);
                    break;
                }
                return std::nullopt;
            default:
                return std::nullopt;
        }
        len += ins.length();
    }
    while (decoder.can_decode()) {
        if (!decoder.decode(ins)) {
            break;
        }
        const x86::Flow flow = x86::flow(ins);
        if (flow == x86::Flow::ConditionalBranch || flow == x86::Flow::Branch) {
            const std::size_t to = x86::branch_target(ins);
            if (to > target && to < target + len) {
                return std::nullopt;
            }
        }
    }
    return Displaced{std::vector<std::uint8_t>(code.begin(), code.begin() + len), std::move(relative)};
}

}  // namespace

// Called by the thunk with the flag 0, before the function's first run: how
// many more runs follow it.
extern "C" std::uint32_t larp_replay_begin(const Entry* entry) {
    if (entry->dirty != 0) {
        // Not a call under way in the sense of the others: what it calls is
        // run again as if called by itself.
        return 0;
    }
    const std::uint32_t depth = DEPTH;
    DEPTH = depth + 1;
    if (depth > 0) {
        return 0;
    }
    return static_cast<std::uint32_t>(ADDED_COUNT.load(std::memory_order_relaxed));
}

// Before each added run (`left` of them still to make, this one counted): the
// thread's bytes say it records for that slot.
extern "C" void larp_replay_pass(const Entry*, std::uint32_t left) {
    const std::size_t count = ADDED_COUNT.load(std::memory_order_relaxed);
    if (left > count) {
        return;
    }
    const std::size_t slot = count - left;
    const std::size_t b = block();
    // The title's TLS block of this thread, which a thread running title code
    // has, at the offsets of the title's two bytes.
    auto* index = reinterpret_cast<std::uint8_t*>(b + INDEX_AT.load(std::memory_order_relaxed));
    if (slot == 0) {
        INDEX_WAS = *index;
        FAKED = true;
        REPLAYED.fetch_add(1, std::memory_order_relaxed);
    }
    *index = ADDED[slot].load(std::memory_order_relaxed);
    *reinterpret_cast<std::uint8_t*>(b + FLAG_AT.load(std::memory_order_relaxed)) = 1;
}

// After the added runs, before the function runs as the title called it
// (last, so what it leaves in the calling thread's own state is what the title
// left there): the thread's two bytes as they were.
extern "C" void larp_replay_restore(const Entry*) {
    const bool faked = FAKED;
    FAKED = false;
    if (!faked) {
        return;
    }
    const std::size_t b = block();
    *reinterpret_cast<std::uint8_t*>(b + INDEX_AT.load(std::memory_order_relaxed)) = INDEX_WAS;
    *reinterpret_cast<std::uint8_t*>(b + FLAG_AT.load(std::memory_order_relaxed)) = 0;
}

extern "C" void larp_replay_end(const Entry* entry) {
    const std::uint32_t dirty = entry->dirty;
    if (dirty == 0) {
        DEPTH = DEPTH - 1;
        return;
    }
    const std::size_t count = ADDED_COUNT.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t slot = std::size_t{ADDED[i].load(std::memory_order_relaxed)} + 1;
        for (auto& row : DIRTY_ROWS) {
            // A dirty word of an added slot, in memory the caller of
            // `replay_dirty` keeps for good; its thread clears bits in it meanwhile.
            std::atomic_ref<std::uint32_t>(*reinterpret_cast<std::uint32_t*>(row.load(std::memory_order_relaxed) + slot * 4))
                .fetch_or(dirty, std::memory_order_relaxed);
        }
    }
}

DetourResult<void> detour_found(std::size_t target, std::size_t end, std::size_t hook,
                                std::atomic<std::size_t>& original) {
    if (auto found = displaced(target, end)) {
        return detour(target, found->bytes, found->relative, hook, original);
    }
    return std::unexpected(DetourError{DetourError::Kind::OtherCode, target});
}

void replay_bytes(std::uint32_t tls_index, std::size_t flag_at, std::size_t index_at) {
    TLS_SLOT.store(std::size_t{tls_index} * 8, std::memory_order_relaxed);
    FLAG_AT.store(flag_at, std::memory_order_relaxed);
    INDEX_AT.store(index_at, std::memory_order_relaxed);
}

void replay_for(std::span<const std::uint8_t> index_bytes) {
    const std::size_t count = std::min(index_bytes.size(), MAX_ADDED);
    for (std::size_t i = 0; i < count; ++i) {
        ADDED[i].store(index_bytes[i], std::memory_order_relaxed);
    }
    ADDED_COUNT.store(count, std::memory_order_release);
}

void replay_dirty(const std::array<std::size_t, 3>& rows) {
    for (std::size_t i = 0; i < 3; ++i) {
        DIRTY_ROWS[i].store(rows[i], std::memory_order_relaxed);
    }
}

std::size_t replayed() { return REPLAYED.load(std::memory_order_relaxed); }

std::vector<std::pair<std::size_t, DetourError>> replay_install(std::span<const ReplayFunction> functions) {
    // One stub per function: `mov r11, entry; mov rax, thunk; jmp rax`.
    constexpr std::size_t STUB = 24;
    // Leaked, like the Rust `Vec::leak`.
    auto* entries = new Entry[functions.size()];
    for (std::size_t i = 0; i < functions.size(); ++i) {
        entries[i].original.store(0);
        entries[i].dirty = functions[i].dirty;
    }
    const std::size_t bytes = std::max<std::size_t>(functions.size() * STUB, 1);
    auto* stubs = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    std::vector<std::pair<std::size_t, DetourError>> failed;
    if (!stubs) {
        for (const auto& f : functions) {
            failed.emplace_back(f.start, DetourError{DetourError::Kind::NoRoom, f.start});
        }
        return failed;
    }
    for (std::size_t i = 0; i < functions.size(); ++i) {
        std::uint8_t code[STUB];
        std::memset(code, 0xCC, sizeof code);
        code[0] = 0x49;
        code[1] = 0xBB;
        const std::uint64_t entry = reinterpret_cast<std::uint64_t>(&entries[i]);
        std::memcpy(code + 2, &entry, 8);
        code[10] = 0x48;
        code[11] = 0xB8;
        const std::uint64_t thunk = reinterpret_cast<std::uint64_t>(&larp_replay_thunk);
        std::memcpy(code + 12, &thunk, 8);
        code[20] = 0xFF;
        code[21] = 0xE0;
        std::memcpy(stubs + i * STUB, code, STUB);
    }
    DWORD old = 0;
    VirtualProtect(stubs, bytes, PAGE_EXECUTE_READ, &old);
    detail::flush_code(stubs, bytes);
    for (std::size_t i = 0; i < functions.size(); ++i) {
        const auto& f = functions[i];
        // A whole function of mapped code, by contract; the detour displaces
        // whole instructions with no branch among them and none into them,
        // found by decoding.
        DetourResult<void> placed = std::unexpected(DetourError{DetourError::Kind::OtherCode, f.start});
        if (auto found = displaced(f.start, f.end)) {
            placed = detour(f.start, found->bytes, found->relative, reinterpret_cast<std::size_t>(stubs + i * STUB),
                            entries[i].original);
        }
        if (!placed) {
            failed.emplace_back(f.start, placed.error());
        }
    }
    return failed;
}

}  // namespace larp::loader
