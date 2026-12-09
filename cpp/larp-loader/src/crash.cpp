// Names the faulting code when title code crashes.
//
// A vectored handler sees every exception first, so it only prints the kinds
// that end a process (access violations and the like, and breakpoints: titles
// assert with `int3`, fatal without a debugger) as first-chance, since a
// handler may still take them (ntdll's loader does with its own probes). What
// nobody handles, of any kind (an uncaught C++ exception too), is reported
// from the unhandled-exception filter (`report_unhandled`, which the runtime
// calls ahead of the title's own) and appended to the crash log, with the
// title's last debug output, which often states the reason. A `std::terminate`
// of ours goes to the crash log too (the Rust crate's panics).
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>

#include "internal.hpp"
#include "larp/core/path.hpp"
#include "larp/core/rust.hpp"

namespace larp::loader {
namespace {

constexpr LONG EXCEPTION_CONTINUE_SEARCH_ = 0;
constexpr LONG EXCEPTION_CONTINUE_EXECUTION_ = -1;

// The file crash reports are appended to, besides being printed.
std::mutex LOG_LOCK;
std::optional<std::filesystem::path> LOG;
std::terminate_handler PREVIOUS_TERMINATE = nullptr;

// The title's last lines of debug output, kept for crash reports.
std::mutex SAID_LOCK;
std::deque<std::string> SAID;
constexpr std::size_t SAID_LINES = 8;

// The kept lines, one per report line; nothing if another thread holds them
// (it may be the one that faulted).
std::string title_output() {
    std::unique_lock lock(SAID_LOCK, std::try_to_lock);
    if (!lock.owns_lock()) {
        return {};
    }
    std::string out;
    for (const auto& line : SAID) {
        out += "  title said: " + line + "\n";
    }
    return out;
}

void append_to_log(const std::string& text) {
    std::filesystem::path file;
    {
        std::lock_guard lock(LOG_LOCK);
        if (!LOG) {
            return;
        }
        file = *LOG;
    }
    const auto now = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    const std::string record = std::format("unix time {}, process {}\n{}\n", now, GetCurrentProcessId(), text);
    HANDLE f = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(f, record.data(), static_cast<DWORD>(record.size()), &written, nullptr);
    CloseHandle(f);
}

std::string thread_name() {
    PWSTR name = nullptr;
    std::string out;
    if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &name)) && name) {
        out = core::rust::from_utf16_lossy(name);
        LocalFree(name);
    }
    return out.empty() ? "?" : out;
}

void on_terminate() {
    std::string what = "terminate called";
    if (auto e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& ex) {
            what = ex.what();
        } catch (...) {
            what = "unknown exception";
        }
    }
    const std::string text =
        std::format("larp: panic on thread {}: {}\n{}", core::rust::debug_str(thread_name()), what, title_output());
    core::rust::eprint(text + "\n");
    append_to_log(text);
    if (PREVIOUS_TERMINATE) {
        PREVIOUS_TERMINATE();
    }
    std::abort();
}

// What the vectored handler reports as it happens.
bool is_fatal(DWORD code) {
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
           code == EXCEPTION_PRIV_INSTRUCTION || code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
           code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_BREAKPOINT;
}

// `clwb m8` (`66 [rex] 0f ae /6`, a memory operand), which Intel CPUs before
// Ice Lake lack: its length, or nothing for any other instruction.
std::optional<std::size_t> clwb_len(const std::uint8_t (&code)[15]) {
    const std::size_t at = (code[1] & 0xf0) == 0x40 ? 2 : 1;
    if (code[0] != 0x66 || code[at] != 0x0f || code[at + 1] != 0xae) {
        return std::nullopt;
    }
    const std::uint8_t modrm = code[at + 2];
    const std::uint8_t mode = modrm >> 6, rm = modrm & 7;
    if (mode == 3 || ((modrm >> 3) & 7) != 6) {
        return std::nullopt;
    }
    std::size_t len = at + 3;
    std::uint8_t base = rm;
    if (rm == 4) {
        base = code[len] & 7;
        len += 1;
    }
    switch (mode) {
        case 0:
            if (rm == 5 || (rm == 4 && base == 5)) {
                len += 4;
            }
            break;
        case 1:
            len += 1;
            break;
        case 2:
            len += 4;
            break;
        default:
            break;
    }
    return len;
}

