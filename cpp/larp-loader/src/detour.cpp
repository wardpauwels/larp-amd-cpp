// Detours: our code in place of a title function, which stays callable.
//
//     function:  jmp relay              ; E9 rel32, over its first instructions
//     relay:     jmp [rip+0]; <hook>    ; FF 25 00000000, imm64
//     original:  <the instructions the jump displaced>
//                jmp [rip+0]; <function + their length>
//
// The relay and the copy lie in a page of ours within reach of a 32-bit jump
// of the function (as the TLS thunks do, tls.cpp); the hook may lie anywhere.
// Calling `original` runs the function as it was: no register is touched on
// either way, and from the end of the displaced instructions on the
// function's frame and unwind data are its own (a stack walk from inside it
// passes through the hook's frame to the title's caller). The copy itself has
// no unwind data: a walk of a thread caught in those few instructions reads
// it as a leaf.
//
// shortcut: there is no instruction decoder here. The caller names the
// displaced bytes (whole instructions, five bytes or more, from the
// disassembly of the one build the hook is for), and they are compared with
// the image before anything is written, so another build is refused and not
// broken. A moved instruction needs one thing changed, a RIP-relative
// displacement, and the caller says where those lie. Relative branches and
// calls cannot be displaced, nor can instructions another branch of the
// function jumps to.
#include <algorithm>
#include <cstring>
#include <format>
#include <mutex>

#include "internal.hpp"
#include "larp/core/logging.hpp"

namespace larp::loader {
namespace {

// `jmp [rip+0]`, followed by the address.
constexpr std::uint8_t JUMP[6] = {0xFF, 0x25, 0, 0, 0, 0};
constexpr std::size_t JUMP_LEN = sizeof JUMP + 8;
// The most bytes a detour displaces: a five-byte jump can end inside an
// instruction of up to fifteen.
constexpr std::size_t MAX_DISPLACED = 19;
// One detour's room in a page: the relay, the copy and the jump back.
constexpr std::size_t SLOT = (JUMP_LEN + MAX_DISPLACED + JUMP_LEN + 15) / 16 * 16;
constexpr std::size_t PAGE = 0x1000;
// How far from a function a page of an earlier detour may lie to serve it
// too. A new page lies within 1 GiB (`near_page`), and a 32-bit displacement
// reaches 2 GiB: the rest is for what the displaced instructions address,
// elsewhere in the function's image.
constexpr std::size_t REACH = 0x6000'0000;

// Our pages and how much of each is used.
std::mutex PAGES_LOCK;
std::vector<std::pair<std::size_t, std::size_t>> PAGES;

std::size_t abs_diff(std::size_t a, std::size_t b) { return a > b ? a - b : b - a; }

DetourError error(DetourError::Kind kind, std::size_t value) { return {kind, value}; }

std::optional<std::int32_t> to_i32(std::int64_t v) {
    if (v < INT32_MIN || v > INT32_MAX) {
        return std::nullopt;
    }
    return static_cast<std::int32_t>(v);
}

// The index of a page of ours that serves `target` and has room (a new one if
// none does). `PAGES_LOCK` is held.
DetourResult<std::size_t> page_for(std::size_t target) {
    for (std::size_t i = 0; i < PAGES.size(); ++i) {
        if (abs_diff(PAGES[i].first, target) <= REACH && PAGES[i].second + SLOT <= PAGE) {
            return i;
        }
    }
    auto page = detail::near_page(target, 0);
    if (!page) {
        return std::unexpected(error(DetourError::Kind::NoRoom, target));
    }
    PAGES.emplace_back(reinterpret_cast<std::size_t>(*page), 0);
    return PAGES.size() - 1;
}

bool same_bytes(std::size_t at, std::span<const std::uint8_t> bytes) {
    return std::memcmp(reinterpret_cast<const void*>(at), bytes.data(), bytes.size()) == 0;
}

// The 32-bit displacement that takes a five-byte jump or call at `target` to
// `hook`: to the hook itself where it is in reach, else to a relay
// (`jmp [rip+0]; <hook>`) in a page of ours near `target`.
DetourResult<std::int32_t> reach(std::size_t target, std::size_t hook) {
    auto aim = [&](std::size_t to) {
        return to_i32(static_cast<std::int64_t>(to) - static_cast<std::int64_t>(target + 5));
    };
    if (auto jump = aim(hook)) {
        return *jump;
    }
    std::lock_guard lock(PAGES_LOCK);
    auto index = page_for(target);
    if (!index) {
        return std::unexpected(index.error());
    }
    const auto [page, used] = PAGES[*index];
    const std::size_t relay = page + used;
    auto jump = aim(relay);
    if (!jump) {
        return std::unexpected(error(DetourError::Kind::Reach, relay));
    }
    std::vector<std::uint8_t> code(JUMP, JUMP + sizeof JUMP);
    const std::uint64_t h = hook;
    code.insert(code.end(), reinterpret_cast<const std::uint8_t*>(&h), reinterpret_cast<const std::uint8_t*>(&h) + 8);
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(page), PAGE, PAGE_EXECUTE_READWRITE, &old)) {
        return std::unexpected(error(DetourError::Kind::Protect, page));
    }
    std::memcpy(reinterpret_cast<void*>(relay), code.data(), code.size());
    VirtualProtect(reinterpret_cast<void*>(page), PAGE, PAGE_EXECUTE_READ, &old);
    detail::flush_code(reinterpret_cast<void*>(relay), code.size());
    PAGES[*index].second = used + SLOT;
    return *jump;
}

}  // namespace

