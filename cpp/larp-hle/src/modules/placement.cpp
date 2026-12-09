#include "larp/hle/modules/placement.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <numeric>
#include <optional>
#include <vector>

#include "larp/core/logging.hpp"
#include "larp/core/rust.hpp"
#include "larp/hle/deps.hpp"
#include "larp/hle/host.hpp"

#include <windows.h>

namespace larp::hle::placement {

namespace {

namespace log = core::logging;
namespace rust = core::rust;
constexpr std::string_view TARGET = "larp_hle::modules::placement";

// Processors the console gives a title, numbered from 0.
constexpr std::size_t CONSOLE_PROCESSORS = 14;

// Why the host has no core for each console processor.
struct NoCores {
    enum class Kind { NotTold, Groups, Few } kind;
    // It has this many cores of its fastest kind, fewer than the console has
    // processors.
    std::size_t few = 0;
};

// The host's cores of its fastest kind in the host's order, as the mask of each
// core's processors: the first `CONSOLE_PROCESSORS` of them, one for each
// console processor.
struct Cores {
    bool ok = false;
    std::array<std::uint64_t, CONSOLE_PROCESSORS> masks{};
    NoCores why{NoCores::Kind::NotTold, 0};
};

// `RelationProcessorCore`.
constexpr std::uint32_t CORE = 0;
// `RelationCache`.
constexpr std::uint32_t CACHE = 2;

// The `n` bytes of `bytes` at `at` as a number.
std::uint64_t word(const std::vector<std::uint8_t>& bytes, std::size_t at, std::size_t n) {
    std::uint64_t v = 0;
    for (std::size_t i = n; i-- > 0;) {
        v = v << 8 | bytes[at + i];
    }
    return v;
}

// The host's description of itself by `relation`
// (`GetLogicalProcessorInformationEx`): of each entry, its bytes.
std::optional<std::vector<std::vector<std::uint8_t>>> described(std::uint32_t relation) {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(static_cast<LOGICAL_PROCESSOR_RELATIONSHIP>(relation), nullptr, &len);
    // (In 8-byte words: the entries hold 8-byte masks.)
    std::vector<std::uint64_t> words((static_cast<std::size_t>(len) + 7) / 8, 0);
    if (len == 0 || GetLogicalProcessorInformationEx(static_cast<LOGICAL_PROCESSOR_RELATIONSHIP>(relation),
                                                     reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(words.data()),
                                                     &len) == 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(words.data()),
                                    reinterpret_cast<const std::uint8_t*>(words.data()) + std::min<std::size_t>(words.size() * 8, len));
    std::vector<std::vector<std::uint8_t>> entries;
    std::size_t at = 0;
    while (at + 8 <= bytes.size()) {
        std::size_t size = word(bytes, at + 4, 4);
        if (size < 8 || at + size > bytes.size()) {
            return std::nullopt;
        }
        if (static_cast<std::uint32_t>(word(bytes, at, 4)) == relation) {
            entries.emplace_back(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.begin() + static_cast<std::ptrdiff_t>(at + size));
        }
        at += size;
    }
    return entries;
}

// The host's cores: of each, its efficiency class and its processors.
struct ClassedCores {
    bool ok = false;
    std::vector<std::pair<std::uint8_t, std::uint64_t>> cores;
    NoCores why{NoCores::Kind::NotTold, 0};
};

ClassedCores classed_cores() {
    // A `SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX` of a core with one group:
    // relationship and size, flags, efficiency class, 20 reserved bytes, the
    // group count at 30, the group's mask at 32 and its number at 40.
    constexpr std::size_t ENTRY = 48;
    ClassedCores out;
    auto entries = described(CORE);
    if (!entries) {
        out.why = {NoCores::Kind::NotTold, 0};
        return out;
    }
    for (const auto& entry : *entries) {
        if (entry.size() < ENTRY) {
            out.why = {NoCores::Kind::NotTold, 0};
            return out;
        }
        if (word(entry, 30, 2) != 1 || word(entry, 40, 2) != 0) {
            out.why = {NoCores::Kind::Groups, 0};
            return out;
        }
        out.cores.emplace_back(entry[9], word(entry, 32, 8));
    }
    out.ok = true;
    return out;
}

Cores host_cores() {
    Cores out;
    // (efficiency class, the core's processors)
    ClassedCores found = classed_cores();
    if (!found.ok) {
        out.why = found.why;
        return out;
    }
    // On a host with two kinds of core, the faster kind (the higher class).
    if (found.cores.empty()) {
        out.why = {NoCores::Kind::NotTold, 0};
        return out;
    }
    std::uint8_t fastest = 0;
    for (const auto& c : found.cores) {
        fastest = std::max(fastest, c.first);
    }
    std::vector<std::uint64_t> masks;
    for (const auto& c : found.cores) {
        if (c.first == fastest && c.second != 0) {
            masks.push_back(c.second);
        }
    }
    auto trailing_zeros = [](std::uint64_t m) { return m == 0 ? 64 : std::countr_zero(m); };
    std::stable_sort(masks.begin(), masks.end(),
                     [&](std::uint64_t a, std::uint64_t b) { return trailing_zeros(a) < trailing_zeros(b); });
    if (masks.size() < CONSOLE_PROCESSORS) {
        out.why = {NoCores::Kind::Few, masks.size()};
        return out;
    }
    out.ok = true;
    for (std::size_t k = 0; k < CONSOLE_PROCESSORS; ++k) {
        out.masks[k] = masks[k];
    }
    return out;
}

const Cores& cores() {
    static const Cores CORES = [] {
        Cores c = host_cores();
        if (c.ok) {
            std::string list;
            for (std::size_t i = 0; i < c.masks.size(); ++i) {
                if (i) {
                    list += ", ";
                }
                list += listed(c.masks[i]);
            }
            log::info(TARGET,
                      "thread placement: a console processor is a host core; console processors 0 to {} are the "
                      "host's processors {}",
                      CONSOLE_PROCESSORS - 1, list);
        } else {
            std::string why;
            switch (c.why.kind) {
            case NoCores::Kind::NotTold: why = "it would not describe its cores"; break;
            case NoCores::Kind::Groups: why = "its processors are in more than one group"; break;
            case NoCores::Kind::Few: why = std::format("it has {} cores of its fastest kind", c.why.few); break;
            }
            log::info(TARGET,
                      "thread placement: the host has no core for each of the console's {} processors ({}); the "
                      "title's placement of its threads is not passed on",
                      CONSOLE_PROCESSORS, why);
        }
        return c;
    }();
    return CORES;
}

// The host's better cores, as a mask of their processors: of its cores of the
// fastest class, those under the largest third-level cache where the sizes of
// those caches differ (a processor with the stacked cache on one half of its
// cores), else all of that class. Nothing where the host does not describe its
// cores or has several processor groups.
std::optional<std::uint64_t> better() {
    // A cache's entry: its level at 8, its size at 12, its processors' mask at
    // 40 and their group at 48.
    constexpr std::size_t ENTRY = 56;
    ClassedCores classed = classed_cores();
    if (!classed.ok || classed.cores.empty()) {
        return std::nullopt;
    }
    std::uint8_t fastest = 0;
    for (const auto& c : classed.cores) {
        fastest = std::max(fastest, c.first);
    }
    std::uint64_t fast = 0;
    for (const auto& c : classed.cores) {
        if (c.first == fastest) {
            fast |= c.second;
        }
    }
    // (size, the processors under it) of each third-level cache over them.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> caches;
    if (auto entries = described(CACHE)) {
        for (const auto& entry : *entries) {
            if (entry.size() >= ENTRY && entry[8] == 3 && word(entry, 48, 2) == 0) {
                std::pair<std::uint64_t, std::uint64_t> cache{word(entry, 12, 4), word(entry, 40, 8)};
                if ((cache.second & fast) != 0) {
                    caches.push_back(cache);
                }
            }
        }
    }
    std::optional<std::uint64_t> largest;
    for (const auto& c : caches) {
        if (!largest || c.first > *largest) {
            largest = c.first;
        }
    }
    std::uint64_t under = 0;
    for (const auto& c : caches) {
        if (largest && c.first == *largest) {
            under |= c.second;
        }
    }
    return (under & fast) != 0 ? (under & fast) : fast;
}

// What `LARP_CORES` asks for (the module's text).
enum class Mode { Fast, Title, Free };

// The mode, read when first asked (`start`).
Mode mode() {
    static const Mode MODE = [] {
        Mode m = Mode::Fast;
        auto v = rust::env_var("LARP_CORES");
        if (v) {
            std::string_view t = rust::trim(*v);
            if (t == "title") {
                m = Mode::Title;
            } else if (t == "free") {
                m = Mode::Free;
            } else if (t == "fast") {
                m = Mode::Fast;
            } else {
                log::warn(TARGET, "thread placement: LARP_CORES={} is none of fast, title and free; fast is used", t);
                m = Mode::Fast;
            }
        }
        if (m == Mode::Free) {
            log::info(TARGET, "thread placement: LARP_CORES=free; nothing is bound");
        }
        return m;
    }();
    return MODE;
}

std::optional<std::size_t> chosen() {
    HANDLE process = GetCurrentProcess();
    DWORD_PTR allowed = 0, system = 0;
    if (GetProcessAffinityMask(process, &allowed, &system) == 0) {
        log::warn(TARGET, "thread placement: the host would not say the process's processors; nothing is bound");
        return std::nullopt;
    }
    auto b = better();
    if (!b) {
        log::info(TARGET, "thread placement: the host does not describe its cores in one group; nothing is bound");
        return std::nullopt;
    }
    // (Inside what the process was started with.)
    std::uint64_t wanted = *b & static_cast<std::uint64_t>(allowed);
    if (wanted == 0 || wanted == static_cast<std::uint64_t>(allowed)) {
        log::info(TARGET, {log::field("processors", listed(allowed))},
                  "thread placement: the host's cores are all alike to the process; nothing is bound");
        return std::nullopt;
    }
    log::info(TARGET, {log::field("bound", listed(wanted)), log::field("free", listed(allowed))},
              "thread placement: the title's threads and the layer's frame threads are bound to the host's better "
              "cores as each starts; every other thread (pipeline compiles, the layer's writers, storage and XMA, the "
              "host libraries' threads) runs on all of the process's processors");
    return static_cast<std::size_t>(wanted);
}

// The processors the title's threads and the layer's frame threads are bound
// to (the module's text): in Fast mode the host's better cores within the
// process's processors, where they are fewer than those; otherwise none, and
// nothing is bound.
std::optional<std::size_t> bound_to() {
    static const std::optional<std::size_t> BOUND = mode() == Mode::Fast ? chosen() : std::nullopt;
    return BOUND;
}

// Whose a bound thread is.
enum class Side { Title = 0, Layer = 1 };

// Threads bound so far: the title's, the layer's frame threads; and binds the
// host refused.
std::atomic<std::uint64_t> BOUND_THREADS[3];

// Binds `thread` to `bound_to`'s processors, if any.
void bind(void* thread, Side side) {
    auto mask = bound_to();
    if (!mask) {
        return;
    }
    if (::SetThreadAffinityMask(static_cast<HANDLE>(thread), *mask) == 0) {
        DWORD error = GetLastError();
        if (BOUND_THREADS[2].fetch_add(1, std::memory_order_relaxed) == 0) {
            std::string text = rust::os_error(error);
            log::warn(TARGET, {log::display("error", text)},
                      "thread placement: the host refused to bind a thread; it runs on all of the process's "
                      "processors");
        }
        return;
    }
    BOUND_THREADS[static_cast<std::size_t>(side)].fetch_add(1, std::memory_order_relaxed);
}

// `title_thread` for a thread of the layer's that does a frame's work
// (`gpu::on_frame_thread`).
void frame_thread() { bind(GetCurrentThread(), Side::Layer); }

#ifdef LARP_DIAGNOSTICS
// The report's line, when threads were bound since the last one.
void report() {
    static std::mutex lock;
    static std::array<std::uint64_t, 3> said{};
    std::array<std::uint64_t, 3> now;
    for (int i = 0; i < 3; ++i) {
        now[i] = BOUND_THREADS[i].load(std::memory_order_relaxed);
    }
    std::lock_guard guard(lock);
    if (said == now) {
        return;
    }
    said = now;
    log::debug(TARGET,
               "thread placement: bound to the better cores so far: {} title threads, {} of the layer's frame "
               "threads; {} binds refused",
               now[0], now[1], now[2]);
}
#endif

// `CREATE_SUSPENDED`.
constexpr std::uint32_t CREATE_SUSPENDED_FLAG = 4;

// What the layer does with a mask the title places a thread with, in Title
// mode.
struct Placed {
    enum class Kind {
        // A mask of console processors: these host processors.
        Host,
        // A mask of console processors on a host with no core for each: the
        // thread is not placed.
        Dropped,
        // Not console processors (no processor, or one past the console's: the
        // title's mask of "all", which it makes from the host's own count): to
        // the host as it is.
        AsItIs,
    } kind;
    std::uint64_t host = 0;
};

Placed placed(std::uint64_t mask) {
    if (mask == 0 || (mask >> CONSOLE_PROCESSORS) != 0) {
        return {Placed::Kind::AsItIs, 0};
    }
    const Cores& c = cores();
    if (!c.ok) {
        return {Placed::Kind::Dropped, 0};
    }
    std::uint64_t host = 0;
    for (std::size_t k = 0; k < CONSOLE_PROCESSORS; ++k) {
        if ((mask >> k & 1) == 1) {
            host |= c.masks[k];
        }
    }
    return {Placed::Kind::Host, host};
}

// Says each mask of console processors the title places threads with once,
// with what became of it.
void said(std::uint64_t mask, std::optional<std::uint64_t> host, bool done) {
    static std::mutex lock;
    static std::vector<std::uint64_t> SAID;
    std::lock_guard guard(lock);
    if (std::find(SAID.begin(), SAID.end(), mask) != SAID.end()) {
        return;
    }
    SAID.push_back(mask);
    if (host) {
        log::debug(TARGET,
                   {log::field("console", listed(mask)), log::field("host", listed(*host)), log::field("accepted", done)},
                   "thread placement: the title places a thread on console processors; it runs on the host's");
    } else {
        log::debug(TARGET, {log::field("console", listed(mask))},
                   "thread placement: the title places a thread on console processors; not passed on");
    }
}

} // namespace

std::string listed(std::uint64_t mask) {
    std::vector<std::string> out;
    int n = 0;
    while (n < 64) {
        if ((mask >> n & 1) == 0) {
            n += 1;
            continue;
        }
        int first = n;
        while (n < 64 && (mask >> n & 1) == 1) {
            n += 1;
        }
        out.push_back(n - 1 == first ? std::format("{}", first) : std::format("{}-{}", first, n - 1));
    }
    std::string joined;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i) {
            joined += ", ";
        }
        joined += out[i];
    }
    return joined;
}

