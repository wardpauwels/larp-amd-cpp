// Thread notices for title images. The prepared copies have no entry point and
// no TLS callbacks, so the Windows loader tells them nothing when a thread
// starts or ends. Our own TLS callback, which Windows calls on every thread of
// the process whoever created it (title, host CRT or our runtime), passes each
// notice on to every attached image: its TLS callbacks, then a DLL's `DllMain`.
//
// The Rust crate also puts back the state its standard library keeps in the
// thread's own TLS block, which title code may touch before the runtime has set
// the thread up; C++ has no such state, so there is nothing to put back.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "internal.hpp"
#include <tlhelp32.h>
#include "larp/core/logging.hpp"

namespace larp::loader {
namespace {

constexpr DWORD DLL_THREAD_ATTACH_ = 2;
constexpr DWORD DLL_THREAD_DETACH_ = 3;

struct Mapped {
    std::shared_ptr<const LoadedImage> image;
    // Its `DLL_PROCESS_ATTACH` is done; only then does it get thread notices.
    bool attached = false;
    // `DisableThreadLibraryCalls`: no more `DllMain` thread notices.
    bool quiet = false;
};

// Every title image we mapped, in load order.
std::mutex IMAGES_LOCK;
std::vector<Mapped> IMAGES;

// Set once the process is ending: no more thread notices.
std::atomic<bool> EXITING{false};

// How long title images may take to detach before the process ends anyway (a
// thread ended while holding a lock their detach code wants).
constexpr std::chrono::seconds DETACH_DEADLINE{5};

// Ends this process when the title images do not detach in time. It does not
// use the heap or any lock: a thread that ended can hold them.
[[noreturn]] void end_process() {
    TerminateProcess(GetCurrentProcess(), 1);
    for (;;) {
        Sleep(1000);
    }
}

// Ends every thread of the process but this one and those in `keep` (and the
// ones started while doing so), as `ExitProcess` does first; except the
// system's thread-pool workers, which `TerminateThread` refuses (the process
// fails fast) and which run no title code (no title image uses that pool).
void end_other_threads(std::span<const DWORD> keep) {
    const DWORD process = GetCurrentProcessId();
    const DWORD me = GetCurrentThreadId();
    std::set<DWORD> ended;
    for (;;) {
        std::vector<DWORD> others;
        {
            HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snapshot == INVALID_HANDLE_VALUE) {
                break;
            }
            THREADENTRY32 entry{};
            entry.dwSize = sizeof entry;
            bool more = Thread32First(snapshot, &entry) != 0;
            while (more) {
                if (entry.th32OwnerProcessID == process && entry.th32ThreadID != me &&
                    std::find(keep.begin(), keep.end(), entry.th32ThreadID) == keep.end()) {
                    others.push_back(entry.th32ThreadID);
                }
                more = Thread32Next(snapshot, &entry) != 0;
            }
            CloseHandle(snapshot);
        }
        std::vector<DWORD> fresh;
        for (DWORD id : others) {
            if (ended.insert(id).second) {
                fresh.push_back(id);
            }
        }
        if (fresh.empty()) {
            break;
        }
        for (DWORD id : fresh) {
            // A thread of this process, which is exiting.
            HANDLE thread = OpenThread(THREAD_TERMINATE | THREAD_QUERY_INFORMATION, FALSE, id);
            if (thread) {
                if (!detail::starts_in(thread, "ntdll.dll")) {
                    TerminateThread(thread, 0);
                }
                CloseHandle(thread);
            }
        }
    }
}

// Its thread id, set when it runs its own code; 0 until then.
std::atomic<DWORD> WATCHDOG{0};

// Process exit (the CRT's `exit`, which titles call), in `ExitProcess`'s order:
// the title's exit functions have run; every other thread ends (title threads
// and ours); every attached image gets `DLL_PROCESS_DETACH`, DLLs in reverse
// initialisation order, then the exe's TLS callbacks; then the CRT ends the
// process.
void detach_all() {
    std::vector<std::shared_ptr<const LoadedImage>> attached;
    {
        std::lock_guard lock(IMAGES_LOCK);
        for (auto& m : IMAGES) {
            if (m.attached) {
                m.attached = false;
                attached.push_back(m.image);
            }
        }
    }
    std::vector<std::shared_ptr<const LoadedImage>> dlls, exes;
    for (auto it = attached.rbegin(); it != attached.rend(); ++it) {
        ((*it)->info().is_dll() ? dlls : exes).push_back(*it);
    }
    core::logging::info("larp_loader::threads", {core::logging::field("images", dlls.size() + exes.size())},
                        "process exit: ending other threads, detaching title images");
    EXITING.store(true, std::memory_order_seq_cst);
    // As on Windows, a lock a thread held when it ended stays taken; detach
    // code that waits for one would hang the exit. The watchdog runs before the
    // other threads end: a thread that ends can hold the heap lock or the
    // loader lock, and a new thread needs both to start. After the deadline it
    // only ends the process; it does not log, because logging needs the heap
    // and the log writer's lock.
    std::thread([] {
        WATCHDOG.store(GetCurrentThreadId(), std::memory_order_seq_cst);
        std::this_thread::sleep_for(DETACH_DEADLINE);
        end_process();
    }).detach();
    // Its start (loader notices, thread set-up) is done only when it runs its
    // own code. The loader notices need the loader lock. This thread can hold
    // it, or a thread that waits for this thread can hold it. Then the watchdog
    // does not start, so this wait has the same deadline.
    const auto waiting = std::chrono::steady_clock::now();
    DWORD watchdog;
    for (;;) {
        watchdog = WATCHDOG.load(std::memory_order_seq_cst);
        if (watchdog != 0) {
            break;
        }
        if (std::chrono::steady_clock::now() - waiting >= DETACH_DEADLINE) {
            end_process();
        }
        std::this_thread::yield();
    }
    end_other_threads(std::span<const DWORD>(&watchdog, 1));
    for (const auto* group : {&dlls, &exes}) {
        for (const auto& image : *group) {
            // Attached images are bound. A non-null third argument tells the
            // entry points the process is ending.
            image->notify(dll_process_detach, true, reinterpret_cast<void*>(1));
        }
    }
}

void NTAPI on_thread(PVOID, DWORD reason, PVOID) {
    if (reason != DLL_THREAD_ATTACH_ && reason != DLL_THREAD_DETACH_) {
        return;
    }
    if (EXITING.load(std::memory_order_seq_cst)) {
        return;  // our exit watchdog, or threads ending with the process
    }
    // A snapshot: title code may map and attach another DLL from here.
    std::vector<std::pair<std::shared_ptr<const LoadedImage>, bool>> notify;
    {
        std::lock_guard lock(IMAGES_LOCK);
        for (const auto& m : IMAGES) {
            if (m.attached) {
                notify.emplace_back(m.image, !m.quiet);
            }
        }
    }
    if (notify.empty()) {
        return;
    }
#ifdef LARP_DIAGNOSTICS
    if (reason == DLL_THREAD_ATTACH_) {
        detail::arm_tls_watch();
    }
#endif
    // Starts in load order, ends in reverse, as the Windows loader does.
    auto notify_one = [&](const std::pair<std::shared_ptr<const LoadedImage>, bool>& n) {
        // Attached images have their imports bound.
        n.first->notify(reason, n.second, nullptr);
    };
    if (reason == DLL_THREAD_ATTACH_) {
        std::for_each(notify.begin(), notify.end(), notify_one);
    } else {
        std::for_each(notify.rbegin(), notify.rend(), notify_one);
    }
}

}  // namespace
}  // namespace larp::loader