// A `clwb` write-back loop as the title's compilers build it, one cache line a
// pass (`base` and `limit` any registers):
//
//     top: clwb [base]
//          add  base, 0x40
//          cmp  base, limit
//          jbe  top
//
// An exception costs about a microsecond and the title writes back whole
// buffers this way while it loads, so the loop is done in one: `clwb` has
// nothing to do on the PC, `base` ends past `limit` as the last pass leaves it.
struct ClwbLoop {
    std::uint8_t base;
    std::uint8_t limit;
    // Bytes from `clwb` to the instruction after `jbe`.
    std::size_t len;
};

std::optional<ClwbLoop> clwb_loop(std::span<const std::uint8_t> code) {
    // clwb [base]: 66 [40|41] 0f ae, ModRM mod 00, reg 6, no SIB or displacement.
    if (code.size() < 2) {
        return std::nullopt;
    }
    std::uint8_t rex = 0;
    std::size_t at = 1;
    if (code[1] == 0x40 || code[1] == 0x41) {
        rex = code[1];
        at = 2;
    }
    if (code[0] != 0x66 || code.size() < at + 2 || code[at] != 0x0f || code[at + 1] != 0xae) {
        return std::nullopt;
    }
    if (code.size() < at + 3) {
        return std::nullopt;
    }
    const std::uint8_t modrm = code[at + 2];
    const std::uint8_t rm = modrm & 7;
    if ((modrm >> 6) != 0 || ((modrm >> 3) & 7) != 6 || rm == 4 || rm == 5) {
        return std::nullopt;
    }
    const std::uint8_t base = rm | ((rex & 1) << 3);
    // add base, 0x40: REX.W(+B) 83 /0 ib.
    const std::size_t add = at + 3;
    if (code.size() < add + 4) {
        return std::nullopt;
    }
    if (code[add] != (0x48 | (base >> 3)) || code[add + 1] != 0x83 || code[add + 2] != (0xc0 | (base & 7)) ||
        code[add + 3] != 0x40) {
        return std::nullopt;
    }
    // cmp base, limit: REX.W 39 /r with base in r/m.
    const std::size_t cmp = add + 4;
    if (code.size() < cmp + 3) {
        return std::nullopt;
    }
    const std::uint8_t cmp_rex = code[cmp];
    if (cmp_rex < 0x48 || cmp_rex > 0x4f || code[cmp + 1] != 0x39) {
        return std::nullopt;
    }
    const std::uint8_t cmp_modrm = code[cmp + 2];
    if ((cmp_modrm >> 6) != 3 || ((cmp_modrm & 7) | ((cmp_rex & 1) << 3)) != base) {
        return std::nullopt;
    }
    const std::uint8_t limit = ((cmp_modrm >> 3) & 7) | ((cmp_rex & 4) << 1);
    // jbe top.
    const std::size_t jump = cmp + 3;
    const std::size_t len = jump + 2;
    if (code.size() < jump + 2) {
        return std::nullopt;
    }
    if (code[jump] != 0x76 || static_cast<std::int64_t>(static_cast<std::int8_t>(code[jump + 1])) != -static_cast<std::int64_t>(len)) {
        return std::nullopt;
    }
    if (limit == base) {
        return std::nullopt;
    }
    return ClwbLoop{base, limit, len};
}

// The general register numbered `n` as instructions encode it.
std::uint64_t& gpr(CONTEXT& context, std::uint8_t n) {
    switch (n & 15) {
        case 0: return context.Rax;
        case 1: return context.Rcx;
        case 2: return context.Rdx;
        case 3: return context.Rbx;
        case 4: return context.Rsp;
        case 5: return context.Rbp;
        case 6: return context.Rsi;
        case 7: return context.Rdi;
        case 8: return context.R8;
        case 9: return context.R9;
        case 10: return context.R10;
        case 11: return context.R11;
        case 12: return context.R12;
        case 13: return context.R13;
        case 14: return context.R14;
        default: return context.R15;
    }
}

