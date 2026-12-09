// Ported from Darner (crates/darner-loader/src/callhook.rs, GPL-3.0, TrustNo1,
// git.gtahub.st/trustno1/Darner, release v2026.12.04.01) for the native mouse
// camera (`larp_hle::mousehook`), by way of the Rust crate. Unchanged but for
// this note.
//
// Small hooks in the title's code: a `call rel32` redirected to a thunk
// (call-site redirect), or a function entry turned into a jump to one (entry
// hook). Same mechanism as the static TLS redirect (tls.cpp): generated code
// on a page within `rel32` reach of the image, the title's bytes rewritten
// while no title code runs, after checking them.
//
// The thunk saves every volatile register, the flags and xmm0-5, calls a
// routine of ours with a pointer to the saved general registers (`Regs`),
// restores everything, runs the bytes it replaced (an entry hook's prologue;
// nothing for a call site) and jumps on to the original code: the title sees
// the same registers, flags and stack as without it. The routine runs on a
// 16-byte aligned stack with its shadow space.
//
// A routine may replace `Regs::ret` (the return address of the call being
// made) with an `after_stub`: the function then returns there, the stub calls
// a second routine with the function's `rax` and a slot to put the real
// return address in, and returns there with `rax` and xmm0 as the function
// left them.
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>

#include "internal.hpp"

namespace larp::loader::callhook {
namespace {

using Bytes = std::vector<std::uint8_t>;

void extend(Bytes& to, std::initializer_list<std::uint8_t> bytes) { to.insert(to.end(), bytes); }
void extend_u64(Bytes& to, std::uint64_t v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    to.insert(to.end(), p, p + 8);
}

// The thunk: saves, calls `before`, restores, runs `replaced`, jumps to
// `resume`. Position independent.
Bytes before_thunk(std::size_t before, std::span<const std::uint8_t> replaced, std::size_t resume) {
    Bytes c = {0x9C, 0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53};
    extend(c, {0x48, 0x81, 0xEC, 0x88, 0, 0, 0});  // sub rsp, 0x88
    for (std::uint8_t x = 0; x < 6; ++x) {
        extend(c, {0xF3, 0x0F, 0x7F, static_cast<std::uint8_t>(0x44 | (x << 3)), 0x24,
                   static_cast<std::uint8_t>(0x20 + 0x10 * x)});  // movdqu [rsp+..], xmmN
    }
    extend(c, {0x48, 0x8D, 0x8C, 0x24, 0x88, 0, 0, 0});  // lea rcx, [rsp+0x88]: the saved registers
    extend(c, {0x48, 0xB8});
    extend_u64(c, before);  // mov rax, before
    extend(c, {0xFF, 0xD0});  // call rax
    for (std::uint8_t x = 0; x < 6; ++x) {
        extend(c, {0xF3, 0x0F, 0x6F, static_cast<std::uint8_t>(0x44 | (x << 3)), 0x24,
                   static_cast<std::uint8_t>(0x20 + 0x10 * x)});  // movdqu xmmN, [rsp+..]
    }
    extend(c, {0x48, 0x81, 0xC4, 0x88, 0, 0, 0});  // add rsp, 0x88
    extend(c, {0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58, 0x9D});
    c.insert(c.end(), replaced.begin(), replaced.end());
    extend(c, {0xFF, 0x25, 0, 0, 0, 0});  // jmp [rip]
    extend_u64(c, resume);
    return c;
}

// The stub a function returns to when a `Before` routine took its return
// (`after_stub`).
Bytes after_code(std::size_t after) {
    Bytes c = {0x48, 0x83, 0xEC, 0x08, 0x50, 0x48, 0x83, 0xEC, 0x30};  // sub rsp,8; push rax; sub rsp,0x30
    extend(c, {0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20});                    // movdqu [rsp+0x20], xmm0
    extend(c, {0x48, 0x89, 0xC1, 0x48, 0x8D, 0x54, 0x24, 0x38});        // mov rcx, rax; lea rdx, [rsp+0x38]
    extend(c, {0x48, 0xB8});
    extend_u64(c, after);
    extend(c, {0xFF, 0xD0});                                            // call rax
    extend(c, {0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20});                    // movdqu xmm0, [rsp+0x20]
    extend(c, {0x48, 0x83, 0xC4, 0x30, 0x58, 0xC3});                    // add rsp,0x30; pop rax; ret
    return c;
}

// Our code on a fresh page near `near_to`, made executable.
Result<std::size_t> place(std::size_t near_to, const Bytes& code) {
    if (code.size() > 4096) {
        return std::unexpected(Error("hook thunk too large"));
    }
    auto page = detail::near_page(near_to, 0);
    if (!page) {
        return std::unexpected(std::move(page.error()));
    }
    std::memcpy(*page, code.data(), code.size());
    DWORD old = 0;
    if (!VirtualProtect(*page, 4096, PAGE_EXECUTE_READ, &old)) {
        return std::unexpected(Error("VirtualProtect(hook thunk) failed: " + detail::last_error_text()));
    }
    // The page now contains executable code; make the generated thunk visible to the CPU.
    detail::flush_code(*page, code.size());
    return reinterpret_cast<std::size_t>(*page);
}

// Writes `bytes` over the code at `at`.
Result<void> write_code(std::size_t at, std::span<const std::uint8_t> bytes) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), bytes.size(), PAGE_EXECUTE_READWRITE, &old)) {
        return std::unexpected(Error("VirtualProtect(code) failed: " + detail::last_error_text()));
    }
    std::memcpy(reinterpret_cast<void*>(at), bytes.data(), bytes.size());
    VirtualProtect(reinterpret_cast<void*>(at), bytes.size(), old, &old);
    detail::flush_code(reinterpret_cast<void*>(at), bytes.size());
    return {};
}