void start() {
    if (bound_to()) {
        gpu::on_frame_thread(frame_thread);
#ifdef LARP_DIAGNOSTICS
        gpu::on_report(report);
#endif
    }
}

void title_thread() { bind(GetCurrentThread(), Side::Title); }

void* CreateThread(const void* attributes, std::size_t stack, const void* start_address, void* parameter,
                   std::uint32_t flags, std::uint32_t* id) {
    using Fn = void* (*)(const void*, std::size_t, const void*, void*, std::uint32_t, std::uint32_t*);
    auto create = host<Fn, "kernel32.dll", "CreateThread">();
    if (!bound_to()) {
        return create(attributes, stack, start_address, parameter, flags, id);
    }
    void* thread = create(attributes, stack, start_address, parameter, flags | CREATE_SUSPENDED_FLAG, id);
    if (thread == nullptr) {
        return thread;
    }
    bind(thread, Side::Title);
    if ((flags & CREATE_SUSPENDED_FLAG) == 0) {
        host<std::uint32_t (*)(void*), "kernel32.dll", "ResumeThread">()(thread);
    }
    return thread;
}

std::size_t SetThreadAffinityMask(void* thread, std::size_t mask) {
    static std::once_flag SAID;
    if (auto bound = bound_to()) {
        std::call_once(SAID, [&] {
            log::debug(TARGET, {log::field("asked", listed(mask))},
                       "thread placement: a title image places a thread with SetThreadAffinityMask; not passed on");
        });
        return *bound;
    }
    return host<std::size_t (*)(void*, std::size_t), "kernel32.dll", "SetThreadAffinityMask">()(thread, mask);
}

