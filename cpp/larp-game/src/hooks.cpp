// C++ port of crates/larp-game/src/hooks.rs: the hooks of the one build we know.
#include "larp/game/hooks.hpp"

#include <limits>

namespace larp::game::hooks {

std::optional<std::array<uint8_t, 6>> AudioMixUnlock::patched() const {
    const int64_t rel = int64_t(tail) - (int64_t(rva) + 6);
    if (rel < std::numeric_limits<int32_t>::min() || rel > std::numeric_limits<int32_t>::max()) {
        return std::nullopt;
    }
    const uint32_t bits = uint32_t(int32_t(rel));
    return std::array<uint8_t, 6>{0x0F, 0x84, uint8_t(bits), uint8_t(bits >> 8), uint8_t(bits >> 16), uint8_t(bits >> 24)};
}

namespace {

const std::vector<Hooks> HOOKS = {Hooks{
    .blake3 = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93",
    .constant_alignments = {0x4D9F530, 0x4EECCD0, 0x378DD, 0x4C11D, 0x248D6ED, 0x248D79D},
    .pieces = (Pieces{
        .create = Function{
            .rva = 0x006DC20,
            // Three pushes.
            .entry = {0x41, 0x57, 0x41, 0x56, 0x56},
            .rip_relative = {},
        },
        .lock = Function{
            .rva = 0x5121690,
            // Three pushes.
            .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55},
            .rip_relative = {},
        },
        .graphics_root_view = Function{
            .rva = 0x4F80240,
            // Three pushes and the frame's allocation.
            .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20},
            .rip_relative = {},
        },
        .compute_root_view = Function{
            .rva = 0x248FF90,
            // The load of window A's base, RIP-relative.
            .entry = {0x4C, 0x8B, 0x0D, 0x29, 0xDB, 0x98, 0x07},
            .rip_relative = {3},
        },
        .bvh_geometry = Function{
            .rva = 0x4EE0430,
            // Three pushes.
            .entry = {0x41, 0x57, 0x41, 0x56, 0x56},
            .rip_relative = {},
        },
        .uav_alias = Function{
            .rva = 0x06EB570,
            // Four pushes.
            .entry = {0x41, 0x56, 0x56, 0x57, 0x53},
            .rip_relative = {},
        },
        .loads = {
            // sub_140033CC0, twice.
            Load{ .rva = 0x0033EF9, .old = {0x48, 0x8B, 0x50, 0x18}, .new_ = {0x48, 0x8B, 0x50, 0x38} },
            Load{ .rva = 0x003433E, .old = {0x49, 0x8B, 0x51, 0x18}, .new_ = {0x49, 0x8B, 0x51, 0x38} },
            // sub_1409D3540.
            Load{ .rva = 0x09D3995, .old = {0x48, 0x8B, 0x50, 0x18}, .new_ = {0x48, 0x8B, 0x50, 0x38} },
            // xmem_vglass_draw_vertex_copy_q.
            Load{ .rva = 0x0EF5F6F, .old = {0x48, 0x8B, 0x50, 0x18}, .new_ = {0x48, 0x8B, 0x50, 0x38} },
            // sub_14141F930.
            Load{ .rva = 0x14201C5, .old = {0x48, 0x8B, 0x56, 0x18}, .new_ = {0x48, 0x8B, 0x56, 0x38} },
            // sub_1439DAA00.
            Load{ .rva = 0x39DB069, .old = {0x49, 0x8B, 0x57, 0x18}, .new_ = {0x49, 0x8B, 0x57, 0x38} },
            // xmem_vglass_entry_draw_vertex_copy_q.
            Load{ .rva = 0x39DB2F6, .old = {0x48, 0x8B, 0x57, 0x18}, .new_ = {0x48, 0x8B, 0x57, 0x38} },
            // gbuf_thread_ring_draw_all_q.
            Load{ .rva = 0x3A00EFC, .old = {0x48, 0x8B, 0x50, 0x18}, .new_ = {0x48, 0x8B, 0x50, 0x38} },
            // pass_geom_draw_vb_override_q (displacement at +4).
            Load{ .rva = 0x43C5937, .old = {0x49, 0x8B, 0x54, 0x24, 0x18}, .new_ = {0x49, 0x8B, 0x54, 0x24, 0x38} },
            // gctx_bind_vpull_vb_and_ib_q.
            Load{ .rva = 0x4B95C27, .old = {0x48, 0x8B, 0x57, 0x18}, .new_ = {0x48, 0x8B, 0x57, 0x38} },
            // pass_vfxvbuffer_draw_geom_cb.
            Load{ .rva = 0x4E96CBB, .old = {0x48, 0x8B, 0x50, 0x18}, .new_ = {0x48, 0x8B, 0x50, 0x38} },
            // sub_144F80120.
            Load{ .rva = 0x4F801C6, .old = {0x48, 0x8B, 0x50, 0x18}, .new_ = {0x48, 0x8B, 0x50, 0x38} },
            // The compute setter's one caller.
            Load{ .rva = 0x325A33B, .old = {0x48, 0x8B, 0x50, 0x18}, .new_ = {0x48, 0x8B, 0x50, 0x38} },
        },
        .calls = PiecesCalls{
            .alloc_gpu_memory = 0x2474690,
            .free_gpu_memory = 0x01086B0,
            .wants_d3d_resource = 0x55AC2B0,
            .check_hresult = 0x4E9B660,
            .view_pool_alloc = 0x006DE60,
            .transient_page_release = 0x4DA9F50,
            .plane_layout = 0x5121980,
            .bits_per_element = 0x4D9F3C0,
            .new_rw = 0x06EBAA0,
            .alias_make_views = 0x06EB6B0,
            .alias_views_release = 0x1190230,
            .buffer_release = 0x4FAF600,
        },
        .globals = PiecesGlobals{
            .device = 0x75DF048,
            .device_main = 0x8759D00,
            .resource_iid = 0x63FA690,
            .buffer_desc = 0x615C080,
            .window_a = 0x9E1DAC0,
            .window_size = 0x9E1DAC8,
            .window_b = 0x9E1DAD0,
            .placed_vtable = 0x61E0350,
            .vertex_vtable = 0x65F6FB0,
        },
        .graphics_address_at = 0xDA40,
        .graphics_size_at = 0xDA60,
        .graphics_dirty_at = 0x24,
        .graphics_page_at = 0x47A00,
        .compute_address_at = 0xDAC0,
        .compute_size_at = 0xDAE0,
        .compute_dirty_at = 0x1252C,
    }),
    .streamed = (StreamedChunks{
        .place = Function{
            .rva = 0x50F75C0,
            // The load of window A's base, RIP-relative (then the compare
            // with window B's, a short branch and a return).
            .entry = {0x48, 0x8B, 0x05, 0xF9, 0x64, 0xD2, 0x04},
            .rip_relative = {3},
        },
        .release = Function{
            .rva = 0x4F8EB60,
            // The frame's allocation.
            .entry = {0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00},
            .rip_relative = {},
        },
        .release_map = Function{
            .rva = 0x4F8EA40,
            // Five pushes.
            .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53},
            .rip_relative = {},
        },
        .window_a = 0x9E1DAC0,
        .window_size = 0x9E1DAC8,
        .window_b = 0x9E1DAD0,
        // Each begins with four pushes (r15, r14, r13, r12).
        .vertex_copy_fills = {
            Function{ .rva = 0x9B1CC0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
            Function{ .rva = 0xF833E0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
            Function{ .rva = 0x3361680, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
        },
    }),
    .stream_pager = (StreamPager{
        // Four pushes (r15, r14, r13, r12).
        .init = Function{ .rva = 0x1E6C110, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
        // Four pushes (r14, rsi, rdi, rbx).
        .alloc_map = Function{ .rva = 0x14C640, .entry = {0x41, 0x56, 0x56, 0x57, 0x53}, .rip_relative = {} },
        // Three pushes (r15, r14, r13).
        .free_map = Function{ .rva = 0x4F8ED40, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // Four pushes (r14, rsi, rdi, rbx).
        .span_encode = Function{ .rva = 0x4FFD920, .entry = {0x41, 0x56, 0x56, 0x57, 0x53}, .rip_relative = {} },
        // Six pushes (r15, r14, rsi, rdi, rbp, rbx).
        .readback_dest = Function{
            .rva = 0x9799E0,
            .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53},
            .rip_relative = {},
        },
        .readback_calls = ReadbackCalls{
            .substitute = 0x2484B20,
            .blocks = 0x5151F10,
            .bits = 0x4D9F3C0,
            .getter = 0x979BC0,
            .set_getter = 0x19C380,
            .copy_wanted = 0x4F668F0,
            .new16 = 0x4F97130,
            .plain_size = 0x979820,
        },
        .lock = 0x71BFAD8,
        .lock_fn = 0x4B40,
        .unlock_fn = 0x4D9DAB0,
        .used = 0x98D26D8,
        .budget = 0x9C3E060,
        .starved = 0x98D26D0,
        .peak = 0x75DDB98,
        .categories = 0x98D26E0,
        .prereserved = 0x71BF970,
        .prereserved_size = 0x71BF980,
        .window_a = 0x9E1DAC0,
        .window_size = 0x9E1DAC8,
        .window_b = 0x9E1DAD0,
    }),
    // `push r15`, `push r14`, `push rsi`, `push rdi`; `push rbx` and
    // `sub rsp, 40h` follow.
    .render_phases_create = (Function{ .rva = 0x1D87EF0, .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57}, .rip_relative = {} }),
    // `push rsi`, `sub rsp, 30h`; `mov rsi, rcx` and a call follow.
    .ingame_tick = (Function{ .rva = 0x812620, .entry = {0x56, 0x48, 0x83, 0xEC, 0x30}, .rip_relative = {} }),
    // `sub rsp, 58h`, `mov rax, cs:g_frame_index`.
    .post_frame_token = (Function{
        .rva = 0x24844D0,
        .entry = {0x48, 0x83, 0xEC, 0x58, 0x48, 0x8B, 0x05, 0x2D, 0x9E, 0x86, 0x04},
        .rip_relative = {7},
    }),
    .render_phases = (RenderPhases{
        // Two loads from the record (`mov edx, [rcx+18h]`, `mov rax,
        // [rcx+8]`); a third and a jump follow.
        .invoke = Function{ .rva = 0x43C3890, .entry = {0x8B, 0x51, 0x18, 0x48, 0x8B, 0x41, 0x08}, .rip_relative = {} },
        .id = 0x1C,
        .names = {
            {1, "lighting"},
            {2, "radar"},
            {6, "video"},
            {7, "script"},
            {9, "trees"},
            {10, "scene"},
            {11, "scene, water"},
            {15, "scene, post effects"},
            {17, "water surface"},
            {18, "reflection map"},
            {19, "indirect lighting"},
            {21, "paraboloid shadows"},
            {22, "cascade shadows"},
            {23, "cascade shadows 0"},
            {24, "cascade shadows 1"},
            {25, "cascade shadows 2"},
            {26, "cascade shadows 3"},
            {29, "phone"},
            {30, "hud"},
            {31, "front end"},
            {32, "preamble"},
            {33, "terrain virtual texture"},
            {34, "height map"},
            {35, "g-buffer"},
            {38, "ped damage"},
            {40, "rain update"},
            {41, "rain collision map"},
            {43, "mirror reflection"},
            {44, "trail map"},
            {45, "meshlet flush"},
            {46, "ray-traced local shadows"},
            {47, "ray-traced directional shadows"},
            {48, "hair cascade shadows"},
            {59, "lens distortion"},
            {62, "begin of the frame's draws"},
            {64, "end of the frame's draws"},
            {65, "g-buffer, depth prepass"},
            {66, "g-buffer, first"},
            {69, "g-buffer, batch lod"},
            {70, "g-buffer, lod"},
            {73, "g-buffer, cutout"},
            {74, "g-buffer, decals"},
            {76, "g-buffer, trees"},
            {77, "g-buffer, grass"},
            {79, "g-buffer, hair"},
            {82, "g-buffer, last"},
        },
    }),
    .global_tables = (GlobalTables{
        // Each begins with four pushes (r15, r14, r13, r12).
        .binds = {
            Function{ .rva = 0x4D5880, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
            Function{ .rva = 0x102830, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
        },
        .written = 0x7651190,
        .blocks = 62,
    }),
    .descriptor_tables = (DescriptorTables{
        // Each begins with eight pushes and the frame's allocation; the
        // first four pushes (r15, r14, r13, r12) are displaced.
        .fills = {
            Function{ .rva = 0x4D9EFD0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
            Function{ .rva = 0x4EEC8E0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
        },
        .objects = 0x7650D90,
        .count = 124,
        .made = 0x765118C,
        .layout_at = 8,
        .table_at = 0x10,
    }),
    .wcheap = (WcHeapWrites{
        .ring_lock = Function{
            .rva = 0x5121550,
            // Three pushes and the frame's allocation.
            .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20},
            .rip_relative = {},
        },
        .unlock = Function{
            .rva = 0x4E8ABE0,
            // The lock kept in r8, the load of its unmap resource.
            .entry = {0x49, 0x89, 0xC8, 0x48, 0x8B, 0x49, 0x10},
            .rip_relative = {},
        },
        .release = Function{
            .rva = 0x4FAFE10,
            // A push and the frame's allocation.
            .entry = {0x56, 0x48, 0x83, 0xEC, 0x20},
            .rip_relative = {},
        },
        .ring_fill = Function{
            .rva = 0x24959D0,
            // Three pushes.
            .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54},
            .rip_relative = {},
        },
        .taken_rings = {
            Function{
                .rva = 0x5D158A0,
                // Three pushes and the frame's allocation.
                .entry = {0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00},
                .rip_relative = {},
            },
            Function{
                .rva = 0x22C990,
                // Four pushes (r15, r14, r13, r12).
                .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54},
                .rip_relative = {},
            },
            Function{
                .rva = 0x15E1170,
                // Three pushes and the frame's allocation.
                .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x60},
                .rip_relative = {},
            },
            // `gbuf_ring_1498FB580_create`: ring 1498FB580's three members
            // and nothing else; one caller. Its window opens in the game
            // tick and closes before the frame that names the member is
            // recorded.
            Function{
                .rva = 0xCBC970,
                // Three pushes and the frame's allocation.
                .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x50},
                .rip_relative = {},
            },
        },
        .object_rings = {
            // `gbuf_rec64_ring_create`: the rec64 ring's two members.
            Function{
                .rva = 0xCBBFE0,
                // Two pushes and the frame's allocation.
                .entry = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x58},
                .rip_relative = {},
            },
        },
        .buffer_release = Function{
            .rva = 0x4FAFDB0,
            // A push and the frame's allocation.
            .entry = {0x56, 0x48, 0x83, 0xEC, 0x40},
            .rip_relative = {},
        },
        .watched_rings = WatchedRings{
            // ymmword_147BE0328 (per-entity slots), g_gbuf_ring_14AB56208_q
            // (fire voxel records).
            .rings = {0x7BE0328, 0xAB56208},
            .thread_flags = 0x12D8,
            .thread_mask = 6,
            // g_frame_game_tick_count, g_frame_tick_count_render_ptr.
            .live_counter = 0xABCE29C,
            .snapshot_counter = 0xABCE2A8,
        },
    }),
    .viewports = (Viewports{
        // g_frame_viewports_q; g_frame_render_thread +0x58 and +0x5C, as
        // pass_postfx_chain_q picks between them.
        .table = 0xA94BBB0,
        .record = 0x730,
        .index = {0xA210D10, 0xA210D14},
        .thread_flags = 0x12D8,
        .thread_mask = 0x26,
        .camera = 0xC0,
        .perspective = 0x6D0,
    }),
    .subrender = &subrender::SUBRENDER,
    .capacities = (Capacities{
        .wc_heap = {{{0x6186268, 0x4FD00000}, {0x61862B8, 0x89700000}}},
        .wc_heap_allocator = 0x71C2808,
        // Four pushes and the frame's allocation.
        .wc_heap_alloc = Function{
            .rva = 0x221A620,
            .entry = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28},
            .rip_relative = {},
        },
        // Three pushes and the frame's allocation.
        .wc_heap_free = Function{ .rva = 0x53EA000, .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
        .alias_pages = {{{0x1D488AC, 0xB8, 0x1290}, {0x1D488B1, 0xBE, 0x2C60}}},
        .alias_page_table = 0x75EAEE0,
        .alias_page_table_uses = {{
            {0x2473FA1, {0x4C, 0x8D, 0x1D}},
            {0x2474079, {0x4C, 0x8D, 0x1D}},
            {0x24740EC, {0x4C, 0x8D, 0x1D}},
            {0x5EB278D, {0x4C, 0x8D, 0x05}},
        }},
    }),
    .range_allocator = (RangeAllocator{
        // push rsi; push rdi; push rbp; push rbx; sub rsp, 28h.
        .slot_ensure = Function{ .rva = 0xBC0380, .entry = {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28}, .rip_relative = {} },
        .lock = 0x76B8E70,
        .lock_fn = 0x4B40,
        .unlock_fn = 0x4D9DAB0,
    }),
    .upscaler_mode = (UpscalerMode{
        .pick = Function{
            .rva = 0x7E93F0,
            // The frame's allocation and the compare of the caps' guard
            // byte, RIP-relative (an 8-bit immediate after it).
            .entry = {0x48, 0x83, 0xEC, 0x28, 0x80, 0x3D, 0x6D, 0xF0, 0x3A, 0x07, 0x00},
            .rip_relative = {6},
        },
        .caps = 0x7B9846C,
        .render_size = Function{
            .rva = 0x28EF680,
            // push r14, rsi, rdi, rbx.
            .entry = {0x41, 0x56, 0x56, 0x57, 0x53},
            .rip_relative = {},
        },
        .reset_sizes = Function{
            .rva = 0x26192A0,
            // push rsi; sub rsp, 0x210.
            .entry = {0x56, 0x48, 0x81, 0xEC, 0x10, 0x02, 0x00, 0x00},
            .rip_relative = {},
        },
        .reset_request = 0x75DE420,
    }),
    // sub rsp, 28h; mov dl, 1.
    .bvh_alloc = (Function{ .rva = 0x56ABF90, .entry = {0x48, 0x83, 0xEC, 0x28, 0xB2, 0x01}, .rip_relative = {} }),
    // A push and the frame's allocation.
    .bvh_free = (Function{ .rva = 0xBFAFB0, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} }),
    .bvh_arena = (0x8420808),
    .bvh_alloc_fail = (0x840DB20),
    // mov rax, rcx; sub rax, [the pool's base], RIP-relative.
    .view_pool_free = (Function{
        .rva = 0x4FB0580,
        .entry = {0x48, 0x89, 0xC8, 0x48, 0x2B, 0x05, 0x5E, 0x6F, 0x63, 0x02},
        .rip_relative = {6},
    }),
    // test r8d, r8d; jz short (compared only: the function is replaced, not
    // run).
    .stream_band = (Function{ .rva = 0x4F50520, .entry = {0x45, 0x85, 0xC0, 0x74, 0x2C}, .rip_relative = {} }),
    .settings = (SettingsManager{
        .apply = Function{
            .rva = 0x1D70C40,
            // push r15, r14, r13, r12, rsi, rdi, rbp, rbx.
            .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53},
            .rip_relative = {},
        },
        // push rsi; sub rsp, 20h.
        .update = Function{ .rva = 0xCAB420, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
        // mov edx, [rcx+840h]; mov al, 1.
        .needs_update = Function{ .rva = 0x4F6C90, .entry = {0x8B, 0x91, 0x40, 0x08, 0x00, 0x00, 0xB0, 0x01}, .rip_relative = {} },
        .current_at = 0x848,
        .pending_flag_at = 0x2488,
        .restart_flag_at = 0x248B,
        .set_slot = 0x40,
    }),
    .copy_back = (CopyBack{
        // push rsi, rdi, rbx; sub rsp, 20h.
        .view_init = Function{ .rva = 0x1FE2E30, .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
        // push r15, r14, rsi, rdi, rbp, rbx.
        .views_setup = Function{ .rva = 0x4F41850, .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53}, .rip_relative = {} },
        // push rsi, rdi; sub rsp, 38h.
        .target_create = Function{ .rva = 0x2913410, .entry = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38}, .rip_relative = {} },
        // sub rsp, 28h; movsxd rax, [rip+disp] (never run again: its
        // displacement needs no fixing).
        .targets_a_clear = Function{
            .rva = 0x5EBEA10,
            .entry = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x63, 0x05, 0xBD, 0x57, 0x7F, 0x01},
            .rip_relative = {},
        },
        // push rsi, rdi, rbx; sub rsp, 30h.
        .copy_from_texture = Function{ .rva = 0x979650, .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30}, .rip_relative = {} },
        // push rsi; sub rsp, 20h.
        .free_copy_dest = Function{ .rva = 0x1F79130, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
        // push rsi, rdi, rbx; sub rsp, 30h.
        .query_item_create = Function{ .rva = 0x29260E0, .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30}, .rip_relative = {} },
        .query_read = CallSite{ .rva = 0x1491356, .bytes = {0xE8, 0xE5, 0x15, 0xB4, 0x03} },
        .calls = CopyBackCalls{
            .bits_per_element = 0x4D9F3C0,
            .thread_id = 0x63F0,
            .uav_target_create = 0x29134E0,
            .uav_target_create_square = 0x29134B0,
            .query_item_buffer = 0x1FB66C0,
            .fill_watersystemheightmap = 0xB4760,
            .fill_heightmap_bc7 = 0xB46E0,
            .fill_rgba8_256x128 = 0xB4670,
            .gpu_address = 0x4ECC8F0,
            .cmdlist_begin = 0x188430,
            .free = 0x4D9C130,
        },
        .globals = CopyBackGlobals{
            .region_map_layout = 0x7EC8940,
            .views = {0x7ED03D0, 0x7EC8950, 0x7ED0410},
            .query_sampler = 0x7EC8678,
            .query_scale = 0xA91D740,
            .context_list = 0x127C8,
            .context_begin = 0x12780,
            .tls_thread_id = 0x1438,
            .tls_thread_id_set = 0x1440,
        },
        // push r15, r14, r13, r12.
        .region_sample = Function{ .rva = 0x51DCFF0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
        // push r14, rsi, rdi, rbp, rbx.
        .set_b_sample = Function{ .rva = 0x47640, .entry = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53}, .rip_relative = {} },
        .set_b = WaterSetB{
            .slot = 0x7B99A38,
            .kinds = {{{0x7B996B0, 0x40, 1}, {0x7B99770, 0x78, 2}, {0x7B998D8, 0x40, 1}}},
            .record = 0x38,
            .pointers = {0x10, 0x28},
            .written = 0x30,
        },
        // push r15, r14, r13.
        .set_a_sample = Function{ .rva = 0x124E100, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        .set_a_pointers = {0x20, 0x38, 0x60, 0x78, 0xA0, 0xB8},
    }),
    .mip_counts = (MipCounts{
        // push r15, r14, r13.
        .add_entry = Function{ .rva = 0xFCFB0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push rsi; push rdi; and ecx, 0FFFh.
        .eligible = Function{ .rva = 0xFCF00, .entry = {0x56, 0x57, 0x81, 0xE1, 0xFF, 0x0F, 0x00, 0x00}, .rip_relative = {} },
        // push r15, r14, r13.
        .lower_caps = Function{ .rva = 0x3E45000, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, r13.
        .expire = Function{ .rva = 0x4E463F0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push rsi; sub rsp, 20h.
        .release = Function{ .rva = 0x4E3AF50, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
        // push r14, rsi, rdi, rbp.
        .record_init = Function{ .rva = 0x51AC1F0, .entry = {0x41, 0x56, 0x56, 0x57, 0x55}, .rip_relative = {} },
        // push r15, r14, rsi, rdi.
        .set_band = Function{ .rva = 0x4DAC230, .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57}, .rip_relative = {} },
        .slots = 0x9C3E108,
        .classes = 0x9C3E1D0,
        .limits = 0x9C3E1C0,
        .starved = 0x98D26D0,
        .pressure = 0x98CC2A6,
        .reserve = 0x98CC298,
        .used = 0x98D26D8,
        .budget = 0x9C3E060,
        .step = 0xAB5D020,
        .view = 0x7128818,
        .scales = 0x7128834,
        .mip_bias = 0x75B3120,
        .motion = 0x98D7800,
    }),
    .video_planes = (VideoPlanes{
        // push rsi, rdi, rbx; sub rsp, 20h.
        .writeback = Function{ .rva = 0x532F140, .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
        .no_textures_at = 408,
        .state_at = 452,
        .playing = 9,
        .set_at = 108,
        .sets_at = 112,
        .set_stride = 80,
        .plane_stride = 16,
        .sets = 3,
        .planes = 5,
    }),
    .heap_events = (HeapEvents{
        // lea rax, [rdx+rcx-1].
        .writeback = Function{ .rva = 0x4E4B670, .entry = {0x48, 0x8D, 0x44, 0x0A, 0xFF}, .rip_relative = {} },
        // movzx eax, byte [rip+...] (a buffer index), RIP-relative.
        .flip = Function{ .rva = 0x26784B0, .entry = {0x0F, 0xB6, 0x05, 0x4D, 0x5E, 0x13, 0x05}, .rip_relative = {3} },
        // push r15, r14, r13.
        .enqueue_lists = Function{ .rva = 0x2A42D0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, r13.
        .enqueue_batch = Function{ .rva = 0x607530, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, r13.
        .discard_batch = Function{ .rva = 0x1F6130, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, rsi.
        .kick = Function{ .rva = 0x57300, .entry = {0x41, 0x57, 0x41, 0x56, 0x56}, .rip_relative = {} },
        // push r15, r14, rsi.
        .kick_async = Function{ .rva = 0x94460, .entry = {0x41, 0x57, 0x41, 0x56, 0x56}, .rip_relative = {} },
        // push rsi, rbx; sub rsp, 28h.
        .end_phase_submit = Function{ .rva = 0x60780, .entry = {0x56, 0x53, 0x48, 0x83, 0xEC, 0x28}, .rip_relative = {} },
        // push r15, r14, r13.
        .material_create = Function{ .rva = 0x4F966A0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, r13.
        .material_set_param = Function{ .rva = 0x4F96890, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, r12.
        .material_copy_param = Function{ .rva = 0x12808C0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54}, .rip_relative = {} },
        // push r15, r14, r12.
        .material_set_texture = Function{ .rva = 0x4F669B0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54}, .rip_relative = {} },
        // push rbp, r15, r14.
        .material_rebuild_textures = Function{ .rva = 0x249A790, .entry = {0x55, 0x41, 0x57, 0x41, 0x56}, .rip_relative = {} },
        // push r15, r14, r13.
        .material_bind = Function{ .rva = 0x4DA8BD0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, r13.
        .hit_record = Function{ .rva = 0x4EE0570, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        .hit_table_at = 64,
        // push r14, rsi, rdi, rbx.
        .record_rebuild = Function{ .rva = 0x4F3F640, .entry = {0x41, 0x56, 0x56, 0x57, 0x53}, .rip_relative = {} },
        // push r15, r14, r13.
        .drawpacket_build = Function{ .rva = 0x35A3B80, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        // push r15, r14, r13.
        .view_finish = Function{ .rva = 0x31890, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        .view_items = ViewItems{
            .view_at = 0x184,
            .lists = 0x8563F08,
            .list_stride = 16,
            .count_at = 4,
            .entries_at = 8,
            .entry = 24,
            .entry_entity_at = 8,
            .skip_at = 0x33C,
            .skip_bit = 4,
            .item_count_at = 0x2B0,
            .items_at = 0x160,
            .items_most = 23,
            .item_key_at = 0xA0,
            .view_shift = 25,
            .sub_shift = 23,
            .sub_mask = 3,
            .lod_lists_at = 0x28,
            .lods = 4,
            .list_entry = 4,
            .record_count_at = 32,
            .map = 0x876FC48,
            .map_group = 0x90,
            .entry_object_at = 0,
            .pool_at = 0x30,
            .pools = 0xABBE7C0,
            .pool_stride_at = 8,
            .pool_generations_at = 0x28,
        },
        .frame_heaps = FrameHeapGlobals{
            .base = 0x77AE310,
            .state = 0x77AE340,
            .buffers = 0x77AE1D0,
            .buffer_stride = 0x18,
            .buffer_slots = 3,
            .sizes = 0x77AE260,
            .counts = 0x77AE280,
            .written_back = {1, 2, 3},
            .cards = {4},
            .gpupool = 0x77AE390,
            .gpupool_size = 0x77AE398,
        },
        .transient = TransientPages{
            .pool_base = 0x75DF1B8,
            .pool_size = 0x75DF1D0,
            .page_count = 0x75DF1C8,
            .page_size = 0x75DF1CC,
            .batch_entries_at = 0x58,
            .entry_next_at = 0x70,
            .entry_freed_at = 0x68,
            .page_next_at = 0x38,
            .page_memory_at = 0x10,
            .entry_taken_at = 0x60,
            .page_next_taken_at = 0x30,
            .page_at = 0x88,
            .cursor_at = 0x90,
            .left_at = 0x98,
            .trim = 0x80,
            .context_cmdbuf_at = 0x12780,
            .submit_flag_at = 0xC,
            .submit_flag = 1,
        },
        .materials = MaterialInstances{
            .handles_at = 0x30,
            .handle = 16,
            .stamp_at = 8,
            .block_count_at = 0,
            .block_sizes_at = 24,
            .params_at = 80,
            .param_stride = 16,
            .param_block_at = 8,
            .param_kind_at = 12,
            .param_constant = 3,
            .table_slots_at = 3325,
            .table_slot = 4,
            .view_index_base = 0xA943AA8,
            .bind_root_at = 0,
            .bind_view_at = 1,
            .bind_textures_at = 2,
            .no_root_constant = 0xFF,
        },
        .record_pool = RecordPool{
            .rebuild_at = 16,
            .index_mask = 0x3FFFFF,
            .pool = 0x8F237C8,
            .records_at = 16,
            .stride_at = 32,
            .record = 48,
        },
        .draw_record_at = 0x60,
        .draw_record = 92,
    }),
    .rain_height_range = (RainHeightRange{
        // push rsi, rdi; sub rsp, 38h.
        .prepare = Function{ .rva = 0x200E050, .entry = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38}, .rip_relative = {} },
        .reads = {
            CallSite{ .rva = 0x359DEFD, .bytes = {0xE8, 0x2E, 0xB5, 0xC0, 0xFD} },
            CallSite{ .rva = 0x359DF10, .bytes = {0xE8, 0x1B, 0xB5, 0xC0, 0xFD} },
        },
        .range_at = 0xF50,
    }),
    .speech = (Speech{
        // push r15, r14, r13 / push r15, r14, r12 / push r14, rsi, rdi, rbp, rbx.
        .line_play = Function{ .rva = 0x1AA9BB0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55}, .rip_relative = {} },
        .prepare_sound = Function{ .rva = 0x2A9B810, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54}, .rip_relative = {} },
        .prepare_with_dsp = Function{ .rva = 0x2A9C100, .entry = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53}, .rip_relative = {} },
    }),
    .audio_mix_unlock = (AudioMixUnlock{
        // je title+0x526_7CFB (the epilogue and ret that skip the unlock).
        .rva = 0x5267747,
        .bytes = {0x0F, 0x84, 0xAE, 0x05, 0x00, 0x00},
        // mov rcx, rdi; add rsp, 468h; pop rbx, rbp, rdi, rsi, r12, r13,
        // r14, r15; vzeroupper; jmp title+0x4D9_DAB0 (the unlock).
        .tail = 0x5267C7F,
        .tail_bytes = {
            0x48, 0x89, 0xF9, 0x48, 0x81, 0xC4, 0x68, 0x04, 0x00, 0x00, 0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5C, 0x41, 0x5D,
            0x41, 0x5E, 0x41, 0x5F, 0xC5, 0xF8, 0x77, 0xE9, 0x13, 0x5E, 0xB3, 0xFF,
        },
        // push rsi, rdi, rbx; sub rsp, 20h.
        .no_output = Function{ .rva = 0x5A65430, .entry = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
    }),
    .first_person = (FirstPerson{
        // push r15, r14, rsi, rdi, rbx.
        .select = Function{ .rva = 0x8317A0, .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53}, .rip_relative = {} },
        .view_state = 0x5073C20,
        .view_mode_at = 0x98,
    }),
}};

}  // namespace

const Hooks* hooks(std::string_view blake3_hex) {
    for (const Hooks& h : HOOKS) {
        if (eq_ignore_ascii_case(h.blake3, blake3_hex)) {
            return &h;
        }
    }
    return nullptr;
}

}  // namespace larp::game::hooks