Result<std::array<std::uint8_t, 4>> rel32(std::size_t from_end, std::size_t to) {
    const std::int64_t rel = static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from_end);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        return std::unexpected(Error("hook thunk out of rel32 reach"));
    }
    const auto r = static_cast<std::int32_t>(rel);
    std::array<std::uint8_t, 4> out;
    std::memcpy(out.data(), &r, 4);
    return out;
}

}  // namespace

bool is_call_to(std::span<const std::uint8_t> code, std::size_t site, std::size_t target) {
    if (code.size() < 5 || code[0] != 0xE8) {
        return false;
    }
    std::int32_t rel;
    std::memcpy(&rel, &code[1], 4);
    return static_cast<std::size_t>(static_cast<std::int64_t>(site) + 5 + rel) == target;
}

Result<void> redirect_call(std::size_t site, std::size_t target, Before before) {
    std::span<const std::uint8_t> found(reinterpret_cast<const std::uint8_t*>(site), 5);
    if (!is_call_to(found, site, target)) {
        return std::unexpected(Error(std::format("bytes at {:#x} are {}, not a call to {:#x}", site,
                                                 detail::hex_debug(found), target)));
    }
    auto thunk = place(site, before_thunk(reinterpret_cast<std::size_t>(before), {}, target));
    if (!thunk) {
        return std::unexpected(std::move(thunk.error()));
    }
    Bytes call = {0xE8};
    auto rel = rel32(site + 5, *thunk);
    if (!rel) {
        return std::unexpected(std::move(rel.error()));
    }
    call.insert(call.end(), rel->begin(), rel->end());
    return write_code(site, call);
}

Result<void> hook_entry(std::size_t entry, std::span<const std::uint8_t> prologue, Before before) {
    if (prologue.size() < 5) {
        return std::unexpected(Error(std::format("a prologue of {} bytes has no room for a jump", prologue.size())));
    }
    std::span<const std::uint8_t> found(reinterpret_cast<const std::uint8_t*>(entry), prologue.size());
    if (std::memcmp(found.data(), prologue.data(), prologue.size()) != 0) {
        return std::unexpected(Error(std::format("bytes at {:#x} are {}, expected {}", entry, detail::hex_debug(found),
                                                 detail::hex_debug(prologue))));
    }
    auto thunk = place(entry, before_thunk(reinterpret_cast<std::size_t>(before), prologue, entry + prologue.size()));
    if (!thunk) {
        return std::unexpected(std::move(thunk.error()));
    }
    Bytes jump = {0xE9};
    auto rel = rel32(entry + 5, *thunk);
    if (!rel) {
        return std::unexpected(std::move(rel.error()));
    }
    jump.insert(jump.end(), rel->begin(), rel->end());
    jump.resize(prologue.size(), 0x90);
    return write_code(entry, jump);
}

Result<void> patch_bytes(std::size_t at, std::span<const std::uint8_t> expected,
                         std::span<const std::uint8_t> new_bytes) {
    std::span<const std::uint8_t> found(reinterpret_cast<const std::uint8_t*>(at), expected.size());
    if (std::memcmp(found.data(), expected.data(), expected.size()) != 0) {
        return std::unexpected(Error(std::format("bytes at {:#x} are {}, expected {}", at, detail::hex_debug(found),
                                                 detail::hex_debug(expected))));
    }
    return write_code(at, new_bytes);
}

Result<std::size_t> after_stub(After after) {
    static std::mutex made_lock;
    static std::vector<std::pair<std::size_t, std::size_t>> made;
    static std::atomic<std::size_t> last_stub{0};
    std::lock_guard lock(made_lock);
    for (const auto& m : made) {
        if (m.first == reinterpret_cast<std::size_t>(after)) {
            return m.second;
        }
    }
    // Anywhere does: the stub is reached by a return, not a rel32.
    const std::size_t n = last_stub.load(std::memory_order_relaxed);
    const std::size_t near_to = n == 0 ? reinterpret_cast<std::size_t>(after) : n;
    auto stub = place(near_to, after_code(reinterpret_cast<std::size_t>(after)));
    if (!stub) {
        return std::unexpected(std::move(stub.error()));
    }
    last_stub.store(*stub, std::memory_order_relaxed);
    made.emplace_back(reinterpret_cast<std::size_t>(after), *stub);
    return *stub;
}

}  // namespace larp::loader::callhook