// The status flags `cmp a, b` leaves (CF, PF, AF, ZF, SF, OF) as `EFLAGS` bits.
std::uint32_t cmp_flags(std::uint64_t a, std::uint64_t b) {
    const std::uint64_t r = a - b;
    return static_cast<std::uint32_t>(a < b) |
           (static_cast<std::uint32_t>(std::popcount(static_cast<std::uint8_t>(r)) % 2 == 0) << 2) |
           ((static_cast<std::uint32_t>((a ^ b ^ r) >> 4) & 1) << 4) | (static_cast<std::uint32_t>(r == 0) << 6) |
           (static_cast<std::uint32_t>(r >> 63) << 7) |
           ((static_cast<std::uint32_t>(((a ^ b) & (a ^ r)) >> 63)) << 11);
}
constexpr std::uint32_t CMP_FLAGS = 0x8d5;

// SSE4a's `extrq`/`insertq` (register forms, the only ones there are) on the
// saved XMM registers; returns the instruction's length.
std::optional<std::size_t> sse4a(const std::uint8_t* code, M128A* xmm) {
    auto b = [&](std::size_t i) { return code[i]; };
    const std::uint8_t prefix = b(0);
    std::uint8_t rex = 0;
    std::size_t at = 1;
    if ((b(1) & 0xf0) == 0x40) {
        rex = b(1);
        at = 2;
    }
    if (!(prefix == 0x66 || prefix == 0xf2) || b(at) != 0x0f || !(b(at + 1) == 0x78 || b(at + 1) == 0x79)) {
        return std::nullopt;
    }
    const std::uint8_t modrm = b(at + 2);
    if ((modrm >> 6) != 3) {
        return std::nullopt;
    }
    const std::size_t dst = ((modrm >> 3) & 7) | ((rex & 4) << 1);
    const std::size_t src = (modrm & 7) | ((rex & 1) << 3);
    const bool immediate = b(at + 1) == 0x78;
    std::pair<std::uint8_t, std::uint8_t> fields;
    std::size_t len;
    if (immediate) {
        fields = {b(at + 3), b(at + 4)};
        len = at + 5;
    } else {
        // extrq reads its fields from src's low half, insertq from its high.
        const std::uint64_t f = prefix == 0x66 ? xmm[src].Low : static_cast<std::uint64_t>(xmm[src].High);
        fields = {static_cast<std::uint8_t>(f), static_cast<std::uint8_t>(f >> 8)};
        len = at + 3;
    }
    const std::uint32_t n = fields.first & 63, at_bit = fields.second & 63;
    const std::uint32_t bits = n == 0 ? 64 : n;
    const std::uint64_t mask = bits == 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bits) - 1;
    if (prefix == 0x66) {
        // extrq: register form takes its fields from src, works on dst.
        if (immediate && ((modrm >> 3) & 7) != 0) {
            return std::nullopt;
        }
        const std::size_t target = immediate ? src : dst;
        xmm[target].Low = (xmm[target].Low >> at_bit) & mask;
    } else {
        const std::uint64_t value = (xmm[src].Low & mask) << at_bit;
        xmm[dst].Low = (xmm[dst].Low & ~(mask << at_bit)) | value;
    }
    return len;
}

