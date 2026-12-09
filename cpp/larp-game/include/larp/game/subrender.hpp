// More recording threads than the build has: what the layer changes in the
// title for it, for one exact executable. The mechanism and the order are
// in `apps/larp` `subrender.rs`.
//
// The title records its parallel render phases on five threads. A thread's
// TLS block has a flag byte (1 on a recording thread) and an index byte
// (the thread's number), and the title's per-thread data are static tables
// addressed by the index ("by worker", five elements) or by index + flag
// ("by slot", six: the render thread's and the five). An added thread gets
// an index byte the build never used, far enough up that its elements of
// every table lie behind the title's own, and every table is moved to
// where it has that room.
//
// C++ port of crates/larp-game/src/subrender.rs and subrender_table.rs.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "larp/game/types.hpp"

namespace larp::game::subrender {

using game::CallSite;

// What a table is addressed by.
enum class By : uint8_t {
    // The TLS index byte plus the flag byte: six elements in the build.
    Slot,
    // The TLS index byte: five elements in the build.
    Worker,
    // The thread's number among the recording threads (0, 1, 2, ...).
    Thread,
    // The number of tasks under way when a task is made.
    Rank,
};

// What an added thread's element of a table starts as.
enum class Fill : uint8_t {
    Zero,
    // Every byte 0xFF: the title's initialisers set the build's elements
    // to -1, one by one.
    Ones,
    // The bytes of the build's last element when the recording threads are
    // first started: until then nothing has addressed that element by
    // itself, so it holds what the title's initialisers and its "every
    // element" code made of each.
    Copy,
};

// A static table of the title's with an element per recording thread.
struct Table {
    // Its offset in the image and its length there.
    size_t rva;
    size_t len;
    // An element's size.
    size_t stride;
    // Where in the table each row's first element lies: one row, or
    // several the code reaches from the first one's address.
    std::vector<size_t> rows;
    By by;
    Fill fill;
    // How many instructions of the build address it.
    uint32_t sites;
    // Instructions that reach it from an address outside it.
    std::vector<uint32_t> extra;
    // 32-bit displacements that reach it from a register holding the
    // address of an object it lies in, which stays: where, and the value.
    std::vector<T2<uint32_t, int32_t>> fields;
    // Offsets in an element of pointers into the element itself, which a
    // copy of it has to have aimed at the copy.
    std::vector<size_t> fix;
};

// Title code rewritten in place: where, and the bytes there.
struct Site {
    size_t rva;
    std::vector<uint8_t> old;
};

// What is done for the added threads' elements after a call of the
// title's that finishes the build's last element of an array (its rcx).
enum class Act : uint8_t {
    // The same call with each added element's address.
    Call,
    // The last element's bytes copied to each added one: the title makes
    // the elements alike and copies them itself with memcpy (viewports).
    Copy,
};

// A call in code that builds or rewrites an array by worker or by slot
// element by element, written out five or six times: the one on the last
// element.
struct Built {
    CallSite call;
    size_t stride;
    By by;
    Act act;
    // Where the last element of each array the code has just finished
    // lies from the call's rcx.
    std::vector<ptrdiff_t> rows;
    // The array among `tables` the added elements are in, where the
    // call's rcx is not its last element (a temporary the title then
    // stores from).
    std::optional<size_t> into;
};

// The seven viewports the title allocates for "the thread's slot, or the
// one after it while the thread has a current viewport", all alike: the
// added threads' are allocated after the function that makes them and
// copied from the last after the one that refreshes them.
struct SlotViewports {
    // The table of their pointers among `tables`.
    size_t table;
    size_t create;
    size_t refresh;
    // `xmem_new16(size) -> address`, and a viewport's size.
    size_t allocate;
    size_t size;
};

// The queue object of async compute, which ends with an event per slot:
// it is made longer and the added slots' events are made after its
// constructor.
struct AsyncQueue {
    // `mov ecx, size` before the allocation and `mov edx, size` before the
    // sized free.
    Site alloc;
    Site free;
    size_t size;
    // The call of its constructor (`this`).
    CallSite construct;
    // The events' offset in the object (by slot) and
    // `frame_event_create_auto() -> handle`.
    size_t events_at;
    size_t event_create;
};

// The particle manager's three arrays by worker, which lie inside the
// object: the object is made longer and the arrays are used at its end.
struct Particles {
    // `mov ecx, size` before the allocation and `mov edx, size` before the
    // sized free.
    Site alloc;
    Site free;
    size_t size;
    // The constructor (`this`), which fills the arrays where the build has
    // them.
    size_t constructor;
    // Each array's offset in the object, its element's size and the byte
    // its elements are filled with.
    std::array<T3<size_t, size_t, uint8_t>, 3> arrays;
    // The 32-bit displacements that address an array: offset in the image,
    // and which array.
    std::vector<T2<size_t, size_t>> uses;
};

struct Subrender {
    std::vector<Table> tables;
    // The table of wait semaphores among `tables`, and
    // `frame_sema_create(initial) -> handle`.
    size_t wait_semaphores;
    size_t semaphore_create;
    // Functions that change every slot when called off a recording thread
    // (`larp_loader` `replay`), each with 0 (it is run again for an
    // added slot) or the dirty bits it sets in every slot while it stores
    // to the first only (they are set in the added slots' words). And the
    // table of the dirty words among `tables`: three rows of a word per
    // slot.
    std::vector<T2<size_t, uint32_t>> replay;
    size_t dirty_words;
    // `frame_run_render_phases(list)`: its first call makes the recording
    // threads.
    size_t run_phases;
    // `mov [count], 5`: the immediate is the instruction's last four bytes.
    Site count;
    // In `frame_subrender_worker_main`, `mov byte [rax + flag], 1` with the
    // thread's number in sil and its TLS block in rax; rsi is not read
    // again.
    Site index_store;
    // In `frame_worker_tagged_wait_q`, `movzx r10d, byte [rax + index]`:
    // r10 becomes the waiter's tag (less one) and its semaphore's number.
    Site tag_index;
    // `cmp reg, 4`: the highest rank that has a page reservation.
    std::array<Site, 3> rank_bounds;
    // `mov byte [g_rdev_async_compute_enabled_q], 1`.
    Site async_compute;
    AsyncQueue async_queue;
    // `mov byte [mask], 0x1F`: a bit for each recording thread's context,
    // which takes its "queue slot" (`ctx+0x12300`) from this mask when it
    // is made; a context without one indexes with -1. The mask is a byte,
    // so the recording threads are eight at most.
    Site context_slots;
    // A texture's state record has two pointers per queue slot, five of
    // each (`first_use_rec` at +0, `worker_xrec` at +0x28): the six
    // instructions that address them by the slot, in this order: in
    // `gctx_record_first_use` the load of the first into r12, its store
    // from r12 and the clearing of the second (record r13, slot rdi); in
    // `gctx_worker_xrec_get_or_alloc` the load of the second into rbx, its
    // store from rbx and the clearing of the first (record r14, slot r12).
    std::array<Site, 6> track_slots;
    // The local lights' shadow maps keep a view of each depth target for
    // each of five recording threads (`[12 rows][5]` of {views, count}, 16
    // bytes each, by the index byte): the two places in
    // `rtgt_shadow_zcm_copy_map_q` that take this thread's view, `mov rax,
    // [rax + rdx]` (rax 16 times the index byte, rdx the row) and the load
    // of view rcx into r12 at the first, into r15 at the second.
    std::array<Site, 2> shadow_views;
    // In `tex_alloc_state_track`, the call that clears a record just
    // allocated (rcx).
    CallSite track_made;
    std::vector<Built> built;
    SlotViewports slot_viewports;
    // Sizes of objects that end, or are made to end, with an array by
    // worker (`mov ecx, size` at the allocation, `mov edx, size` at the
    // sized free), and the size that holds the added elements.
    std::vector<T2<Site, uint32_t>> grown;
    // A function that sets every element of a table (its number in
    // `tables`) to -1, the build's five by name: the layer does it for the
    // added ones after it.
    T2<size_t, size_t> reset;
    Particles particles;
    // Offsets of the flag and the index bytes in the TLS block.
    size_t flag_at;
    size_t index_at;
    // The index bytes of the threads that can be added, in order.
    std::vector<uint8_t> added;
};

// The build's one table (`SUBRENDER` in the Rust crate).
extern const Subrender SUBRENDER;

}  // namespace larp::game::subrender
