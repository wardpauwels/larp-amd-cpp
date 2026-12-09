// Operand fields of GFX10 instructions, by encoding (the Rust gfx10/fields.rs).
//
// Layouts follow AMD's RDNA ISA reference. Register ranges carry their size
// in dwords, which depends on the opcode (read from its name) and, for lane
// masks (VCC, EXEC, compare results), on the wave size.
#include <algorithm>
#include <bit>

#include "larp/shader/gfx10.hpp"

namespace larp::shader::gfx10 {

namespace {

constexpr std::uint8_t VCC = 106;
constexpr std::uint8_t EXEC = 126;

bool one_of(std::string_view s, std::initializer_list<std::string_view> list) {
    return std::find(list.begin(), list.end(), s) != list.end();
}

bool contains(std::string_view s, std::string_view part) { return s.find(part) != std::string_view::npos; }

// `s.split(sep)`, without allocating: opcode names have a handful of parts.
struct Split {
    std::array<std::string_view, 16> parts{};
    std::size_t n = 0;
    const std::string_view* begin() const { return parts.data(); }
    const std::string_view* end() const { return parts.data() + n; }
    std::size_t size() const { return n; }
    const std::string_view& operator[](std::size_t i) const { return parts[i]; }
    const std::string_view& back() const { return parts[n - 1]; }
};

Split split(std::string_view s, char sep) {
    Split out;
    std::size_t at = 0;
    while (true) {
        std::size_t end = s.find(sep, at);
        if (end == std::string_view::npos || out.n + 1 == out.parts.size()) {
            out.parts[out.n++] = s.substr(at);
            return out;
        }
        out.parts[out.n++] = s.substr(at, end - at);
        at = end + 1;
    }
}

Operand scalar(std::uint8_t code, std::uint8_t dwords) { return Operand::scalar(code, dwords); }

Operand vector(std::uint32_t reg, std::uint8_t dwords) {
    return Operand::vector(static_cast<std::uint8_t>(reg), dwords);
}

// A 9-bit source field (8-bit scalar fields are the same codes below 256).
Operand source(std::uint32_t code, std::uint8_t dwords, std::uint32_t literal) {
    if (code <= 127) {
        return scalar(static_cast<std::uint8_t>(code), dwords);
    }
    if (code == 255) {
        return Operand::literal(literal);
    }
    if (code >= 256) {
        return vector(code - 256, dwords);
    }
    return Operand::constant(static_cast<std::uint8_t>(code));
}

// VALU destinations that are SGPRs.
Operand valu_dst(std::string_view name, std::uint32_t field, std::uint8_t dwords) {
    if (name == "v_readlane_b32" || name == "v_readfirstlane_b32") {
        return scalar(static_cast<std::uint8_t>(field), 1);
    }
    return vector(field, dwords);
}

// Dwords of a type suffix such as `b64` or `f32`.
std::uint8_t type_dwords(std::string_view token) { return one_of(token, {"b64", "u64", "i64", "f64"}) ? 2 : 1; }

struct SaluDwords {
    std::uint8_t dst, src0, src1;
};

// (sdst, ssrc0, ssrc1) dwords of a scalar ALU opcode.
SaluDwords salu_dwords(std::string_view name) {
    if (one_of(name, {"s_lshl_b64", "s_lshr_b64", "s_ashr_i64", "s_bfe_u64", "s_bfe_i64", "s_bitcmp0_b64",
                      "s_bitcmp1_b64"})) {
        return {2, 2, 1};
    }
    if (one_of(name, {"s_bfm_b64", "s_bitset0_b64", "s_bitset1_b64", "s_bitreplicate_b64_b32"})) {
        return {2, 1, 1};
    }
    if (one_of(name, {"s_bcnt0_i32_b64", "s_bcnt1_i32_b64", "s_ff0_i32_b64", "s_ff1_i32_b64", "s_flbit_i32_b64",
                      "s_flbit_i32_i64"})) {
        return {1, 2, 2};
    }
    std::size_t us = name.rfind('_');
    std::uint8_t n = type_dwords(us == std::string_view::npos ? name : name.substr(us + 1));
    return {n, n, n};
}

struct ValuDwords {
    std::uint8_t dst;
    std::array<std::uint8_t, 3> src;
};

// (vdst, [src0, src1, src2]) dwords of a VALU opcode.
ValuDwords valu_dwords(std::string_view name) {
    auto parts = split(name, '_');
    if (one_of(name, {"v_lshlrev_b64", "v_lshrrev_b64", "v_ashrrev_i64"})) {
        return {2, {1, 2, 2}};
    }
    if (one_of(name, {"v_ldexp_f64", "v_trig_preop_f64", "v_cmp_class_f64", "v_cmpx_class_f64"})) {
        return {2, {2, 1, 2}};
    }
    if (one_of(name, {"v_mad_u64_u32", "v_mad_i64_i32"})) {
        return {2, {1, 1, 2}};
    }
    if (one_of(name, {"v_qsad_pk_u16_u8", "v_mqsad_pk_u16_u8"})) {
        return {2, {2, 1, 2}};
    }
    if (name == "v_mqsad_u32_u8") {
        return {4, {2, 1, 4}};
    }
    if (name == "v_frexp_exp_i32_f64") {
        return {1, {2, 2, 2}};
    }
    if (parts.size() == 4 && parts[1] == "cvt") {
        std::uint8_t s = type_dwords(parts[3]);
        return {type_dwords(parts[2]), {s, s, s}};
    }
    std::uint8_t n = type_dwords(parts.back());
    return {n, {n, n, n}};
}

// Dwords of loaded, stored or atomic data, from the opcode name.
std::uint8_t data_dwords(std::string_view name) {
    std::uint8_t n = 1;
    for (std::string_view token : split(name, '_')) {
        if (one_of(token, {"dwordx2", "x2", "xy", "b64", "u64", "i64", "f64"})) {
            n = 2;
        } else if (one_of(token, {"dwordx3", "xyz", "b96"})) {
            n = 3;
        } else if (one_of(token, {"dwordx4", "xyzw", "b128"})) {
            n = 4;
        } else if (token == "dwordx8") {
            n = 8;
        } else if (token == "dwordx16") {
            n = 16;
        }
    }
    if (contains(name, "cmpswap")) {
        n = static_cast<std::uint8_t>(n * 2);
    }
    if (contains(name, "format_d16")) {
        n = static_cast<std::uint8_t>((n + 1) / 2);
    }
    return n;
}

std::uint8_t div_ceil2(std::uint8_t v) { return static_cast<std::uint8_t>(v / 2 + (v % 2)); }

// Address dwords of an image opcode: offset, bias, compare, derivatives,
// coordinates, then LOD/clamp/mip, packed in pairs with `a16`.
std::uint8_t image_addr_dwords(std::string_view name, std::uint8_t dim, bool a16) {
    // (coordinates, derivatives per direction) for 1D 2D 3D CUBE 1D_ARRAY
    // 2D_ARRAY 2D_MSAA 2D_MSAA_ARRAY.
    static constexpr std::uint8_t DIMS[8][2] = {{1, 1}, {2, 2}, {3, 3}, {3, 2}, {2, 1}, {3, 2}, {3, 2}, {4, 2}};
    std::uint8_t coords = DIMS[dim & 7][0], grads = DIMS[dim & 7][1];
    if (name == "image_bvh_intersect_ray") {
        return a16 ? 8 : 11;
    }
    if (name == "image_bvh64_intersect_ray") {
        return a16 ? 9 : 12;
    }
    if (name == "image_get_resinfo") {
        return 1;
    }
    std::uint8_t whole = 0, derivs = 0, packed = coords;
    std::optional<std::string_view> rest;
    if (name.starts_with("image_sample")) {
        rest = name.substr(12);
    } else if (name.starts_with("image_gather4")) {
        rest = name.substr(13);
    }
    if (rest) {
        for (std::string_view token : split(*rest, '_')) {
            if (one_of(token, {"o", "b", "c"})) {
                ++whole;
            } else if (one_of(token, {"d", "cd"})) {
                derivs = grads;
            } else if (one_of(token, {"l", "cl"})) {
                ++packed;
            }
        }
    } else if (contains(name, "_mip")) {
        ++packed;
    }
    if (a16) {
        return static_cast<std::uint8_t>(whole + 2 * div_ceil2(derivs) + div_ceil2(packed));
    }
    return static_cast<std::uint8_t>(whole + 2 * derivs + packed);
}

// VOP3-only opcodes that take two sources (the rest take three).
constexpr std::string_view VOP3_TWO_SOURCES[] = {
    "v_add_f64",           "v_mul_f64",           "v_min_f64",           "v_max_f64",
    "v_ldexp_f64",         "v_mul_lo_u32",        "v_mul_hi_u32",        "v_mul_lo_i32",
    "v_mul_hi_i32",        "v_trig_preop_f64",    "v_lshlrev_b64",       "v_lshrrev_b64",
    "v_ashrrev_i64",       "v_add_nc_u16",        "v_sub_nc_u16",        "v_mul_lo_u16",
    "v_lshrrev_b16",       "v_ashrrev_i16",       "v_max_u16",           "v_max_i16",
    "v_min_u16",           "v_min_i16",           "v_add_nc_i16",        "v_sub_nc_i16",
    "v_add_co_u32",        "v_sub_co_u32",        "v_subrev_co_u32",     "v_pack_b32_f16",
    "v_cvt_pknorm_i16_f16", "v_cvt_pknorm_u16_f16", "v_lshlrev_b16",      "v_interp_p1ll_f16",
    "v_readlane_b32",      "v_writelane_b32",     "v_ldexp_f32",         "v_bfm_b32",
    "v_bcnt_u32_b32",      "v_mbcnt_lo_u32_b32",  "v_mbcnt_hi_u32_b32",  "v_cvt_pknorm_i16_f32",
    "v_cvt_pknorm_u16_f32", "v_cvt_pk_u16_u32",   "v_cvt_pk_i16_i32",    "v_sub_nc_i32",
    "v_add_nc_i32",
};

// VOP3 opcodes whose bits 14:8 hold a scalar destination instead of abs/opsel.
constexpr std::string_view VOP3B[] = {
    "v_add_co_u32",    "v_sub_co_u32",    "v_subrev_co_u32", "v_add_co_ci_u32", "v_sub_co_ci_u32",
    "v_subrev_co_ci_u32", "v_div_scale_f32", "v_div_scale_f64", "v_mad_u64_u32",   "v_mad_i64_i32",
};

template <std::size_t N>
bool in(const std::string_view (&list)[N], std::string_view s) {
    return std::find(std::begin(list), std::end(list), s) != std::end(list);
}

Valu valu(const Instruction& inst, std::string_view name, std::uint8_t lanes) {
    // No operands; the console compiler stores a shader hash in their fields.
    if (one_of(name, {"v_nop", "v_pipeflush", "v_clrexcp"})) {
        return {};
    }
    auto w = [&](std::size_t i) -> std::uint32_t { return i < inst.words.size() ? inst.words[i] : 0; };
    const std::uint32_t w0 = w(0);
    auto [dst_n, src_n] = valu_dwords(name);
    bool compare = inst.encoding == Encoding::Vopc || (inst.encoding == Encoding::Vop3 && inst.opcode < 0x100);
    bool vop3b = in(VOP3B, name);
    bool carry_in = name.ends_with("_co_ci_u32") || name == "v_cndmask_b32";
    Valu v;
    switch (inst.encoding) {
    case Encoding::Vop1:
    case Encoding::Vop2:
    case Encoding::Vopc: {
        const std::uint32_t ext = w(1);
        std::uint32_t src0 = w0 & 0x1FF;
        const std::uint32_t vsrc1 = 256 + (w0 >> 9 & 0xFF);
        std::uint32_t src1 = vsrc1;
        if (src0 == 0xF9) {
            Sdwa sdwa{static_cast<std::uint8_t>(ext >> 8 & 7), static_cast<std::uint8_t>(ext >> 11 & 3),
                      {static_cast<std::uint8_t>(ext >> 16 & 7), static_cast<std::uint8_t>(ext >> 24 & 7)},
                      static_cast<std::uint8_t>((ext >> 19 & 1) | (ext >> 26 & 2))};
            // The s0/s1 bits select an SGPR or constant instead of a VGPR.
            src0 = (ext & 0xFF) | ((ext >> 23 & 1) == 0 ? 256u : 0u);
            if (ext >> 31 == 1) {
                src1 = vsrc1 - 256;
            }
            v.neg = static_cast<std::uint8_t>((ext >> 20 & 1) | (ext >> 27 & 2));
            v.abs = static_cast<std::uint8_t>((ext >> 21 & 1) | (ext >> 28 & 2));
            if (compare) {
                if ((ext >> 15 & 1) == 1) {
                    v.dst = scalar(static_cast<std::uint8_t>(ext >> 8 & 0x7F), lanes);
                }
                Sdwa c = sdwa;
                c.dst_sel = 6;
                c.dst_unused = 0;
                v.sdwa = c;
            } else {
                v.clamp = (ext >> 13 & 1) == 1;
                v.omod = static_cast<std::uint8_t>(ext >> 14 & 3);
                v.sdwa = sdwa;
            }
        } else if (src0 == 0xFA) {
            src0 = 256 + (ext & 0xFF);
            v.neg = static_cast<std::uint8_t>((ext >> 20 & 1) | (ext >> 21 & 2));
            v.abs = static_cast<std::uint8_t>((ext >> 21 & 1) | (ext >> 22 & 2));
            Dpp d;
            d.kind = Dpp::Kind::Row;
            d.ctrl = static_cast<std::uint16_t>(ext >> 8 & 0x1FF);
            d.row_mask = static_cast<std::uint8_t>(ext >> 28);
            d.bank_mask = static_cast<std::uint8_t>(ext >> 24 & 0xF);
            d.bound_ctrl = (ext >> 19 & 1) == 1;
            d.fi = (ext >> 18 & 1) == 1;
            v.dpp = d;
        } else if (src0 == 0xE9 || src0 == 0xEA) {
            Dpp d;
            d.kind = Dpp::Kind::Lanes;
            d.sel = ext >> 8;
            d.fi = src0 == 0xEA;
            v.dpp = d;
            src0 = 256 + (ext & 0xFF);
        }
        Operand op0 = source(src0, src_n[0], ext);
        Operand op1 = source(src1, src_n[1], ext);
        if (inst.encoding == Encoding::Vopc) {
            std::uint8_t mask = name.starts_with("v_cmpx") ? EXEC : VCC;
            if (!v.dst) {
                v.dst = scalar(mask, lanes);
            }
            v.src = {op0, op1};
        } else if (inst.encoding == Encoding::Vop1) {
            v.dst = valu_dst(name, w0 >> 17 & 0xFF, dst_n);
            v.src = {op0};
        } else {
            v.dst = vector(w0 >> 17 & 0xFF, dst_n);
            if (name.ends_with("mk_f32") || name.ends_with("mk_f16")) {
                v.src = {op0, Operand::literal(ext), op1};
            } else if (name.ends_with("ak_f32") || name.ends_with("ak_f16")) {
                v.src = {op0, op1, Operand::literal(ext)};
            } else {
                v.src = {op0, op1};
            }
            if (carry_in) {
                v.src.push_back(scalar(VCC, lanes));
            }
            if (name.ends_with("_co_ci_u32")) {
                v.carry = scalar(VCC, lanes);
            }
        }
        break;
    }
    case Encoding::Vop3:
    case Encoding::Vop3p: {
        const std::uint32_t w1 = w(1);
        auto field = [&](std::uint32_t i) { return w1 >> (9 * i) & 0x1FF; };
        std::size_t count;
        if (inst.encoding == Encoding::Vop3p) {
            count = name.starts_with("v_pk_") && !contains(name, "_fma_") && !contains(name, "_mad_") ? 2 : 3;
        } else if (inst.opcode < 0x100) {
            count = 2;
        } else if (inst.opcode < 0x140) {
            count = 2 + (carry_in ? 1 : 0);
        } else if (inst.opcode >= 0x180 && inst.opcode < 0x200) {
            count = 1;
        } else if (in(VOP3_TWO_SOURCES, name)) {
            count = 2;
        } else {
            count = 3;
        }
        for (std::size_t i = 0; i < count; ++i) {
            std::uint32_t code = field(static_cast<std::uint32_t>(i));
            if (i == 0 && name.starts_with("v_interp_")) {
                v.src.push_back(Operand::attr(static_cast<std::uint8_t>(code & 0x3F),
                                              static_cast<std::uint8_t>(code >> 6 & 3), (code >> 8 & 1) == 1));
            } else if (i == 2 && carry_in) {
                v.src.push_back(source(code, lanes, w(2)));
            } else {
                v.src.push_back(source(code, src_n[i], w(2)));
            }
        }
        v.clamp = (w0 >> 15 & 1) == 1;
        v.neg = static_cast<std::uint8_t>(w1 >> 29);
        if (inst.encoding == Encoding::Vop3p) {
            v.neg_hi = static_cast<std::uint8_t>(w0 >> 8 & 7);
            v.opsel = static_cast<std::uint8_t>(w0 >> 11 & 7);
            v.opsel_hi = static_cast<std::uint8_t>((w1 >> 27 & 3) | (w0 >> 12 & 4));
        } else {
            v.omod = static_cast<std::uint8_t>(w1 >> 27 & 3);
            if (vop3b) {
                v.carry = scalar(static_cast<std::uint8_t>(w0 >> 8 & 0x7F), lanes);
            } else {
                v.abs = static_cast<std::uint8_t>(w0 >> 8 & 7);
                v.opsel = static_cast<std::uint8_t>(w0 >> 11 & 0xF);
            }
        }
        const std::uint32_t vdst = w0 & 0xFF;
        if (name.starts_with("v_cmpx")) {
            v.dst = scalar(EXEC, lanes);
        } else if (compare) {
            v.dst = scalar(static_cast<std::uint8_t>(vdst), lanes);
        } else {
            v.dst = valu_dst(name, vdst, dst_n);
        }
        break;
    }
    default: break;
    }
    return v;
}

} // namespace

bool ds_pair(std::string_view name) {
    for (std::string_view t : split(name, '_')) {
        if (t.starts_with("read2") || t.starts_with("write2") || t.starts_with("wrxchg2")) {
            return true;
        }
    }
    return false;
}

Fields Instruction::fields(bool wave64) const {
    std::string_view name = name_or_empty();
    auto w = [&](std::size_t i) -> std::uint32_t { return i < words.size() ? words[i] : 0; };
    const std::uint32_t w0 = w(0), w1 = w(1);
    auto bit = [](std::uint32_t word, std::uint32_t n) { return (word >> n & 1) != 0; };
    auto cache = [](bool glc, bool slc, bool dlc) { return Cache{glc, slc, dlc}; };
    switch (encoding) {
    case Encoding::Sop2:
    case Encoding::Sop1:
    case Encoding::Sopc: {
        auto [dst_n, src0_n, src1_n] = salu_dwords(name);
        Operand sdst = scalar(static_cast<std::uint8_t>(w0 >> 16 & 0x7F), dst_n);
        auto ssrc = [&](std::uint32_t shift, std::uint8_t dwords) { return source(w0 >> shift & 0xFF, dwords, w1); };
        fields::Sop f;
        if (encoding == Encoding::Sop2) {
            f.dst = sdst;
            f.src = {ssrc(0, src0_n), ssrc(8, src1_n)};
        } else if (encoding == Encoding::Sopc) {
            f.src = {ssrc(0, src0_n), ssrc(8, src1_n)};
        } else if (name == "s_getpc_b64") {
            f.dst = sdst;
        } else if (name == "s_setpc_b64" || name == "s_rfe_b64") {
            f.src = {ssrc(0, src0_n)};
        } else {
            f.dst = sdst;
            f.src = {ssrc(0, src0_n)};
        }
        return f;
    }
    case Encoding::Sopk: {
        Operand sdst = scalar(static_cast<std::uint8_t>(w0 >> 16 & 0x7F), name == "s_call_b64" ? 2 : 1);
        fields::Sop f;
        if (name == "s_setreg_imm32_b32") {
            f.src = {Operand::literal(w1)};
        } else if (name == "s_version") {
        } else if (name.starts_with("s_cmpk_") || name.starts_with("s_waitcnt_") || name == "s_setreg_b32") {
            f.src = {sdst};
        } else {
            f.dst = sdst;
        }
        f.imm = static_cast<std::uint16_t>(w0);
        return f;
    }
    case Encoding::Sopp: return fields::Sopp{static_cast<std::uint16_t>(w0)};
    case Encoding::Smem: {
        std::optional<std::uint8_t> data;
        if (one_of(name, {"s_gl1_inv", "s_dcache_inv", "s_dcache_wb"}) || name.starts_with("s_dcache_discard")) {
        } else if (one_of(name, {"s_memtime", "s_memrealtime"})) {
            data = std::uint8_t{2};
        } else {
            data = data_dwords(name);
        }
        std::uint8_t base = name.starts_with("s_buffer_") ? 4 : 2;
        fields::Smem f;
        if (data) {
            f.data = scalar(static_cast<std::uint8_t>(w0 >> 6 & 0x7F), *data);
        }
        f.base = scalar(static_cast<std::uint8_t>((w0 & 0x3F) << 1), base);
        f.offset = static_cast<std::int32_t>(w1 << 11) >> 11;
        f.soffset = scalar(static_cast<std::uint8_t>(w1 >> 25), 1);
        f.cache = cache(bit(w0, 16), false, bit(w0, 14));
        return f;
    }
    case Encoding::Vop1:
    case Encoding::Vop2:
    case Encoding::Vopc:
    case Encoding::Vop3:
    case Encoding::Vop3p: return valu(*this, name, wave64 ? 2 : 1);
    case Encoding::Vintrp: {
        std::uint8_t vsrc = static_cast<std::uint8_t>(w0 & 0xFF);
        fields::Vintrp f;
        f.dst = vector(w0 >> 18, 1);
        f.src = name == "v_interp_mov_f32" ? Operand::constant(vsrc) : vector(vsrc, 1);
        f.attr = Operand::attr(static_cast<std::uint8_t>(w0 >> 10 & 0x3F), static_cast<std::uint8_t>(w0 >> 8 & 3), false);
        return f;
    }
    case Encoding::Ds: {
        std::uint8_t ty = data_dwords(name);
        bool pair = ds_pair(name);
        bool returns = contains(name, "read") || contains(name, "_rtn") ||
                       one_of(name, {"ds_swizzle_b32", "ds_permute_b32", "ds_bpermute_b32", "ds_append", "ds_consume",
                                     "ds_ordered_count"});
        bool no_addr = name.starts_with("ds_gws") || contains(name, "addtid") ||
                       one_of(name, {"ds_nop", "ds_append", "ds_consume"});
        std::uint32_t data;
        if (contains(name, "read") || contains(name, "src2") ||
            one_of(name, {"ds_swizzle_b32", "ds_nop", "ds_append", "ds_consume", "ds_ordered_count", "ds_gws_sema_v",
                          "ds_gws_sema_p", "ds_gws_sema_release_all"})) {
            data = 0;
        } else if (pair || contains(name, "cmpst") || contains(name, "mskor")) {
            data = 2;
        } else {
            data = 1;
        }
        fields::Ds f;
        if (returns) {
            f.dst = vector(w1 >> 24, static_cast<std::uint8_t>(ty * (1 + (pair ? 1 : 0))));
        }
        if (!no_addr) {
            f.addr = vector(w1 & 0xFF, 1);
        }
        for (std::uint32_t i = 0; i < data; ++i) {
            f.data.push_back(vector(w1 >> (8 + 8 * i) & 0xFF, ty));
        }
        f.offset0 = static_cast<std::uint8_t>(w0);
        f.offset1 = static_cast<std::uint8_t>(w0 >> 8);
        f.gds = bit(w0, 17);
        return f;
    }
    case Encoding::Mubuf:
    case Encoding::Mtbuf: {
        bool offen = bit(w0, 12), idxen = bit(w0, 13), tfe = bit(w1, 23);
        bool mtbuf = encoding == Encoding::Mtbuf;
        fields::Buffer f;
        if (!name.ends_with("_inv")) {
            f.data = vector(w1 >> 8 & 0xFF, static_cast<std::uint8_t>(data_dwords(name) + (tfe ? 1 : 0)));
        }
        f.addr = vector(w1 & 0xFF, offen && idxen ? 2 : 1);
        f.rsrc = scalar(static_cast<std::uint8_t>((w1 >> 16 & 0x1F) << 2), 4);
        f.soffset = source(w1 >> 24, 1, 0);
        f.offset = static_cast<std::uint16_t>(w0 & 0xFFF);
        f.offen = offen;
        f.idxen = idxen;
        if (mtbuf) {
            f.format = static_cast<std::uint8_t>(w0 >> 19 & 0x7F);
        }
        f.lds = !mtbuf && bit(w0, 16);
        f.tfe = tfe;
        f.cache = cache(bit(w0, 14), bit(w1, 22), bit(w0, 15));
        return f;
    }
    case Encoding::Mimg: {
        std::uint8_t dim = static_cast<std::uint8_t>(w0 >> 3 & 7);
        std::uint8_t dmask = static_cast<std::uint8_t>(w0 >> 8 & 0xF);
        bool a16 = bit(w1, 30), d16 = bit(w1, 31);
        bool r128 = bit(w0, 15), tfe = bit(w0, 16), lwe = bit(w0, 17);
        std::uint8_t data =
            name.starts_with("image_gather4") ? 4 : static_cast<std::uint8_t>(std::max(std::popcount(dmask), 1));
        if (d16) {
            data = div_ceil2(data);
        }
        std::uint8_t count = image_addr_dwords(name, dim, a16);
        fields::Image f;
        if ((w0 >> 1 & 3) == 0) {
            f.addr = {vector(w1 & 0xFF, count)};
        } else {
            // NSA: one VGPR per address, the first in dword 1, the rest in
            // the extra dwords.
            for (std::size_t i = 0; i < count; ++i) {
                if (i == 0) {
                    f.addr.push_back(vector(w1 & 0xFF, 1));
                } else {
                    f.addr.push_back(vector(w(2 + (i - 1) / 4) >> (8 * ((i - 1) % 4)) & 0xFF, 1));
                }
            }
        }
        bool sampled =
            name.starts_with("image_sample") || name.starts_with("image_gather4") || name.starts_with("image_get_lod");
        f.data = vector(w1 >> 8 & 0xFF, static_cast<std::uint8_t>(data + (tfe || lwe ? 1 : 0)));
        f.rsrc = scalar(static_cast<std::uint8_t>((w1 >> 16 & 0x1F) << 2), r128 ? 4 : 8);
        if (sampled) {
            f.sampler = scalar(static_cast<std::uint8_t>((w1 >> 21 & 0x1F) << 2), 4);
        }
        f.dmask = dmask;
        f.dim = dim;
        f.unorm = bit(w0, 12);
        f.r128 = r128;
        f.a16 = a16;
        f.d16 = d16;
        f.tfe = tfe;
        f.lwe = lwe;
        f.cache = cache(bit(w0, 13), bit(w0, 25), bit(w0, 7));
        return f;
    }
    case Encoding::Flat:
    case Encoding::Global:
    case Encoding::Scratch: {
        std::uint8_t saddr = static_cast<std::uint8_t>(w1 >> 16 & 0x7F);
        bool glc = bit(w0, 16);
        std::uint8_t n = data_dwords(name);
        bool load = contains(name, "_load_"), atomic = contains(name, "_atomic_");
        fields::Flat f;
        if (encoding == Encoding::Flat) {
            f.addr = vector(w1 & 0xFF, 2);
        } else if (encoding == Encoding::Global) {
            f.addr = vector(w1 & 0xFF, saddr == NULL_CODE ? 2 : 1);
        } else if (saddr == NULL_CODE) {
            // With an SGPR base, scratch takes no VGPR.
            f.addr = vector(w1 & 0xFF, 1);
        }
        std::uint8_t ret = atomic && contains(name, "cmpswap") ? static_cast<std::uint8_t>(n / 2) : n;
        if (load || (atomic && glc)) {
            f.dst = vector(w1 >> 24, ret);
        }
        if (!load) {
            f.data = vector(w1 >> 8 & 0xFF, n);
        }
        if (encoding != Encoding::Flat) {
            f.saddr = scalar(saddr, encoding == Encoding::Global ? 2 : 1);
        }
        f.offset = encoding == Encoding::Flat
                       ? static_cast<std::int16_t>(w0 & 0x7FF)
                       : static_cast<std::int16_t>(static_cast<std::int16_t>(static_cast<std::uint16_t>(w0 << 4)) >> 4);
        f.lds = bit(w0, 13);
        f.cache = cache(glc, bit(w0, 17), bit(w0, 12));
        return f;
    }
    case Encoding::Exp: {
        bool compr = bit(w0, 10);
        fields::Exp f;
        f.target = static_cast<std::uint8_t>(w0 >> 4 & 0x3F);
        for (std::uint32_t i = 0; i < 4; ++i) {
            std::uint32_t slot = compr ? i / 2 : i;
            if (bit(w0, i)) {
                f.src[i] = vector(w1 >> (8 * slot) & 0xFF, 1);
            }
        }
        f.compr = compr;
        f.done = bit(w0, 11);
        f.vm = bit(w0, 12);
        return f;
    }
    }
    return fields::Sopp{};
}

} // namespace larp::shader::gfx10
