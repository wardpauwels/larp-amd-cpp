// Native GFX10 programs that the console compiler stores in a `DXIL` part.
//
// An `XDAT` index after the program header lists blobs stored around the
// bitcode; one or more of them hold native programs, zlib-packed (a vertex
// shader can carry two: compiled for use with and without a geometry
// shader). Layout as observed in shipped titles (index offsets are relative
// to the part data):
//
//   +0x18 "XDAT"  u32 entry count, u32 (0x24 seen), then per entry:
//                 u32 kind, u32 offset, u32 size
//   kind 0x0d     "XBCH" u32 version (3), u64 packed size, u64 unpacked size,
//                 zlib stream
//   unpacked      "FSSM" u32 version (0x101), u64 payload size, payload
//   payload +0x00 u64 graphics slot count (6)
//           +0x08 u64 record offsets: LS HS ES GS VS PS (0x08..0x30),
//                 mesh 0x48, compute 0x60; unused ones are 0xDEADBEEF_DEADBEEF
//   record  +0x00 u64 code offset, +0x08 u64 code size (payload-relative),
//           +0x14 u32 flags: bit 5 wave32 (else wave64)
//           +0x28 u64 root layout table, +0x30 u64 used-resource table
//                 (payload-relative), +0x38 u32 and +0x3c u32 their counts
//           +0x50 u32 bits 0-9 VGPRs used, bits 20-27 SGPRs used
//   layout  20 B: u32 root type, u32 table offset (dwords), u32 user SGPRs,
//                 u32 base register, u8 first user-data dword, u8 root slot,
//                 u16 0
//   used    20 B: u8 resource type, u8 root type, u16 0, u32 table offset
//                 (dwords), u32 lower bound, u32 stride, u8 descriptor
//                 dwords, u8 first user-data dword, u8 root slot, u8 0
//
// Stage data follows the record; offsets from its end (E = record + 0x54):
//
//   PS  E+0x24  32 inputs of 8 B: u8 usage, u8 signature row, u8 channel
//               mask, u8 attribute (v_interp `attr`), u8 default, u8 second
//               row (of a packed pair), u8 parameter slot, u8 flags (bit 0
//               flat, 1 linear, 3 fp16, 4 fp16 packed); E+0x124 u32 count
//       E+0x134 u32 SPI_PS_INPUT_ADDR, E+0x138 u32 DB_SHADER_CONTROL
//       E+0x148 u32 export patch size (dwords), E+0x14c 8 patches, one per
//               MRT: u32 code offset (dwords, -1 none), then the export code
//               for each color format in 10 slots of 10 dwords (ZERO, 32_R,
//               32_GR, 32_AR, FP16, UNORM16, SNORM16, UINT16, SINT16, 32_ABGR)
//   VS  E+0x24  32 inputs of 5 B: u8 usage, u8 row, u8 channel mask, u8 VGPR
//               of channel 0 (channel k in VGPR + k), u8 highest channel;
//               E+0xc4 u32 count
//       E+0xc8  32 outputs of 6 B: u8 usage, u8 row, u8 parameter (`exp
//               param<n>`), u8 row again, u8 slot, u8 flags (bit 0 fp16,
//               bit 1 two fp16 values per dword); E+0x188 u32 count
//   CS  E+0x24  u32 COMPUTE_PGM_RSRC2, E+0x28 u32 x3 thread-group size
//   MS  E+0xc8  outputs as VS, E+0x188 count; the param byte's bit 7 marks a
//               per-primitive output (`PSG1` row); the 3 bytes more are the
//               second row of a packed pair, a slot, flags (bit 0 fp16, bit 1
//               two fp16 elements packed)
//       E+0x18c u32 SPI_VS_OUT_CONFIG, SPI_SHADER_POS_FORMAT,
//               PA_CL_VS_OUT_CNTL, VGT_STRMOUT_CONFIG, SPI_SHADER_PGM_RSRC2_GS,
//               VGT_GS_OUT_PRIM_TYPE, VGT_GS_INSTANCE_CNT, SPI_SHADER_IDX_FORMAT
//       E+0x448 u16 thread-group size in lanes, u16 maximum vertices,
//               u16 maximum primitives, u8 user SGPRs, u8 output topology
//               (2 triangles); code follows at E+0x45c
//   record +0x4c u32 LDS bytes (`lds_byte_size`; mesh programs read it here)
//
// Rows are registers of the container's signature parts (`ISG1`, `OSG1`).
// Merged stages keep their stage data in another layout (not read).
//
// Other kinds seen: 0x07 program header + bitcode (or a stub when stripped),
// 0x0a `xbop` (compiler options), 0x0e a table not decoded yet, 0x10 and
// 0x12 16-byte blobs (0x10 is the shader hash).
// Unknown versions are rejected so a format change shows up as an error.
#include "larp/shader/native.hpp"

