// Streamed textures' functions that name memory, by build: the title
// functions `apps/larp` `mips.rs` replaces whole (each with its first
// instructions, compared before the replacement's jump is written), the
// title functions the replacements call and the title's globals they
// read. Offsets are for one exact executable. What each function does
// is said at the replacements.
//
// C++ port of crates/larp-game/src/mips.rs.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "larp/game/types.hpp"

namespace larp::game::mips {

using game::CallSite;
using game::Function;

// Where a fill finds its texture.
struct ViewTexture {
    enum class Kind : uint8_t { Global, Getter };
    Kind kind;
    // Global: the title's global that holds it. Getter: a getter of no
    // argument.
    size_t at;
    // Getter only: called to test, then for the texture, then for the texture
    // whose swizzle picks the layout.
    bool thrice;
    static constexpr ViewTexture global(size_t at) { return {Kind::Global, at, false}; }
    static constexpr ViewTexture getter(size_t call, bool thrice) { return {Kind::Getter, call, thrice}; }
};

// The fill's entry of `g_tex_cpu_view_layouts_q` (10 more for a texture of
// swizzle mode 9).
struct ViewLayout {
    enum class Kind : uint8_t { Fixed, ByHeight };
    Kind kind;
    // Fixed: the entry. ByHeight: the entry for a texture `height` rows high.
    size_t at;
    // ByHeight only: the height (the view's height then the constant), and the
    // entry for any other.
    uint16_t height;
    size_t otherwise;
    static constexpr ViewLayout fixed(size_t at) { return {Kind::Fixed, at, 0, 0}; }
    static constexpr ViewLayout by_height(uint16_t height, size_t at, size_t otherwise) {
        return {Kind::ByHeight, at, height, otherwise};
    }
};

// A CPU sampler view's fill: the view (its address: +8 the texels'
// address, +16 width | height << 32, +24 the layout object), where the fill
// finds its texture, and which of `g_tex_cpu_view_layouts_q` it gives the
// view.
struct ViewFill {
    Function function;
    size_t view;
    ViewTexture texture;
    ViewLayout layout;
};
// Title functions the replacements call, by offset in the image; each
// signature as read in the database.
struct Calls {
    // `xmem_stream_pool_release(bytes)`: `g_mem_stream_pool_used -= bytes`
    // under the pager's lock (a break when it would go negative).
    size_t pool_release;
    // `xmem_mip_round_alloc_size(bytes) -> bytes`.
    size_t round_size;
    // `tex_mip_file_offset_q(texinfo, level entry) -> file offset`.
    size_t file_offset;
    // `tex_mip_file_object_q(file index) -> file`.
    size_t file_object;
    // `xmem_stream_read_to_address_q(file, file offset, destination,
    // destination offset, size)`.
    size_t read;
    // `xmem_stream_issued_seq() -> seq`.
    size_t issued_seq;
    // `tex_create_thunk(owner, desc, cpu, mapping, placement, bind, gpu,
    // clear, packed, existing) -> texture`.
    size_t create_texture;
    // `tex_mip_texinfo_name_hash(texinfo) -> u64`.
    size_t name_hash;
    // `tex_take_storage_or_release_deferred_q(texture, from)`.
    size_t take_storage;
    // `tex_release_ref(texture)`.
    size_t release_ref;
    // `desc_texture_srv_set_min_mip(texture, mode, first level)`.
    size_t set_min_mip;
    // `tex_mip_slot_srv_set_min_mip(slot index, first level)`.
    size_t slot_set_min_mip;
    // `tex_mip_class_level_bytes(class key, level entry) -> bytes`.
    size_t level_bytes;
    // `tex_mip_slot_requested_bytes_q(class key, slot index) -> bytes`.
    size_t requested_bytes;
    // `tex_mip_slot_push_free_q(texinfo)`.
    size_t push_free;
    // `tex_desc_to_d3d_desc_thunk(out, rage_tex_desc, bind, allow swizzle)`:
    // the console's 56-byte resource description.
    size_t d3d_desc;
    // `desc_view_pool_alloc_thunk(&slot)`.
    size_t view_alloc;
    // `desc_create_srv(resource, view desc, slot)`.
    size_t create_srv;
    // `sub_144ECC890(out, view desc)`: the view description (40 bytes)
    // as the console's 16 dwords of device method 0x230.
    size_t view_desc;
    // `desc_create_placed_srv(resource desc, view desc, slot)`: device
    // method 0x230, then `desc_publish_record(slot, 0)`.
    size_t create_placed_srv;
    // `desc_publish_record(slot, to the sampler heap)`.
    size_t publish_record;
    // `sub_144E3EE00(dictionary) -> bool`: the dictionary is loaded.
    size_t dict_ready;
    // `tex_mip_slot_texture_by_hash_in_dict_q(dictionary, hash) -> texture`.
    size_t texture_by_hash;
    // `tex_readback_item_create_level0_q(texture) -> item`.
    size_t readback_item;
    // `sub_141F79130(item)`: frees the item's copy destination (+0x50).
    size_t item_free_dest;
    // `sub_1418EF680(item)`: the item's destructor (vt+8) with delete.
    size_t item_free;
    // `d3dx_format_bits_per_element_q(format) -> bits`.
    size_t bits_per_element;
    // `tex_xg_layout_linear_offset_vfn_q`: the layout object's vt+24 that
    // a readback item's plain-image mode reads rows with.
    size_t linear_offset;
    // `sub_1455DB994()`: the calling thread's static TLS block made, where
    // its byte +8 is 0 (the title tests it before it uses a readback item).
    size_t tls_init;
    // `gbuf_resource_place_base(object, &map)`.
    size_t place_base;
    // `tex_needs_state_track(bind) -> bool`.
    size_t needs_state_track;
    // `tex_alloc_state_track(texture, levels, slices, bind)`.
    size_t alloc_state_track;
    // `tex_desc_plain_size_q(rage_tex_desc) -> bytes`: every level's bytes,
    // times the slices.
    size_t plain_size;
    // `tex_create_d3d_resource(texture, placement) -> bool`.
    size_t create_resource;
    // `tex_view_object_init_q(view)`: the texture's view object's vtable.
    size_t view_init;
    // `tex_view_params_clamp(texture, packed out, params)`.
    size_t view_params_clamp;
    // `tex_cpu_address_of_q(memory, resource) -> address`.
    size_t cpu_address_of;
    // `tex_release_parts(parts)`.
    size_t release_parts;
    // `gctx_texture_readback_sync_level_q(texture, level, copy out) -> item`.
    size_t readback_sync_level;
    // `xmem_new16(bytes) -> memory`.
    size_t new16;
    // `tex_readback_item_free_copied_src_q(item)`: frees +0x18 when the
    // item copied out (+0x49).
    size_t item_free_source;
    // `array_ptr_reserve_q(array, count)`: {+0 capacity, +4 count, +8 items}.
    size_t array_reserve;
    // The plain image's measures at a level: `tex_level_row_pitch_q(width,
    // format, level)`, `tex_level_slice_pitch_q(rage_tex_desc, level)`,
    // `tex_level_extent_aligned_q(extent, format, level)`,
    // `tex_level_depth_q(depth, dimension, level)`.
    size_t row_pitch;
    size_t slice_pitch;
    size_t level_extent;
    size_t level_depth;
    // `archetype_drawable_q(archetype) -> drawable`: by the archetype's
    // kind (+132) and index (+88), from its store; 0 while not loaded.
    size_t archetype_drawable;
    // The allocator of the calling thread: `sub_144D9C140(alignment,
    // bytes) -> memory` and `j_j_xmem_free_any_allocator_0(memory)`.
    size_t alloc_aligned;
    size_t free;
};

// Title globals, by offset in the image.
struct Globals {
    // `g_tex_mip_class_table` (56-byte classes, the array itself) and
    // `g_tex_mip_slots` (a pointer to the 16-byte slots).
    size_t classes;
    size_t slots;
    // `g_tex_mip_jobs_pending` and `g_tex_mip_jobs_reading` with its tail.
    size_t jobs_pending;
    size_t jobs_reading;
    size_t jobs_reading_tail;
    // `word_14A943AB8`: a texture is tracked (has a resource object of
    // its own) when its +0x12 minus 1 is below this u16.
    size_t tracked;
    // The one mip texture the CPU reads: the done flag (byte), the
    // dictionary (u32), the texture and the item (pointers), the table of
    // 16-byte texels.
    size_t readback_done;
    size_t readback_dict;
    size_t readback_texture;
    size_t readback_item;
    size_t readback_table;
    // The name hash the reader finds its texture by (an immediate in its
    // code), and `TlsIndex`, the title's static TLS slot (u32).
    uint64_t readback_hash;
    size_t tls_index;
    // The loaded texture's vtable (`off_1461E0370`), the view parameters'
    // 16 bytes that show every level and slice (`xmmword_14615C120`), the
    // import slot of `VirtualFree`, `g_tex_cpu_view_layouts_q` (20
    // pointers) and the XG layout object's vtable (`off_1461ECEF0`).
    size_t loaded_vtable;
    size_t view_params_all;
    size_t virtual_free;
    size_t view_layouts;
    size_t layout_vtable;
    // `qword_14999E9E0`: the view of the default texture that stands in
    // where an object's texture is missing.
    size_t default_view;
    // `g_tex_mip_files`: the registered mip files' records (56 bytes; +0
    // the file's texinfos, 8 bytes each; +36 the hash of the file's path),
    // an array of pointers indexed by a texinfo's byte +4
    // (`tex_mip_file_object_q`, `tex_mip_texinfo_name_hash`).
    size_t files;
};

struct Mips {
    // BLAKE3 of the original executable, hex.
    std::string_view blake3;
    // `tex_mip_residency_update_q(job) -> issued seq`, with what only it
    // calls (`tex_mip_commit_levels_q`, `tex_mip_create_texture_fresh_range_q`,
    // `tex_mip_drop_levels_q`, `tex_mip_free_fresh_range_q` from the drop).
    Function residency_update;
    // `tex_mip_release_levels_q(texinfo, entry)`.
    Function release_levels;
    // `tex_mip_release_ready_q(class key, levels, old memory) -> bool`.
    Function release_ready;
    // `tex_mip_drop_ready_q(texinfo, levels) -> bool`.
    Function drop_ready;
    // `tex_mip_swap_in_levels(texinfo, entry)`.
    Function swap_in;
    // `tex_mip_slot_free_memory_q(texinfo, &slot.texture) -> texture`, with
    // `tex_mip_free_fresh_range_q`.
    Function slot_free_memory;
    // `tex_get_gpu_address(texture) -> address`.
    Function gpu_address;
    // `desc_write_texture_srv(view, texture, params) -> bool`.
    Function write_view;
    // `desc_rewrite_texture_srv_mip_range(view, first level, mode)`.
    Function rewrite_view;
    // `tex_hashed_texture_readback_once_q()`.
    Function readback_once;
    // `tex_init_loaded_q(texture, &map) -> texture`: a loaded texture's
    // place constructor.
    Function init_loaded;
    // `tex_release(texture)`.
    Function release;
    // The eight CPU sampler views' fills `tex_cpu_view_fill_*_q()`.
    std::array<ViewFill, 8> fills;
    // `tex_bc_readback_sync_level0_q(texture) -> block cache`.
    Function bc_level0;
    // `tex_wind_entry_level_readbacks_create_q(entry)`.
    Function wind_levels;
    // `tex_rows_u32_read_from_memory_q(object)`: the rows of dwords an
    // archetype extension object keeps, read from a texture's memory.
    Function rows_from_memory;
    // The two calls inside `tex_colour_ramp_sample_cpu_q` 0x140779DA0 that
    // are made to call the layer (the function stands: 4.3 KB of vector
    // math with these two in it): of `tex_cpu_address_of_q(memory,
    // resource)` and of `tex_xg_layout_create_q(description block)`.
    CallSite ramp_address;
    CallSite ramp_layout;
    Calls calls;
    Globals globals;
};

// The table of the build with this BLAKE3 hash, if we have one for it.
const Mips* mips(std::string_view blake3_hex);

}  // namespace larp::game::mips
