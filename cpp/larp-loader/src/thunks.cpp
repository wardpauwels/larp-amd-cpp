// Stubs for imports nobody implements yet.
//
// Each unresolved import gets 32 bytes of generated code:
//
//     mov rcx, <ImportSite*>   ; 48 B9 imm64
//     mov rax, <unimplemented_import>  ; 48 B8 imm64
//     jmp rax                  ; FF E0
//
// The jump keeps the title's return address on the stack, so the handler
// returns straight to the caller. Bring-up then shows exactly which API to
// implement next, rather than failing at load time.
#include <cstring>
#include <intrin.h>

#include "internal.hpp"
#include "larp/core/logging.hpp"

namespace larp::loader::detail {
namespace {

constexpr std::size_t THUNK_SIZE = 32;

std::uint64_t __stdcall unimplemented_import(ImportSite* site) {
    namespace log = core::logging;
    const std::uint64_t previous = site->calls.fetch_add(1, std::memory_order_relaxed);
    switch (site->policy) {
        case UnimplementedPolicy::ReturnZero:
            if (previous == 0) {
                log::warn("larp_loader::thunks", {log::display("dll", site->dll), log::display("symbol", site->symbol)},
                          "unimplemented import: called, returning 0");
            }
            return 0;
        case UnimplementedPolicy::Trap:
            log::error("larp_loader::thunks", {log::display("dll", site->dll), log::display("symbol", site->symbol)},
                       "unimplemented import: called");
            // Into the crash log too: `abort` ends the process without
            // running the handlers that write it.
            log_crash("larp: unimplemented import " + site->dll + "!" + site->symbol + " called");
            if (IsDebuggerPresent()) {
                DebugBreak();
            }
            // `std::process::abort` on Windows: `int 0x29` with FAST_FAIL_FATAL_APP_EXIT.
            __fastfail(7);
    }
    return 0;
}

}  // namespace

Result<ThunkBlock> ThunkBlock::create(std::size_t count) {
    const std::size_t want = (count < 1 ? 1 : count) * THUNK_SIZE;
    const std::size_t len = (want + 4095) / 4096 * 4096;
    void* base = VirtualAlloc(nullptr, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!base) {
        return std::unexpected(Error("VirtualAlloc for import stubs failed: " + last_error_text()));
    }
    return ThunkBlock(static_cast<std::uint8_t*>(base), len);
}

Result<std::size_t> ThunkBlock::emit(const ImportSite* site) {
    if (used_ + THUNK_SIZE > len_) {
        return std::unexpected(Error("import stub block is full"));
    }
    std::uint8_t code[THUNK_SIZE];
    std::memset(code, 0xCC, sizeof code);  // int3 padding
    code[0] = 0x48;
    code[1] = 0xB9;
    const std::uint64_t site_address = reinterpret_cast<std::uint64_t>(site);
    std::memcpy(code + 2, &site_address, 8);
    code[10] = 0x48;
    code[11] = 0xB8;
    const std::uint64_t handler = reinterpret_cast<std::uint64_t>(&unimplemented_import);
    std::memcpy(code + 12, &handler, 8);
    code[20] = 0xFF;
    code[21] = 0xE0;
    std::uint8_t* at = base_ + used_;
    std::memcpy(at, code, THUNK_SIZE);
    used_ += THUNK_SIZE;
    return reinterpret_cast<std::size_t>(at);
}

Result<void> ThunkBlock::seal() {
    DWORD old = 0;
    if (!VirtualProtect(base_, len_, PAGE_EXECUTE_READ, &old)) {
        return std::unexpected(Error("VirtualProtect for import stubs failed: " + last_error_text()));
    }
    flush_code(base_, len_);
    return {};
}

}  // namespace larp::loader::detail