// Windows calls every pointer between the CRT's markers `.CRT$XLA` and
// `.CRT$XLZ`; `XLAV` sorts ahead of the usual `XLB`, so ours runs before any
// other callback linked into the exe.
extern "C" {
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:larp_loader_on_thread")
#pragma const_seg(".CRT$XLAV")
extern const PIMAGE_TLS_CALLBACK larp_loader_on_thread = larp::loader::on_thread;
#pragma const_seg()
}

namespace larp::loader::detail {

void threads_mapped(const LoadedImage& image) {
    auto copy = std::make_shared<const LoadedImage>(image);
    std::lock_guard lock(IMAGES_LOCK);
    std::erase_if(IMAGES, [&](const Mapped& m) { return m.image->base() == copy->base(); });
    IMAGES.push_back({copy, false, false});
}

// Its `DLL_PROCESS_ATTACH` is done. The list keeps attach order, which is the
// Windows loader's initialisation order.
void threads_attached(std::size_t base) {
    {
        std::lock_guard lock(IMAGES_LOCK);
        auto it = std::find_if(IMAGES.begin(), IMAGES.end(), [&](const Mapped& m) { return m.image->base() == base; });
        if (it != IMAGES.end()) {
            Mapped m = std::move(*it);
            IMAGES.erase(it);
            m.attached = true;
            IMAGES.push_back(std::move(m));
        }
    }
    static std::once_flag at_exit;
    // Registered before the title's own exit functions, so it runs after them,
    // as `ExitProcess` follows `exit`'s functions on Windows.
    std::call_once(at_exit, [] { std::atexit([] { detach_all(); }); });
}

void threads_detached(std::size_t base) {
    std::lock_guard lock(IMAGES_LOCK);
    for (auto& m : IMAGES) {
        if (m.image->base() == base) {
            m.attached = false;
            break;
        }
    }
}

void threads_unmapped(std::size_t base) {
    std::lock_guard lock(IMAGES_LOCK);
    std::erase_if(IMAGES, [&](const Mapped& m) { return m.image->base() == base; });
}

}  // namespace larp::loader::detail

namespace larp::loader {

std::optional<bool> disable_thread_calls(std::size_t base) {
    std::lock_guard lock(IMAGES_LOCK);
    for (auto& m : IMAGES) {
        if (m.image->base() == base) {
            if (m.image->info().tls) {
                return false;
            }
            m.quiet = true;
            return true;
        }
    }
    return std::nullopt;
}

}  // namespace larp::loader