// Console CPUs are Zen 2: titles use AMD-only instructions Intel CPUs lack.
// Does their job instead: `clzero` (`0f 01 fc`) zeroes the 64-byte line at
// `rax`; `monitorx`/`mwaitx` (`0f 01 fa`/`fb`) are wait hints, so a spin loop
// around them works with mwaitx as a yield.
bool emulate_amd_only(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    CONTEXT& context = *info->ContextRecord;
    if (record.ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION) {
        return false;
    }
    const auto* code = reinterpret_cast<const std::uint8_t*>(context.Rip);
    const std::uint8_t three[3] = {code[0], code[1], code[2]};
    if (three[0] == 0x0f && three[1] == 0x01 && three[2] == 0xfc) {
        std::memset(reinterpret_cast<void*>(context.Rax & ~std::uint64_t{63}), 0, 64);
    } else if (three[0] == 0x0f && three[1] == 0x01 && three[2] == 0xfa) {
    } else if (three[0] == 0x0f && three[1] == 0x01 && three[2] == 0xfb) {
        SwitchToThread();
    } else {
        // Only bytes inside the faulting instruction's page are read: the next
        // page may not be mapped.
        const std::size_t room = 0x1000 - (context.Rip & 0xfff);
        std::uint8_t bytes[32] = {};
        const std::size_t n = std::min<std::size_t>(room, sizeof bytes);
        std::memcpy(bytes, code, n);
        if (auto pass = clwb_loop(std::span<const std::uint8_t>(bytes, n))) {
            // A whole write-back loop in one exception (see `clwb_loop`).
            const std::uint64_t limit = gpr(context, pass->limit);
            std::uint64_t& base = gpr(context, pass->base);
            base = base <= limit ? base + ((limit - base) / 64 + 1) * 64 : base + 64;
            const std::uint32_t flags = cmp_flags(base, limit);
            context.EFlags = (context.EFlags & ~CMP_FLAGS) | flags;
            context.Rip += pass->len;
            return true;
        }
        if (n >= 15) {
            std::uint8_t fifteen[15];
            std::memcpy(fifteen, bytes, 15);
            if (auto len = clwb_len(fifteen)) {
                // A write-back hint: the PC's memory is coherent, so it has nothing to do.
                context.Rip += *len;
                return true;
            }
        }
        auto len = sse4a(code, context.FltSave.XmmRegisters);
        if (!len) {
            return false;
        }
        context.Rip += *len;
        return true;
    }
    context.Rip += 3;
    return true;
}

// A write to address 0: how the title kills itself on purpose. Its watchdog
// (`hooks.cpp`'s heartbeat) writes there 30 s after the frame loop stops
// (`+0x23cf683`).
bool writes_zero(const EXCEPTION_RECORD& record) {
    return record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2 &&
           record.ExceptionInformation[0] == 1 && record.ExceptionInformation[1] == 0;
}

// `LARP_STACKS_AT_KILL=1`: on the first such write, every other thread's
// stack, to name what the frame loop was stuck in.
bool stacks_at_kill() {
    static const bool on = [] {
        auto v = core::rust::env_var_os(L"LARP_STACKS_AT_KILL");
        return v && *v == L"1";
    }();
    static std::atomic<bool> done{false};
    return on && !done.exchange(true, std::memory_order_relaxed);
}

// The bytes at `at` as hex, as many as the longest x86 instruction (15), but
// none past the end of `at`'s page: the next page may not be mapped. For an
// instruction the CPU refused, they name it (`0f 01 fd` is `rdpru`), which the
// address alone does not.
std::string instruction_bytes(std::size_t at) {
    const std::size_t n = std::min<std::size_t>(0x1000 - (at & 0xfff), 15);
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(at);
    std::string out;
    for (std::size_t i = 0; i < n; ++i) {
        if (i) {
            out += ' ';
        }
        out += std::format("{:02x}", bytes[i]);
    }
    return out;
}

// MSVC's code for a C++ `throw`, and its magic first parameter.
constexpr DWORD CPP_EXCEPTION = 0xE06D'7363;
constexpr std::size_t CPP_MAGIC = 0x1993'0520;

std::size_t rva_at(std::size_t at) {
    std::uint32_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(at), 4);
    return v;
}