std::string DetourError::message() const {
    switch (kind) {
        case Kind::Length:
            return std::format("a detour displaces 5 to {} bytes and a patch as many as it replaces, not {}",
                               MAX_DISPLACED, value);
        case Kind::Displacement:
            return std::format("a displacement at {} is not inside the displaced bytes", value);
        case Kind::OtherCode:
            return std::format("the code at {:#x} is not the code the hook was written for", value);
        case Kind::NoRoom:
            return std::format("no free page near {:#x}", value);
        case Kind::Reach:
            return std::format("{:#x} is out of reach of a 32-bit displacement", value);
        case Kind::Protect:
            return std::format("the code at {:#x} cannot be made writable", value);
    }
    return {};
}

DetourResult<void> detour(std::size_t target, std::span<const std::uint8_t> displaced,
                          std::span<const std::size_t> rip_relative, std::size_t hook,
                          std::atomic<std::size_t>& original) {
    const std::size_t len = displaced.size();
    if (len < 5 || len > MAX_DISPLACED) {
        return std::unexpected(error(DetourError::Kind::Length, len));
    }
    for (std::size_t at : rip_relative) {
        if (at + 4 > len) {
            return std::unexpected(error(DetourError::Kind::Displacement, at));
        }
    }
    if (!same_bytes(target, displaced)) {
        return std::unexpected(error(DetourError::Kind::OtherCode, target));
    }
    std::lock_guard lock(PAGES_LOCK);
    auto index = page_for(target);
    if (!index) {
        return std::unexpected(index.error());
    }
    const auto [page, used] = PAGES[*index];
    const std::size_t relay = page + used;
    const std::size_t copy = relay + JUMP_LEN;

    std::vector<std::uint8_t> code;
    code.reserve(SLOT);
    code.insert(code.end(), JUMP, JUMP + sizeof JUMP);
    const std::uint64_t h = hook;
    code.insert(code.end(), reinterpret_cast<const std::uint8_t*>(&h), reinterpret_cast<const std::uint8_t*>(&h) + 8);
    code.insert(code.end(), displaced.begin(), displaced.end());
    for (std::size_t at : rip_relative) {
        // The operand is where it was; the instruction is not.
        const std::size_t field = JUMP_LEN + at;
        std::int32_t old;
        std::memcpy(&old, &code[field], 4);
        const std::size_t aimed = target + at + 4 + static_cast<std::size_t>(static_cast<std::int64_t>(old));
        auto fixed = to_i32(static_cast<std::int64_t>(aimed) - static_cast<std::int64_t>(copy + at + 4));
        if (!fixed) {
            return std::unexpected(error(DetourError::Kind::Reach, aimed));
        }
        std::memcpy(&code[field], &*fixed, 4);
    }
    code.insert(code.end(), JUMP, JUMP + sizeof JUMP);
    const std::uint64_t back = target + len;
    code.insert(code.end(), reinterpret_cast<const std::uint8_t*>(&back), reinterpret_cast<const std::uint8_t*>(&back) + 8);
    auto jump = to_i32(static_cast<std::int64_t>(relay) - static_cast<std::int64_t>(target + 5));
    if (!jump) {
        return std::unexpected(error(DetourError::Kind::Reach, relay));
    }

    // Our page, executable whenever a detour in it can run (other slots of it
    // may be running now); then the function's first bytes, by contract, made
    // writable for the jump and given their protection back.
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(page), PAGE, PAGE_EXECUTE_READWRITE, &old)) {
        return std::unexpected(error(DetourError::Kind::Protect, page));
    }
    std::memcpy(reinterpret_cast<void*>(relay), code.data(), code.size());
    VirtualProtect(reinterpret_cast<void*>(page), PAGE, PAGE_EXECUTE_READ, &old);
    detail::flush_code(reinterpret_cast<void*>(relay), code.size());
    PAGES[*index].second = used + SLOT;
    original.store(copy, std::memory_order_release);

    if (!VirtualProtect(reinterpret_cast<void*>(target), len, PAGE_EXECUTE_READWRITE, &old)) {
        return std::unexpected(error(DetourError::Kind::Protect, target));
    }
    auto* entry = reinterpret_cast<std::uint8_t*>(target);
    // The jump, and traps over what is left of the last instruction.
    entry[0] = 0xE9;
    std::memcpy(entry + 1, &*jump, 4);
    std::memset(entry + 5, 0xCC, len - 5);
    VirtualProtect(reinterpret_cast<void*>(target), len, old, &old);
    detail::flush_code(reinterpret_cast<void*>(target), len);
    core::logging::trace("larp_loader::detour",
                         {core::logging::debug_field("target", std::format("{:#x}", target)),
                          core::logging::debug_field("relay", std::format("{:#x}", relay)),
                          core::logging::debug_field("hook", std::format("{:#x}", hook))},
                         "detour: placed");
    return {};
}

