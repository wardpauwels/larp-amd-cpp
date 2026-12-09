// Which of the host's processors the title runs on.
//
// The console is uniform: eight cores of one kind with two hardware threads
// each, seven of them the title's, which are the fourteen processors its masks
// count. The title places its threads by those numbers with
// `SetThreadGroupAffinity`, its only placement call (the five recording
// threads share 8 to 12). On the console that only keeps groups of threads
// apart; it says nothing about which of a host's cores are the better ones,
// and a host has kinds: cores with a larger shared cache, or cores of a faster
// class.
//
// `LARP_CORES` says what is done:
// - `fast`, the default: the threads that run the title are bound to the
//   host's better cores (`better`), with the layer's threads that do a frame's
//   work beside them, and the title's masks are not passed on: the host's
//   scheduler spreads those threads over those cores. Every other thread runs
//   on all the processors the process was started with, so that compiles and
//   writes do not take processors from the title's threads while the others
//   idle: the layer's pipeline workers, its writers and watchers, the emulated
//   console units (storage, XMA), and the host libraries' threads (the host
//   D3D12's, the card driver's, the host's thread pool). The process itself is
//   not bound: a thread's mask must lie inside its process's. A new thread
//   starts with its process's mask, not its creator's (on Windows; Wine's
//   server does the same), so each thread is bound by itself, before it runs
//   anything of its own:
//   - the title's main thread first thing (`spawn_main`'s start,
//     `title_thread`);
//   - every thread a title image creates: the title's `CreateThread` is this
//     module's, which creates it suspended and binds it (`CreateThread`);
//   - the layer's threads that run title code (the task queues' workers,
//     delayed deliveries and completions, input callbacks, suspend routines)
//     as each starts (`title_thread`);
//   - the layer's frame threads as each starts (`gpu::on_frame_thread`).
//
//   A mask a title image gives a thread with `SetThreadAffinityMask` (the video
//   library's, for its own threads: one console processor) is not passed on
//   either (`SetThreadAffinityMask`): it would take the thread off those
//   cores, or put it on one processor of them.
//
//   A thread the card driver starts from the host's own side under Proton is
//   not a Windows thread: it takes its creator's mask (Linux), which is all of
//   the process's processors unless a bound thread created it. A host whose
//   cores are all alike to the process binds nothing.
// - `title`: the process is not bound, and a mask of console processors is
//   translated: each console processor is one host core, taken in the host's
//   order, and the thread may run on every hardware thread of the cores its
//   mask names. A host that cannot give each console processor a core of its
//   own gets no placement.
// - `free`: nothing is bound and no mask is passed on.
#pragma once

#include <cstdint>
#include <string>

#include "larp/hle/hle.hpp"

namespace larp::hle::placement {

// `GROUP_AFFINITY`.
struct GroupAffinity {
    std::size_t mask;
    std::uint16_t group;
    std::uint16_t reserved[3];
};

// Reads the mode and, in Fast mode, which processors threads are bound to, and
// has the layer's frame threads bound as they start. Called once, before any
// title code runs.
void start();

// Binds the calling thread, one that runs title code, where the title's
// threads run (the module's text). Called first by such a thread.
void title_thread();

// A title image's new thread, bound where the title's threads run before it
// runs: created suspended, bound, then let go unless the title asked for it
// suspended.
void* CreateThread(const void* attributes, std::size_t stack, const void* start_address, void* parameter,
                   std::uint32_t flags, std::uint32_t* id);
// A title image's mask for a thread: in Fast mode not passed on (the answer is
// the mask the thread is taken to have, the better cores); in the other modes
// the host's call as it is.
std::size_t SetThreadAffinityMask(void* thread, std::size_t mask);
// The title's placement of a thread: not passed on, or translated from the
// console's processors to the host's, by the mode.
std::int32_t SetThreadGroupAffinity(void* thread, const GroupAffinity* affinity, GroupAffinity* previous);

// The processors of `mask` as text: "8-12", "0-7, 13".
std::string listed(std::uint64_t mask);

HleModule module();

} // namespace larp::hle::placement