// What a C++ throw threw: the decorated name of its type, then its value where
// that names the cause (an integer, e.g. an HRESULT; a standard exception's
// message). `p` are the parameters of a live MSVC throw (`p[0]` the magic).
//
// The throw's ThrowInfo, its RVAs relative to `p[3]`: catchable type array at
// +12 (count, then type RVAs), each type's descriptor at +4, whose decorated
// name starts at +16; the object is at `p[1]`.
std::string thrown(const ULONG_PTR* p) {
    const std::size_t types = p[3] + rva_at(p[2] + 12);
    auto name = [&](std::size_t i) {
        const std::size_t descriptor = p[3] + rva_at(p[3] + rva_at(types + 4 + 4 * i) + 4);
        return core::rust::from_utf8_lossy(reinterpret_cast<const char*>(descriptor + 16));
    };
    const std::string first = name(0);
    std::string value;
    if ((first == ".H" || first == ".I" || first == ".J" || first == ".K") && p[1] != 0) {
        // int, unsigned, long (HRESULT), unsigned long
        std::uint32_t v;
        std::memcpy(&v, reinterpret_cast<const void*>(p[1]), 4);
        value = std::format(" = {:#010x}", v);
    } else {
        bool is_std_exception = false;
        for (std::size_t i = 0, count = rva_at(types); i < count; ++i) {
            if (name(i) == ".?AVexception@std@@") {
                is_std_exception = true;
                break;
            }
        }
        if (is_std_exception) {
            // std::exception keeps its message after the table pointer.
            const char* message;
            std::memcpy(&message, reinterpret_cast<const char* const*>(p[1]) + 1, sizeof message);
            if (message) {
                value = ": " + core::rust::from_utf8_lossy(message);
            }
        }
    }
    return first + value;
}

// `module+rva`, or nothing.
std::optional<std::string> module_of(std::size_t address) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &module)) {
        return std::nullopt;
    }
    wchar_t path[260] = {};
    const DWORD len = GetModuleFileNameW(module, path, 260);
    const std::string full = core::rust::from_utf16_lossy(std::wstring_view(path, len));
    const std::size_t slash = full.rfind('\\');
    const std::string name = slash == std::string::npos ? full : full.substr(slash + 1);
    return std::format("{}+{:#x}", name, address - reinterpret_cast<std::size_t>(module));
}

// What is at `address`, for an access violation there: nothing, memory
// reserved but never committed, a guard page, or the protection the access
// broke (with the module, for an image's pages). Each points at a different
// cause: a wild pointer, an allocation whose commit failed, a stack overrun, a
// write to code or constants.
std::string memory_at(std::size_t address) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof info) == 0) {
        // Above the process's address space: Windows reports a non-canonical
        // address as all ones.
        return "outside the address space";
    }
    if (info.State == MEM_FREE) {
        return "nothing mapped there";
    }
    if (info.State == MEM_RESERVE) {
        return "reserved, never committed";
    }
    if ((info.Protect & PAGE_GUARD) != 0) {
        return "a guard page";
    }
    std::string protect;
    switch (info.Protect & 0xff) {
        case PAGE_NOACCESS: protect = "no access"; break;
        case PAGE_READONLY: protect = "read-only"; break;
        case PAGE_READWRITE: protect = "read-write"; break;
        case PAGE_WRITECOPY: protect = "copy-on-write"; break;
        case PAGE_EXECUTE: protect = "execute-only"; break;
        case PAGE_EXECUTE_READ: protect = "read-execute"; break;
        case PAGE_EXECUTE_READWRITE: protect = "read-write-execute"; break;
        case PAGE_EXECUTE_WRITECOPY: protect = "copy-on-write, executable"; break;
        default: protect = std::format("protection {:#x}", info.Protect); break;
    }
    if (info.Type == MEM_IMAGE) {
        if (auto module = module_of(address)) {
            return protect + ", in " + *module;
        }
    }
    return protect;
}