#include <algorithm>
#include <cstring>
#include <format>

#include <zlib.h>

#include "larp/tracy/tracy.hpp"

namespace larp::shader {

namespace {

constexpr std::size_t XDAT_OFFSET = 0x18;
constexpr std::size_t MAX_XDAT_ENTRIES = 64;
constexpr std::uint32_t KIND_NATIVE = 0x0d;
constexpr std::uint32_t XBCH_VERSION = 3;
constexpr std::size_t XBCH_HEADER = 0x18;
constexpr std::uint32_t FSSM_VERSION = 0x101;
constexpr std::size_t FSSM_HEADER = 0x10;
constexpr std::uint64_t GRAPHICS_SLOT_COUNT = 6;
constexpr std::pair<HwStage, std::size_t> SLOTS[] = {
    {HwStage::Ls, 0x08}, {HwStage::Hs, 0x10}, {HwStage::Es, 0x18}, {HwStage::Gs, 0x20},
    {HwStage::Vs, 0x28}, {HwStage::Ps, 0x30}, {HwStage::Ms, 0x48}, {HwStage::Cs, 0x60},
};
constexpr std::uint64_t ABSENT = 0xDEADBEEFDEADBEEF;
constexpr std::uint64_t RECORD_SIZE = 0x54;
constexpr std::size_t RECORD_FLAGS = 0x14;
constexpr std::uint32_t FLAG_WAVE32 = 1u << 5;
constexpr std::size_t RECORD_REGS = 0x50;
constexpr std::size_t RECORD_LAYOUT = 0x28;
constexpr std::size_t RECORD_USED = 0x30;
constexpr std::size_t RECORD_COUNTS = 0x38;
constexpr std::uint64_t ENTRY_SIZE = 20;
constexpr std::uint32_t MAX_SEMANTICS = 32;
constexpr std::size_t PS_INPUTS = 0x24;
constexpr std::size_t PS_INPUT_COUNT = 0x124;
constexpr std::size_t PS_INPUT_ADDR = 0x134;
constexpr std::size_t PS_DB_SHADER_CONTROL = 0x138;
constexpr std::size_t PS_PATCH_SIZE = 0x148;
constexpr std::size_t PS_PATCHES = 0x14c;
constexpr std::size_t PATCH_SLOT_DWORDS = 10;
// The variant that exports every channel as a raw 32-bit value.
constexpr std::size_t PATCH_FULL = 9;
constexpr std::size_t PATCH_BYTES = 4 + 10 * PATCH_SLOT_DWORDS * 4;
constexpr std::size_t MRTS = 8;
constexpr std::size_t VS_INPUTS = 0x24;
constexpr std::size_t VS_INPUT_COUNT = 0xc4;
constexpr std::size_t VS_OUTPUTS = 0xc8;
constexpr std::size_t VS_OUTPUT_COUNT = 0x188;
constexpr std::size_t CS_RSRC2 = 0x24;
constexpr std::size_t CS_THREADS = 0x28;
constexpr std::size_t RECORD_LDS = 0x4c;
constexpr std::size_t MS_CLIP_CNTL = 0x194;
constexpr std::size_t MS_INFO = 0x448;
// Unpacked blobs are a few KiB; refuse to allocate for absurd sizes.
constexpr std::uint64_t MAX_UNPACKED = 16u << 20;

// `data[offset..offset + len]` with untrusted 64-bit bounds.
std::optional<Bytes> bytes(Bytes data, std::uint64_t offset, std::uint64_t len) {
    if (offset > data.size() || len > data.size() - offset) {
        return std::nullopt;
    }
    return data.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(len));
}

bool magic(Bytes data, const char (&m)[5]) { return data.size() >= 4 && std::memcmp(data.data(), m, 4) == 0; }

std::uint32_t le32(Bytes e, std::size_t at) {
    return std::uint32_t{e[at]} | std::uint32_t{e[at + 1]} << 8 | std::uint32_t{e[at + 2]} << 16 |
           std::uint32_t{e[at + 3]} << 24;
}

#define TRY(var, expr)                                                                                                 \
    auto var##_r = (expr);                                                                                             \
    if (!var##_r) return std::unexpected(var##_r.error());                                                             \
    auto var = *var##_r

Result<std::vector<std::uint8_t>> unpack(Bytes blob) {
    if (!magic(blob, "XBCH")) {
        return std::unexpected(ShaderError::malformed("native blob lacks XBCH magic"));
    }
    TRY(version, u32_at(blob, 4));
    if (version != XBCH_VERSION) {
        return std::unexpected(ShaderError::malformed("unknown XBCH version"));
    }
    TRY(packed, u64_at(blob, 8));
    TRY(unpacked, u64_at(blob, 16));
    if (unpacked > MAX_UNPACKED) {
        return std::unexpected(ShaderError::malformed("implausible XBCH unpacked size"));
    }
    auto stream = bytes(blob, XBCH_HEADER, packed);
    if (!stream) {
        return std::unexpected(ShaderError::malformed("XBCH stream out of bounds"));
    }
    auto out = inflate_zlib_exact(*stream, static_cast<std::size_t>(unpacked));
    if (!out) {
        return std::unexpected(ShaderError::malformed("XBCH stream does not inflate to its stated size"));
    }
    return std::move(*out);
}

// The entries of `size` bytes from `at`, with their count at `count_at`.
Result<Bytes> semantics(Bytes data, std::size_t at, std::size_t size, std::size_t count_at) {
    TRY(count, u32_at(data, count_at));
    if (count > MAX_SEMANTICS) {
        return std::unexpected(ShaderError::malformed("implausible semantic count"));
    }
    std::size_t end = at + size * count;
    if (at > data.size() || end > data.size()) {
        return std::unexpected(ShaderError::malformed("stage data out of bounds"));
    }
    return data.subspan(at, end - at);
}

Result<StageIo> ps_io(Bytes data, std::size_t code_len) {
    TRY(table, semantics(data, PS_INPUTS, 8, PS_INPUT_COUNT));
    stage_io::Ps ps;
    for (std::size_t i = 0; i + 8 <= table.size(); i += 8) {
        Bytes e = table.subspan(i, 8);
        ps.inputs.push_back(PsInput{
            .usage = Usage{e[0]},
            .row = e[1],
            .mask = static_cast<std::uint8_t>(e[2] & 0xf),
            .attr = e[3],
            .flat = (e[7] & 1) != 0,
            .fp16 = (e[7] & 8) != 0,
            .pack2 = (e[7] & 0x10) != 0,
            .row2 = e[5],
        });
    }
    TRY(size32, u32_at(data, PS_PATCH_SIZE));
    std::size_t size = size32;
    if (size > PATCH_SLOT_DWORDS) {
        return std::unexpected(ShaderError::malformed("implausible export patch size"));
    }
    for (std::size_t mrt = 0; mrt < MRTS; ++mrt) {
        std::size_t at = PS_PATCHES + mrt * PATCH_BYTES;
        TRY(offset, u32_at(data, at));
        if (offset == UINT32_MAX) {
            continue;
        }
        if ((std::size_t{offset} + size) * 4 > code_len) {
            return std::unexpected(ShaderError::malformed("export patch outside the code"));
        }
        std::size_t full = at + 4 + PATCH_FULL * PATCH_SLOT_DWORDS * 4;
        ExportPatch patch{static_cast<std::uint8_t>(mrt), offset, {}};
        for (std::size_t i = 0; i < size; ++i) {
            TRY(word, u32_at(data, full + 4 * i));
            patch.code.push_back(word);
        }
        ps.patches.push_back(std::move(patch));
    }
    TRY(input_addr, u32_at(data, PS_INPUT_ADDR));
    TRY(db, u32_at(data, PS_DB_SHADER_CONTROL));
    ps.input_addr = input_addr;
    ps.db_shader_control = db;
    return StageIo{std::move(ps)};
}

Result<stage_io::Vs> vs_io(Bytes data) {
    stage_io::Vs vs;
    TRY(inputs, semantics(data, VS_INPUTS, 5, VS_INPUT_COUNT));
    for (std::size_t i = 0; i + 5 <= inputs.size(); i += 5) {
        Bytes e = inputs.subspan(i, 5);
        vs.inputs.push_back(VsInput{Usage{e[0]}, e[1], static_cast<std::uint8_t>(e[2] & 0xf), e[3]});
    }
    TRY(outputs, semantics(data, VS_OUTPUTS, 6, VS_OUTPUT_COUNT));
    for (std::size_t i = 0; i + 6 <= outputs.size(); i += 6) {
        Bytes e = outputs.subspan(i, 6);
        vs.outputs.push_back(VsOutput{Usage{e[0]}, e[1], e[2], (e[5] & 1) != 0, (e[5] & 2) != 0});
    }
    return vs;
}

Result<StageIo> ms_io(Bytes data, std::uint32_t lds_bytes) {
    TRY(vs, vs_io(data));
    if (data.size() < MS_INFO + 8) {
        return std::unexpected(ShaderError::malformed("stage data out of bounds"));
    }
    Bytes info = data.subspan(MS_INFO, 8);
    auto half = [&](std::size_t at) { return std::uint32_t{info[at]} | std::uint32_t{info[at + 1]} << 8; };
    TRY(clip, u32_at(data, MS_CLIP_CNTL));
    return StageIo{MeshIo{std::move(vs.outputs), clip, half(0), half(2), half(4), info[7], lds_bytes}};
}

Result<std::vector<NativeProgram>> programs(Bytes fssm) {
    if (!magic(fssm, "FSSM")) {
        return std::unexpected(ShaderError::malformed("native blob lacks FSSM magic"));
    }
    TRY(version, u32_at(fssm, 4));
    if (version != FSSM_VERSION) {
        return std::unexpected(ShaderError::malformed("unknown FSSM version"));
    }
    Bytes payload = fssm.subspan(std::min(FSSM_HEADER, fssm.size()));
    TRY(size, u64_at(fssm, 8));
    if (size != payload.size()) {
        return std::unexpected(ShaderError::malformed("FSSM payload size disagrees"));
    }
    TRY(slots, u64_at(payload, 0));
    if (slots != GRAPHICS_SLOT_COUNT) {
        return std::unexpected(ShaderError::malformed("unexpected FSSM slot count"));
    }
    std::vector<NativeProgram> out;
    for (auto [stage, at] : SLOTS) {
        TRY(start, u64_at(payload, at));
        if (start == ABSENT) {
            continue;
        }
        auto record_o = bytes(payload, start, RECORD_SIZE);
        if (!record_o) {
            return std::unexpected(ShaderError::malformed("FSSM record out of bounds"));
        }
        Bytes record = *record_o;
        TRY(code_at, u64_at(record, 0));
        TRY(code_len, u64_at(record, 8));
        auto code = bytes(payload, code_at, code_len);
        if (!code) {
            return std::unexpected(ShaderError::malformed("native code out of bounds"));
        }
        TRY(regs, u32_at(record, RECORD_REGS));
        auto vgprs = static_cast<std::uint16_t>(regs & 0x3FF);
        if (vgprs > 256) {
            return std::unexpected(ShaderError::malformed("implausible VGPR count"));
        }
        auto table = [&](std::size_t at, std::size_t count_at) -> Result<Bytes> {
            TRY(count, u32_at(record, count_at));
            std::uint64_t len = ENTRY_SIZE * std::uint64_t{count};
            if (len == 0) {
                return Bytes{};
            }
            TRY(where, u64_at(record, at));
            auto t = bytes(payload, where, len);
            if (!t) {
                return std::unexpected(ShaderError::malformed("FSSM root table out of bounds"));
            }
            return *t;
        };
        NativeProgram p;
        p.stage = stage;
        p.vgprs = vgprs;
        TRY(layout, table(RECORD_LAYOUT, RECORD_COUNTS));
        for (std::size_t i = 0; i + ENTRY_SIZE <= layout.size(); i += ENTRY_SIZE) {
            Bytes e = layout.subspan(i, ENTRY_SIZE);
            p.layout.push_back(
                RootParam{RootType::from_raw(le32(e, 0)), le32(e, 4), le32(e, 8), le32(e, 12), e[16], e[17]});
        }
        TRY(used, table(RECORD_USED, RECORD_COUNTS + 4));
        for (std::size_t i = 0; i + ENTRY_SIZE <= used.size(); i += ENTRY_SIZE) {
            Bytes e = used.subspan(i, ENTRY_SIZE);
            ResourceType kind;
            switch (e[0]) {
            case 0: kind.kind = ResourceType::Kind::Srv; break;
            case 1: kind.kind = ResourceType::Kind::Sampler; break;
            case 2: kind.kind = ResourceType::Kind::Cbv; break;
            case 3: kind.kind = ResourceType::Kind::Uav; break;
            default: kind = {ResourceType::Kind::Other, e[0]};
            }
            p.used.push_back(UsedResource{kind, RootType::from_raw(e[1]), le32(e, 4), le32(e, 8), le32(e, 12), e[16],
                                          e[17], e[18]});
        }
        // The record is in bounds, so its end is too.
        Bytes stage_data = payload.subspan(static_cast<std::size_t>(start + RECORD_SIZE));
        switch (stage) {
        case HwStage::Ps: {
            TRY(io, ps_io(stage_data, code->size()));
            p.io = std::move(io);
            break;
        }
        case HwStage::Vs: {
            TRY(io, vs_io(stage_data));
            p.io = std::move(io);
            break;
        }
        case HwStage::Cs: {
            TRY(rsrc2, u32_at(stage_data, CS_RSRC2));
            TRY(x, u32_at(stage_data, CS_THREADS));
            TRY(y, u32_at(stage_data, CS_THREADS + 4));
            TRY(z, u32_at(stage_data, CS_THREADS + 8));
            p.io = ComputeIo{rsrc2, {x, y, z}};
            break;
        }
        case HwStage::Ms: {
            TRY(lds, u32_at(record, RECORD_LDS));
            TRY(io, ms_io(stage_data, lds));
            p.io = std::move(io);
            break;
        }
        default: break;
        }
        TRY(flags, u32_at(record, RECORD_FLAGS));
        p.wave64 = (flags & FLAG_WAVE32) == 0;
        p.code.assign(code->begin(), code->end());
        out.push_back(std::move(p));
    }
    return out;
}

std::string usages(const auto& list) {
    std::string out = "[";
    for (std::size_t i = 0; i < list.size(); ++i) {
        out += (i ? ", " : "") + list[i].debug();
    }
    return out + "]";
}

} // namespace

std::string_view debug(HwStage s) {
    static constexpr std::string_view NAMES[] = {"Ls", "Hs", "Es", "Gs", "Vs", "Ps", "Ms", "Cs"};
    return NAMES[static_cast<int>(s)];
}

std::uint8_t user_sgpr(HwStage s, std::uint8_t index) {
    switch (s) {
    case HwStage::Ls:
    case HwStage::Hs:
    case HwStage::Es:
    case HwStage::Gs:
    case HwStage::Ms: return static_cast<std::uint8_t>(index + 8);
    default: return index;
    }
}

std::string Usage::debug() const {
    if (raw == 6) return "Generic";
    if (raw == 7) return "ClipDistance";
    return std::format("Other({})", raw);
}

std::string PsInput::debug() const {
    return std::format("PsInput {{ usage: {}, row: {}, mask: {}, attr: {}, flat: {}, fp16: {}, pack2: {}, row2: {} }}",
                       usage.debug(), row, mask, attr, flat, fp16, pack2, row2);
}

std::string VsInput::debug() const {
    return std::format("VsInput {{ usage: {}, row: {}, mask: {}, vgpr: {} }}", usage.debug(), row, mask, vgpr);
}

std::string VsOutput::debug() const {
    return std::format("VsOutput {{ usage: {}, row: {}, param: {}, fp16: {}, pack2: {} }}", usage.debug(), row, param,
                       fp16, pack2);
}

std::string ExportPatch::debug() const {
    std::string words = "[";
    for (std::size_t i = 0; i < code.size(); ++i) {
        words += std::format("{}{}", i ? ", " : "", code[i]);
    }
    return std::format("ExportPatch {{ mrt: {}, offset: {}, code: {}] }}", mrt, offset, words);
}

std::string MeshIo::debug() const {
    return std::format("MeshIo {{ outputs: {}, clip_cntl: {}, threads: {}, max_vertices: {}, max_primitives: {}, "
                       "topology: {}, lds_bytes: {} }}",
                       usages(outputs), clip_cntl, threads, max_vertices, max_primitives, topology, lds_bytes);
}

std::pair<std::array<std::optional<std::uint8_t>, 3>, std::optional<std::uint8_t>> ComputeIo::system_sgprs() const {
    std::uint8_t next = user_sgprs();
    auto take = [&](unsigned bit) -> std::optional<std::uint8_t> {
        if ((rsrc2 >> bit & 1) == 0) return std::nullopt;
        return next++;
    };
    std::array<std::optional<std::uint8_t>, 3> ids;
    ids[0] = take(7);
    ids[1] = take(8);
    ids[2] = take(9);
    auto info = take(10);
    return {ids, info};
}

std::uint8_t ComputeIo::initialized_sgprs() const {
    auto [ids, info] = system_sgprs();
    unsigned end = 0;
    for (auto s : {ids[0], ids[1], ids[2], info}) {
        if (s) end = std::max<unsigned>(end, *s + 1u);
    }
    return static_cast<std::uint8_t>(std::max<unsigned>(end, user_sgprs()) + (rsrc2 & 1));
}

std::string ComputeIo::debug() const {
    return std::format("ComputeIo {{ rsrc2: {}, threads: [{}, {}, {}] }}", rsrc2, threads[0], threads[1], threads[2]);
}

std::string debug(const StageIo& io) {
    struct V {
        std::string operator()(const stage_io::None&) const { return "None"; }
        std::string operator()(const stage_io::Vs& v) const {
            return std::format("Vs {{ inputs: {}, outputs: {} }}", usages(v.inputs), usages(v.outputs));
        }
        std::string operator()(const stage_io::Ps& p) const {
            return std::format("Ps {{ inputs: {}, input_addr: {}, db_shader_control: {}, patches: {} }}",
                               usages(p.inputs), p.input_addr, p.db_shader_control, usages(p.patches));
        }
        std::string operator()(const ComputeIo& c) const { return std::format("Cs({})", c.debug()); }
        std::string operator()(const MeshIo& m) const { return std::format("Ms({})", m.debug()); }
    };
    return std::visit(V{}, io);
}

RootType RootType::from_raw(std::uint32_t raw) {
    switch (raw) {
    case 0: return {Kind::Constants, 0};
    case 1: return {Kind::Descriptor, 0};
    case 3: return {Kind::Table, 0};
    case 4: return {Kind::ImmediateSampler, 0};
    case 5: return {Kind::ResourceHeap, 0};
    case 6: return {Kind::SamplerHeap, 0};
    default: return {Kind::Other, raw};
    }
}

std::string RootType::debug() const {
    switch (kind) {
    case Kind::Constants: return "Constants";
    case Kind::Descriptor: return "Descriptor";
    case Kind::Table: return "Table";
    case Kind::ImmediateSampler: return "ImmediateSampler";
    case Kind::ResourceHeap: return "ResourceHeap";
    case Kind::SamplerHeap: return "SamplerHeap";
    default: return std::format("Other({})", other);
    }
}

std::string RootParam::debug() const {
    return std::format("RootParam {{ root: {}, table_offset_dwords: {}, sgprs: {}, base_register: {}, user_data: {}, "
                       "slot: {} }}",
                       root.debug(), table_offset_dwords, sgprs, base_register, user_data, slot);
}

std::string ResourceType::debug() const {
    switch (kind) {
    case Kind::Srv: return "Srv";
    case Kind::Sampler: return "Sampler";
    case Kind::Cbv: return "Cbv";
    case Kind::Uav: return "Uav";
    default: return std::format("Other({})", other);
    }
}

std::string UsedResource::debug() const {
    return std::format("UsedResource {{ kind: {}, root: {}, table_offset_dwords: {}, lower_bound: {}, stride: {}, "
                       "dwords: {}, user_data: {}, slot: {} }}",
                       kind.debug(), root.debug(), table_offset_dwords, lower_bound, stride, dwords, user_data, slot);
}

Result<std::vector<NativeProgram>> native_programs(Bytes part) {
    larp::tracy::Zone zone = LARP_TRACY_ZONE("shader: decode");
    if (part.size() < XDAT_OFFSET + 4 || std::memcmp(part.data() + XDAT_OFFSET, "XDAT", 4) != 0) {
        return std::vector<NativeProgram>{};
    }
    TRY(count, u32_at(part, XDAT_OFFSET + 4));
    if (count > MAX_XDAT_ENTRIES) {
        return std::unexpected(ShaderError::malformed("implausible XDAT entry count"));
    }
    std::vector<NativeProgram> out;
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t at = XDAT_OFFSET + 12 + 12 * i;
        TRY(kind, u32_at(part, at));
        if (kind != KIND_NATIVE) {
            continue;
        }
        TRY(offset, u32_at(part, at + 4));
        TRY(size, u32_at(part, at + 8));
        auto blob = bytes(part, offset, size);
        if (!blob) {
            return std::unexpected(ShaderError::malformed("XDAT entry out of bounds"));
        }
        TRY(fssm, unpack(*blob));
        TRY(list, programs(fssm));
        for (auto& p : list) {
            out.push_back(std::move(p));
        }
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> inflate_zlib_exact(Bytes source, std::size_t expected) {
    // One byte more than expected: a stream that fills it is too long.
    std::vector<std::uint8_t> out(expected + 1);
    z_stream z{};
    if (inflateInit2(&z, 15) != Z_OK) {
        return std::nullopt;
    }
    z.next_in = const_cast<Bytef*>(source.data());
    z.avail_in = static_cast<uInt>(source.size());
    z.next_out = out.data();
    z.avail_out = static_cast<uInt>(out.size());
    std::optional<std::vector<std::uint8_t>> result;
    for (;;) {
        uLong in_before = z.total_in;
        uLong out_before = z.total_out;
        int status = inflate(&z, Z_NO_FLUSH);
        if (status == Z_STREAM_END) {
            if (z.total_out == expected) {
                out.resize(expected);
                result = std::move(out);
            }
            break;
        }
        if (status != Z_OK || (z.total_in == in_before && z.total_out == out_before) || z.avail_out == 0) {
            break;
        }
    }
    inflateEnd(&z);
    return result;
}

} // namespace larp::shader
