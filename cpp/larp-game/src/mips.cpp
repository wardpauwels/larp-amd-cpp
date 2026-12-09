// C++ port of crates/larp-game/src/mips.rs: the table of the one build we know.
#include "larp/game/mips.hpp"

namespace larp::game::mips {

namespace {

const std::vector<Mips> MIPS = {Mips{
    .blake3 = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93",
    // push r15, r14, r13, r12.
    .residency_update = Function{ .rva = 0x122CE0, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, .rip_relative = {} },
    // push r14, rsi, rdi, rbx; sub rsp, 28h.
    .release_levels = Function{ .rva = 0x121C70, .entry = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28}, .rip_relative = {} },
    // push rsi; sub rsp, 20h; mov rsi, r8.
    .release_ready = Function{ .rva = 0x4FD2620, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x4C, 0x89, 0xC6}, .rip_relative = {} },
    // push r15, r14, rsi, rdi, rbp, rbx.
    .drop_ready = Function{ .rva = 0x4FD26E0, .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53}, .rip_relative = {} },
    // push rsi, rdi, rbp, rbx; movzx eax, word [rcx+6].
    .swap_in = Function{ .rva = 0x43C4BF0, .entry = {0x56, 0x57, 0x55, 0x53, 0x0F, 0xB7, 0x41, 0x06}, .rip_relative = {} },
    // push r15, r14, rsi, rdi, rbx.
    .slot_free_memory = Function{ .rva = 0x516B5D0, .entry = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53}, .rip_relative = {} },
    // sub rsp, 28h; mov rax, rcx.
    .gpu_address = Function{ .rva = 0x4ECC8F0, .entry = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xC8}, .rip_relative = {} },
    // push r14, rsi, rdi, rbp, rbx.
    .write_view = Function{ .rva = 0x501F530, .entry = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53}, .rip_relative = {} },
    // push r14, rsi, rdi, rbp, rbx.
    .rewrite_view = Function{ .rva = 0x4ECC510, .entry = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53}, .rip_relative = {} },
    // push r15, r14, r12, rsi, rdi, rbp, rbx.
    .readback_once = Function{ .rva = 0x123730, .entry = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}, .rip_relative = {} },
    // push rsi, rdi, rbp, rbx; sub rsp, 78h.
    .init_loaded = Function{ .rva = 0x325090, .entry = {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x78}, .rip_relative = {} },
    // push rsi; sub rsp, 40h.
    .release = Function{ .rva = 0x4FB0460, .entry = {0x56, 0x48, 0x83, 0xEC, 0x40}, .rip_relative = {} },
    // Each: push rsi; sub rsp, 20h; or sub rsp, 28h and the test of the
    // view's address (cmp qword [rip+disp], 0: never run again, so its
    // displacement needs no fixing).
    .fills = {
        ViewFill{
            // tex_cpu_view_fill_rgba8_256x128_q
            .function = Function{
                .rva = 0xB4670,
                .entry = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0x94, 0xBD, 0xE1, 0x07, 0x00},
                .rip_relative = {},
            },
            .view = 0x7ED0408,
            .texture = ViewTexture::global(0x7C84470),
            .layout = ViewLayout::fixed(8),
        },
        ViewFill{
            // tex_cpu_view_fill_heightmap_bc7_q
            .function = Function{ .rva = 0xB46E0, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
            .view = 0x7EC8948,
            .texture = ViewTexture::getter(0x5CD6EE0, true),
            .layout = ViewLayout::fixed(0),
        },
        ViewFill{
            // tex_cpu_view_fill_watersystemheightmap_q
            .function = Function{ .rva = 0xB4760, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
            .view = 0x7ED03C8,
            .texture = ViewTexture::getter(0x5043E10, true),
            .layout = ViewLayout::fixed(2),
        },
        ViewFill{
            // tex_cpu_view_fill_efc05bbf_q
            .function = Function{ .rva = 0x1F2960, .entry = {0x56, 0x48, 0x83, 0xEC, 0x20}, .rip_relative = {} },
            .view = 0x7ECEB48,
            .texture = ViewTexture::getter(0x5043D40, true),
            .layout = ViewLayout::fixed(3),
        },
        ViewFill{
            // tex_cpu_view_fill_9eaefcc6_q
            .function = Function{
                .rva = 0x2DEC90,
                .entry = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0x94, 0x17, 0xBF, 0x07, 0x00},
                .rip_relative = {},
            },
            .view = 0x7ED0428,
            .texture = ViewTexture::global(0x7C84480),
            .layout = ViewLayout::fixed(9),
        },
        ViewFill{
            // tex_cpu_view_fill_98d5b7cd_q
            .function = Function{
                .rva = 0x2E78200,
                .entry = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0xC4, 0x1F, 0x05, 0x05, 0x00},
                .rip_relative = {},
            },
            .view = 0x7ECA1C8,
            .texture = ViewTexture::getter(0x5043D70, false),
            .layout = ViewLayout::by_height(2112, 0, 5),
        },
        ViewFill{
            // tex_cpu_view_fill_f8abfe2d_q
            .function = Function{
                .rva = 0x2E782A0,
                .entry = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0xA4, 0x37, 0x05, 0x05, 0x00},
                .rip_relative = {},
            },
            .view = 0x7ECBA48,
            .texture = ViewTexture::getter(0x5043CE0, false),
            .layout = ViewLayout::by_height(2112, 1, 6),
        },
        ViewFill{
            // tex_cpu_view_fill_230beef4_q
            .function = Function{
                .rva = 0x2E78340,
                .entry = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0xA4, 0x80, 0x05, 0x05, 0x00},
                .rip_relative = {},
            },
            .view = 0x7ED03E8,
            .texture = ViewTexture::getter(0x5043D10, false),
            .layout = ViewLayout::by_height(1056, 4, 7),
        },
    },
    // push rsi, rdi; sub rsp, 28h.
    .bc_level0 = Function{ .rva = 0x56E1990, .entry = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28}, .rip_relative = {} },
    // push r15, r14, rsi.
    .wind_levels = Function{ .rva = 0x9782F0, .entry = {0x41, 0x57, 0x41, 0x56, 0x56}, .rip_relative = {} },
    // push rbp, r15, r14.
    .rows_from_memory = Function{ .rva = 0x404D770, .entry = {0x55, 0x41, 0x57, 0x41, 0x56}, .rip_relative = {} },
    .ramp_address = CallSite{ .rva = 0x77A75D, .bytes = {0xE8, 0xDE, 0x81, 0x85, 0x04} },
    .ramp_layout = CallSite{ .rva = 0x77A876, .bytes = {0xE8, 0x45, 0xF3, 0x1F, 0x00} },
    .calls = Calls{
        .pool_release = 0x221C130,
        .round_size = 0x4FD2840,
        .file_offset = 0x4ED31E0,
        .file_object = 0x55C4FE0,
        .read = 0x1941B0,
        .issued_seq = 0x1940C0,
        .create_texture = 0x5204E60,
        .name_hash = 0x50E2130,
        .take_storage = 0x5454CA0,
        .release_ref = 0x4FB0380,
        .set_min_mip = 0x555EB70,
        .slot_set_min_mip = 0x4ECC4F0,
        .level_bytes = 0x3BDD2C0,
        .requested_bytes = 0x43C5080,
        .push_free = 0x516B6B0,
        .d3d_desc = 0x4ECC7F0,
        .view_alloc = 0x6DE60,
        .create_srv = 0x164EE0,
        .view_desc = 0x4ECC890,
        .create_placed_srv = 0x4ECC800,
        .publish_record = 0x4ECC830,
        .dict_ready = 0x4E3EE00,
        .texture_by_hash = 0x2E7220,
        .readback_item = 0x5CAC460,
        .item_free_dest = 0x1F79130,
        .item_free = 0x18EF680,
        .bits_per_element = 0x4D9F3C0,
        .linear_offset = 0x2484B50,
        .tls_init = 0x55DB994,
        .place_base = 0x4EC5580,
        .needs_state_track = 0x4EC5500,
        .alloc_state_track = 0x48D790,
        .plain_size = 0x979820,
        .create_resource = 0x193DE10,
        .view_init = 0x4EC5540,
        .view_params_clamp = 0x54DBDA0,
        .cpu_address_of = 0x4FD2940,
        .release_parts = 0x4FB0540,
        .readback_sync_level = 0x979590,
        .new16 = 0x4F97130,
        .item_free_source = 0x979E00,
        .array_reserve = 0x5791040,
        .row_pitch = 0x16F7250,
        .slice_pitch = 0x16F7280,
        .level_extent = 0x5151F10,
        .level_depth = 0x979900,
        .archetype_drawable = 0x4E91330,
        .alloc_aligned = 0x4D9C140,
        .free = 0x4D9C130,
    },
    .globals = Globals{
        .classes = 0x9C3E1D0,
        .slots = 0x9C3E108,
        .jobs_pending = 0x9C3D808,
        .jobs_reading = 0x9C3D818,
        .jobs_reading_tail = 0x9C3D820,
        .tracked = 0xA943AB8,
        .readback_done = 0x8D42B44,
        .readback_dict = 0x8D42B40,
        .readback_texture = 0x8D42B48,
        .readback_item = 0x8D42B50,
        .readback_table = 0x8D42B60,
        .readback_hash = 0xC4A9C59F29BB24DD,
        .tls_index = 0x6E08B2C,
        .loaded_vtable = 0x61E0370,
        .view_params_all = 0x615C120,
        .virtual_free = 0x6793A70,
        .view_layouts = 0x7EC88A0,
        .layout_vtable = 0x61ECEF0,
        .default_view = 0x999E9E0,
        .files = 0x929CF20,
    },
}};

}  // namespace

const Mips* mips(std::string_view blake3_hex) {
    for (const Mips& m : MIPS) {
        if (eq_ignore_ascii_case(m.blake3, blake3_hex)) {
            return &m;
        }
    }
    return nullptr;
}

}  // namespace larp::game::mips