// The general register an unwind code numbers `n` (0 rax .. 15 r15).
std::uint64_t register_of(const CONTEXT& context, std::uint8_t n) {
    switch (n) {
        case 1: return context.Rcx;
        case 2: return context.Rdx;
        case 3: return context.Rbx;
        case 4: return context.Rsp;
        case 5: return context.Rbp;
        case 6: return context.Rsi;
        case 7: return context.Rdi;
        case 8: return context.R8;
        case 9: return context.R9;
        case 10: return context.R10;
        case 11: return context.R11;
        case 12: return context.R12;
        case 13: return context.R13;
        case 14: return context.R14;
        case 15: return context.R15;
        default: return context.Rax;
    }
}

void line_out(std::string& text, const std::string& l) {
    core::rust::eprint(l + "\n");
    text += l;
    text += '\n';
}

void report(const char* what, const EXCEPTION_POINTERS* info, bool to_file) {
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    const CONTEXT& context = *info->ContextRecord;
    const DWORD code = record.ExceptionCode;
    const std::size_t at = reinterpret_cast<std::size_t>(record.ExceptionAddress);
    const ULONG_PTR* p = record.ExceptionInformation;
    std::string detail;
    if (code == EXCEPTION_ACCESS_VIOLATION) {
        const char* kind = p[0] == 0 ? "read" : p[0] == 1 ? "write" : "execute";
        detail = std::format(" ({} {:#x}: {})", kind, static_cast<std::size_t>(p[1]), memory_at(p[1]));
    } else if (code == CPP_EXCEPTION && record.NumberParameters >= 4 && p[0] == CPP_MAGIC) {
        detail = std::format(" (C++ {} thrown)", thrown(p));
    } else if (code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_PRIV_INSTRUCTION) {
        // The CPU refused the instruction at `at`, so it fetched it.
        detail = std::format(" (code {})", instruction_bytes(at));
    }
    // Printed line by line (a fault while unwinding must not lose the lines
    // before it), and kept for the file.
    std::string text;
    line_out(text, std::format("larp: {} {:#010x} at {}{}", what, code, locate(at), detail));
    line_out(text, std::format("  rax {:#x} rbx {:#x} rcx {:#x} rdx {:#x} rsi {:#x} rdi {:#x} rsp {:#x} rbp {:#x}",
                               context.Rax, context.Rbx, context.Rcx, context.Rdx, context.Rsi, context.Rdi, context.Rsp,
                               context.Rbp));
    line_out(text, std::format("  r8 {:#x} r9 {:#x} r10 {:#x} r11 {:#x} r12 {:#x} r13 {:#x} r14 {:#x} r15 {:#x}",
                               context.R8, context.R9, context.R10, context.R11, context.R12, context.R13, context.R14,
                               context.R15));
    std::size_t i = 0;
    for (std::uint64_t pc : detail::unwind(context)) {
        line_out(text, std::format("  #{:<2} {}", i++, locate(static_cast<std::size_t>(pc))));
    }
    // A breakpoint is a title assertion. One of them fires on a pointer read
    // from the thread's static block (the texture-request job's lists at
    // +0x188 to +0x1C8): the words there say how wide the write that spoiled
    // it was.
    if (code == 0x8000'0003) {
        if (auto index = title_tls_index()) {
            // The thread's TLS array pointer, a plain load.
            const std::size_t array = __readgsqword(0x58);
            // The array has the title's slot; its block, if the thread has
            // one, is larger than the words read.
            std::size_t block = 0;
            if (array != 0) {
                block = *reinterpret_cast<const std::size_t*>(array + std::size_t{*index} * 8);
            }
            if (block != 0) {
                std::string words;
                for (std::size_t offset = 0x180; offset < 0x1D0; offset += 8) {
                    if (!words.empty()) {
                        words += ' ';
                    }
                    words += std::format("{:#x}", *reinterpret_cast<const std::uint64_t*>(block + offset));
                }
                line_out(text, std::format("  the title's thread-local block at {:#x}, +0x180 to +0x1c8: {}", block,
                                           words));
#ifdef LARP_DIAGNOSTICS
                line_out(text, detail::tls_watch_at_assertion(block));
#endif
            }
        }
    }
    if (to_file) {
        const std::string said = title_output();
        core::rust::eprint(said);
        text += said;
        append_to_log(text);
    }
}

