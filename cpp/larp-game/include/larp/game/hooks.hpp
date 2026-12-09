// The hooks we place in the title's own code, by build: where each
// function is, what its first instructions are (the signature a detour
// checks before it writes, and what it moves), and what the function
// means to us. Offsets are for one exact executable.
//
// C++ port of crates/larp-game/src/hooks.rs.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "larp/game/subrender.hpp"
#include "larp/game/types.hpp"

namespace larp::game::hooks {

using game::CallSite;
using game::Function;
using subrender::Subrender;



// Title functions the pieces' replacements call, by offset in the image.
struct PiecesCalls {
    // `xmem_alloc_gpu_memory(gpu_kind, cpu_kind, size, align) -> memory`.
    size_t alloc_gpu_memory;
    // `xmem_free_gpu_memory(cpu_kind, memory)`.
    size_t free_gpu_memory;
    // `gbuf_wants_d3d_resource(buf) -> byte`.
    size_t wants_d3d_resource;
    // `rdev_check_hresult_fatal_q(hr)`.
    size_t check_hresult;
    // `desc_view_pool_alloc_thunk(out)`: a slot of the view pool, its
    // record's address at `out+0` (56 bytes of room).
    size_t view_pool_alloc;
    // `gctx_transient_page_release_ref(context, page) -> byte`.
    size_t transient_page_release;
    // `tex_get_plane_layout_cached(out, desc, bind, swizzle, plane)`: a
    // plane's layout (0x6C8 bytes): +0x10 an array slice's bytes; per mip
    // from +0x38, 0x70 apart: +0 the size, +8 the offset, +0x10 the dword
    // the lock takes at +0xC, +0x1C the one it takes at +8 (the pitches).
    size_t plane_layout;
    // `d3dx_format_bits_per_element_q(format) -> bits`.
    size_t bits_per_element;
    // `gbuf_new_rw(count, stride, cpu_kind, init, bind, gpu_kind, format,
    // format2, owner) -> buffer`.
    size_t new_rw;
    // `gbuf_uav_alias_slot_make_views_q(views, buffer)`; the views' release
    // `sub_141190230(views)`; `gbuf_release_q(buffer)`.
    size_t alias_make_views;
    size_t alias_views_release;
    size_t buffer_release;
};


// A load in title code rewritten in place: its bytes and what they become
// (the same length).
struct Load {
    size_t rva;
    std::vector<uint8_t> old;
    std::vector<uint8_t> new_;
};


// Title globals the pieces' replacements read, by offset in the image.
struct PiecesGlobals {
    // `g_rdev_device` (its method +0x428 makes a resource at an address)
    // and `g_rdev_device_main` (byte +0x18: its method +0x88 writes a
    // constant-view record; else the record is written inline).
    size_t device;
    size_t device_main;
    // The resource interface's identifier the creation passes, and the
    // qword of the buffer description's format, sample count, quality and
    // layout (`qword_14615C080`).
    size_t resource_iid;
    size_t buffer_desc;
    // The pager's windows: A's base, their size, B's base.
    size_t window_a;
    size_t window_size;
    size_t window_b;
    // The vtables a buffer object has at its creation when placed in a
    // streamed resource (`gbuf_place_from_resource`) and when a vertex
    // buffer (`gbuf_vertex_buffer_create`, a vertex copy's in the arena).
    size_t placed_vtable;
    size_t vertex_vtable;
};


// Streamed buffers on the card as pieces of the layer's buffers
// (`larp_gpu` `pieces`, `apps/larp` `pieces.rs`): the title functions
// that give a buffer object its GPU address or read one, replaced whole
// (each with its first instructions, compared before the replacement's
// jump is written over them), the loads of +0x18 as a GPU address
// rewritten to read +0x38, and the title functions, globals and offsets the
// replacements use.
struct Pieces {
    // `gbuf_create_resource(buf, init) -> byte`: the buffer's memory (its
    // own allocation when `init` is null or its +0x10 is 0, with `init`'s
    // +0 source of +8 bytes copied in), a resource object at its GPU
    // address for a buffer that wants one, +0x18 the memory, +0x38 the GPU
    // address or, for bind & 4, a constant-view record made from it.
    Function create;
    // `tex_lock(lock) -> byte`: points the lock at a texture's or a
    // buffer's memory (`rage_tex_lock`: +0 the pointer, +8 and +0xC the
    // pitches, +0x10 the resource to unmap, +0x18 the size, +0x30 the
    // resource, +0x38 the subresource).
    Function lock;
    // `gctx_set_root_srv(context, address, size) -> size` and
    // `cctx_set_root_srv`: store a root shader resource view's address and
    // size in the recording context.
    Function graphics_root_view;
    Function compute_root_view;
    // `xmem_bvh_title_geometry_from_drawable_q(out, geometry, opaque,
    // own_format)`: a 48-byte ray-tracing geometry from a drawable's.
    Function bvh_geometry;
    // `gbuf_uav_alias_slot_create_q(slot, key, source) -> byte`: an
    // unordered-access buffer over the compute graph's constants.
    Function uav_alias;
    // The thirteen `mov rdx, [reg+18h]` that load a buffer's memory as the
    // address given to a root view setter.
    std::vector<Load> loads;
    PiecesCalls calls;
    PiecesGlobals globals;
    // In the graphics context: the root view's address and size, the
    // dirty byte (bit 0x10), the transient page whose reference the setter
    // lets go. In the compute context: the address, the size, the dirty
    // byte.
    size_t graphics_address_at;
    size_t graphics_size_at;
    size_t graphics_dirty_at;
    size_t graphics_page_at;
    size_t compute_address_at;
    size_t compute_size_at;
    size_t compute_dirty_at;
};


// The streaming pager's statements about its physical chunks, the bytes
// the GPU reads of a streamed resource.
struct StreamedChunks {
    // `xmem_pager_writeback_ranges_if_unaliased_q(map)`: every store's
    // place function ends with it, on the resource's map, once the
    // resource is built. It walks the map's physical chunks and on the
    // console writes their cache lines back only when the pager's two
    // windows are one: the title's own point at which those chunks are
    // final. The map: byte +0 the virtual chunks' count, +1 the physical
    // chunks', chunks of 24 bytes `{source, destination, size}` from +16,
    // the physical ones after the virtual ones; a destination is an
    // address in window A.
    Function place;
    // `xmem_stream_free_single_chunk_q(address, size, is_physical)`:
    // gives one chunk's range back to the pager (its address space is
    // free at once, for the next hand-out).
    Function release;
    // `xmem_resource_map_release_q(manager, map)`: releases a resource's
    // chunks, the last first. Chunks under 0x801 bytes go back to the tiny
    // slab one by one (`release` sees only a slab block that empties),
    // and a map with a page count at +2 goes back whole
    // (`xmem_stream_free_resource_map`), neither through `release`.
    Function release_map;
    // Offsets in the image of the title's globals: window A's base (the
    // CPU's), the windows' size, window B's base (the GPU's).
    size_t window_a;
    size_t window_size;
    size_t window_b;
    // The three functions that write the vertices of a vertex-buffer
    // editor copy, each `fn(owner, ...)` of at most four integer
    // arguments: `gbuf_vertex_copy_fill_q`,
    // `gbuf_vertex_copy_fill_from_editor_q`, `gbuf_vertex_copy_fill_b_q`.
    // The copy's memory is an allocation in the pager's windows that its
    // vertex buffer uses in place (made before any vertex is written); the
    // bytes are final when the function returns, with the copy at
    // owner +32 and its memory at copy +24.
    std::array<Function, 3> vertex_copy_fills;
};


// The two rings whose write lock stays open while the render side
// records and submits, and what the ring functions read of the calling
// thread to choose a member (`gbuf_ring_lock_write`, `gbuf_ring_current_index`).
struct WatchedRings {
    // Offsets in the image of the globals that hold them
    // (`rage_gpu_buffer_ring *`: members +0, flags +0x18, counter +0x20).
    std::vector<size_t> rings;
    // The thread's flags byte in the title's static TLS block, and the
    // bits tested: set, the snapshot count is used, else the live one.
    size_t thread_flags;
    uint8_t thread_mask;
    // Offsets of the live game tick count (a dword) and of the pointer to
    // the snapshot count.
    size_t live_counter;
    size_t snapshot_counter;
};


// The write-combined heap's write windows: where a buffer there is
// written by the CPU and where it stops being written (`larp_gpu`
// `wcheap`). `tex_lock` and `gbuf_create_resource`, whose events it hears
// too, are replaced whole with them inside ([`Pieces`]). The lock (`rage_tex_lock`, 64 bytes): +0 the pointer, +0x18
// the size (four bytes), +0x30 the resource, +0x3C the mode (a byte: 1
// read, 2 write, 3 read-write, 4 discard, 5 no-overwrite). The buffer
// (`rage_gpu_buffer`): +8 the count (four bytes), +0xC the stride (low 12
// bits of two bytes), +0x10 mem_flags (two bytes: cpu_kind in bits 0-1,
// bit 2 memory it owns, & 0x1F80 is 0x980 for a texture), +0x18 the
// memory.
struct WcHeapWrites {
    // `gbuf_ring_lock_write(ring, lock) -> bool`: sets the lock's resource
    // to the ring's member for this frame and mode 2, then jumps to
    // `tex_lock`. Detoured in diagnostics builds only, for the watched
    // rings below.
    Function ring_lock;
    // `tex_unlock(lock)`: the end of every write window; called even when
    // the lock failed (the caller zeroed the lock).
    Function unlock;
    // `gbuf_release_parts(parts)`: gives a buffer's memory back (+0x18,
    // the memory if the buffer owns it, else 0; +0x10 cpu_kind, a byte).
    Function release;
    // `gbuf_ring_fill(ring, flags, factory) -> bool` (a byte): makes the
    // ring's two or three members through `factory->make`, synchronously
    // on the calling thread; every buffer ring makes its members here,
    // whatever their bind: ring members are told apart by it.
    Function ring_fill;
    // The functions that make rings whose members are the GPU's from their
    // creation (each at most three arguments): the ring members with a
    // GPU-write bind made while one runs on its thread are taken; a write
    // lock's close sends the whole member up, and shader writes stay on the
    // card. Each makes its rings through `gbuf_ring_create` and so
    // `gbuf_ring_fill`, synchronously on its thread:
    // - `sub_145D158A0(sim)`, the shallow-water simulation's two rings
    //   (`gbuf_ring_create_rw_q`, two members, bind 0x88): no CPU code
    //   writes or locks them after their creation; shaders write them and
    //   read them;
    // - `gbuf_rtobj_create_instance_rings_q(object)`, the ray-tracing
    //   scene object's instance rings (+104[i], `gbuf_ring_create_rw_q`):
    //   the CPU writes whole instance descriptions under the ring lock in
    //   `rt_MakeBvhRecord_Prebuild`, then in the same `rt_scene_fill` the
    //   top-level build reads them and `instance_rotation_fixup` rewrites
    //   them in place, which the frame's resolve programs read; no CPU code
    //   reads them. It also makes each object's u16 index rings (+120[i],
    //   bind 8), which are not taken;
    // - `gbuf_ring_create_rw_uav3_q(ring, count, stride)`, one ring of three
    //   members, bind 0x88, per call; its only callers make ring
    //   14AB1A5A8+0x10 (`sub_1415E2A60`, 128 records of 1472 B) and the
    //   per-view record writer's ring (`sub_14577D1E0`, writer+40, 6976
    //   records of 164 B). The CPU writes each between a lock and its
    //   unlock in one render-update run (nodes 44 and 103) or one run of
    //   graph b (nodes 228 and 235), before the frame that dispatches the
    //   programs reading it is recorded; programs rewrite +180 of each
    //   record (`BuildProjDecalTrailProjectionBoxInstances`) or whole
    //   records below the count (`FarScatter`); no CPU code reads them.
    std::array<Function, 4> taken_rings;
    // The functions that make rings whose members are buffer objects of
    // the CPU-written class despite a
    // copy-destination bind (each at most three arguments): the ring
    // members made while one runs on its thread are in the class, so the
    // whole member goes up at each close of a write lock on it and nothing
    // asks the write watch for it. Each makes its ring through
    // `gbuf_ring_create` and so `gbuf_ring_fill`, synchronously on its
    // thread:
    // - `gbuf_rec64_ring_create()`, the rec64 ring (`g_gbuf_rec64_ring`,
    //   two members of 24,000 x 64 B, bind 0x108, so a resource and a
    //   state-track slot) and nothing else that reaches
    //   `gbuf_create_resource`; one caller. The CPU writes a member whole
    //   from its shadow between `gbuf_ring_lock_write` and `tex_unlock` in
    //   `gbuf_rec64_ring_upload_shadow`; the ring's other users bind the
    //   current member's SRV, transition it to the SRV state, or release
    //   it: no copy or unordered view reaches a member.
    std::array<Function, 1> object_rings;
    // `gbuf_release(buf)`: what a buffer object's destructor calls while
    // its memory or resource is set; passes `gbuf_release_parts` the
    // memory only when the buffer allocated it (mem_flags bit 2), so a
    // buffer on borrowed memory is named here only.
    Function buffer_release;
    // The rings and the thread state of the open-lock diagnostic.
    WatchedRings watched_rings;
};


// The title's viewport records (`g_frame_viewports_q`), from which its
// post-processing pass takes the planes and the field of view it gives
// its upscaler: the camera of the frame being drawn, for frame generation
// (`larp_gpu::dlssfg`).
struct Viewports {
    // Offset in the image of the records, and the size of one.
    size_t table;
    size_t record;
    // Offsets in the image of the two indices of the record in use (two
    // dwords): the first for a thread whose flags have none of
    // `thread_mask`, the second for the others (the threads that draw).
    std::array<size_t, 2> index;
    // The thread's flags in the title's static TLS block.
    size_t thread_flags;
    uint32_t thread_mask;
    // In a record: the camera matrix (sixteen floats: the rows right, up,
    // back and position in the world), and the near and far distance, the
    // vertical field of view in degrees and the aspect (four floats).
    size_t camera;
    size_t perspective;
};


// The title's two stores of render-target memory sized for the console
// it sees, each fixed at start and never grown, each ending the title at
// a break when a set of targets does not fit. Offsets in the image.
struct Capacities {
    // The write-combined heap's size (memtype 2) in the two rows of
    // `g_mem_memtype_size_table`, Series S then Series X: the u64 and its
    // value. `xmem_init_memtype_heaps` commits that much once and gives
    // it to the heap's allocator (`xmem_extheap_ctor`), which keeps
    // offsets and lengths as u32: under 4 GiB. Every dedicated render
    // target, and every buffer and texture made with CPU kind 0 or 1,
    // draws on it; `xmem_allocator_alloc_or_break` breaks when no free
    // range fits.
    std::array<T2<size_t, uint64_t>, 2> wc_heap;
    // `g_mem_wc_heap_allocator`, that heap's allocator object: +48 the
    // heap's size, +88 the bytes handed out (what its entry +0x60
    // returns), +128 the largest allocation made.
    size_t wc_heap_allocator;
    // `xmem_extheap_alloc_vfn(allocator, size, align) -> address` and
    // `xmem_extheap_free_vfn(allocator, address)`: the two entries of the
    // allocator's class (the heap's object and the ray-tracing structure
    // arena's) that every allocation and every free of the heap ends in;
    // the alloc returns 0 when no range fits, the free takes no size.
    Function wc_heap_alloc;
    Function wc_heap_free;
    // The alias pool's count of 64 KiB pages, Series S then Series X: the
    // instruction that loads it (`mov eax, imm32`, `mov esi, imm32`, in
    // the pool's page allocation called from `rdev_graphics_init_q`), its
    // opcode byte and the count. The count goes through a 32-bit `shl 16`
    // to bytes: under 0x10000. `xmem_aliaspool_place_resources_q` breaks
    // when the most bytes of aliased targets and buffers alive at one
    // render step pass it.
    std::array<T3<size_t, uint8_t, uint32_t>, 2> alias_pages;
    // `g_mem_aliaspool_pages`, the pool's page numbers: a u64 a page, with
    // room for 0x4000 before the next global.
    size_t alias_page_table;
    // The four instructions that address that table, each `lea reg,
    // [rip + disp32]` of seven bytes: its offset and its first three
    // bytes (three in the placer, one in the page allocation). No other
    // code names the table.
    std::array<T2<size_t, std::array<uint8_t, 3>>, 4> alias_page_table_uses;
};


// The title's range allocator with 16-bit node indices (its node array
// `[+0x908F020]`, 20-byte nodes on two doubly linked lists between a head
// and a tail sentinel; each slot's 48-byte record at `[+0x908EFF0]` names
// a node for each of its two ranges), and the race that breaks its lists.
//
// `slot_ensure(owner, size, slot)` reads a slot's two range sizes with no
// lock held, then frees and allocates each range through functions that
// each take the allocator's lock for themselves. Two worker threads that
// ensure the same slot at once both find it too small and both allocate its
// node, which links a live node twice; the lists then hold a cycle (a worker
// walks it forever, the frame never begins and the title's watchdog ends it
// with a write to 0 at +0x2215C35) or a -1 link. Holding the allocator's own
// recursive lock across the whole of `slot_ensure` keeps the lists whole.
//
// Found and fixed in VIctory (pull request 466), ported through larp-linux;
// the lock functions are the pager's (`StreamPager::lock_fn`, `unlock_fn`).
struct RangeAllocator {
    // `slot_ensure(owner, size, slot) -> u64`, whose only caller is `+0x82CD41`.
    Function slot_ensure;
    // Offsets in the image of the allocator's lock token and of the title's
    // recursive lock's enter and leave functions.
    size_t lock;
    size_t lock_fn;
    size_t unlock_fn;
};


// The title's pick of its upscaler (`LARP_UPSCALER`, `larp_gpu::dlss`).
struct UpscalerMode {
    // `frame_upscaler_pick_mode() -> u32`: 7 (FidelityFX) when the device
    // class is 6 (a Series S) and the caps have 0x40, else 6 (the title's
    // own temporal upscaler). It fills the caps on first use.
    Function pick;
    // Offset in the image of `g_frame_upscaler_caps` (a byte is enough).
    size_t caps;
    // `frame_upscaler_fsr_render_size(fsr, *width, *height, output width,
    // output height)`, the FidelityFX object's render size: the output
    // size times 0.6667 when the device class is 6, times 1.0 otherwise.
    Function render_size;
    // `frame_reset_cb_output_render_size()`, the frame reset's callback
    // that sets the output and the render size from the current settings
    // and the upscaler's answer: the first that makes anything again
    // (after the one that commits the settings), called only by the
    // reset.
    Function reset_sizes;
    // Offset in the image of `g_frame_reset_request`, the byte the
    // title's settings set to 1 to have the frame reset run.
    size_t reset_request;
};


// Title globals and offsets the copy-back replacements read.
struct CopyBackGlobals {
    // `g_tex_region_map_layout_q`: the region views' layout object.
    size_t region_map_layout;
    // The three sampler views the query setup needs filled (their first
    // qword: the view's address field is tested): `xmmword_147ED03D0`,
    // `qword_147EC8950`, `xmmword_147ED0410`.
    std::array<size_t, 3> views;
    // `qword_147EC8678`: what the setup puts at query+0xD0; and the float
    // at `qword_14A91D740` it puts at query+0xD8.
    size_t query_sampler;
    size_t query_scale;
    // In the graphics context: its command list (`+0x127C8`) and what
    // `gctx_cmdlist_begin` takes (`+0x12780`).
    size_t context_list;
    size_t context_begin;
    // In the calling thread's TLS block 0: the thread id cached (`+0x1438`)
    // and its flag (`+0x1440`).
    size_t tls_thread_id;
    size_t tls_thread_id_set;
};


// Title functions the copy-back replacements call, by offset in the image.
struct CopyBackCalls {
    // `d3dx_format_bits_per_element_q(format) -> bits`.
    size_t bits_per_element;
    // `sub_1400063F0() -> thread id` (`GetCurrentThreadId`, zero-extended),
    // which the title keeps in its TLS block.
    size_t thread_id;
    // `tex_water_uav_target_create_q(object, format, width, height, lifetime,
    // cpu, _)`.
    size_t uav_target_create;
    // `tex_water_uav_target_create_square_q(object, format, size, lifetime,
    // bind)`.
    size_t uav_target_create_square;
    // `sub_141FB66C0(buffer, layout)`: one of a query item's two plain
    // CPU buffers.
    size_t query_item_buffer;
    // The three CPU sampler view fills the query setup calls first:
    // `tex_cpu_view_fill_watersystemheightmap_q`,
    // `tex_cpu_view_fill_heightmap_bc7_q`, `tex_cpu_view_fill_rgba8_256x128_q`.
    size_t fill_watersystemheightmap;
    size_t fill_heightmap_bc7;
    size_t fill_rgba8_256x128;
    // `tex_get_gpu_address(texture) -> address`.
    size_t gpu_address;
    // `gctx_cmdlist_begin(context + list_begin_at)`.
    size_t cmdlist_begin;
    // `j_j_xmem_free_any_allocator_0(memory)`.
    size_t free;
};


// Water set B as `tex_water_set_b_sample_cpu` reads it: a ring of three
// slots of records `{+0x10 CPU pointer, +0x28 CPU pointer, +0x30 written
// flag}`; the GPU writes slot `[slot]`, the CPU reads `(slot + 1) % 3`.
struct WaterSetB {
    // Offset in the image of `g_tex_water_set_b_slot`.
    size_t slot;
    // Per kind (0, 1, 2; a kind past 1 reads as 2): offset in the image of
    // slot 0's first record, the stride of the slots, and the records a
    // slot has, `record` apart.
    std::array<T3<size_t, size_t, size_t>, 3> kinds;
    size_t record;
    // Offsets in a record of its targets' CPU pointers and of its written
    // flag (1 once the slot's write is recorded).
    std::array<size_t, 2> pointers;
    size_t written;
};


// The textures the card writes and the title's CPU reads by address
// (`larp_gpu` `copyback::buffers`): the title functions
// `apps/larp` `copyback.rs` replaces whole (each with its first
// instructions, compared before the replacement's jump is written), the
// query step's call it retargets, the title functions and globals the
// replacements use, and the points where the diagnostics check judges the
// water's reads.
struct CopyBack {
    // `tex_rtgt_cpu_view_init_q(view, rtgt, _)`: a region map's CPU view.
    Function view_init;
    // `tex_water_query_cpu_views_setup_q(query, slots, f, f, f) -> byte`
    // (its one caller drops the result).
    Function views_setup;
    // `tex_water_uav_target_create_cpu_view_q(object, format, width,
    // height, cpu)`: a water set target with its CPU pointer (+0x10).
    Function target_create;
    // `tex_water_targets_a_clear_cpu_q()`: set A's ten targets zeroed
    // through their pointers.
    Function targets_a_clear;
    // `gctx_copy_from_texture_memory_q(context, item)`: a readback item's
    // copy into its destination (+0x50).
    Function copy_from_texture;
    // `tex_readback_item_free_copy_dest_q(item)`: frees +0x50.
    Function free_copy_dest;
    // `tex_water_query_item_create(item, layout)`: one of the 32 water
    // query items, with its target (+0x278 the target object, +0x288 its
    // texture).
    Function query_item_create;
    // The call of `tex_cpu_address_of_q(memory, resource)` in
    // `tex_water_query_readback_step_q` (state 3): a query target's address,
    // read right after.
    CallSite query_read;
    CopyBackCalls calls;
    CopyBackGlobals globals;
    // The read points the check judges: `tex_water_region_map_sample_q(query,
    // out, xy)`, whose query holds the views' count at +12 and their CPU
    // addresses at +24 and +120, 32 bytes apart.
    Function region_sample;
    // The CPU water query's samplers, which the check judges:
    // `tex_water_set_b_sample_cpu(kind, cells, count, out)` reads set B's
    // slot `(slot + 1) % 3` ([`WaterSetB`]); `tex_water_query_sample_set_a_q(entry,
    // xy, out, out)` reads set A through the CPU pointers in `entry` at
    // `set_a_pointers` (the current and the previous slot of each of its
    // three samplers).
    Function set_b_sample;
    WaterSetB set_b;
    Function set_a_sample;
    std::vector<size_t> set_a_pointers;
};


// A direct call in title code: where it is and its five bytes.

// The rain collision volume's height range, read by the height map's
// build after the next tick may have rewritten it
// (`larp_hle::rainrange`): where the layer copies it and the two reads
// it points at the copy.
struct RainHeightRange {
    // `pass_rain_collision_render_prepare_q(phase) -> byte`, the phase's
    // vt+0x88, run for every phase at the update/render sync: copies the
    // phase's view (+32) to the copy its depth draws use (+1984).
    Function prepare;
    // The two calls of `pass_rain_collision_phase_get()` in
    // `pass_weathering_heightmap_build`, each followed by one load from
    // what it returns: the top (`[rax+range_at]`), then the bottom
    // (`[rax+range_at+4]`). The function's other reads are of the render
    // index's viewport.
    std::array<CallSite, 2> reads;
    // In the phase object: the top, then the bottom (two floats, world
    // heights), written only by the phase's update
    // (`pass_rain_collision_update_view`).
    size_t range_at;
};


// The video player's statement that a decoded frame is complete, which
// the texture events (`larp_gpu` `texevents`) hear for the movie's
// planes: the decoder writes them through pointers it keeps, with no
// lock.
struct VideoPlanes {
    // `tex_bink_writeback_frame_planes(player)`: called at the end of
    // `tex_bink_decode_frame` after the decode was waited for; it covers
    // every present plane of the set just decoded (CLWB), and does nothing
    // unless the player has plane textures of its own and plays. One
    // argument in rcx.
    Function writeback;
    // Offsets in the player: a byte that is 0 when the player has plane
    // textures of its own (1: none, nothing is decoded), the state byte and
    // its value while playing (the only state in which frames are decoded),
    // the set just decoded (a dword, Bink's `FrameNum`), and the sets'
    // planes: plane `p` of set `i` at `sets_at + set_stride * i +
    // plane_stride * p`, its pointer (window A) at +0 and, present when not
    // 0, its `Allocate` dword at +8.
    size_t no_textures_at;
    size_t state_at;
    uint8_t playing;
    size_t set_at;
    size_t sets_at;
    size_t set_stride;
    size_t plane_stride;
    // Sets and planes a set the player has at most.
    uint32_t sets;
    uint32_t planes;
};


// Mip streaming's decisions, for the diagnostics counts that follow each
// mip slot (`larp_gpu` `texevents` `mips`). Read in the title's code;
// a mip slot is named by the u16 at texinfo+6, the index into the slot array.
struct MipCounts {
    // `tex_mip_job_add_entry_q(job, texinfo, target, prio) -> u32`: adds
    // one entry to the job, cur = the slot's +13 byte, wanted = r8b
    // `target` (a level count; more is a load). Returns 0 added, 1 the
    // job's page budget (job+36) passed, 2 its ring full. Four register
    // arguments, none on the stack; one caller,
    // `tex_mip_job_fill_from_requests_q` @0x144F9A598, which sets
    // `starved` on a 1.
    Function add_entry;
    // `tex_mip_request_eligible_q(class, slot, job, target, force) -> u8`:
    // ecx the class key (low 12 bits the class), dx the slot, r8 the job,
    // r9b the target, the fifth (force) on the stack. Unless force, 0
    // when `(slot+12 == 0 || n >= target) && job+0x90 >= limits[0]`, or
    // `job+0x70 >= limits[1]`, or `job+0x74 > limits[2]`, in that order
    // (n = class word +4 bits 24-26); then 0 when the slot's +10 word is
    // nonzero and the class has n >= 2 (or n == 1 with more than one
    // level entry): one job per texture. One caller, the same @0x144F9A4C8.
    Function eligible;
    // `tex_stream_budget_lower_caps(&saved, shortfall, lo, hi) -> u32`:
    // lowers the lowest-priority owners' caps one band until the
    // shortfall (rdx, bytes) is covered, adding what it saves to the i64
    // at rcx; does nothing for a shortfall of 0. Four register arguments.
    Function lower_caps;
    // `tex_stream_records_expire_q(map)`: ages every record and releases
    // the handle of each whose age reached its timeout, through
    // `release`. One argument.
    Function expire;
    // `tex_stream_handle_release(&handle)`: a live handle (low 29 bits
    // nonzero) leaves its owner's band; the handle := 0x80000000. One
    // argument; called from many sites.
    Function release;
    // `tex_stream_record_init_q(record, handle, band, ...)`: a stream
    // record made (seven arguments, three on the stack, the sixth a float).
    Function record_init;
    // `tex_stream_owner_set_band(owner, band)`: the owner's band (byte
    // +13 bits 4-6) moves to dl (0..3, 3 the finest; 4 none); returns at
    // once when it is already that band. Two arguments.
    Function set_band;
    // Offsets in the image: `g_tex_mip_slots` (a pointer to the 16-byte
    // slots: +0 texture, +10 load / +11 drop counters, +12 requested,
    // +13 last queued, +14 resident), `g_tex_mip_class_table` (56-byte
    // classes), the three job limits (u32 each, 4 apart), and
    // `g_mem_stream_starved` (byte, set when a job's page budget refused
    // an entry; cleared once a frame by `xmem_stream_pressure_frame_update_q`).
    // The texture's `rage_tex_desc` is at +0x38 (u16 width, height, u8
    // format at +7, mip levels at +0xA). Then `g_mem_stream_pressure`
    // (byte, 1 while frames are starved), `g_mem_stream_pressure_reserve`,
    // `g_mem_stream_pool_used`, `g_mem_stream_pool_budget` (u64 bytes
    // each), `g_frame_step_ms_q` (u32). Then what scales the stream
    // distance and the bands (`tex_stream_frame_tick_q`): `view`, the
    // streaming tick's viewport (f32 field of view, f32 aspect, u32
    // width); `scales`, four f32 (the projected scale at 3840x2160, the
    // current viewport's, s = exp2(-mip bias) and s squared); and
    // `mip_bias`, the samplers' global mip bias the upscaler sets (f32).
    // `motion`, the streaming motion state: +0x10 the speed (f32), +0x1D
    // the byte that lets `tex_stream_band_motion_demote_q` lower a rising
    // band, +0x30 `g_tex_stream_speed_threshold_q` (f32).
    size_t slots;
    size_t classes;
    size_t limits;
    size_t starved;
    size_t pressure;
    size_t reserve;
    size_t used;
    size_t budget;
    size_t step;
    size_t view;
    size_t scales;
    size_t mip_bias;
    size_t motion;
};


// The title's settings manager, through which the layer's settings
// (`crate::settings`) reach it: at every apply of a settings block, and
// for a change made while the game runs, by the route the title's own
// changes take.
struct SettingsManager {
    // `frame_settings_mgr_apply(manager, settings, flag)`: copies a settings
    // block (0x6F8 bytes) over the manager's current one and applies it. The
    // only writer of the current block: the boot preset, the pending and the
    // restart-pending blocks all go through it, the boot one before the
    // device's frame interval and the game timer's least step are made from
    // the frame-rate cap.
    Function apply;
    // `frame_settings_mgr_update(manager)`, the manager's vt+0x18: commits
    // the pending block when its flag is set (`frame_settings_mgr_commit_pending`,
    // then `apply`) and clears the flag. One argument; `al` returned.
    Function update;
    // `frame_settings_mgr_needs_update(manager) -> bool`, the manager's
    // vt+0x20: the condition of the update's node in a job graph the title
    // begins every frame. True while the settings file is being read or
    // written or a pending block waits; in the world neither holds and
    // the update is not entered.
    Function needs_update;
    // Offsets in the manager: the current block, the pending block's flag
    // (a byte, 1 while a pending block waits for the update) and the
    // restart-pending flag (a byte; while it is 1 the update commits
    // nothing).
    size_t current_at;
    size_t pending_flag_at;
    size_t restart_flag_at;
    // The manager's vtable slot of `frame_settings_mgr_set(manager, settings)
    // -> bool`: nothing when the block equals the current one; else a copy
    // of it becomes the restart-pending block when a field of the title's
    // restart list differs (`frame_settings_needs_restart_cmp`), the pending
    // block otherwise. The title's menu pages change a setting so: a copy
    // of the current block, the field changed, this call.
    size_t set_slot;
};


// Title functions `xmem_readback_item_alloc_dest_q` calls, by offset.
struct ReadbackCalls {
    // `fn(format) -> format`, for formats 20, 40, 55 and 118.
    size_t substitute;
    // `fn(dimension, format, 0) -> blocks`.
    size_t blocks;
    // `d3dx_format_bits_per_element_q(format)`.
    size_t bits;
    // `fn(&block) -> getter` and `fn(item, getter)`.
    size_t getter;
    size_t set_getter;
    // `tex_readback_copy_wanted_q(attributes, flags)`.
    size_t copy_wanted;
    // `xmem_new16(size)`.
    size_t new16;
    // `fn(&item.desc) -> bytes`.
    size_t plain_size;
};


// The streaming pager's entry points, which the layer's allocator
// (`larp_gpu::pager`) replaces whole: every call the rest of the title
// makes into the pager for memory, and the readback's destination, which
// decides between a copy and a read in place by the pager's windows. Each
// `entry` is the function's first whole instructions, compared before the
// replacement's jump is written over them.
struct StreamPager {
    // `xmem_pager_init(window_size, pool_size) -> bool`: reserves (or takes
    // the prereserved) windows, the pool's physical pages, its view and the
    // pager's copy queue; 0 if window A is already set. Its one caller is
    // `xmem_pager_init_from_budget`, at the graphics init, after the device.
    Function init;
    // `xmem_pager_alloc_resource_map(cmds, map) -> bool` and
    // `xmem_pager_free_resource_map(cmds, map)`, under `g_xmem_pager_lock`;
    // reached through the stream devices' vfns.
    Function alloc_map;
    Function free_map;
    // `xmem_pager_span_encode(address, size) -> u64`: a read's destination
    // as a span of pool pages, 0 for none (the read then names the address).
    Function span_encode;
    // `xmem_readback_item_alloc_dest_q(item) -> i64`, and the title
    // functions it calls: the format substitution, the blocks of a
    // dimension, the bits per element, the getter's make and set, whether
    // a copy is wanted, `xmem_new16`, the size of a plain texture.
    Function readback_dest;
    ReadbackCalls readback_calls;
    // Offsets in the image of `g_xmem_pager_lock` and the functions that
    // take and give it.
    size_t lock;
    size_t lock_fn;
    size_t unlock_fn;
    // `g_mem_stream_pool_used`, `g_mem_stream_pool_budget`,
    // `g_mem_stream_starved`, the used count's peak.
    size_t used;
    size_t budget;
    size_t starved;
    size_t peak;
    // `g_mem_stream_category_budgets`: ten budgets of eight bytes each,
    // set with the pool's by `xmem_set_stream_budgets`.
    size_t categories;
    // `g_mem_pager_window_A_prereserved` and
    // `g_mem_pager_window_size_prereserved`: the windows the boot reserved
    // (`xmem_init_memtype_heaps`), whose size overrides the init's argument.
    size_t prereserved;
    size_t prereserved_size;
    // The windows' bases and size.
    size_t window_a;
    size_t window_size;
    size_t window_b;
};


// The title's shared tables of views, one per global shader block and
// frame half (`g_desc_global_tables`): the first bind of a block in a
// frame runs the block's setter and rewrites every entry of its table,
// then sets the block's byte in `g_desc_global_table_written`; a bind
// that finds the byte set binds the table's address alone. Nothing orders
// the threads that record: each that binds a block before the first has
// set its byte rewrites the same table, while one that has finished may be
// recording draws that name it. The console reads the entries when the
// card runs the draws; we read them when a draw is recorded.
struct GlobalTables {
    // `desc_global_table_bind_gfx_q(context, block)` and
    // `desc_global_table_bind_compute_q(context, block)`, two integer
    // arguments each.
    std::array<Function, 2> binds;
    // Offset in the image of `g_desc_global_table_written`, a byte per
    // block (bit 0: written this frame), and the number of blocks.
    size_t written;
    size_t blocks;
};


// What describes the title's descriptor tables to the layer
// (`larp_gpu` `tablefill`).
// A transient table is filled whole by one of two functions and
// bound right after, in the same call on the same thread; the persistent
// tables of the global blocks are objects made once at the title's init.
struct DescriptorTables {
    // `descriptor_table_fill(binding block, layout, table)` (graphics, and
    // dispatches on a graphics context) and
    // `cctx_descriptor_table_fill_impl` (async compute), the same
    // arguments; neither returns a value. Each is reached only through the
    // jump of its thunk, and writes every entry the layout names into the
    // table, which nothing writes after.
    std::array<Function, 2> fills;
    // Offset in the image of `g_desc_global_tables`, `count` pointers to
    // the table objects (null until the title's init makes them, and for
    // a block whose hash has no layout); of the byte
    // `desc_global_tables_create_q` sets when it has made them all; in an
    // object, the layout pointer (its low two bits the root table index)
    // and the table's address.
    size_t objects;
    size_t count;
    size_t made;
    size_t layout_at;
    size_t table_at;
};


// The render phases of a frame: the stretches the title's render thread
// and its recording workers record one after another, each a numbered
// kind of work.
struct RenderPhases {
    // `frame_render_phase_invoke(phase)`: calls a phase's function with
    // its arguments, on the thread that records the phase into its
    // contexts; the runner of serial phases and the workers' task
    // function both go through it, and nothing else does.
    Function invoke;
    // The offset of the phase's number (32 bits) in the record it is
    // called with.
    size_t id;
    // Our names for the numbers we know.
    std::vector<T2<uint32_t, std::string_view>> names;
};


// A material's constant instances in the matcb pool. P = *material,
// S = *P; the handles H at `handles_at` in the material (16 bytes each,
// `{ptr, stamp}`; 0 none): block i at H[i], the texture-index table at
// H[n] when the table has slots.
struct MaterialInstances {
    size_t handles_at;
    size_t handle;
    size_t stamp_at;
    // In S: n, the count of constant blocks (a byte); the pointer to their
    // sizes (u16 each); the pointer to the parameter table, whose entry
    // for parameter p (from 1) is at `param_stride * (p - 1)` and holds
    // its block's index (u16) at `param_block_at`.
    size_t block_count_at;
    size_t block_sizes_at;
    size_t params_at;
    size_t param_stride;
    size_t param_block_at;
    // In a parameter's record: its kind (a byte) at `param_kind_at`;
    // `param_constant` is a constant parameter, whose bytes lie in a block.
    size_t param_kind_at;
    uint8_t param_constant;
    // In P: t, the texture-index table's slots (a byte; 4 bytes each).
    size_t table_slots_at;
    size_t table_slot;
    // The title's global `g_desc_view_index_base`: the record of view slot
    // 0, from which a table's slot numbers count in records.
    size_t view_index_base;
    // In the bind descriptor (bytes): the table's root constant
    // (`no_root_constant`: none) and its view flag (non-zero: bound as a
    // view); either names the table. Then the count c of texture indices,
    // the c indices, the count m of blocks and the m block indices.
    size_t bind_root_at;
    size_t bind_view_at;
    size_t bind_textures_at;
    uint8_t no_root_constant;
};


// The frame heaps as the title's globals hold them (offsets in the image),
// valid once `frameheap_init_layout` has run.
struct FrameHeapGlobals {
    // `g_frameheap_base`: per heap (index 0 to 5) the current buffer's
    // base, eight bytes; written only by plain stores (the flip, the
    // layout).
    size_t base;
    // `g_frameheap_state`: per heap eight bytes, the low dword the bottom
    // cursor and the high dword the top cursor, both byte offsets from
    // the base; written only by `lock cmpxchg` and the flip.
    size_t state;
    // `g_frameheap_buffers`: per heap `buffer_slots` buffers of eight
    // bytes, `buffer_stride` apart; a slot past the heap's count is 0.
    size_t buffers;
    size_t buffer_stride;
    size_t buffer_slots;
    // Per heap its size in bytes and its count of buffers (u32 each).
    size_t sizes;
    size_t counts;
    // The heaps the CPU writes bottom up and the write-back job writes
    // back (1 to 3, in R4), and the one only the card writes (4, in R3).
    // Heap 5 (R3) the CPU writes: the instance lists of [`ViewItems`].
    std::array<size_t, 3> written_back;
    std::array<size_t, 1> cards;
    // The gpupool region (in R4): its address and its size in bytes (u64
    // each), which the write-back job writes back whole.
    size_t gpupool;
    size_t gpupool_size;
};


// The instance lists a view's finish job fills on the CPU
// (`HeapEvents::view_finish`), as the title's structures hold them.
struct ViewItems {
    // Offset in `vis` of the view's id (an i32).
    size_t view_at;
    // `g_frameheap_view_cpu_instance_lists` (offset in the image): per
    // view, `list_stride` bytes apart, a u32 count at `count_at` and the
    // address of the entries at `entries_at`.
    size_t lists;
    size_t list_stride;
    size_t count_at;
    size_t entries_at;
    // An entry's size, and where it holds its entity.
    size_t entry;
    size_t entry_entity_at;
    // An entity is passed over when the byte at `skip_at` has `skip_bit`.
    size_t skip_at;
    uint8_t skip_bit;
    // An entity's drawpacket items: a u32 count at `item_count_at`, their
    // addresses from `items_at`, at most `items_most` stored; an address
    // of 0 is no item.
    size_t item_count_at;
    size_t items_at;
    size_t items_most;
    // The u32 of an item that names its view (the bits from `view_shift`
    // up) and its sub-item (`sub_mask` at `sub_shift`): the finish job
    // takes the view's item with sub-item 0
    // (`pass_entity_view_item_find(entity, view, 0)`).
    size_t item_key_at;
    uint32_t view_shift;
    uint32_t sub_shift;
    uint32_t sub_mask;
    // An item's per-LOD lists: `lods` addresses from `lod_lists_at` (0: no
    // list), each of as many `list_entry`-byte entries as the u32 at
    // `record_count_at` of the item's draw record
    // (`HeapEvents::draw_record_at`) says.
    size_t lod_lists_at;
    size_t lods;
    size_t list_entry;
    size_t record_count_at;
    // The frame's instance map, which the finish job asks for the slot of
    // each listed object whose entity has an item, and asks without an end:
    // its probe goes on to the next group until it finds the key, so an
    // object the map does not hold keeps the job (and with it the frame)
    // turning for ever. Offset in the image of the map's u32 count of
    // groups (a power of two); its u32 count of entries follows, its
    // groups' address at `map + 8`. A group is `map_group` bytes: 16
    // control bytes (the hash's low 7 bits, 0x80 empty), then 16 slots of
    // 8 bytes whose u32 key comes first.
    size_t map;
    size_t map_group;
    // Where an entry holds the object whose key the job asks for (the
    // entity is at `entry_entity_at`).
    size_t entry_object_at;
    // The object's key: its pool's index is the byte at `pool_at`; the
    // pools' descriptors are eight bytes apart from `pools` (offset in the
    // image), each with the pool's base at 0, its u32 stride at
    // `pool_stride_at` and the address of its u32 generations at
    // `pool_generations_at`. The key is the object's index in the pool (17
    // bits), the pool's index (5 bits) above it and the index's
    // generation shifted left by five in the top ten bits; an entry
    // without an object has key 0x1FFFF.
    size_t pool_at;
    size_t pools;
    size_t pool_stride_at;
    size_t pool_generations_at;
};


// The transient pool (R2) and what the enqueues read of its pages.
struct TransientPages {
    // Offsets in the image, written once by `transient_pool_init`:
    // `g_transient_pool_base` (u64, page 0's address), `g_transient_pool_size`
    // (u64 bytes), `g_transient_page_count` and `g_transient_page_size`
    // (u32 each). Page i is [base + i * size, + size).
    size_t pool_base;
    size_t pool_size;
    size_t page_count;
    size_t page_size;
    // In a submit batch: its first entry (a pointer). In an entry: the
    // next entry and the head of its freed page chain (pointers; both
    // chains end at 0). In a page record: the next record and the page's
    // memory.
    size_t batch_entries_at;
    size_t entry_next_at;
    size_t entry_freed_at;
    size_t page_next_at;
    size_t page_memory_at;
    // In an entry: the head of the chain of pages first taken while it was
    // its context's newest entry; in a page record: the next on that chain
    // (`transient_page_take` links them; the chain ends at 0).
    size_t entry_taken_at;
    size_t page_next_taken_at;
    // In a context's page state (`cmdbuf`): the current page record (0
    // none), the top-down cursor (a pointer) and the bytes left (u32).
    size_t page_at;
    size_t cursor_at;
    size_t left_at;
    // The granule of the trim before a keep-enqueue: the cursor is lowered
    // by `min(cursor % trim, bytes left)`.
    size_t trim;
    // In a graphics context: its page state, and the byte
    // `gctx_end_phase_submit` acts on when it is `submit_flag`.
    size_t context_cmdbuf_at;
    size_t submit_flag_at;
    uint8_t submit_flag;
};


// The record pool (R3) as `gpupool_record48_rebuild_q` writes it.
struct RecordPool {
    // In the set: the word that is negative when a record is to be
    // written (i64).
    size_t rebuild_at;
    // The bits of the return value that are the record's index.
    uint64_t index_mask;
    // Offset in the image of the pool's descriptor Q (a pointer); in Q the
    // records' base (a pointer) and their stride (u32); a record's size.
    size_t pool;
    size_t records_at;
    size_t stride_at;
    size_t record;
};


// The title's statements that a range of its graphics heap (regions R2 to
// R4) is written, for the heap as a card buffer (`larp_gpu` `heapfeed`).
// Each function is reached only by direct
// calls, a function pointer or a jump to its entry, and none has an
// inlined copy, so a detour at the entry sees every call.
struct HeapEvents {
    // `xmem_cache_writeback_range(address, len) -> u64`: the only cache
    // write-back form for R4; [address, address + len) is final at the
    // call (a len of 0 still writes one line back: empty). The frame
    // heaps' write-back job calls it with [base, base + bottom cursor) of
    // heaps 1 to 3 and the whole gpupool region.
    Function writeback;
    // `frameheap_flip()`: moves each frame heap to its next buffer (new
    // base, cursors reset). Runs on the update thread at the sync with the
    // render thread idle; at its entry base and cursors of the ending
    // frame still stand.
    Function flip;
    // `frame_gpuqueue_enqueue_lists(batch, ...) -> u64`: the graphics
    // queue's enqueue. At its entry the pages on the freed chains of the
    // batch's entries are final. Also the nested enqueue of `kick` and
    // `end_phase_submit`, on their thread, after the list close and the
    // trim of the cursor and before anything is posted.
    Function enqueue_lists;
    // `frame_gpuqueue_enqueue_batch(queue, batch, ...) -> u64`: the compute
    // queues' enqueue (from the async scheduler); the same chains.
    Function enqueue_batch;
    // `frame_gpuqueue_discard_batch_items_q(queue, batch) -> u64`: a batch
    // that is never executed (an async context that recorded nothing): the
    // pages on its entries' freed chains go back to the free list through
    // `transient_pages_release_marked_q`, the one release besides the
    // enqueues'. The same chains as the enqueues; nothing is read there.
    Function discard_batch;
    // `gctx_kick_q(cmdbuf, &token, ctx) -> u64`: a graphics context's
    // mid-frame enqueue that keeps its page; closes the list, trims the
    // cursor, then calls `enqueue_lists` on the same thread.
    Function kick;
    // `cctx_kick_async_q(cmdbuf, &token, cctx) -> u64`: an async compute
    // context's enqueue that keeps its page; hands the batch to the async
    // scheduler, which may enqueue it later on another thread.
    Function kick_async;
    // `gctx_end_phase_submit(ctx)`: when the context's flag byte at
    // `submit_flag_at` is 1, closes its lists keeping the page and calls
    // `enqueue_lists` on the same thread.
    Function end_phase_submit;
    // The four writers of material constants in the matcb pool (R3), each
    // `fn(material, ...)`, whose bytes are final at their return:
    // `gbuf_material_cb_instances_create_q(material)` (every block and the
    // texture-index table), `gbuf_material_set_cb_param_q(material, u8
    // param, source, size)` (one block, copy-on-write when stamped),
    // `gbuf_material_set_texture_index_q(material, slot) -> u64` and
    // `gbuf_material_rebuild_texture_indices_q(material)` (the table).
    Function material_create;
    Function material_set_param;
    // `gbuf_material_copy_param_q(material, u8 param, source material, u8
    // source param)`: a fifth writer. It copies one parameter from another
    // material; for a constant parameter it writes the parameter's whole
    // block in place into the pool, whatever the instance's stamp (its
    // callers write a material they have just made or cloned). The block
    // is final at its return. (For a texture parameter it goes on into
    // `gbuf_material_set_texture_index_q`.)
    Function material_copy_param;
    Function material_set_texture;
    Function material_rebuild_textures;
    // `gbuf_material_bind_instances_q(material, ctx, descriptor)`: binds
    // the table and the blocks the descriptor names and stamps each named
    // handle with the frame counter, bound or not; a handle not stamped
    // since it was written is bound for the first time. Once per draw.
    Function material_bind;
    // `sub_144EE0570(geometry, record, ..)` (six arguments): writes one
    // 116-byte ray-tracing hit record at `record`; `*geometry` is the
    // material, and the record's dword at `hit_table_at` is not 0 when it
    // names the material's texture-index table (H[n], which it stamps).
    // Detoured in diagnostics builds only (`larp_gpu` `tableslots`).
    Function hit_record;
    size_t hit_table_at;
    // `gpupool_record48_rebuild_q(set) -> u64`: writes one 48-byte record
    // of the record pool (R3) when the set's word at `rebuild_at` is
    // negative at entry; returns the record's index in its low bits.
    Function record_rebuild;
    // `drawpacket_build(item, model, u8, u32, u8 on the stack) -> u64`:
    // writes the 92-byte draw record at item `record_at` (heap 1, top
    // down) after its own write-backs, on every path; nothing writes it
    // back.
    Function drawpacket_build;
    // `frameheap_view_finish_fill_items(vis) -> u64`: the first call of a
    // view's finish job, on a job worker. For the view's entities that are
    // not culled on the card it stores their instances into the per-LOD
    // lists of their drawpacket items, which lie in frame heap 5 (R3,
    // write-combined: no write-back announces them); the view's phases are
    // recorded only after the job that follows releases the view's
    // waiters, so at the function's return those lists are final. It ends
    // in a jump to another function, whose return is its own.
    Function view_finish;
    ViewItems view_items;
    FrameHeapGlobals frame_heaps;
    TransientPages transient;
    MaterialInstances materials;
    RecordPool record_pool;
    // Offset in the drawpacket item of the 92-byte record's address, and
    // the record's size.
    size_t draw_record_at;
    size_t draw_record;
};


// TEMPORARY (phone audio): the title's speech functions, detoured in a
// diagnostics build to log each line played and each change of a speech
// sound's prepare result (`apps/larp` `hooks.rs` `speech`).
struct Speech {
    // `aud_speech_line_play_q(line, params) -> byte`: `line+48` points at
    // the line's description (+0 and +8 its two names, +16 its volume
    // type), `params+96` the route object's hash, `params+404` the player
    // index the route set; after it, `line+24` holds the speech sound
    // (state +532, 6 is dead) and that its owner at +456. 0 is failure.
    Function line_play;
    // `aud_speech_prepare_sound_q(owner, slot, a3)` and its override
    // `aud_speech_prepare_with_dsp_q`: 0 ready, 1 pending, 2 failed.
    Function prepare_sound;
    Function prepare_with_dsp;
};


// The audio mixer's lock leak, and the title's mode without an audio
// output (`apps/larp` `hooks.rs` `audio_mix_unlock`).
//
// `aud_mix_output_streams_q(manager, params)` (title+0x526_7720) takes
// the stream manager's lock (`manager+0`, a recursive lock of the title's)
// and, when the manager has no output stream (`manager+0x52C` is 0),
// returns at once without giving it back. It is the engine's vtable
// +0x80 (`aud_engine_mix_q`, title+0x526_7350), which every engine update
// (`aud_engine_update_q`, title+0x6D_8DA0, run on a job worker) calls
// last; the output setup also calls it to prefill, once the streams
// exist. The manager has no stream when the title's setup of the default
// playback device failed (`aud_engine_init_devices_q`, title+0x43A_EA20:
// the endpoint enumeration, then `ISpatialAudioClient` and its render
// stream, all the host's own COM): the engine then runs in its mode
// without an output (`aud_engine_set_no_output_q(engine, on)`,
// title+0x5A6_5430, `engine+0x3CDF9`). Its first update leaves the lock
// held by the job worker, the audio thread (title+0x1E9_5040) waits for it
// forever on its next pass, nothing empties the effect command buffers the
// game thread fills each tick, and the title breaks in
// `aud_cmdbuf_write_q` (title+0x4DC_BC9D) once one is full, about 15 s in
// (frame 82). On the console the setup does not fail, so the path is not
// taken. The early return is pointed at the function's own unlocking
// exit, which ends the same way otherwise: the title then runs, without
// sound, and the layer says so when it enters that mode. Whether sound
// comes back is up to the title: its recovery thread (title+0x1DA_8740)
// sets the outputs up again on a device change and leaves the mode when
// the setup had failed at init; entered from the audio loop (no render
// endpoint), nothing seen leaves it until the title restarts. The mode is
// also the engine's vtable +0x10, so a virtual call elsewhere would reach
// the hook too; none was found.
//
// Seen on one PC on its first runs, with the default playback device's
// spatial sound never set; after it was set once (Windows Sonic for
// Headphones, then Off again) the setup succeeded every time. Which call
// failed is not known.
struct AudioMixUnlock {
    // Offset in the image of the early return's `je rel32` (after the
    // lock and `cmp dword [rdi+52Ch], 0`), with its bytes.
    size_t rva;
    std::array<uint8_t, 6> bytes;
    // Offset in the image of the function's unlocking exit (`mov rcx,
    // rdi`, the epilogue, `vzeroupper` and a jump to the unlock; `rdi`
    // holds the manager from before the lock on), with all its bytes. The
    // early return's epilogue is the same but for the unlock, so the frame
    // is as the exit expects it.
    size_t tail;
    std::array<uint8_t, 30> tail_bytes;
    // `aud_engine_set_no_output_q(engine, on)`: `on` (dl) 1 when the
    // title gives up on an output, 0 when it has one again; hooked to say
    // so, every register kept.
    Function no_output;

