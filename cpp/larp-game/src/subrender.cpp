// C++ port of crates/larp-game/src/subrender.rs and subrender_table.rs: the
// tables of the one build we know (the second file's were written by a script
// from a scan of the build).
#include "larp/game/subrender.hpp"

namespace larp::game::subrender {

namespace {

const std::vector<Table> TABLES = {
    Table{ .rva = 0x75E75A0, .len = 0x30, .stride = 8, .rows = {0x0}, .by = By::Slot, .fill = Fill::Zero, .sites = 7, .extra = {}, .fields = {}, .fix = {} }, // slot_staging_srvs
    Table{ .rva = 0x78A9C00, .len = 0x1E00, .stride = 1280, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 81, .extra = {}, .fields = {}, .fix = {0x8, 0x190} }, // slot_state_1280b
    Table{ .rva = 0x84A3600, .len = 0x23F0, .stride = 1840, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 11, .extra = {}, .fields = {}, .fix = {} }, // worker_viewports_1484a3600
    Table{ .rva = 0x87669C0, .len = 0x38, .stride = 8, .rows = {0x0}, .by = By::Slot, .fill = Fill::Zero, .sites = 53, .extra = {}, .fields = {}, .fix = {} }, // slot_viewport_ptrs
    Table{ .rva = 0x8767770, .len = 0x23F0, .stride = 1840, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 17, .extra = {}, .fields = {}, .fix = {} }, // worker_viewports_148767770
    Table{ .rva = 0x87703E0, .len = 0xDA70, .stride = 3728, .rows = {0x0, 0x48D0, 0x91A0}, .by = By::Worker, .fill = Fill::Copy, .sites = 79, .extra = {}, .fields = {}, .fix = {} }, // worker_objs_e90
    Table{ .rva = 0x8FEF390, .len = 0x14040, .stride = 13664, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 13, .extra = {}, .fields = {}, .fix = {} }, // slot_state_13664b
    Table{ .rva = 0x6891A10, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Worker, .fill = Fill::Ones, .sites = 4, .extra = {}, .fields = {}, .fix = {} }, // pass_vbuf_buffer_index
    Table{ .rva = 0x75EAC00, .len = 0x58, .stride = 4, .rows = {0x0, 0x1C, 0x38}, .by = By::Slot, .fill = Fill::Copy, .sites = 17, .extra = {}, .fields = {}, .fix = {} }, // slot_mask_records
    Table{ .rva = 0x84DCBA8, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 5, .extra = {}, .fields = {{0x53755E, 0x1E8}, {0x4EA6662, 0x1E8}, {0x55BC90D, 0x1E8}}, .fix = {} }, // embedded_u32_1484dcba8
    Table{ .rva = 0x9DD8F38, .len = 0x28, .stride = 8, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 0, .extra = {0x5338D1A}, .fields = {}, .fix = {} }, // embedded_qwords_149dd8f38
    Table{ .rva = 0x68B6EA0, .len = 0x18, .stride = 4, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // slot_u32_1468b6ea0
    Table{ .rva = 0x6B4D702, .len = 0x5, .stride = 1, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // worker_bytes_146b4d702
    Table{ .rva = 0x75DEFC0, .len = 0x28, .stride = 8, .rows = {0x0}, .by = By::Thread, .fill = Fill::Zero, .sites = 12, .extra = {}, .fields = {}, .fix = {} }, // worker_wait_sems
    Table{ .rva = 0x75EACC0, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 5, .extra = {}, .fields = {}, .fix = {} }, // pass_vbuf_record_counter
    Table{ .rva = 0x75EACE0, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 8, .extra = {}, .fields = {}, .fix = {} }, // pass_vbuf_mode
    Table{ .rva = 0x7658960, .len = 0x6, .stride = 1, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // slot_bytes_147658960
    Table{ .rva = 0x77AEBE8, .len = 0x12, .stride = 1, .rows = {0x0, 0xC}, .by = By::Slot, .fill = Fill::Copy, .sites = 11, .extra = {}, .fields = {}, .fix = {} }, // slot_flags_a_b
    Table{ .rva = 0x84A1030, .len = 0x23F0, .stride = 1840, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 8, .extra = {}, .fields = {}, .fix = {} }, // worker_1840_1484a1030
    Table{ .rva = 0x84A3420, .len = 0x28, .stride = 8, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // worker_qwords_1484a3420
    Table{ .rva = 0x85283E0, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 2, .extra = {}, .fields = {}, .fix = {} }, // worker_u32_1485283e0
    Table{ .rva = 0x8528400, .len = 0x28, .stride = 8, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 1, .extra = {}, .fields = {}, .fix = {} }, // worker_qwords_148528400
    Table{ .rva = 0x8528430, .len = 0x28, .stride = 8, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 2, .extra = {}, .fields = {}, .fix = {} }, // worker_qwords_148528430
    Table{ .rva = 0x8528460, .len = 0x50, .stride = 16, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 2, .extra = {}, .fields = {}, .fix = {} }, // worker_16b_148528460
    Table{ .rva = 0x855A520, .len = 0x23F0, .stride = 1840, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 6, .extra = {}, .fields = {}, .fix = {} }, // worker_1840_14855a520
    Table{ .rva = 0x855D060, .len = 0x23F0, .stride = 1840, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 6, .extra = {}, .fields = {}, .fix = {} }, // worker_1840_14855d060
    Table{ .rva = 0x8767740, .len = 0x5, .stride = 1, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // worker_bytes_148767740
    Table{ .rva = 0x8767745, .len = 0x5, .stride = 1, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // worker_bytes_148767745
    Table{ .rva = 0x876FEB0, .len = 0x140, .stride = 64, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // worker_64b_14876feb0
    Table{ .rva = 0x876FFF0, .len = 0x50, .stride = 16, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 3, .extra = {}, .fields = {}, .fix = {} }, // worker_16b_14876fff0
    Table{ .rva = 0x8770040, .len = 0x50, .stride = 16, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 25, .extra = {}, .fields = {}, .fix = {} }, // worker_16b_148770040
    Table{ .rva = 0x87BAA00, .len = 0x168, .stride = 72, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 19, .extra = {}, .fields = {}, .fix = {} }, // worker_72b_1487baa00
    Table{ .rva = 0x8FCA220, .len = 0x300, .stride = 128, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 96, .extra = {}, .fields = {}, .fix = {} }, // skel_draw_constants
    Table{ .rva = 0x8FCA520, .len = 0x198, .stride = 68, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 30, .extra = {}, .fields = {}, .fix = {} }, // slot_state_68b
    Table{ .rva = 0x8FCA6C0, .len = 0x7F8, .stride = 340, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 28, .extra = {}, .fields = {}, .fix = {} }, // slot_state_340b
    Table{ .rva = 0x8FCAEC0, .len = 0x2FE8, .stride = 2044, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 132, .extra = {}, .fields = {}, .fix = {} }, // slot_state_2044b
    Table{ .rva = 0x8FCDEB0, .len = 0xF60, .stride = 656, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 83, .extra = {}, .fields = {}, .fix = {} }, // slot_state_656b
    Table{ .rva = 0x8FCEE10, .len = 0x48, .stride = 12, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 8, .extra = {}, .fields = {}, .fix = {} }, // slot_state_12b
    Table{ .rva = 0x8FCEE60, .len = 0x6C0, .stride = 288, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 78, .extra = {}, .fields = {}, .fix = {} }, // slot_state_288b
    Table{ .rva = 0x8FCF520, .len = 0x198, .stride = 68, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 16, .extra = {}, .fields = {}, .fix = {} }, // slot_state_68b_b
    Table{ .rva = 0x8FCF880, .len = 0x48, .stride = 4, .rows = {0x0, 0x18, 0x30}, .by = By::Slot, .fill = Fill::Copy, .sites = 3251, .extra = {}, .fields = {}, .fix = {} }, // slot_dirty
    Table{ .rva = 0x8FCF8D4, .len = 0x6, .stride = 1, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 6, .extra = {}, .fields = {}, .fix = {} }, // slot_bytes_148fcf8d4
    Table{ .rva = 0x8FCF8E0, .len = 0x18, .stride = 4, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 12, .extra = {}, .fields = {}, .fix = {} }, // slot_u32_148fcf8e0
    Table{ .rva = 0x8FCF900, .len = 0x18, .stride = 4, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 4, .extra = {}, .fields = {}, .fix = {} }, // slot_u32_148fcf900
    Table{ .rva = 0x908F660, .len = 0x30, .stride = 8, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 6, .extra = {}, .fields = {}, .fix = {} }, // slot_qwords_14908f660
    Table{ .rva = 0x908F690, .len = 0x30, .stride = 8, .rows = {0x0}, .by = By::Slot, .fill = Fill::Copy, .sites = 6, .extra = {}, .fields = {}, .fix = {} }, // slot_qwords_14908f690
    Table{ .rva = 0x9C3B750, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Worker, .fill = Fill::Ones, .sites = 4, .extra = {}, .fields = {}, .fix = {} }, // worker_u32_149c3b750
    Table{ .rva = 0x9C3B770, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Worker, .fill = Fill::Ones, .sites = 9, .extra = {}, .fields = {}, .fix = {} }, // worker_u32_149c3b770
    Table{ .rva = 0xA942F20, .len = 0x5, .stride = 1, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 17, .extra = {}, .fields = {}, .fix = {} }, // worker_bytes_14a942f20
    Table{ .rva = 0xA942F30, .len = 0x50, .stride = 16, .rows = {0x0}, .by = By::Worker, .fill = Fill::Zero, .sites = 7, .extra = {}, .fields = {}, .fix = {} }, // worker_16b_14a942f30
    Table{ .rva = 0x9C3D670, .len = 0x140, .stride = 64, .rows = {0x0}, .by = By::Thread, .fill = Fill::Zero, .sites = 5, .extra = {}, .fields = {}, .fix = {} }, // subrender_workers
    Table{ .rva = 0x9C3D7F0, .len = 0x14, .stride = 4, .rows = {0x0}, .by = By::Rank, .fill = Fill::Zero, .sites = 8, .extra = {}, .fields = {}, .fix = {} }, // subrender_rank_budget
};

constexpr size_t RESET_TABLE = 47;
constexpr size_t DIRTY_TABLE = 40;
constexpr size_t SEMAPHORE_TABLE = 13;
constexpr size_t STAGING_TABLE = 0;
constexpr size_t VIEWPORT_POINTERS_TABLE = 3;

const std::vector<T2<size_t, uint32_t>> REPLAY = {
    {0x206EA0, 0x0}, {0x209050, 0x800}, {0x8CBED0, 0x0}, {0x8CC5D0, 0x0}, {0x978E60, 0x0}, {0xA689C0, 0x0},
    {0xFF0120, 0x410}, {0x1034A30, 0x0}, {0x1181470, 0x0}, {0x11818D0, 0x0}, {0x15BFC30, 0x0}, {0x175E380, 0x0},
    {0x204FEC0, 0x0}, {0x2050590, 0x0}, {0x2053340, 0x0}, {0x2053670, 0x0}, {0x2053D20, 0x0}, {0x20543E0, 0x0},
    {0x2054740, 0x0}, {0x37510C0, 0x0}, {0x37517B0, 0x0}, {0x37521B0, 0x0}, {0x4E35520, 0x0}, {0x4E55390, 0x0},
    {0x4E55600, 0x0}, {0x4E55D80, 0x0}, {0x4E565A0, 0x0}, {0x4E57340, 0x0}, {0x4E7BD10, 0x0}, {0x4E96E50, 0x0},
    {0x4EFBE60, 0x0}, {0x4F192A0, 0x100}, {0x4F19610, 0x100}, {0x4F199D0, 0x100}, {0x4F19DC0, 0x100}, {0x4F4DC10, 0x0},
    {0x4FA7AD0, 0x618}, {0x4FA8650, 0x0}, {0x4FA8840, 0x618}, {0x5004200, 0x800}, {0x5004850, 0x800}, {0x5004C30, 0x800},
    {0x50050D0, 0x0}, {0x5005BC0, 0x800}, {0x50178C0, 0x0}, {0x5095490, 0x0}, {0x5095DE0, 0x0}, {0x5096530, 0x0},
    {0x50CD410, 0x0}, {0x50CF790, 0x0}, {0x50D2200, 0x0}, {0x50D30E0, 0x0}, {0x50D3FC0, 0x0}, {0x50D4700, 0x0},
    {0x50D4DC0, 0x0}, {0x50D54E0, 0x0}, {0x50D6C20, 0x0}, {0x50D75D0, 0x0}, {0x51DA8C0, 0x0}, {0x51FAB80, 0x0},
    {0x5216120, 0x0}, {0x52168A0, 0x0}, {0x525C1F0, 0x0}, {0x525CB20, 0x0}, {0x5339BE0, 0x20}, {0x5339F90, 0x0},
    {0x533A630, 0x0}, {0x533ADA0, 0x0}, {0x533B480, 0x0}, {0x533BB70, 0x0}, {0x533C260, 0x0}, {0x533C970, 0x0},
    {0x533D270, 0x0}, {0x533DB70, 0x0}, {0x533E470, 0x0}, {0x533ED70, 0x0}, {0x533F4A0, 0x0}, {0x533FE70, 0x0},
    {0x5340B70, 0x0}, {0x5341290, 0x0}, {0x53419F0, 0x0}, {0x5342B30, 0x0}, {0x5343C80, 0x0}, {0x53B3B70, 0x0},
    {0x53C8630, 0x0}, {0x53C8F20, 0x0}, {0x53CB980, 0x0}, {0x550DC10, 0x0}, {0x557CD60, 0x0}, {0x557D730, 0x0},
    {0x557DE80, 0x0}, {0x557E540, 0x0}, {0x557EC50, 0x0}, {0x557F310, 0x0}, {0x557F9D0, 0x0}, {0x5580080, 0x0},
    {0x5580730, 0x0}, {0x5580DE0, 0x0}, {0x5581630, 0x0}, {0x5581DC0, 0x0},
};

const std::vector<T2<size_t, size_t>> PARTICLE_USES = {
        {0xC530A, 0},
        {0x4DE565F, 0},
        {0x4F5DD35, 0},
        {0xC5335, 1},
        {0x4AA60D, 1},
        {0x4AA666, 1},
        {0x4AA698, 1},
        {0x4F5DD60, 1},
        {0x5338C0E, 2},
};

}  // namespace

const Subrender SUBRENDER = Subrender{
    .tables = TABLES,
    .wait_semaphores = SEMAPHORE_TABLE,
    .semaphore_create = 0x1662430,
    .replay = REPLAY,
    .dirty_words = DIRTY_TABLE,
    .run_phases = 0x43C38A0,
    .count = Site{ .rva = 0x43C38DC, .old = {0xC7, 0x05, 0x7A, 0x9D, 0x87, 0x05, 0x05, 0x00, 0x00, 0x00} },
    .index_store = Site{ .rva = 0x43C41DB, .old = {0xC6, 0x80, 0x10, 0x11, 0x00, 0x00, 0x01} },
    .tag_index = Site{ .rva = 0x37A5D, .old = {0x44, 0x0F, 0xB6, 0x90, 0x94, 0x12, 0x00, 0x00} },
    .rank_bounds = {
        Site{ .rva = 0x55CC060, .old = {0x41, 0x83, 0xF9, 0x04} },
        Site{ .rva = 0x55CC066, .old = {0x41, 0x83, 0xFA, 0x04} },
        Site{ .rva = 0x4DEB657, .old = {0x48, 0x83, 0xF8, 0x04} },
    },
    .async_compute = Site{ .rva = 0x19F4F78, .old = {0xC6, 0x05, 0xDA, 0xE9, 0xF4, 0x08, 0x01} },
    .async_queue = AsyncQueue{
        .alloc = Site{ .rva = 0x24789AC, .old = {0xB9, 0x60, 0x08, 0x00, 0x00} },
        .free = Site{ .rva = 0x248B607, .old = {0xBA, 0x60, 0x08, 0x00, 0x00} },
        .size = 0x860,
        .construct = CallSite{ .rva = 0x24789C8, .bytes = {0xE8, 0xA3, 0x1C, 0x00, 0x00} },
        .events_at = 0x830,
        .event_create = 0x19ECD00,
    },
    .context_slots = Site{ .rva = 0x2470CE4, .old = {0xC6, 0x05, 0x91, 0xCE, 0x16, 0x05, 0x1F} },
    .track_slots = {
        Site{ .rva = 0x4DBD74D, .old = {0x4D, 0x8B, 0x64, 0xFD, 0x00} },
        Site{ .rva = 0x4DBD7E0, .old = {0x4D, 0x89, 0x64, 0xFD, 0x00} },
        Site{ .rva = 0x4DBD7E9, .old = {0x49, 0xC7, 0x44, 0xFD, 0x28, 0x00, 0x00, 0x00, 0x00} },
        Site{ .rva = 0x4DBE4EF, .old = {0x4B, 0x8B, 0x5C, 0xE6, 0x28} },
        Site{ .rva = 0x4DBE572, .old = {0x4B, 0x89, 0x5C, 0xE6, 0x28} },
        Site{ .rva = 0x4DBE57C, .old = {0x4B, 0xC7, 0x04, 0xE6, 0x00, 0x00, 0x00, 0x00} },
    },
    .shadow_views = {
        Site{ .rva = 0x1064B45, .old = {0x48, 0x8B, 0x04, 0x10, 0x4C, 0x8B, 0x24, 0xC8} },
        Site{ .rva = 0x1065347, .old = {0x48, 0x8B, 0x04, 0x10, 0x4C, 0x8B, 0x3C, 0xC8} },
    },
    .track_made = CallSite{ .rva = 0x48D881, .bytes = {0xE8, 0xFA, 0x2C, 0xAB, 0x05} },
    .built = {
        // `frame_viewport_ctor_q` on element 4 of a static array of
        // viewports by worker: a static initialiser's, and three a function
        // builds at its first call on the thread that makes it.
        Built{ .call = CallSite{ .rva = 0x325219D, .bytes = {0xE8, 0xFE, 0xF5, 0xF7, 0x01} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x32B2E09, .bytes = {0xE8, 0x92, 0xE9, 0xF1, 0x01} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x32B439B, .bytes = {0xE8, 0x00, 0xD4, 0xF1, 0x01} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x1065E98, .bytes = {0xE8, 0x03, 0xB9, 0x16, 0x04} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x354C846, .bytes = {0xE8, 0x55, 0x4F, 0xC8, 0x01} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        // The last write to element 4 where two of them are rewritten at
        // every call of their user.
        Built{ .call = CallSite{ .rva = 0x1065707, .bytes = {0xE8, 0x54, 0xAE, 0xED, 0x04} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x1DC3DE, .bytes = {0xE8, 0x5D, 0x57, 0xFF, 0x04} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        // The render-phase objects' viewports by worker (post effects,
        // alpha, mirror, and the G-buffer's three arrays): element 4 in the
        // constructor, and in the method that rewrites all of them every
        // frame, where its last call sits on the second array's element.
        Built{ .call = CallSite{ .rva = 0x5D448D7, .bytes = {0xE8, 0xC4, 0xCE, 0x48, 0xFF} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x32B5CB1, .bytes = {0xE8, 0xEA, 0xBA, 0xF1, 0x01} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x1D18650, .bytes = {0xE8, 0x0B, 0x7F, 0x22, 0x04} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x5C0C668, .bytes = {0xE8, 0x33, 0x51, 0x5C, 0xFF} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x5C0C6A4, .bytes = {0xE8, 0xF7, 0x50, 0x5C, 0xFF} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x5C0C6E0, .bytes = {0xE8, 0xBB, 0x50, 0x5C, 0xFF} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x200EC63, .bytes = {0xE8, 0xE8, 0x6B, 0x34, 0x03} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x55774CC, .bytes = {0xE8, 0x7F, 0xE3, 0xDD, 0xFF} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0xCDFE4D, .bytes = {0xE8, 0x0E, 0x07, 0x26, 0x05} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {0}, .into = std::nullopt },
        Built{ .call = CallSite{ .rva = 0x654996, .bytes = {0xE8, 0xA5, 0xD1, 0xB7, 0x04} }, .stride = 0x730, .by = By::Worker, .act = Act::Copy, .rows = {-0x23F0, 0, 0x23F0}, .into = std::nullopt },
        // `desc_view_pool_alloc_thunk(&handle)` for slot 5's staging
        // descriptor: the handle comes back in a temporary.
        Built{ .call = CallSite{ .rva = 0x24792E5, .bytes = {0xE8, 0x76, 0x4B, 0xBF, 0xFD} }, .stride = 8, .by = By::Slot, .act = Act::Call, .rows = {0}, .into = (STAGING_TABLE) },
    },
    .slot_viewports = SlotViewports{ .table = VIEWPORT_POINTERS_TABLE, .create = 0x58045B0, .refresh = 0x2493310, .allocate = 0x4F97130, .size = 0x730 },
    // The four render-phase objects, as long as index byte 25 needs.
    .grown = {
        {Site{ .rva = 0x1D886E7, .old = {0xB9, 0x90, 0x2B, 0x00, 0x00} }, 0xC260},
        {Site{ .rva = 0x32B0B04, .old = {0xBA, 0x90, 0x2B, 0x00, 0x00} }, 0xC260},
        {Site{ .rva = 0x1D88669, .old = {0xB9, 0xE0, 0x2B, 0x00, 0x00} }, 0xC2A0},
        {Site{ .rva = 0x32B9E34, .old = {0xBA, 0xE0, 0x2B, 0x00, 0x00} }, 0xC2A0},
        {Site{ .rva = 0x1D885FF, .old = {0xB9, 0x60, 0x99, 0x00, 0x00} }, 0xC290},
        {Site{ .rva = 0x329B604, .old = {0xBA, 0x60, 0x99, 0x00, 0x00} }, 0xC290},
        {Site{ .rva = 0x1D881A5, .old = {0xB9, 0xC0, 0x73, 0x00, 0x00} }, 0x11510},
        {Site{ .rva = 0x3296154, .old = {0xBA, 0xC0, 0x73, 0x00, 0x00} }, 0x11510},
    },
    .reset = {0x511AF0, RESET_TABLE},
    .particles = Particles{
        .alloc = Site{ .rva = 0x15E08D1, .old = {0xB9, 0xB0, 0xB7, 0x02, 0x00} },
        .free = Site{ .rva = 0x4ADE444, .old = {0xBA, 0xB0, 0xB7, 0x02, 0x00} },
        .size = 0x2B7B0,
        .constructor = 0x58A4210,
        .arrays = {{{0x295E8, 4, 0xFF}, {0x295FC, 4, 0xFF}, {0x29610, 1, 0}}},
        .uses = PARTICLE_USES,
    },
    .flag_at = 0x1110,
    .index_at = 0x1294,
    // Far enough up that an added thread's element lies behind everything
    // of the build's in the arrays that have rows or fields behind them
    // (the dirty words' three rows of six; a phase object's viewports with
    // its other fields after them), and five in a row because rows of five
    // and of six lie back to back: two index bytes 5, 6, 7, 10, 12 or 14
    // apart would share an element.
    .added = {21, 22, 23, 24, 25},
};

}  // namespace larp::game::subrender