LONG CALLBACK handler(EXCEPTION_POINTERS* info) {
    // An instruction of the console's CPU this one lacks: emulated, the title goes on.
    if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION) {
        const int r = emulate(*info->ContextRecord);
        if (r != 0) {
            return r;
        }
    }
    if (emulate_amd_only(info)) {
        return EXCEPTION_CONTINUE_EXECUTION_;
    }
    if (is_fatal(info->ExceptionRecord->ExceptionCode)) {
        report("first-chance exception", info, false);
        if (writes_zero(*info->ExceptionRecord) && stacks_at_kill()) {
            dump_stacks();
        }
    }
    return EXCEPTION_CONTINUE_SEARCH_;
}

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* info) {
    report_unhandled(info);
    return EXCEPTION_CONTINUE_SEARCH_;
}

}  // namespace

void log_crashes_to(std::filesystem::path file) {
    {
        std::lock_guard lock(LOG_LOCK);
        if (LOG) {
            return;
        }
        LOG = std::move(file);
    }
    PREVIOUS_TERMINATE = std::set_terminate(on_terminate);
}

void log_crash(std::string_view text) {
    const std::string full = std::string(text) + "\n" + title_output();
    core::rust::eprint(full);
    append_to_log(full);
}

void note_title_output(std::string_view line) {
    if (line.empty()) {
        return;
    }
    std::lock_guard lock(SAID_LOCK);
    if (SAID.size() == SAID_LINES) {
        SAID.pop_front();
    }
    SAID.emplace_back(line);
}

void report_crashes() {
#ifdef LARP_DIAGNOSTICS
    detail::install_tls_watch();
#endif
    // Handlers that only read the exception they are given; the title's own
    // filter, once it sets one, takes the place of ours and calls
    // `report_unhandled` first.
    AddVectoredExceptionHandler(0, handler);
    SetUnhandledExceptionFilter(unhandled_filter);
}

void report_unhandled(const _EXCEPTION_POINTERS* info) { report("unhandled exception", info, true); }

std::string locate(std::size_t address) {
    if (auto m = module_of(address)) {
        return *m;
    }
    return std::format("{:#x}", address);
}

namespace detail {

std::vector<std::uint64_t> unwind(const CONTEXT& context) {
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    std::vector<std::uint64_t> frames;
    frames.reserve(MAX_FRAMES);
    unwind_into(context, low, high, frames);
    return frames;
}

// `unwind` for any thread of the process, its stack being `low..high`; pushes
// no more than `MAX_FRAMES`, so it does not allocate when `frames` has that
// capacity (another thread may be suspended holding the heap).
void unwind_into(const CONTEXT& original, std::size_t low, std::size_t high, std::vector<std::uint64_t>& frames) {
    // `RtlVirtualUnwind` writes the context with 16-byte aligned stores: a copy
    // at the alignment CONTEXT has.
    CONTEXT aligned = original;
    CONTEXT* context = &aligned;
    frames.push_back(context->Rip);
    while (frames.size() < MAX_FRAMES) {
        // Stop where reading the stack would fault inside this handler.
        const std::size_t rsp = context->Rsp;
        if (rsp < low || rsp + 8 > high) {
            break;
        }
        DWORD64 image = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context->Rip, &image, nullptr);
        if (!entry) {
            std::uint64_t value;
            std::memcpy(&value, reinterpret_cast<const void*>(rsp), 8);
            context->Rip = value;
            context->Rsp += 8;
        } else {
            // A function that keeps a frame register is unwound through it:
            // RtlVirtualUnwind reads the stack at that register. Walking a
            // thread that was stopped anywhere (`dump_stacks`), the register
            // can hold anything, and the read faulted inside ntdll. Stop where
            // it does not point into this thread's stack. The unwind
            // information lies in that image, the frame register in the low
            // four bits of its fourth byte.
            const std::size_t info = static_cast<std::size_t>(image) + entry->UnwindInfoAddress;
            const std::uint8_t frame_register = reinterpret_cast<const std::uint8_t*>(info)[3] & 0x0F;
            if (frame_register != 0) {
                const std::size_t value = register_of(*context, frame_register);
                if (value < low || value >= high) {
                    break;
                }
            }
            PVOID data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context->Rip, entry, context, &data, &frame, nullptr);
        }
        if (context->Rip == 0) {
            break;
        }
        frames.push_back(context->Rip);
    }
}