    // The `je rel32` that goes to `tail` in place of `bytes`; nullopt if the
    // distance does not fit.
    std::optional<std::array<uint8_t, 6>> patched() const;
};

// The title's first-person view, which no control of its reaches
// (`larp_hle::firstperson`). Seen working in this build on foot and in a
// car (2026-12-04, under another layer, from the same hook). What did not
// work there: asking for the camera's hash at the camera switch
// (title+0x1DBBD50) or holding the director's phone flags (+0xBEB to
// +0xBEE) leaves the camera at the hips; the class
// `camFirstPersonOrFreeCam` (factory title+0x3236360) ships no metadata.
struct FirstPerson {
    // The camera selector, on the title's camera thread: it picks the
    // first-person camera (metadata hash 0xE7F48565, the one the phone
    // uses in a car) when the title's own test (title+0xB79480) finds the
    // view mode 2. Its arguments are not known: the hook keeps every
    // register.
    Function select;
    // Offset in the image of the accessor (no arguments) of the object
    // that holds the view mode, a u32 at `view_mode_at` in it.
    size_t view_state;
    size_t view_mode_at;
};

// The hooks of one build.
struct Hooks {
    // BLAKE3 of the original executable, hex.
    std::string_view blake3;
    // Offsets in the image of `mov r8d, 10h` (`41 B8 10 00 00 00`), the
    // alignment each function that uploads a constant buffer passes to
    // the transient pool's allocator for it: the deferred uploads
    // (`gctx_upload_cbv_slot_impl`, `cctx_upload_cbv_slot_impl_q`), the
    // immediate ones (`gctx_upload_cbv_now_impl`,
    // `cctx_upload_cbv_now_impl`) and the ranges the caller fills
    // (`gctx_fill_cbv_now_impl`, `cctx_fill_cbv_now_impl`). The
    // allocator aligns from the pool's base, top down, and nothing else
    // reads the alignment: the view's size is rounded by other code, no
    // two allocations are taken to be adjacent, and a page that fills
    // earlier is followed by a new one. With 100h the constants lie on
    // 256 bytes, which a constant buffer view on the PC must.
    std::vector<size_t> constant_alignments;
    std::optional<Pieces> pieces;
    std::optional<StreamedChunks> streamed;
    std::optional<StreamPager> stream_pager;
    // `frame_render_phases_create()`: builds every render phase once, in
    // the session start that follows the start press. Its constructors
    // create the title's second batch of pipelines, and it ends by
    // waiting for all its pipeline jobs (`shd_pso_jobs_wait_all`).
    std::optional<Function> render_phases_create;
    // `frame_game_state_ingame_tick_q(state)`: one frame of the game in
    // play, on the title's update thread, called by its state machine
    // with the state object alone. It runs the tick's job graph (the pads
    // are read in it, then the game updates), waits for the render thread
    // and builds the frame's draws. The loading screen does not come
    // through it.
    std::optional<Function> ingame_tick;
    // `frame_post_frame_token(token)`: the render thread, at the start of
    // each of its frames (`frame_new_gpu_frame_q`, its one caller), posts
    // the frame's token item to the submit thread. `token` is 0 for a
    // frame whose record has none: the submit thread then runs the item as
    // `WaitFrameEventX(origin)`. A record that has its token passes it,
    // and the item makes no device call.
    std::optional<Function> post_frame_token;
    std::optional<RenderPhases> render_phases;
    std::optional<GlobalTables> global_tables;
    std::optional<DescriptorTables> descriptor_tables;
    std::optional<WcHeapWrites> wcheap;
    std::optional<Viewports> viewports;
    // More recording threads than the build's five (`crate::subrender`).
    const Subrender* subrender;
    std::optional<Capacities> capacities;
    std::optional<RangeAllocator> range_allocator;
    std::optional<UpscalerMode> upscaler_mode;
    // `xmem_alloc_wc_256_or_break(size) -> address`: a block of ray-tracing structure memory
    // from the write-combined heap (it calls `xmem_alloc_bvh_q(size, 1)` and breaks on a null
    // return). Its callers: the structure arena's block (`xmem_bvh_arena_create_q`), each top
    // level's block (`gbuf_rtobj_create_instance_rings_q`), the cube's and the quad's
    // (`rt_make_single_geometry_bvh_record_q`). Its entry displaces the frame's allocation and
    // `mov dl, 1`; the relative call after them cannot be displaced. Detoured with
    // `bvh_free`, or neither is.
    std::optional<Function> bvh_alloc;
    // `xmem_free_bvh(memory)`: gives the memory of a ray-tracing structure back (to the
    // structure arena when the arena's owns entry says it holds it, else to the
    // write-combined heap); every caller delays it past the GPU's last use. Its callers are
    // reached through a jump to it.
    std::optional<Function> bvh_free;
    // Offset in the image of `g_mem_bvh_arena_q`: the ray-tracing structure arena, an
    // allocator object (null before it is made and after the device's end) whose vtable entry
    // +0x48 takes (this, address) and returns, under a lock of the title's, the size of the
    // range it handed out there, 0 for an address it did not hand out, and entry +0xC0 (this,
    // address) whether the address lies in its block (`larp_gpu::bvh`).
    std::optional<size_t> bvh_arena;
    // Offset in the image of `g_mem_bvh_alloc_fail_count_q`: two qwords counting the title's
    // failed allocations of structure memory (read by diagnostics builds).
    std::optional<size_t> bvh_alloc_fail;
    // `desc_view_pool_free(slot)`: gives a slot of the view heap's pool of
    // single views back by storing the free list's link into the first
    // dword of the slot's 32-byte record; no device call. The only writer
    // of the free list besides the pool's init and its alloc; its callers
    // reach it through a jump and a tail call.
    std::optional<Function> view_pool_free;
    // `tex_stream_band_from_thresholds(d2, thresholds, n, scale) -> band`
    // (xmm0, rdx, r8d, xmm3; the band in eax): the first `i` below `n`
    // with `thresholds[i] > d2 * scale` (an unordered compare is not
    // above), else `n`, through the byte table {3, 2, 1, 0, 0, 0, 0, 0}.
    // A leaf, and the one place every streamed texture's band is chosen:
    // its five callers are the entity, sized, type-2 and drawable request
    // paths, which cap the result by the view afterwards.
    // Replaced whole (`apps/larp` `hooks.rs`
    // `stream_band`).
    std::optional<Function> stream_band;
    std::optional<SettingsManager> settings;
    std::optional<CopyBack> copy_back;
    std::optional<MipCounts> mip_counts;
    std::optional<VideoPlanes> video_planes;
    std::optional<HeapEvents> heap_events;
    std::optional<RainHeightRange> rain_height_range;
    std::optional<Speech> speech;
    std::optional<AudioMixUnlock> audio_mix_unlock;
    std::optional<FirstPerson> first_person;
};

// The hooks of the build with this BLAKE3 hash, if we have any for it.
const Hooks* hooks(std::string_view blake3_hex);

}  // namespace larp::game::hooks