DetourResult<void> replace(std::size_t target, std::span<const std::uint8_t> entry, std::size_t hook) {
    const std::size_t len = entry.size();
    if (len < 5 || len > MAX_DISPLACED) {
        return std::unexpected(error(DetourError::Kind::Length, len));
    }
    if (!same_bytes(target, entry)) {
        return std::unexpected(error(DetourError::Kind::OtherCode, target));
    }
    auto jump = reach(target, hook);
    if (!jump) {
        return std::unexpected(jump.error());
    }
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(target), len, PAGE_EXECUTE_READWRITE, &old)) {
        return std::unexpected(error(DetourError::Kind::Protect, target));
    }
    auto* bytes = reinterpret_cast<std::uint8_t*>(target);
    bytes[0] = 0xE9;
    std::memcpy(bytes + 1, &*jump, 4);
    std::memset(bytes + 5, 0xCC, len - 5);
    VirtualProtect(reinterpret_cast<void*>(target), len, old, &old);
    detail::flush_code(reinterpret_cast<void*>(target), len);
    core::logging::trace("larp_loader::detour",
                         {core::logging::debug_field("target", std::format("{:#x}", target)),
                          core::logging::debug_field("hook", std::format("{:#x}", hook))},
                         "replacement: placed");
    return {};
}

DetourResult<void> call_site(std::size_t target, const std::array<std::uint8_t, 5>& old, std::size_t hook) {
    if (old[0] != 0xE8) {
        return std::unexpected(error(DetourError::Kind::OtherCode, target));
    }
    if (!same_bytes(target, old)) {
        return std::unexpected(error(DetourError::Kind::OtherCode, target));
    }
    auto to = reach(target, hook);
    if (!to) {
        return std::unexpected(to.error());
    }
    std::array<std::uint8_t, 5> new_bytes{0xE8, 0xE8, 0xE8, 0xE8, 0xE8};
    std::memcpy(&new_bytes[1], &*to, 4);
    return patch(target, old, new_bytes);
}

DetourResult<std::size_t> near_data(std::size_t target, std::size_t len) {
    auto block = detail::near_block(target, 0, len);
    if (!block) {
        return std::unexpected(error(DetourError::Kind::NoRoom, target));
    }
    return reinterpret_cast<std::size_t>(*block);
}

DetourResult<void> patch(std::size_t target, std::span<const std::uint8_t> old,
                         std::span<const std::uint8_t> new_bytes) {
    const std::size_t len = old.size();
    if (len == 0 || new_bytes.size() != len) {
        return std::unexpected(error(DetourError::Kind::Length, new_bytes.size()));
    }
    if (!same_bytes(target, old)) {
        return std::unexpected(error(DetourError::Kind::OtherCode, target));
    }
    DWORD before = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(target), len, PAGE_EXECUTE_READWRITE, &before)) {
        return std::unexpected(error(DetourError::Kind::Protect, target));
    }
    std::memcpy(reinterpret_cast<void*>(target), new_bytes.data(), len);
    VirtualProtect(reinterpret_cast<void*>(target), len, before, &before);
    detail::flush_code(reinterpret_cast<void*>(target), len);
    return {};
}

DetourResult<void> call_stub(std::size_t target, std::span<const std::uint8_t> old,
                             std::span<const std::uint8_t> stub) {
    if (old.size() < 5 || old.size() > MAX_DISPLACED) {
        return std::unexpected(error(DetourError::Kind::Length, old.size()));
    }
    if (stub.size() > SLOT) {
        return std::unexpected(error(DetourError::Kind::Length, stub.size()));
    }
    std::size_t at;
    {
        std::lock_guard lock(PAGES_LOCK);
        auto index = page_for(target);
        if (!index) {
            return std::unexpected(index.error());
        }
        const auto [page, used] = PAGES[*index];
        DWORD was = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(page), PAGE, PAGE_EXECUTE_READWRITE, &was)) {
            return std::unexpected(error(DetourError::Kind::Protect, page));
        }
        std::memcpy(reinterpret_cast<void*>(page + used), stub.data(), stub.size());
        VirtualProtect(reinterpret_cast<void*>(page), PAGE, PAGE_EXECUTE_READ, &was);
        detail::flush_code(reinterpret_cast<void*>(page + used), stub.size());
        PAGES[*index].second = used + SLOT;
        at = page + used;
    }
    auto to = to_i32(static_cast<std::int64_t>(at) - static_cast<std::int64_t>(target + 5));
    if (!to) {
        return std::unexpected(error(DetourError::Kind::Reach, at));
    }
    std::vector<std::uint8_t> new_bytes(old.size(), 0x90);
    new_bytes[0] = 0xE8;
    std::memcpy(&new_bytes[1], &*to, 4);
    return patch(target, old, new_bytes);
}

}  // namespace larp::loader
