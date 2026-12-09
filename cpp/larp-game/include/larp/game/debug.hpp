// Rust's `{:?}` for the tables of larp-game, on one line, for the dump tool.
// Generated from the field lists of the Rust structs; the C++ names of the
// fields are the Rust ones but `new` (`new_`). Not part of the library.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "larp/core/rust.hpp"
#include "larp/game/hooks.hpp"
#include "larp/game/mips.hpp"
#include "larp/game/settings.hpp"
#include "larp/game/subrender.hpp"
#include "larp/game/types.hpp"

namespace larp::game::debug {

void put(std::string& o, const larp::game::hooks::Pieces& v);
void put(std::string& o, const larp::game::hooks::Load& v);
void put(std::string& o, const larp::game::hooks::PiecesCalls& v);
void put(std::string& o, const larp::game::hooks::PiecesGlobals& v);
void put(std::string& o, const larp::game::hooks::StreamedChunks& v);
void put(std::string& o, const larp::game::hooks::WcHeapWrites& v);
void put(std::string& o, const larp::game::hooks::WatchedRings& v);
void put(std::string& o, const larp::game::hooks::Viewports& v);
void put(std::string& o, const larp::game::hooks::Capacities& v);
void put(std::string& o, const larp::game::hooks::RangeAllocator& v);
void put(std::string& o, const larp::game::hooks::UpscalerMode& v);
void put(std::string& o, const larp::game::hooks::CopyBack& v);
void put(std::string& o, const larp::game::hooks::RainHeightRange& v);
void put(std::string& o, const larp::game::hooks::CopyBackCalls& v);
void put(std::string& o, const larp::game::hooks::CopyBackGlobals& v);
void put(std::string& o, const larp::game::hooks::WaterSetB& v);
void put(std::string& o, const larp::game::hooks::VideoPlanes& v);
void put(std::string& o, const larp::game::hooks::MipCounts& v);
void put(std::string& o, const larp::game::hooks::SettingsManager& v);
void put(std::string& o, const larp::game::hooks::StreamPager& v);
void put(std::string& o, const larp::game::hooks::ReadbackCalls& v);
void put(std::string& o, const larp::game::hooks::GlobalTables& v);
void put(std::string& o, const larp::game::hooks::DescriptorTables& v);
void put(std::string& o, const larp::game::hooks::RenderPhases& v);
void put(std::string& o, const larp::game::hooks::HeapEvents& v);
void put(std::string& o, const larp::game::hooks::ViewItems& v);
void put(std::string& o, const larp::game::hooks::FrameHeapGlobals& v);
void put(std::string& o, const larp::game::hooks::TransientPages& v);
void put(std::string& o, const larp::game::hooks::MaterialInstances& v);
void put(std::string& o, const larp::game::hooks::RecordPool& v);
void put(std::string& o, const larp::game::hooks::Speech& v);
void put(std::string& o, const larp::game::hooks::AudioMixUnlock& v);
void put(std::string& o, const larp::game::hooks::Hooks& v);
void put(std::string& o, const larp::game::hooks::FirstPerson& v);
void put(std::string& o, const larp::game::mips::Mips& v);
void put(std::string& o, const larp::game::mips::ViewFill& v);
void put(std::string& o, const larp::game::mips::Calls& v);
void put(std::string& o, const larp::game::mips::Globals& v);
void put(std::string& o, const larp::game::subrender::Table& v);
void put(std::string& o, const larp::game::subrender::Site& v);
void put(std::string& o, const larp::game::subrender::Built& v);
void put(std::string& o, const larp::game::subrender::SlotViewports& v);
void put(std::string& o, const larp::game::subrender::AsyncQueue& v);
void put(std::string& o, const larp::game::subrender::Particles& v);
void put(std::string& o, const larp::game::subrender::Subrender& v);
void put(std::string& o, larp::game::subrender::By v);
void put(std::string& o, larp::game::subrender::Fill v);
void put(std::string& o, larp::game::subrender::Act v);
void put(std::string& o, const larp::game::Function& v);
void put(std::string& o, const larp::game::CallSite& v);
void put(std::string& o, const mips::ViewTexture& v);
void put(std::string& o, const mips::ViewLayout& v);
void put(std::string& o, const settings::Target& v);
void put(std::string& o, const settings::When& v);
void put(std::string& o, const settings::Choice& v);
void put(std::string& o, const settings::Setting& v);
void put(std::string& o, settings::Kind v);
void put(std::string& o, settings::Page v);
void put(std::string& o, const subrender::Subrender* v);

template <class T>
void put(std::string& o, const T& v);

template <class T>
void put(std::string& o, const T& v) {
    if constexpr (std::is_same_v<T, bool>) {
        o += v ? "true" : "false";
    } else if constexpr (std::is_same_v<T, double>) {
        o += core::rust::debug_f64(v);
    } else if constexpr (std::is_same_v<T, std::string_view>) {
        o += core::rust::debug_str(v);
    } else if constexpr (std::is_integral_v<T>) {
        o += std::to_string(v);
    } else if constexpr (std::is_enum_v<T>) {
        o += std::to_string(int(v));
    } else {
        // vectors, arrays, optionals and tuples
        if constexpr (requires { v.begin(); v.end(); }) {
            o += '[';
            bool first = true;
            for (const auto& e : v) {
                if (!first) {
                    o += ", ";
                }
                first = false;
                put(o, e);
            }
            o += ']';
        } else if constexpr (requires { v.has_value(); *v; }) {
            if (v) {
                o += "Some(";
                put(o, *v);
                o += ')';
            } else {
                o += "None";
            }
        } else if constexpr (requires { v._2; }) {
            o += '(';
            put(o, v._0);
            o += ", ";
            put(o, v._1);
            o += ", ";
            put(o, v._2);
            o += ')';
        } else {
            o += '(';
            put(o, v._0);
            o += ", ";
            put(o, v._1);
            o += ')';
        }
    }
}

inline void put(std::string& o, const larp::game::hooks::Pieces& v) {
    o += "Pieces { ";
    o += "create: ";
    put(o, v.create);
    o += ", lock: ";
    put(o, v.lock);
    o += ", graphics_root_view: ";
    put(o, v.graphics_root_view);
    o += ", compute_root_view: ";
    put(o, v.compute_root_view);
    o += ", bvh_geometry: ";
    put(o, v.bvh_geometry);
    o += ", uav_alias: ";
    put(o, v.uav_alias);
    o += ", loads: ";
    put(o, v.loads);
    o += ", calls: ";
    put(o, v.calls);
    o += ", globals: ";
    put(o, v.globals);
    o += ", graphics_address_at: ";
    put(o, v.graphics_address_at);
    o += ", graphics_size_at: ";
    put(o, v.graphics_size_at);
    o += ", graphics_dirty_at: ";
    put(o, v.graphics_dirty_at);
    o += ", graphics_page_at: ";
    put(o, v.graphics_page_at);
    o += ", compute_address_at: ";
    put(o, v.compute_address_at);
    o += ", compute_size_at: ";
    put(o, v.compute_size_at);
    o += ", compute_dirty_at: ";
    put(o, v.compute_dirty_at);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::Load& v) {
    o += "Load { ";
    o += "rva: ";
    put(o, v.rva);
    o += ", old: ";
    put(o, v.old);
    o += ", new: ";
    put(o, v.new_);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::PiecesCalls& v) {
    o += "PiecesCalls { ";
    o += "alloc_gpu_memory: ";
    put(o, v.alloc_gpu_memory);
    o += ", free_gpu_memory: ";
    put(o, v.free_gpu_memory);
    o += ", wants_d3d_resource: ";
    put(o, v.wants_d3d_resource);
    o += ", check_hresult: ";
    put(o, v.check_hresult);
    o += ", view_pool_alloc: ";
    put(o, v.view_pool_alloc);
    o += ", transient_page_release: ";
    put(o, v.transient_page_release);
    o += ", plane_layout: ";
    put(o, v.plane_layout);
    o += ", bits_per_element: ";
    put(o, v.bits_per_element);
    o += ", new_rw: ";
    put(o, v.new_rw);
    o += ", alias_make_views: ";
    put(o, v.alias_make_views);
    o += ", alias_views_release: ";
    put(o, v.alias_views_release);
    o += ", buffer_release: ";
    put(o, v.buffer_release);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::PiecesGlobals& v) {
    o += "PiecesGlobals { ";
    o += "device: ";
    put(o, v.device);
    o += ", device_main: ";
    put(o, v.device_main);
    o += ", resource_iid: ";
    put(o, v.resource_iid);
    o += ", buffer_desc: ";
    put(o, v.buffer_desc);
    o += ", window_a: ";
    put(o, v.window_a);
    o += ", window_size: ";
    put(o, v.window_size);
    o += ", window_b: ";
    put(o, v.window_b);
    o += ", placed_vtable: ";
    put(o, v.placed_vtable);
    o += ", vertex_vtable: ";
    put(o, v.vertex_vtable);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::StreamedChunks& v) {
    o += "StreamedChunks { ";
    o += "place: ";
    put(o, v.place);
    o += ", release: ";
    put(o, v.release);
    o += ", release_map: ";
    put(o, v.release_map);
    o += ", window_a: ";
    put(o, v.window_a);
    o += ", window_size: ";
    put(o, v.window_size);
    o += ", window_b: ";
    put(o, v.window_b);
    o += ", vertex_copy_fills: ";
    put(o, v.vertex_copy_fills);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::WcHeapWrites& v) {
    o += "WcHeapWrites { ";
    o += "ring_lock: ";
    put(o, v.ring_lock);
    o += ", unlock: ";
    put(o, v.unlock);
    o += ", release: ";
    put(o, v.release);
    o += ", ring_fill: ";
    put(o, v.ring_fill);
    o += ", taken_rings: ";
    put(o, v.taken_rings);
    o += ", object_rings: ";
    put(o, v.object_rings);
    o += ", buffer_release: ";
    put(o, v.buffer_release);
    o += ", watched_rings: ";
    put(o, v.watched_rings);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::WatchedRings& v) {
    o += "WatchedRings { ";
    o += "rings: ";
    put(o, v.rings);
    o += ", thread_flags: ";
    put(o, v.thread_flags);
    o += ", thread_mask: ";
    put(o, v.thread_mask);
    o += ", live_counter: ";
    put(o, v.live_counter);
    o += ", snapshot_counter: ";
    put(o, v.snapshot_counter);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::Viewports& v) {
    o += "Viewports { ";
    o += "table: ";
    put(o, v.table);
    o += ", record: ";
    put(o, v.record);
    o += ", index: ";
    put(o, v.index);
    o += ", thread_flags: ";
    put(o, v.thread_flags);
    o += ", thread_mask: ";
    put(o, v.thread_mask);
    o += ", camera: ";
    put(o, v.camera);
    o += ", perspective: ";
    put(o, v.perspective);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::Capacities& v) {
    o += "Capacities { ";
    o += "wc_heap: ";
    put(o, v.wc_heap);
    o += ", wc_heap_allocator: ";
    put(o, v.wc_heap_allocator);
    o += ", wc_heap_alloc: ";
    put(o, v.wc_heap_alloc);
    o += ", wc_heap_free: ";
    put(o, v.wc_heap_free);
    o += ", alias_pages: ";
    put(o, v.alias_pages);
    o += ", alias_page_table: ";
    put(o, v.alias_page_table);
    o += ", alias_page_table_uses: ";
    put(o, v.alias_page_table_uses);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::RangeAllocator& v) {
    o += "RangeAllocator { ";
    o += "slot_ensure: ";
    put(o, v.slot_ensure);
    o += ", lock: ";
    put(o, v.lock);
    o += ", lock_fn: ";
    put(o, v.lock_fn);
    o += ", unlock_fn: ";
    put(o, v.unlock_fn);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::UpscalerMode& v) {
    o += "UpscalerMode { ";
    o += "pick: ";
    put(o, v.pick);
    o += ", caps: ";
    put(o, v.caps);
    o += ", render_size: ";
    put(o, v.render_size);
    o += ", reset_sizes: ";
    put(o, v.reset_sizes);
    o += ", reset_request: ";
    put(o, v.reset_request);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::CopyBack& v) {
    o += "CopyBack { ";
    o += "view_init: ";
    put(o, v.view_init);
    o += ", views_setup: ";
    put(o, v.views_setup);
    o += ", target_create: ";
    put(o, v.target_create);
    o += ", targets_a_clear: ";
    put(o, v.targets_a_clear);
    o += ", copy_from_texture: ";
    put(o, v.copy_from_texture);
    o += ", free_copy_dest: ";
    put(o, v.free_copy_dest);
    o += ", query_item_create: ";
    put(o, v.query_item_create);
    o += ", query_read: ";
    put(o, v.query_read);
    o += ", calls: ";
    put(o, v.calls);
    o += ", globals: ";
    put(o, v.globals);
    o += ", region_sample: ";
    put(o, v.region_sample);
    o += ", set_b_sample: ";
    put(o, v.set_b_sample);
    o += ", set_b: ";
    put(o, v.set_b);
    o += ", set_a_sample: ";
    put(o, v.set_a_sample);
    o += ", set_a_pointers: ";
    put(o, v.set_a_pointers);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::RainHeightRange& v) {
    o += "RainHeightRange { ";
    o += "prepare: ";
    put(o, v.prepare);
    o += ", reads: ";
    put(o, v.reads);
    o += ", range_at: ";
    put(o, v.range_at);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::CopyBackCalls& v) {
    o += "CopyBackCalls { ";
    o += "bits_per_element: ";
    put(o, v.bits_per_element);
    o += ", thread_id: ";
    put(o, v.thread_id);
    o += ", uav_target_create: ";
    put(o, v.uav_target_create);
    o += ", uav_target_create_square: ";
    put(o, v.uav_target_create_square);
    o += ", query_item_buffer: ";
    put(o, v.query_item_buffer);
    o += ", fill_watersystemheightmap: ";
    put(o, v.fill_watersystemheightmap);
    o += ", fill_heightmap_bc7: ";
    put(o, v.fill_heightmap_bc7);
    o += ", fill_rgba8_256x128: ";
    put(o, v.fill_rgba8_256x128);
    o += ", gpu_address: ";
    put(o, v.gpu_address);
    o += ", cmdlist_begin: ";
    put(o, v.cmdlist_begin);
    o += ", free: ";
    put(o, v.free);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::CopyBackGlobals& v) {
    o += "CopyBackGlobals { ";
    o += "region_map_layout: ";
    put(o, v.region_map_layout);
    o += ", views: ";
    put(o, v.views);
    o += ", query_sampler: ";
    put(o, v.query_sampler);
    o += ", query_scale: ";
    put(o, v.query_scale);
    o += ", context_list: ";
    put(o, v.context_list);
    o += ", context_begin: ";
    put(o, v.context_begin);
    o += ", tls_thread_id: ";
    put(o, v.tls_thread_id);
    o += ", tls_thread_id_set: ";
    put(o, v.tls_thread_id_set);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::WaterSetB& v) {
    o += "WaterSetB { ";
    o += "slot: ";
    put(o, v.slot);
    o += ", kinds: ";
    put(o, v.kinds);
    o += ", record: ";
    put(o, v.record);
    o += ", pointers: ";
    put(o, v.pointers);
    o += ", written: ";
    put(o, v.written);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::VideoPlanes& v) {
    o += "VideoPlanes { ";
    o += "writeback: ";
    put(o, v.writeback);
    o += ", no_textures_at: ";
    put(o, v.no_textures_at);
    o += ", state_at: ";
    put(o, v.state_at);
    o += ", playing: ";
    put(o, v.playing);
    o += ", set_at: ";
    put(o, v.set_at);
    o += ", sets_at: ";
    put(o, v.sets_at);
    o += ", set_stride: ";
    put(o, v.set_stride);
    o += ", plane_stride: ";
    put(o, v.plane_stride);
    o += ", sets: ";
    put(o, v.sets);
    o += ", planes: ";
    put(o, v.planes);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::MipCounts& v) {
    o += "MipCounts { ";
    o += "add_entry: ";
    put(o, v.add_entry);
    o += ", eligible: ";
    put(o, v.eligible);
    o += ", lower_caps: ";
    put(o, v.lower_caps);
    o += ", expire: ";
    put(o, v.expire);
    o += ", release: ";
    put(o, v.release);
    o += ", record_init: ";
    put(o, v.record_init);
    o += ", set_band: ";
    put(o, v.set_band);
    o += ", slots: ";
    put(o, v.slots);
    o += ", classes: ";
    put(o, v.classes);
    o += ", limits: ";
    put(o, v.limits);
    o += ", starved: ";
    put(o, v.starved);
    o += ", pressure: ";
    put(o, v.pressure);
    o += ", reserve: ";
    put(o, v.reserve);
    o += ", used: ";
    put(o, v.used);
    o += ", budget: ";
    put(o, v.budget);
    o += ", step: ";
    put(o, v.step);
    o += ", view: ";
    put(o, v.view);
    o += ", scales: ";
    put(o, v.scales);
    o += ", mip_bias: ";
    put(o, v.mip_bias);
    o += ", motion: ";
    put(o, v.motion);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::SettingsManager& v) {
    o += "SettingsManager { ";
    o += "apply: ";
    put(o, v.apply);
    o += ", update: ";
    put(o, v.update);
    o += ", needs_update: ";
    put(o, v.needs_update);
    o += ", current_at: ";
    put(o, v.current_at);
    o += ", pending_flag_at: ";
    put(o, v.pending_flag_at);
    o += ", restart_flag_at: ";
    put(o, v.restart_flag_at);
    o += ", set_slot: ";
    put(o, v.set_slot);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::StreamPager& v) {
    o += "StreamPager { ";
    o += "init: ";
    put(o, v.init);
    o += ", alloc_map: ";
    put(o, v.alloc_map);
    o += ", free_map: ";
    put(o, v.free_map);
    o += ", span_encode: ";
    put(o, v.span_encode);
    o += ", readback_dest: ";
    put(o, v.readback_dest);
    o += ", readback_calls: ";
    put(o, v.readback_calls);
    o += ", lock: ";
    put(o, v.lock);
    o += ", lock_fn: ";
    put(o, v.lock_fn);
    o += ", unlock_fn: ";
    put(o, v.unlock_fn);
    o += ", used: ";
    put(o, v.used);
    o += ", budget: ";
    put(o, v.budget);
    o += ", starved: ";
    put(o, v.starved);
    o += ", peak: ";
    put(o, v.peak);
    o += ", categories: ";
    put(o, v.categories);
    o += ", prereserved: ";
    put(o, v.prereserved);
    o += ", prereserved_size: ";
    put(o, v.prereserved_size);
    o += ", window_a: ";
    put(o, v.window_a);
    o += ", window_size: ";
    put(o, v.window_size);
    o += ", window_b: ";
    put(o, v.window_b);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::ReadbackCalls& v) {
    o += "ReadbackCalls { ";
    o += "substitute: ";
    put(o, v.substitute);
    o += ", blocks: ";
    put(o, v.blocks);
    o += ", bits: ";
    put(o, v.bits);
    o += ", getter: ";
    put(o, v.getter);
    o += ", set_getter: ";
    put(o, v.set_getter);
    o += ", copy_wanted: ";
    put(o, v.copy_wanted);
    o += ", new16: ";
    put(o, v.new16);
    o += ", plain_size: ";
    put(o, v.plain_size);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::GlobalTables& v) {
    o += "GlobalTables { ";
    o += "binds: ";
    put(o, v.binds);
    o += ", written: ";
    put(o, v.written);
    o += ", blocks: ";
    put(o, v.blocks);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::DescriptorTables& v) {
    o += "DescriptorTables { ";
    o += "fills: ";
    put(o, v.fills);
    o += ", objects: ";
    put(o, v.objects);
    o += ", count: ";
    put(o, v.count);
    o += ", made: ";
    put(o, v.made);
    o += ", layout_at: ";
    put(o, v.layout_at);
    o += ", table_at: ";
    put(o, v.table_at);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::RenderPhases& v) {
    o += "RenderPhases { ";
    o += "invoke: ";
    put(o, v.invoke);
    o += ", id: ";
    put(o, v.id);
    o += ", names: ";
    put(o, v.names);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::HeapEvents& v) {
    o += "HeapEvents { ";
    o += "writeback: ";
    put(o, v.writeback);
    o += ", flip: ";
    put(o, v.flip);
    o += ", enqueue_lists: ";
    put(o, v.enqueue_lists);
    o += ", enqueue_batch: ";
    put(o, v.enqueue_batch);
    o += ", discard_batch: ";
    put(o, v.discard_batch);
    o += ", kick: ";
    put(o, v.kick);
    o += ", kick_async: ";
    put(o, v.kick_async);
    o += ", end_phase_submit: ";
    put(o, v.end_phase_submit);
    o += ", material_create: ";
    put(o, v.material_create);
    o += ", material_set_param: ";
    put(o, v.material_set_param);
    o += ", material_copy_param: ";
    put(o, v.material_copy_param);
    o += ", material_set_texture: ";
    put(o, v.material_set_texture);
    o += ", material_rebuild_textures: ";
    put(o, v.material_rebuild_textures);
    o += ", material_bind: ";
    put(o, v.material_bind);
    o += ", hit_record: ";
    put(o, v.hit_record);
    o += ", hit_table_at: ";
    put(o, v.hit_table_at);
    o += ", record_rebuild: ";
    put(o, v.record_rebuild);
    o += ", drawpacket_build: ";
    put(o, v.drawpacket_build);
    o += ", view_finish: ";
    put(o, v.view_finish);
    o += ", view_items: ";
    put(o, v.view_items);
    o += ", frame_heaps: ";
    put(o, v.frame_heaps);
    o += ", transient: ";
    put(o, v.transient);
    o += ", materials: ";
    put(o, v.materials);
    o += ", record_pool: ";
    put(o, v.record_pool);
    o += ", draw_record_at: ";
    put(o, v.draw_record_at);
    o += ", draw_record: ";
    put(o, v.draw_record);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::ViewItems& v) {
    o += "ViewItems { ";
    o += "view_at: ";
    put(o, v.view_at);
    o += ", lists: ";
    put(o, v.lists);
    o += ", list_stride: ";
    put(o, v.list_stride);
    o += ", count_at: ";
    put(o, v.count_at);
    o += ", entries_at: ";
    put(o, v.entries_at);
    o += ", entry: ";
    put(o, v.entry);
    o += ", entry_entity_at: ";
    put(o, v.entry_entity_at);
    o += ", skip_at: ";
    put(o, v.skip_at);
    o += ", skip_bit: ";
    put(o, v.skip_bit);
    o += ", item_count_at: ";
    put(o, v.item_count_at);
    o += ", items_at: ";
    put(o, v.items_at);
    o += ", items_most: ";
    put(o, v.items_most);
    o += ", item_key_at: ";
    put(o, v.item_key_at);
    o += ", view_shift: ";
    put(o, v.view_shift);
    o += ", sub_shift: ";
    put(o, v.sub_shift);
    o += ", sub_mask: ";
    put(o, v.sub_mask);
    o += ", lod_lists_at: ";
    put(o, v.lod_lists_at);
    o += ", lods: ";
    put(o, v.lods);
    o += ", list_entry: ";
    put(o, v.list_entry);
    o += ", record_count_at: ";
    put(o, v.record_count_at);
    o += ", map: ";
    put(o, v.map);
    o += ", map_group: ";
    put(o, v.map_group);
    o += ", entry_object_at: ";
    put(o, v.entry_object_at);
    o += ", pool_at: ";
    put(o, v.pool_at);
    o += ", pools: ";
    put(o, v.pools);
    o += ", pool_stride_at: ";
    put(o, v.pool_stride_at);
    o += ", pool_generations_at: ";
    put(o, v.pool_generations_at);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::FrameHeapGlobals& v) {
    o += "FrameHeapGlobals { ";
    o += "base: ";
    put(o, v.base);
    o += ", state: ";
    put(o, v.state);
    o += ", buffers: ";
    put(o, v.buffers);
    o += ", buffer_stride: ";
    put(o, v.buffer_stride);
    o += ", buffer_slots: ";
    put(o, v.buffer_slots);
    o += ", sizes: ";
    put(o, v.sizes);
    o += ", counts: ";
    put(o, v.counts);
    o += ", written_back: ";
    put(o, v.written_back);
    o += ", cards: ";
    put(o, v.cards);
    o += ", gpupool: ";
    put(o, v.gpupool);
    o += ", gpupool_size: ";
    put(o, v.gpupool_size);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::TransientPages& v) {
    o += "TransientPages { ";
    o += "pool_base: ";
    put(o, v.pool_base);
    o += ", pool_size: ";
    put(o, v.pool_size);
    o += ", page_count: ";
    put(o, v.page_count);
    o += ", page_size: ";
    put(o, v.page_size);
    o += ", batch_entries_at: ";
    put(o, v.batch_entries_at);
    o += ", entry_next_at: ";
    put(o, v.entry_next_at);
    o += ", entry_freed_at: ";
    put(o, v.entry_freed_at);
    o += ", page_next_at: ";
    put(o, v.page_next_at);
    o += ", page_memory_at: ";
    put(o, v.page_memory_at);
    o += ", entry_taken_at: ";
    put(o, v.entry_taken_at);
    o += ", page_next_taken_at: ";
    put(o, v.page_next_taken_at);
    o += ", page_at: ";
    put(o, v.page_at);
    o += ", cursor_at: ";
    put(o, v.cursor_at);
    o += ", left_at: ";
    put(o, v.left_at);
    o += ", trim: ";
    put(o, v.trim);
    o += ", context_cmdbuf_at: ";
    put(o, v.context_cmdbuf_at);
    o += ", submit_flag_at: ";
    put(o, v.submit_flag_at);
    o += ", submit_flag: ";
    put(o, v.submit_flag);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::MaterialInstances& v) {
    o += "MaterialInstances { ";
    o += "handles_at: ";
    put(o, v.handles_at);
    o += ", handle: ";
    put(o, v.handle);
    o += ", stamp_at: ";
    put(o, v.stamp_at);
    o += ", block_count_at: ";
    put(o, v.block_count_at);
    o += ", block_sizes_at: ";
    put(o, v.block_sizes_at);
    o += ", params_at: ";
    put(o, v.params_at);
    o += ", param_stride: ";
    put(o, v.param_stride);
    o += ", param_block_at: ";
    put(o, v.param_block_at);
    o += ", param_kind_at: ";
    put(o, v.param_kind_at);
    o += ", param_constant: ";
    put(o, v.param_constant);
    o += ", table_slots_at: ";
    put(o, v.table_slots_at);
    o += ", table_slot: ";
    put(o, v.table_slot);
    o += ", view_index_base: ";
    put(o, v.view_index_base);
    o += ", bind_root_at: ";
    put(o, v.bind_root_at);
    o += ", bind_view_at: ";
    put(o, v.bind_view_at);
    o += ", bind_textures_at: ";
    put(o, v.bind_textures_at);
    o += ", no_root_constant: ";
    put(o, v.no_root_constant);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::RecordPool& v) {
    o += "RecordPool { ";
    o += "rebuild_at: ";
    put(o, v.rebuild_at);
    o += ", index_mask: ";
    put(o, v.index_mask);
    o += ", pool: ";
    put(o, v.pool);
    o += ", records_at: ";
    put(o, v.records_at);
    o += ", stride_at: ";
    put(o, v.stride_at);
    o += ", record: ";
    put(o, v.record);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::Speech& v) {
    o += "Speech { ";
    o += "line_play: ";
    put(o, v.line_play);
    o += ", prepare_sound: ";
    put(o, v.prepare_sound);
    o += ", prepare_with_dsp: ";
    put(o, v.prepare_with_dsp);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::AudioMixUnlock& v) {
    o += "AudioMixUnlock { ";
    o += "rva: ";
    put(o, v.rva);
    o += ", bytes: ";
    put(o, v.bytes);
    o += ", tail: ";
    put(o, v.tail);
    o += ", tail_bytes: ";
    put(o, v.tail_bytes);
    o += ", no_output: ";
    put(o, v.no_output);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::Hooks& v) {
    o += "Hooks { ";
    o += "blake3: ";
    put(o, v.blake3);
    o += ", pieces: ";
    put(o, v.pieces);
    o += ", streamed: ";
    put(o, v.streamed);
    o += ", stream_pager: ";
    put(o, v.stream_pager);
    o += ", render_phases: ";
    put(o, v.render_phases);
    o += ", render_phases_create: ";
    put(o, v.render_phases_create);
    o += ", ingame_tick: ";
    put(o, v.ingame_tick);
    o += ", post_frame_token: ";
    put(o, v.post_frame_token);
    o += ", global_tables: ";
    put(o, v.global_tables);
    o += ", descriptor_tables: ";
    put(o, v.descriptor_tables);
    o += ", wcheap: ";
    put(o, v.wcheap);
    o += ", upscaler_mode: ";
    put(o, v.upscaler_mode);
    o += ", capacities: ";
    put(o, v.capacities);
    o += ", range_allocator: ";
    put(o, v.range_allocator);
    o += ", subrender: ";
    put(o, v.subrender);
    o += ", viewports: ";
    put(o, v.viewports);
    o += ", bvh_alloc: ";
    put(o, v.bvh_alloc);
    o += ", bvh_free: ";
    put(o, v.bvh_free);
    o += ", bvh_arena: ";
    put(o, v.bvh_arena);
    o += ", bvh_alloc_fail: ";
    put(o, v.bvh_alloc_fail);
    o += ", view_pool_free: ";
    put(o, v.view_pool_free);
    o += ", stream_band: ";
    put(o, v.stream_band);
    o += ", settings: ";
    put(o, v.settings);
    o += ", copy_back: ";
    put(o, v.copy_back);
    o += ", mip_counts: ";
    put(o, v.mip_counts);
    o += ", video_planes: ";
    put(o, v.video_planes);
    o += ", heap_events: ";
    put(o, v.heap_events);
    o += ", rain_height_range: ";
    put(o, v.rain_height_range);
    o += ", speech: ";
    put(o, v.speech);
    o += ", audio_mix_unlock: ";
    put(o, v.audio_mix_unlock);
    o += ", first_person: ";
    put(o, v.first_person);
    o += ", constant_alignments: ";
    put(o, v.constant_alignments);
    o += " }";
}

inline void put(std::string& o, const larp::game::hooks::FirstPerson& v) {
    o += "FirstPerson { ";
    o += "select: ";
    put(o, v.select);
    o += ", view_state: ";
    put(o, v.view_state);
    o += ", view_mode_at: ";
    put(o, v.view_mode_at);
    o += " }";
}

inline void put(std::string& o, const larp::game::mips::Mips& v) {
    o += "Mips { ";
    o += "blake3: ";
    put(o, v.blake3);
    o += ", residency_update: ";
    put(o, v.residency_update);
    o += ", release_levels: ";
    put(o, v.release_levels);
    o += ", release_ready: ";
    put(o, v.release_ready);
    o += ", drop_ready: ";
    put(o, v.drop_ready);
    o += ", swap_in: ";
    put(o, v.swap_in);
    o += ", slot_free_memory: ";
    put(o, v.slot_free_memory);
    o += ", gpu_address: ";
    put(o, v.gpu_address);
    o += ", write_view: ";
    put(o, v.write_view);
    o += ", rewrite_view: ";
    put(o, v.rewrite_view);
    o += ", readback_once: ";
    put(o, v.readback_once);
    o += ", init_loaded: ";
    put(o, v.init_loaded);
    o += ", release: ";
    put(o, v.release);
    o += ", fills: ";
    put(o, v.fills);
    o += ", bc_level0: ";
    put(o, v.bc_level0);
    o += ", wind_levels: ";
    put(o, v.wind_levels);
    o += ", rows_from_memory: ";
    put(o, v.rows_from_memory);
    o += ", ramp_address: ";
    put(o, v.ramp_address);
    o += ", ramp_layout: ";
    put(o, v.ramp_layout);
    o += ", calls: ";
    put(o, v.calls);
    o += ", globals: ";
    put(o, v.globals);
    o += " }";
}

inline void put(std::string& o, const larp::game::mips::ViewFill& v) {
    o += "ViewFill { ";
    o += "function: ";
    put(o, v.function);
    o += ", view: ";
    put(o, v.view);
    o += ", texture: ";
    put(o, v.texture);
    o += ", layout: ";
    put(o, v.layout);
    o += " }";
}

inline void put(std::string& o, const larp::game::mips::Calls& v) {
    o += "Calls { ";
    o += "pool_release: ";
    put(o, v.pool_release);
    o += ", round_size: ";
    put(o, v.round_size);
    o += ", file_offset: ";
    put(o, v.file_offset);
    o += ", file_object: ";
    put(o, v.file_object);
    o += ", read: ";
    put(o, v.read);
    o += ", issued_seq: ";
    put(o, v.issued_seq);
    o += ", create_texture: ";
    put(o, v.create_texture);
    o += ", name_hash: ";
    put(o, v.name_hash);
    o += ", take_storage: ";
    put(o, v.take_storage);
    o += ", release_ref: ";
    put(o, v.release_ref);
    o += ", set_min_mip: ";
    put(o, v.set_min_mip);
    o += ", slot_set_min_mip: ";
    put(o, v.slot_set_min_mip);
    o += ", level_bytes: ";
    put(o, v.level_bytes);
    o += ", requested_bytes: ";
    put(o, v.requested_bytes);
    o += ", push_free: ";
    put(o, v.push_free);
    o += ", d3d_desc: ";
    put(o, v.d3d_desc);
    o += ", view_alloc: ";
    put(o, v.view_alloc);
    o += ", create_srv: ";
    put(o, v.create_srv);
    o += ", view_desc: ";
    put(o, v.view_desc);
    o += ", create_placed_srv: ";
    put(o, v.create_placed_srv);
    o += ", publish_record: ";
    put(o, v.publish_record);
    o += ", dict_ready: ";
    put(o, v.dict_ready);
    o += ", texture_by_hash: ";
    put(o, v.texture_by_hash);
    o += ", readback_item: ";
    put(o, v.readback_item);
    o += ", item_free_dest: ";
    put(o, v.item_free_dest);
    o += ", item_free: ";
    put(o, v.item_free);
    o += ", bits_per_element: ";
    put(o, v.bits_per_element);
    o += ", linear_offset: ";
    put(o, v.linear_offset);
    o += ", tls_init: ";
    put(o, v.tls_init);
    o += ", place_base: ";
    put(o, v.place_base);
    o += ", needs_state_track: ";
    put(o, v.needs_state_track);
    o += ", alloc_state_track: ";
    put(o, v.alloc_state_track);
    o += ", plain_size: ";
    put(o, v.plain_size);
    o += ", create_resource: ";
    put(o, v.create_resource);
    o += ", view_init: ";
    put(o, v.view_init);
    o += ", view_params_clamp: ";
    put(o, v.view_params_clamp);
    o += ", cpu_address_of: ";
    put(o, v.cpu_address_of);
    o += ", release_parts: ";
    put(o, v.release_parts);
    o += ", readback_sync_level: ";
    put(o, v.readback_sync_level);
    o += ", new16: ";
    put(o, v.new16);
    o += ", item_free_source: ";
    put(o, v.item_free_source);
    o += ", array_reserve: ";
    put(o, v.array_reserve);
    o += ", row_pitch: ";
    put(o, v.row_pitch);
    o += ", slice_pitch: ";
    put(o, v.slice_pitch);
    o += ", level_extent: ";
    put(o, v.level_extent);
    o += ", level_depth: ";
    put(o, v.level_depth);
    o += ", archetype_drawable: ";
    put(o, v.archetype_drawable);
    o += ", alloc_aligned: ";
    put(o, v.alloc_aligned);
    o += ", free: ";
    put(o, v.free);
    o += " }";
}

inline void put(std::string& o, const larp::game::mips::Globals& v) {
    o += "Globals { ";
    o += "classes: ";
    put(o, v.classes);
    o += ", slots: ";
    put(o, v.slots);
    o += ", jobs_pending: ";
    put(o, v.jobs_pending);
    o += ", jobs_reading: ";
    put(o, v.jobs_reading);
    o += ", jobs_reading_tail: ";
    put(o, v.jobs_reading_tail);
    o += ", tracked: ";
    put(o, v.tracked);
    o += ", readback_done: ";
    put(o, v.readback_done);
    o += ", readback_dict: ";
    put(o, v.readback_dict);
    o += ", readback_texture: ";
    put(o, v.readback_texture);
    o += ", readback_item: ";
    put(o, v.readback_item);
    o += ", readback_table: ";
    put(o, v.readback_table);
    o += ", readback_hash: ";
    put(o, v.readback_hash);
    o += ", tls_index: ";
    put(o, v.tls_index);
    o += ", loaded_vtable: ";
    put(o, v.loaded_vtable);
    o += ", view_params_all: ";
    put(o, v.view_params_all);
    o += ", virtual_free: ";
    put(o, v.virtual_free);
    o += ", view_layouts: ";
    put(o, v.view_layouts);
    o += ", layout_vtable: ";
    put(o, v.layout_vtable);
    o += ", default_view: ";
    put(o, v.default_view);
    o += ", files: ";
    put(o, v.files);
    o += " }";
}

inline void put(std::string& o, const larp::game::subrender::Table& v) {
    o += "Table { ";
    o += "rva: ";
    put(o, v.rva);
    o += ", len: ";
    put(o, v.len);
    o += ", stride: ";
    put(o, v.stride);
    o += ", rows: ";
    put(o, v.rows);
    o += ", by: ";
    put(o, v.by);
    o += ", fill: ";
    put(o, v.fill);
    o += ", sites: ";
    put(o, v.sites);
    o += ", extra: ";
    put(o, v.extra);
    o += ", fields: ";
    put(o, v.fields);
    o += ", fix: ";
    put(o, v.fix);
    o += " }";
}

inline void put(std::string& o, const larp::game::subrender::Site& v) {
    o += "Site { ";
    o += "rva: ";
    put(o, v.rva);
    o += ", old: ";
    put(o, v.old);
    o += " }";
}

inline void put(std::string& o, const larp::game::subrender::Built& v) {
    o += "Built { ";
    o += "call: ";
    put(o, v.call);
    o += ", stride: ";
    put(o, v.stride);
    o += ", by: ";
    put(o, v.by);
    o += ", act: ";
    put(o, v.act);
    o += ", rows: ";
    put(o, v.rows);
    o += ", into: ";
    put(o, v.into);
    o += " }";
}

inline void put(std::string& o, const larp::game::subrender::SlotViewports& v) {
    o += "SlotViewports { ";
    o += "table: ";
    put(o, v.table);
    o += ", create: ";
    put(o, v.create);
    o += ", refresh: ";
    put(o, v.refresh);
    o += ", allocate: ";
    put(o, v.allocate);
    o += ", size: ";
    put(o, v.size);
    o += " }";
}

inline void put(std::string& o, const larp::game::subrender::AsyncQueue& v) {
    o += "AsyncQueue { ";
    o += "alloc: ";
    put(o, v.alloc);
    o += ", free: ";
    put(o, v.free);
    o += ", size: ";
    put(o, v.size);
    o += ", construct: ";
    put(o, v.construct);
    o += ", events_at: ";
    put(o, v.events_at);
    o += ", event_create: ";
    put(o, v.event_create);
    o += " }";
}

inline void put(std::string& o, const larp::game::subrender::Particles& v) {
    o += "Particles { ";
    o += "alloc: ";
    put(o, v.alloc);
    o += ", free: ";
    put(o, v.free);
    o += ", size: ";
    put(o, v.size);
    o += ", constructor: ";
    put(o, v.constructor);
    o += ", arrays: ";
    put(o, v.arrays);
    o += ", uses: ";
    put(o, v.uses);
    o += " }";
}

inline void put(std::string& o, const larp::game::subrender::Subrender& v) {
    o += "Subrender { ";
    o += "tables: ";
    put(o, v.tables);
    o += ", wait_semaphores: ";
    put(o, v.wait_semaphores);
    o += ", semaphore_create: ";
    put(o, v.semaphore_create);
    o += ", replay: ";
    put(o, v.replay);
    o += ", dirty_words: ";
    put(o, v.dirty_words);
    o += ", run_phases: ";
    put(o, v.run_phases);
    o += ", count: ";
    put(o, v.count);
    o += ", index_store: ";
    put(o, v.index_store);
    o += ", tag_index: ";
    put(o, v.tag_index);
    o += ", rank_bounds: ";
    put(o, v.rank_bounds);
    o += ", async_compute: ";
    put(o, v.async_compute);
    o += ", async_queue: ";
    put(o, v.async_queue);
    o += ", context_slots: ";
    put(o, v.context_slots);
    o += ", track_slots: ";
    put(o, v.track_slots);
    o += ", shadow_views: ";
    put(o, v.shadow_views);
    o += ", track_made: ";
    put(o, v.track_made);
    o += ", built: ";
    put(o, v.built);
    o += ", slot_viewports: ";
    put(o, v.slot_viewports);
    o += ", grown: ";
    put(o, v.grown);
    o += ", reset: ";
    put(o, v.reset);
    o += ", particles: ";
    put(o, v.particles);
    o += ", flag_at: ";
    put(o, v.flag_at);
    o += ", index_at: ";
    put(o, v.index_at);
    o += ", added: ";
    put(o, v.added);
    o += " }";
}

inline void put(std::string& o, larp::game::subrender::By v) {
    using E = larp::game::subrender::By;
    switch (v) {
        case E::Slot: o += "Slot"; return;
        case E::Worker: o += "Worker"; return;
        case E::Thread: o += "Thread"; return;
        case E::Rank: o += "Rank"; return;
    }
}

inline void put(std::string& o, larp::game::subrender::Fill v) {
    using E = larp::game::subrender::Fill;
    switch (v) {
        case E::Zero: o += "Zero"; return;
        case E::Ones: o += "Ones"; return;
        case E::Copy: o += "Copy"; return;
    }
}

inline void put(std::string& o, larp::game::subrender::Act v) {
    using E = larp::game::subrender::Act;
    switch (v) {
        case E::Call: o += "Call"; return;
        case E::Copy: o += "Copy"; return;
    }
}

inline void put(std::string& o, const larp::game::Function& v) {
    o += "Function { ";
    o += "rva: ";
    put(o, v.rva);
    o += ", entry: ";
    put(o, v.entry);
    o += ", rip_relative: ";
    put(o, v.rip_relative);
    o += " }";
}

inline void put(std::string& o, const larp::game::CallSite& v) {
    o += "CallSite { ";
    o += "rva: ";
    put(o, v.rva);
    o += ", bytes: ";
    put(o, v.bytes);
    o += " }";
}

inline void put(std::string& o, const subrender::Subrender* v) {
    if (v == nullptr) {
        o += "None";
    } else {
        o += "Some(";
        put(o, *v);
        o += ')';
    }
}

inline void put(std::string& o, const mips::ViewTexture& v) {
    if (v.kind == mips::ViewTexture::Kind::Global) {
        o += "Global(";
        put(o, v.at);
        o += ')';
    } else {
        o += "Getter { call: ";
        put(o, v.at);
        o += ", thrice: ";
        put(o, v.thrice);
        o += " }";
    }
}

inline void put(std::string& o, const mips::ViewLayout& v) {
    if (v.kind == mips::ViewLayout::Kind::Fixed) {
        o += "Fixed(";
        put(o, v.at);
        o += ')';
    } else {
        o += "ByHeight { height: ";
        put(o, v.height);
        o += ", at: ";
        put(o, v.at);
        o += ", otherwise: ";
        put(o, v.otherwise);
        o += " }";
    }
}

inline void put(std::string& o, settings::Kind v) {
    static constexpr const char* N[] = {"Bool", "U32", "I32", "F32"};
    o += N[int(v)];
}

inline void put(std::string& o, settings::Page v) {
    o += v == settings::Page::Picture ? "Picture" : "Untested";
}

inline void put(std::string& o, const settings::Target& v) {
    using Tag = settings::Target::Tag;
    static constexpr const char* N[] = {"Field", "UpscalerScale", "Reflex", "AntiLag2", "Upscaler",
                                        "Sharpening", "Exposure", "Borderless", "FrameGeneration",
                                        "FrameGenerator", "TextureDetail", "FirstPerson", "DarnerMouse",
                                        "Language", "OutputSize"};
    o += N[int(v.tag)];
    if (v.tag == Tag::Field) {
        o += " { at: ";
        put(o, v.at);
        o += ", kind: ";
        put(o, v.kind);
        o += " }";
    } else if (v.tag == Tag::OutputSize) {
        o += " { width_at: ";
        put(o, v.width_at);
        o += ", height_at: ";
        put(o, v.height_at);
        o += " }";
    }
}

inline void put(std::string& o, const settings::When& v) {
    using Tag = settings::When::Tag;
    if (v.tag == Tag::Now) {
        o += "Now";
    } else if (v.tag == Tag::Reset) {
        o += "Reset";
    } else {
        o += "Start(";
        put(o, v.reason);
        o += ')';
    }
}

inline void put(std::string& o, const settings::Choice& v) {
    o += "Choice { text: ";
    put(o, v.text);
    o += ", value: ";
    put(o, v.value);
    o += " }";
}

inline void put(std::string& o, const settings::Setting& v) {
    o += "Setting { key: ";
    put(o, v.key);
    o += ", page: ";
    put(o, v.page);
    o += ", label: ";
    put(o, v.label);
    o += ", about: ";
    put(o, v.about);
    o += ", target: ";
    put(o, v.target);
    o += ", choices: ";
    put(o, v.choices);
    o += ", when: ";
    put(o, v.when);
    o += ", env: ";
    put(o, v.env);
    o += " }";
}

template <class T>
std::string text(const T& v) {
    std::string o;
    put(o, v);
    return o;
}

}  // namespace larp::game::debug
