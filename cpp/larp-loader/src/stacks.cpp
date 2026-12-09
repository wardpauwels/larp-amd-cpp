// Where every thread is: `LARP_STACKS=<seconds>[,<seconds>...]` prints each
// thread's unwound stack as `module+rva` that many seconds after
// `dump_stacks_on_schedule`, to find what a title waits on.
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <format>
#include <thread>

#include "internal.hpp"
#include <tlhelp32.h>

namespace larp::loader {
namespace {

// The most of a stack copied for a walk (`frames_of`), and the zeros after.
constexpr std::size_t COPY_BYTES = 512 << 10;
constexpr std::size_t COPY_SLACK = 64 << 10;

// A walking thread's copy of the stack it walks, made before any suspend.
thread_local std::vector<std::uint8_t> COPY(COPY_BYTES + COPY_SLACK, 0);

// `THREAD_BASIC_INFORMATION` (ntddk).
struct BasicInfo {
    std::int32_t exit_status;
    const std::size_t* teb;
    std::size_t client_id[2];
    std::size_t affinity;
    std::int32_t priority;
    std::int32_t base_priority;
};

using NtQueryInformationThreadFn = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
constexpr int ThreadBasicInformation = 0;
constexpr int ThreadQuerySetWin32StartAddress = 9;

NtQueryInformationThreadFn nt_query() {
    static const NtQueryInformationThreadFn fn = reinterpret_cast<NtQueryInformationThreadFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
    return fn;
}

// `f64::total_cmp`.
bool total_less(double a, double b) {
    auto key = [](double v) {
        auto bits = std::bit_cast<std::int64_t>(v);
        bits ^= static_cast<std::int64_t>(static_cast<std::uint64_t>(bits >> 63) >> 1);
        return bits;
    };
    return key(a) < key(b);
}

// The thread's frames and its current and base scheduling priority (0-31).
std::pair<std::vector<std::uint64_t>, std::pair<std::int32_t, std::int32_t>> frames_of(HANDLE thread) {
    std::vector<std::uint64_t> frames;
    frames.reserve(detail::MAX_FRAMES);
    // The copy's buffer is made now, before the suspend below (a suspended
    // thread may hold the heap's lock).
    (void)COPY.size();
    BasicInfo info{};
    const LONG status = nt_query()(thread, ThreadBasicInformation, &info, sizeof info, nullptr);
    if (status != 0 || info.teb == nullptr) {
        return {std::move(frames), {0, 0}};
    }
    // The TEB of a live thread of this process: its NT_TIB holds the stack
    // base at +8 and the stack limit at +0x10.
    const std::size_t high = info.teb[1], low = info.teb[2];
    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    // The stack is copied while the thread is suspended and unwound after the
    // resume, in the copy (`unwind_copy`): unwinding the live stack can read
    // pages the thread never committed and fault. The read goes through the
    // kernel, which fails where memory is missing instead of faulting; the
    // buffer was made before the suspend.
    std::vector<std::uint8_t>& copy = COPY;
    std::optional<std::size_t> got;
    // Suspends, reads and resumes a thread that is not this one; nothing
    // between suspend and resume allocates or takes a lock the thread could hold.
    if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
        return {std::move(frames), {info.priority, info.base_priority}};
    }
    if (GetThreadContext(thread, &context)) {
        const std::size_t rsp = context.Rsp;
        const std::size_t want = std::min(high > rsp ? high - rsp : 0, COPY_BYTES);
        SIZE_T read = 0;
        const bool ok = rsp >= low && want > 0 &&
                        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(rsp), copy.data(), want,
                                          &read) != 0;
        got = ok ? want : static_cast<std::size_t>(read);
    }
    ResumeThread(thread);
    if (got) {
        std::fill(copy.begin() + *got, copy.end(), std::uint8_t{0});
        detail::unwind_copy(context, copy, *got, frames);
    }
    return {std::move(frames), {info.priority, info.base_priority}};
}

std::size_t start_of(HANDLE thread) {
    std::size_t start = 0;
    nt_query()(thread, ThreadQuerySetWin32StartAddress, &start, sizeof start, nullptr);
    return start;
}

std::string name_of(HANDLE thread) {
    PWSTR name = nullptr;
    if (FAILED(GetThreadDescription(thread, &name)) || !name) {
        return {};
    }
    std::string text = core::rust::from_utf16_lossy(name);
    LocalFree(name);
    return text;
}

void eprintln(const std::string& line) { core::rust::eprint(line + "\n"); }

}  // namespace

void dump_stacks_on_schedule() {
    auto list = core::rust::env_var("LARP_STACKS");
    if (!list) {
        return;
    }
    std::vector<double> times;
    std::size_t from = 0;
    while (true) {
        const std::size_t comma = list->find(',', from);
        const std::string_view part =
            core::rust::trim(std::string_view(*list).substr(from, comma == std::string::npos ? comma : comma - from));
        if (auto t = core::rust::parse_f64(part)) {
            times.push_back(*t);
        }
        if (comma == std::string::npos) {
            break;
        }
        from = comma + 1;
    }
    std::sort(times.begin(), times.end(), total_less);
    const auto start = std::chrono::steady_clock::now();
    std::thread([times = std::move(times), start] {
        for (double t : times) {
            // `Duration::from_secs_f64(t.max(0.0))`; `saturating_sub`.
            const double seconds = std::isnan(t) || t < 0.0 ? 0.0 : t;
            const auto at = std::chrono::duration<double>(seconds);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (at > elapsed) {
                std::this_thread::sleep_for(at - elapsed);
            }
            dump_stacks();
        }
    }).detach();
}

void dump_stacks() {
    const DWORD me = GetCurrentThreadId();
    const DWORD process = GetCurrentProcessId();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return;
    }
    std::vector<DWORD> ids;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof entry;
    bool more = Thread32First(snapshot, &entry) != 0;
    while (more) {
        if (entry.th32OwnerProcessID == process && entry.th32ThreadID != me) {
            ids.push_back(entry.th32ThreadID);
        }
        more = Thread32Next(snapshot, &entry) != 0;
    }
    CloseHandle(snapshot);
    eprintln(std::format("larp: stacks of {} threads", ids.size()));
    for (DWORD id : ids) {
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
        if (!thread) {
            continue;
        }
        const auto [frames, priorities] = frames_of(thread);
        eprintln(std::format("  thread {} \"{}\" start {} priority {} (base {})", id, name_of(thread),
                             locate(start_of(thread)), priorities.first, priorities.second));
        std::size_t i = 0;
        for (std::uint64_t pc : frames) {
            eprintln(std::format("    #{:<2} {}", i++, locate(static_cast<std::size_t>(pc))));
        }
        CloseHandle(thread);
    }
}

namespace detail {

bool starts_in(HANDLE thread, const char* module) {
    std::size_t start = 0;
    const LONG status = nt_query()(thread, ThreadQuerySetWin32StartAddress, &start, sizeof start, nullptr);
    HMODULE found = nullptr;
    return status == 0 &&
           GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(start), &found) != 0 &&
           found == GetModuleHandleA(module[0] ? module : nullptr);
}

}  // namespace detail
}  // namespace larp::loader
