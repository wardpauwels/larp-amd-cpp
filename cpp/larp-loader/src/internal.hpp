// Shared by the sources of larp-loader; not part of its interface.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "larp/core/rust.hpp"
#include "larp/loader/loader.hpp"

namespace larp::loader::detail {

#ifdef LARP_DIAGNOSTICS
void install_tls_watch();
void arm_tls_watch();
std::string tls_watch_at_assertion(std::size_t block);
#endif

// Frames listed per crash report.
inline constexpr std::size_t MAX_FRAMES = 40;

// `len` writable, zeroed bytes within `rel32` reach of `[base, base + size)`,
// leaked: title code calls into them for the life of the process.
Result<std::uint8_t*> near_block(std::size_t base, std::size_t size, std::size_t len);
// One page of the above.
Result<std::uint8_t*> near_page(std::size_t base, std::size_t size);
// Rewrites each `mov r64, gs:[0x58]` in `code` (at address `at`) as
// `call thunks[r]; nop4`; returns how many.
std::size_t tls_patch(std::span<std::uint8_t> code, std::size_t at, std::size_t thunks);
// Redirects the image's TLS-array loads if the OS gave it an index other than
// 0. Returns the number of loads patched.
Result<std::size_t> tls_redirect(std::size_t base, const pe::ImageInfo& info);

// Thread notices (threads.cpp).
void threads_mapped(const LoadedImage& image);
void threads_attached(std::size_t base);
void threads_detached(std::size_t base);
void threads_unmapped(std::size_t base);

// Stack walks (crash.cpp).
std::vector<std::uint64_t> unwind(const CONTEXT& context);
void unwind_into(const CONTEXT& context, std::size_t low, std::size_t high, std::vector<std::uint64_t>& frames);
void unwind_copy(const CONTEXT& context, std::span<const std::uint8_t> copy, std::size_t len,
                 std::vector<std::uint64_t>& frames);
// Whether the thread's start routine lies in the module `module` (null: our exe).
bool starts_in(HANDLE thread, const char* module);

// `{:02x?}` of a byte slice: `[e8, 00, 0a]`.
std::string hex_debug(std::span<const std::uint8_t> bytes);
// `last_os_error()` as `{}` writes it.
std::string last_error_text();
// `FlushInstructionCache` for our own process.
void flush_code(const void* at, std::size_t len);

// Identifies one unresolved import. Leaked: lives as long as the process.
struct ImportSite {
    std::string dll;
    std::string symbol;
    UnimplementedPolicy policy;
    std::atomic<std::uint64_t> calls{0};
};

// Executable memory holding one 32-byte stub per unresolved import.
class ThunkBlock {
public:
    // Reserves room for `count` stubs (writable until `seal`).
    static Result<ThunkBlock> create(std::size_t count);
    // Emits a stub for `site` and returns its address.
    Result<std::size_t> emit(const ImportSite* site);
    // Makes the block read+execute. The block is intentionally leaked: title
    // code may hold these addresses for the life of the process.
    Result<void> seal();

private:
    ThunkBlock(std::uint8_t* base, std::size_t len) : base_(base), len_(len) {}
    std::uint8_t* base_;
    std::size_t len_;
    std::size_t used_ = 0;
};

}  // namespace larp::loader::detail