// `unwind_into` over a copy of a thread's stack: `copy` holds the bytes from
// `context.Rsp` up (`len` of them, then zeros), taken while the thread was
// suspended. Every address the unwind data makes it read is then in the copy,
// never in a live stack the thread may have grown or left (walking live
// threads read reserved stack pages and faulted). Registers that point into
// the copied range are moved into the copy; a frame register that points
// elsewhere ends the walk.
void unwind_copy(const CONTEXT& original, std::span<const std::uint8_t> copy, std::size_t len,
                 std::vector<std::uint64_t>& frames) {
    CONTEXT aligned = original;
    CONTEXT* context = &aligned;
    frames.push_back(context->Rip);
    const std::size_t real_lo = context->Rsp, buf_lo = reinterpret_cast<std::size_t>(copy.data());
    const std::size_t real_hi = real_lo + len, buf_hi = buf_lo + len;
    auto moved = [&](std::uint64_t x) -> std::uint64_t {
        return (x >= real_lo && x < real_hi) ? x - real_lo + buf_lo : x;
    };
    auto move_all = [&](CONTEXT* c) {
        for (std::uint64_t* r : {&c->Rbx, &c->Rbp, &c->Rsi, &c->Rdi, &c->R12, &c->R13, &c->R14, &c->R15}) {
            *r = moved(*r);
        }
    };
    context->Rsp = buf_lo;
    move_all(context);
    while (frames.size() < MAX_FRAMES) {
        const std::size_t rsp = context->Rsp;
        if (rsp < buf_lo || rsp + 8 > buf_hi) {
            break;
        }
        DWORD64 image = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context->Rip, &image, nullptr);
        if (!entry) {
            std::uint64_t value;
            std::memcpy(&value, reinterpret_cast<const void*>(rsp), 8);
            context->Rip = value;
            context->Rsp += 8;
        } else {
            const std::size_t info = static_cast<std::size_t>(image) + entry->UnwindInfoAddress;
            const std::uint8_t frame_register = reinterpret_cast<const std::uint8_t*>(info)[3] & 0x0F;
            if (frame_register != 0) {
                std::uint64_t* reg = nullptr;
                switch (frame_register) {
                    case 1: reg = &context->Rcx; break;
                    case 2: reg = &context->Rdx; break;
                    case 3: reg = &context->Rbx; break;
                    case 5: reg = &context->Rbp; break;
                    case 6: reg = &context->Rsi; break;
                    case 7: reg = &context->Rdi; break;
                    case 8: reg = &context->R8; break;
                    case 9: reg = &context->R9; break;
                    case 10: reg = &context->R10; break;
                    case 11: reg = &context->R11; break;
                    case 12: reg = &context->R12; break;
                    case 13: reg = &context->R13; break;
                    case 14: reg = &context->R14; break;
                    case 15: reg = &context->R15; break;
                    default: break;
                }
                if (!reg) {
                    break;
                }
                *reg = moved(*reg);
                const std::size_t at = *reg;
                if (at < buf_lo || at >= buf_hi) {
                    break;
                }
            }
            PVOID data = nullptr;
            DWORD64 frame = 0;
            // The context is our copy and its stack registers point into
            // `copy`, whose zeros after `len` take reads past the frames copied.
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context->Rip, entry, context, &data, &frame, nullptr);
            move_all(context);
        }
        if (context->Rip == 0) {
            break;
        }
        frames.push_back(context->Rip);
    }
}

}  // namespace detail
}  // namespace larp::loader
