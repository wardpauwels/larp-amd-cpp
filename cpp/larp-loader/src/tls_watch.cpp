#include "internal.hpp"

#ifdef LARP_DIAGNOSTICS
#include <intrin.h>
#include <format>

#include "larp/core/logging.hpp"

namespace larp::loader {
namespace {
constexpr std::array<std::size_t, 3> WORDS{0x188, 0x198, 0x1a8};
constexpr std::uint64_t DR7_MASK = 0x3f | (0xfffull << 16);
constexpr std::uint64_t DR7_OURS = 0x15 | (0x999ull << 16);
constexpr std::size_t STATE = 7, TESTING = 1, ARMED = 2, NOT_SET = 3, NOT_FIRING = 4;
constexpr std::size_t SMALL_SEEN = 8, COUNT_MAX = 0xfffff;
std::atomic<DWORD> slot{TLS_OUT_OF_INDEXES};
std::atomic<std::uint32_t> armed{}, not_set{}, not_firing{}, logged{};
std::atomic<std::uint64_t> hits{}, small_hits{};

std::size_t state(DWORD index) {
    const auto error = GetLastError();
    const auto value = reinterpret_cast<std::size_t>(TlsGetValue(index));
    SetLastError(error);
    return value;
}

void set_state(DWORD index, std::size_t value) {
    const auto error = GetLastError();
    TlsSetValue(index, reinterpret_cast<void*>(value));
    SetLastError(error);
}

unsigned count_shift(std::size_t word) { return 4 + 20 * static_cast<unsigned>(word); }
std::size_t count(std::size_t value, std::size_t word) { return (value >> count_shift(word)) & COUNT_MAX; }

std::size_t title_block() {
    const auto index = title_tls_index();
    const auto array = __readgsqword(0x58);
    return index && array ? reinterpret_cast<const std::size_t*>(array)[*index] : 0;
}

bool debug_registers(CONTEXT& ctx) {
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    return GetThreadContext(GetCurrentThread(), &ctx) != 0;
}

bool small(std::uint64_t value) { return value != 0 && value < 0x10000; }

void log_small(std::size_t word, std::uint64_t value, const CONTEXT& ctx) {
    const auto frames = detail::unwind(ctx);
    std::string addresses;
    for (std::size_t i = 1; i < frames.size(); ++i) {
        if (i > 1) {
            addresses += ' ';
        }
        addresses += locate(frames[i]);
    }
    core::logging::warn("larp_loader::tls_watch", {},
        "TLS write watch: thread {} wrote {:#x} to its title block +{:#x}; "
                    "the writing instruction is the one before {} (a data breakpoint traps after the "
                    "write); return addresses: {}", GetCurrentThreadId(), value, word, locate(ctx.Rip), addresses);
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const auto index = slot.load(std::memory_order_acquire);
    if (index == TLS_OUT_OF_INDEXES) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    auto value = state(index);
    const auto block = title_block();
    if (!block || (value & STATE) == 0 || (value & STATE) == NOT_SET) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    auto& ctx = *info->ContextRecord;
    if ((ctx.ContextFlags & 0x10) == 0) {
        CONTEXT registers{};
        if (!debug_registers(registers)) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        ctx.Dr0 = registers.Dr0;
        ctx.Dr1 = registers.Dr1;
        ctx.Dr2 = registers.Dr2;
        ctx.Dr3 = registers.Dr3;
        ctx.Dr6 = registers.Dr6;
        ctx.Dr7 = registers.Dr7;
        ctx.ContextFlags |= CONTEXT_DEBUG_REGISTERS;
    }
    const std::array registers{ctx.Dr0, ctx.Dr1, ctx.Dr2};
    std::uint64_t ours = 0;
    for (std::size_t i = 0; i < WORDS.size(); ++i) {
        const auto bit = std::uint64_t{1} << i;
        if ((ctx.Dr6 & bit) == 0 || registers[i] != block + WORDS[i]) {
            continue;
        }
        ours |= bit;
        if (count(value, i) != COUNT_MAX) {
            value += std::size_t{1} << count_shift(i);
        }
        if ((value & STATE) != TESTING) {
            hits.fetch_add(1, std::memory_order_relaxed);
            const auto word = *reinterpret_cast<volatile const std::uint64_t*>(registers[i]);
            if (small(word)) {
                value |= SMALL_SEEN;
                small_hits.fetch_add(1, std::memory_order_relaxed);
                if (logged.fetch_add(1, std::memory_order_relaxed) < 16) {
                    log_small(WORDS[i], word, ctx);
                }
            }
        }
    }
    if (!ours) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    set_state(index, value);
    ctx.Dr6 &= ~ours;
    return (ctx.Dr6 & (1ull << 14)) ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_CONTINUE_EXECUTION;
}
} // namespace

TlsWatchCounts tls_watch_counts() {
    return {armed.load(std::memory_order_relaxed), not_set.load(std::memory_order_relaxed),
            not_firing.load(std::memory_order_relaxed), hits.load(std::memory_order_relaxed),
            small_hits.load(std::memory_order_relaxed)};
}

namespace detail {
void install_tls_watch() {
    const DWORD index = TlsAlloc();
    if (index == TLS_OUT_OF_INDEXES) {
        core::logging::debug("larp_loader::tls_watch", {}, "TLS write watch: no TLS slot free, nothing is watched");
        return;
    }
    DWORD expected = TLS_OUT_OF_INDEXES;
    if (slot.compare_exchange_strong(expected, index, std::memory_order_release)) {
        AddVectoredExceptionHandler(1, on_exception);
    } else {
        TlsFree(index);
    }
}

void arm_tls_watch() {
    const DWORD index = slot.load(std::memory_order_acquire);
    const auto block = title_block();
    if (index == TLS_OUT_OF_INDEXES || !block) {
        return;
    }
    const std::array targets{block + WORDS[0], block + WORDS[1], block + WORDS[2]};
    CONTEXT ctx{};
    CONTEXT readback{};
    bool set = false;
    if (block % 8 == 0 && debug_registers(ctx)) {
        ctx.Dr0 = targets[0];
        ctx.Dr1 = targets[1];
        ctx.Dr2 = targets[2];
        ctx.Dr6 = 0;
        ctx.Dr7 = (ctx.Dr7 & ~DR7_MASK) | DR7_OURS;
        set = SetThreadContext(GetCurrentThread(), &ctx) && debug_registers(readback) &&
              readback.Dr0 == targets[0] && readback.Dr1 == targets[1] && readback.Dr2 == targets[2] &&
              (readback.Dr7 & DR7_MASK) == DR7_OURS;
    }
    const auto thread = core::logging::field("thread", GetCurrentThreadId());
    if (!set) {
        set_state(index, NOT_SET);
        if (not_set.fetch_add(1, std::memory_order_relaxed) == 0) {
            core::logging::debug("larp_loader::tls_watch", {thread},
                "TLS write watch: the debug registers did not read back as set, this thread is not watched");
        }
        return;
    }
    set_state(index, TESTING);
    for (auto target : targets) {
        auto* word = reinterpret_cast<volatile std::uint64_t*>(target);
        *word = *word;
    }
    const auto tested = state(index);
    if (count(tested, 0) == 1 && count(tested, 1) == 1 && count(tested, 2) == 1) {
        set_state(index, ARMED);
        if (armed.fetch_add(1, std::memory_order_relaxed) == 0) {
            core::logging::debug("larp_loader::tls_watch", {thread, core::logging::field("block", block)},
                                 "TLS write watch: armed (the first thread)");
        }
    } else {
        set_state(index, NOT_FIRING);
        if (not_firing.fetch_add(1, std::memory_order_relaxed) == 0) {
            core::logging::debug("larp_loader::tls_watch", {thread},
                "TLS write watch: the debug registers read back as set, but the test writes did not all fire");
        }
    }
}

std::string tls_watch_at_assertion(std::size_t block) {
    const DWORD index = slot.load(std::memory_order_acquire);
    if (index == TLS_OUT_OF_INDEXES) {
        return "  TLS write watch: not installed";
    }
    const auto value = state(index);
    constexpr std::string_view status[]{
        "this thread was never armed", "this thread was armed, its test writes running", "this thread was armed",
        "this thread's debug registers did not read back as set",
        "this thread's debug registers read back as set but its test writes did not fire",
    };
    const bool seen = (value & SMALL_SEEN) != 0;
    std::string words;
    bool small_now = false;
    for (std::size_t i = 0; i < WORDS.size(); ++i) {
        if (i) {
            words += ", ";
        }
        words += std::format("+{:#x} {}", WORDS[i], count(value, i));
        small_now |= small(*reinterpret_cast<volatile const std::uint64_t*>(block + WORDS[i]));
    }
    auto out = std::format("  TLS write watch: {}; hits on this thread: {}; small-value write recorded on this thread: {}",
                           status[value & STATE], words, seen ? "yes" : "no");
    if (small_now && !seen) {
        out += "; a word holds a small value no watched write on this thread left: it was written "
               "by another thread, by the kernel during a system call (a hardware breakpoint set "
               "this way does not fire on a kernel-mode write), or before this thread was armed";
    }
    const auto c = tls_watch_counts();
    out += std::format("; in the process: {} threads armed, {} not set, {} not firing, {} hits, {} small",
                       c.threads_armed, c.threads_not_set, c.threads_not_firing, c.hits, c.small_hits);
    return out;
}
} // namespace detail
} // namespace larp::loader
#endif
