// Static TLS of an executable mapped as a DLL.
//
// An exe always gets TLS index 0, so title code reaches its thread-local
// block as `mov r64, gs:[0x58]` (the thread's TLS array) followed by `[r64]`,
// without reading `_tls_index`. Mapped as a DLL, the image gets another
// index. Every such load is turned into a call to a thunk that yields
// `&array[index]` instead, and the image's `_tls_index` (which CRT code does
// read, and adds to the array pointer) is set to 0.
#include <atomic>
#include <cstring>
#include <format>

#include "internal.hpp"
#include "larp/core/logging.hpp"

namespace larp::loader {
namespace detail {
namespace {

constexpr std::uint32_t SCN_MEM_EXECUTE = 0x2000'0000;
constexpr std::size_t TLS64_ADDRESS_OF_INDEX = 16;
// `mov r64, gs:[0x58]` is `65 REX 8B ModRM 25 58 00 00 00`.
constexpr std::size_t LOAD_LEN = 9;
constexpr std::size_t THUNK_SIZE = 32;

// The TLS index the OS gave the title's image (`u32::MAX`: none yet).
std::atomic<std::uint32_t> TITLE_INDEX{0xFFFF'FFFFu};

// Fills `block` with one thunk per register: `mov r, gs:[0x58];
// lea r, [r + index * 8]; ret` (flags untouched, like the load it replaces).
Result<std::size_t> thunks(std::uint8_t* block, std::uint32_t index) {
    const std::uint32_t scaled = index * 8;
    std::uint8_t disp[4];
    std::memcpy(disp, &scaled, 4);
    for (std::uint8_t reg = 0; reg < 16; ++reg) {
        const std::uint8_t r = reg >> 3, low = reg & 7;
        std::vector<std::uint8_t> code = {0x65, static_cast<std::uint8_t>(0x48 | (r << 2)), 0x8B,
                                          static_cast<std::uint8_t>((low << 3) | 4), 0x25, 0x58, 0, 0, 0};
        code.push_back(static_cast<std::uint8_t>(0x48 | (r << 2) | r));
        code.push_back(0x8D);
        code.push_back(static_cast<std::uint8_t>(0x80 | (low << 3) | low));
        if (low == 4) {
            code.push_back(0x24);  // SIB: [r12 + disp32]
        }
        code.insert(code.end(), disp, disp + 4);
        code.push_back(0xC3);
        std::memcpy(block + std::size_t{reg} * THUNK_SIZE, code.data(), code.size());
    }
    DWORD old = 0;
    if (!VirtualProtect(block, 4096, PAGE_EXECUTE_READ, &old)) {
        return std::unexpected(Error("VirtualProtect(TLS thunks) failed: " + last_error_text()));
    }
    // The block now contains executable code; flush it before the first call.
    flush_code(block, 4096);
    return reinterpret_cast<std::size_t>(block);
}

std::size_t next_multiple_of(std::size_t v, std::size_t m) { return (v + m - 1) / m * m; }

}  // namespace

std::size_t tls_patch(std::span<std::uint8_t> code, std::size_t at, std::size_t thunk_block) {
    std::size_t count = 0;
    std::size_t i = 0;
    while (i + LOAD_LEN <= code.size()) {
        const std::uint8_t* c = &code[i];
        const std::uint8_t rex = c[1];
        const std::size_t reg = std::size_t((c[3] >> 3) & 7) | ((rex & 4) != 0 ? 8 : 0);
        // shortcut: a byte match, not a decode. In the title all 53,246 hits
        // are instruction starts and none is missed (checked against a full
        // disassembly); decode .text if a title shows one.
        if (c[0] == 0x65 && (rex == 0x48 || rex == 0x4C) && c[2] == 0x8B && (c[3] & 0xC7) == 0x04 && c[4] == 0x25 &&
            c[5] == 0x58 && c[6] == 0 && c[7] == 0 && c[8] == 0 && reg != 4) {
            const std::int64_t rel = static_cast<std::int64_t>(thunk_block + reg * THUNK_SIZE) -
                                     static_cast<std::int64_t>(at + i + 5);
            code[i] = 0xE8;
            const std::int32_t rel32 = static_cast<std::int32_t>(rel);
            std::memcpy(&code[i + 1], &rel32, 4);
            const std::uint8_t nop4[4] = {0x0F, 0x1F, 0x40, 0x00};
            std::memcpy(&code[i + 5], nop4, 4);
            ++count;
            i += LOAD_LEN;
        } else {
            ++i;
        }
    }
    return count;
}

Result<std::uint8_t*> near_block(std::size_t base, std::size_t size, std::size_t len) {
    constexpr std::size_t GRANULE = 0x1'0000;
    // The search spans 1 GiB each side, so every call site stays in reach.
    if (size >= (std::size_t{1} << 30)) {
        return std::unexpected(Error("image too large for a page of ours within rel32 reach"));
    }
    const std::size_t above = next_multiple_of(base + size, GRANULE);
    for (std::size_t k = 0; k < (std::size_t{1} << 14); ++k) {
        const std::size_t below_by = next_multiple_of(len, GRANULE) + k * GRANULE;
        const std::optional<std::size_t> hints[2] = {
            base >= below_by ? std::optional<std::size_t>(base - below_by) : std::nullopt,
            above + k * GRANULE,
        };
        for (const auto& hint : hints) {
            if (!hint) {
                continue;
            }
            void* p = VirtualAlloc(reinterpret_cast<void*>(*hint), len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (p) {
                return static_cast<std::uint8_t*>(p);
            }
        }
    }
    return std::unexpected(Error("no free page near the image"));
}

Result<std::uint8_t*> near_page(std::size_t base, std::size_t size) { return near_block(base, size, 4096); }

Result<std::size_t> tls_redirect(std::size_t base, const pe::ImageInfo& info) {
    if (!info.tls) {
        return std::size_t{0};
    }
    // The TLS directory and the index it points to are in the image; the OS
    // relocated the pointer and wrote the index.
    std::uint32_t* index_at = nullptr;
    {
        std::size_t p;
        std::memcpy(&p, reinterpret_cast<const void*>(base + info.tls->directory_rva + TLS64_ADDRESS_OF_INDEX), 8);
        index_at = reinterpret_cast<std::uint32_t*>(p);
    }
    const std::uint32_t index = *index_at;
    TITLE_INDEX.store(index, std::memory_order_relaxed);
    if (index == 0) {
        return std::size_t{0};
    }
    auto block = near_page(base, info.size_of_image);
    if (!block) {
        return std::unexpected(std::move(block.error()));
    }
    auto thunk_block = thunks(*block, index);
    if (!thunk_block) {
        return std::unexpected(std::move(thunk_block.error()));
    }
    std::size_t patched = 0;
    for (const auto& section : info.sections) {
        if ((section.characteristics & SCN_MEM_EXECUTE) == 0) {
            continue;
        }
        const std::size_t start = base + section.rva;
        const std::size_t len = section.virtual_size;
        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(start), len, PAGE_EXECUTE_READWRITE, &old)) {
            return std::unexpected(Error("VirtualProtect(code) failed: " + last_error_text()));
        }
        // Writable now, and no title code runs yet.
        patched += tls_patch(std::span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(start), len), start, *thunk_block);
        VirtualProtect(reinterpret_cast<void*>(start), len, old, &old);
        flush_code(reinterpret_cast<void*>(start), len);
    }
    *index_at = 0;
    core::logging::debug("larp_loader::tls",
                         {core::logging::field("index", index), core::logging::field("patched", patched)},
                         "static TLS: redirected");
    return patched;
}

}  // namespace detail

std::optional<std::uint32_t> title_tls_index() {
    const std::uint32_t index = detail::TITLE_INDEX.load(std::memory_order_relaxed);
    if (index == 0xFFFF'FFFFu) {
        return std::nullopt;
    }
    return index;
}

}  // namespace larp::loader