std::int32_t SetThreadGroupAffinity(void* thread, const GroupAffinity* affinity, GroupAffinity* previous) {
    using SetFn = std::int32_t (*)(void*, const GroupAffinity*, GroupAffinity*);
    auto set = host<SetFn, "kernel32.dll", "SetThreadGroupAffinity">();
    if (affinity == nullptr) {
        return set(thread, affinity, previous);
    }
    GroupAffinity asked;
    std::memcpy(&asked, affinity, sizeof(asked));
    Placed p = mode() == Mode::Title ? placed(asked.mask) : Placed{Placed::Kind::Dropped, 0};
    switch (p.kind) {
    case Placed::Kind::AsItIs:
        return set(thread, affinity, previous);
    case Placed::Kind::Host: {
        // (The group as the title has it: it reads the thread's own first, and
        // the cores are all of group 0.)
        GroupAffinity host_affinity = asked;
        host_affinity.mask = static_cast<std::size_t>(p.host);
        std::int32_t done = set(thread, &host_affinity, previous);
        said(asked.mask, p.host, done != 0);
        return done;
    }
    case Placed::Kind::Dropped: {
        said(asked.mask, std::nullopt, true);
        if (previous == nullptr) {
            return 1;
        }
        // What the thread has, as the call would have told it.
        auto get = host<std::int32_t (*)(void*, GroupAffinity*), "kernel32.dll", "GetThreadGroupAffinity">();
        return get(thread, previous);
    }
    }
    return 0;
}

HleModule module() {
    return HleModule{
        "placement",
        {
            "kernel32.dll",
            "kernelbase.dll",
            "api-ms-win-core-processtopology-*",
            "api-ms-win-core-processthreads-*",
        },
        {LARP_HLE_EXPORT(SetThreadGroupAffinity), LARP_HLE_EXPORT(SetThreadAffinityMask), LARP_HLE_EXPORT(CreateThread)},
    };
}

} // namespace larp::hle::placement
