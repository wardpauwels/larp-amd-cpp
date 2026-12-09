// Something of ours done right after one call in the title's code returns,
// whatever the function called takes and returns.
//
// The call (`E8 rel32`) is aimed at a stub that names the site and jumps to a
// thunk (after.asm). The thunk keeps the return address aside, puts its own
// second half in its place and jumps to the function the title called, which
// so runs with the argument registers (rcx, rdx, r8, r9, r10, xmm0 to xmm3)
// and the stack exactly as the title set them. When it returns, the thunk
// calls what was asked for, with the first argument (rcx) the function was
// called with, and returns to the title with the function's rax and xmm0.
// While the function runs, a walk of the thread's stack is wrong above it: the
// address it returns to is no function's.
#include <cstring>
#include <mutex>

#include "internal.hpp"

extern "C" void larp_after_thunk();

namespace larp::loader {
namespace {

// A site: the function its call named, and what runs after it (with the call's
// rcx and the site's cookie).
struct Site {
    std::size_t callee;
    AfterFn after;
    std::size_t cookie;
};

std::mutex SITES_LOCK;
std::vector<Site> SITES;

struct Call {
    std::size_t site, back, first;
};
// The calls under way on this thread: site, return address, rcx.
thread_local std::vector<Call> UNDER_WAY;

}  // namespace

extern "C" std::size_t larp_after_enter(std::size_t site, std::size_t back, std::size_t first) {
    UNDER_WAY.push_back({site, back, first});
    std::lock_guard lock(SITES_LOCK);
    return SITES[site].callee;
}

extern "C" std::size_t larp_after_leave() {
    const Call call = UNDER_WAY.back();
    UNDER_WAY.pop_back();
    Site site;
    {
        std::lock_guard lock(SITES_LOCK);
        site = SITES[call.site];
    }
    site.after(call.first, site.cookie);
    return call.back;
}

DetourResult<void> call_after(std::size_t target, const std::array<std::uint8_t, 5>& old, AfterFn after,
                              std::size_t cookie) {
    constexpr std::size_t STUB = 24;
    std::int32_t rel;
    std::memcpy(&rel, &old[1], 4);
    const std::size_t callee = target + 5 + static_cast<std::size_t>(static_cast<std::int64_t>(rel));
    std::size_t site;
    {
        std::lock_guard lock(SITES_LOCK);
        SITES.push_back({callee, after, cookie});
        site = SITES.size() - 1;
    }
    // `mov r11, site; mov rax, thunk; jmp rax`, in a page of its own.
    std::uint8_t code[STUB];
    std::memset(code, 0xCC, sizeof code);
    code[0] = 0x49;
    code[1] = 0xBB;
    const std::uint64_t site64 = site;
    std::memcpy(code + 2, &site64, 8);
    code[10] = 0x48;
    code[11] = 0xB8;
    const std::uint64_t thunk = reinterpret_cast<std::uint64_t>(&larp_after_thunk);
    std::memcpy(code + 12, &thunk, 8);
    code[20] = 0xFF;
    code[21] = 0xE0;
    // A fresh allocation of ours, written and then made executable; the call
    // is replaced as `call_site` requires, by contract.
    auto* stub = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, STUB, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!stub) {
        return std::unexpected(DetourError{DetourError::Kind::NoRoom, target});
    }
    std::memcpy(stub, code, STUB);
    DWORD was = 0;
    VirtualProtect(stub, STUB, PAGE_EXECUTE_READ, &was);
    detail::flush_code(stub, STUB);
    return call_site(target, old, reinterpret_cast<std::size_t>(stub));
}

}  // namespace larp::loader
