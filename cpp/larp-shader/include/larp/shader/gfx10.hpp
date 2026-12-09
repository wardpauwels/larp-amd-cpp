// GFX10 machine code: instruction boundaries, encodings and opcodes, the
// operand fields of each encoding, and the instruction text in AMD's SP3
// syntax (the Rust module `gfx10`: mod.rs, fields.rs, sp3.rs).
//
// Instructions are found by following control flow from offset 0, not by a
// linear sweep: compilers place data (constant tables) in the code region
// after the end of the program.
//
// Encodings by the top bits of the first dword:
//
//   0xxxxxxx  VOP2; 0111111 VOP1; 0111110 VOPC
//   10        SOP2; 1011 SOPK; 101111101 SOP1; 101111110 SOPC; 101111111 SOPP
//   110010 VINTRP  110011 VOP3P  110101 VOP3  110110 DS  110111 FLAT/GLOBAL/SCRATCH
//   111000 MUBUF   111010 MTBUF  111100 MIMG  111101 SMEM  111110 EXP
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "larp/shader/dxbc.hpp"
#include "larp/shader/error.hpp"

namespace larp::shader::gfx10 {

enum class Encoding : std::uint8_t {
    Sop2, Sopk, Sop1, Sopc, Sopp, Smem, Vop2, Vop1, Vopc, Vop3, Vop3p, Vintrp, Ds, Mubuf, Mtbuf, Mimg, Exp, Flat,
    Global, Scratch,
};
// `{:?}`: "Sop2" ...
std::string_view debug(Encoding e);

// A source or destination of an instruction (the Rust enum `Operand`).
struct Operand {
    enum class Kind : std::uint8_t {
        // Scalar registers by operand code: 0-105 s0-s105, 106/107 vcc_lo/hi,
        // 108-123 ttmp0-15, 124 m0, 125 null, 126/127 exec_lo/hi. The decoder
        // gives no code above 127; the IR names scalars parked in VGPR lanes
        // by the codes from 128 up (`ir::PARKED`).
        Scalar,
        Vector,
        // Inline constant or read-only special source, by operand code
        // (128-192: 0-64, 193-208: -1 to -16, 240-248: floats, 251-254:
        // vccz, execz, scc, lds_direct).
        Const,
        // The 32-bit literal that follows the instruction.
        Literal,
        // Interpolation attribute and channel (0-3 = x-w); `high` selects
        // the upper f16 half.
        Attr,
    };
    Kind kind = Kind::Scalar;
    // Scalar: the code. Vector: the register. Const: the code. Attr: the index.
    std::uint8_t code = 0;
    // Scalar and Vector: the size in dwords.
    std::uint8_t dwords = 0;
    // Attr.
    std::uint8_t chan = 0;
    bool high = false;
    // Literal.
    std::uint32_t value = 0;

    static constexpr Operand scalar(std::uint8_t code, std::uint8_t dwords) {
        return {Kind::Scalar, code, dwords, 0, false, 0};
    }
    static constexpr Operand vector(std::uint8_t reg, std::uint8_t dwords) {
        return {Kind::Vector, reg, dwords, 0, false, 0};
    }
    static constexpr Operand constant(std::uint8_t code) { return {Kind::Const, code, 0, 0, false, 0}; }
    static constexpr Operand literal(std::uint32_t value) { return {Kind::Literal, 0, 0, 0, false, value}; }
    static constexpr Operand attr(std::uint8_t index, std::uint8_t chan, bool high) {
        return {Kind::Attr, index, 0, chan, high, 0};
    }

    bool is_scalar() const { return kind == Kind::Scalar; }
    bool is_vector() const { return kind == Kind::Vector; }
    std::uint8_t reg() const { return code; }

    // `{}`: SP3 syntax.
    std::string to_string() const;
    // `{:?}`.
    std::string debug() const;

    friend constexpr bool operator==(const Operand&, const Operand&) = default;
};

// Operand code of `null` (no register; reads as 0).
inline constexpr std::uint8_t NULL_CODE = 125;

struct Cache {
    bool glc = false;
    bool slc = false;
    bool dlc = false;
    std::string debug() const;
    friend bool operator==(const Cache&, const Cache&) = default;
};

struct Sdwa {
    // Selects: 0-3 byte, 4-5 word, 6 dword. Compares have no `dst_sel`.
    std::uint8_t dst_sel = 0;
    // 0 pad with zeros, 1 sign-extend, 2 preserve.
    std::uint8_t dst_unused = 0;
    std::array<std::uint8_t, 2> src_sel{};
    // Bit i sign-extends `src[i]`.
    std::uint8_t sext = 0;
    std::string debug() const;
    friend bool operator==(const Sdwa&, const Sdwa&) = default;
};

struct Dpp {
    enum class Kind : std::uint8_t {
        // DPP16: `ctrl` is the 9-bit permutation (quad_perm, row shifts...).
        Row,
        // DPP8: eight 3-bit lane selects.
        Lanes,
    };
    Kind kind = Kind::Row;
    std::uint16_t ctrl = 0;
    std::uint8_t row_mask = 0;
    std::uint8_t bank_mask = 0;
    bool bound_ctrl = false;
    bool fi = false;
    std::uint32_t sel = 0;
    std::string debug() const;
    friend bool operator==(const Dpp&, const Dpp&) = default;
};

// VOP1, VOP2, VOPC, VOP3 and VOP3P, with their SDWA and DPP forms.
struct Valu {
    // A VGPR range, an SGPR (`v_readlane_b32`...) or a lane mask (compares).
    std::optional<Operand> dst;
    // Carry-out or the second result of VOP3B.
    std::optional<Operand> carry;
    // In operand order, including the implicit VCC of VOP2 `v_cndmask_b32`
    // and carry-in, and the literal of `v_madmk`/`v_madak` forms.
    std::vector<Operand> src;
    // Bit i applies to `src[i]`. For VOP3P, `neg` is the low half's.
    std::uint8_t neg = 0;
    std::uint8_t abs = 0;
    // VOP3P: negate the high half (`v_fma_mix*`: absolute value).
    std::uint8_t neg_hi = 0;
    // VOP3: bit 3 is the destination. VOP3P with `opsel_hi`: the halves used.
    std::uint8_t opsel = 0;
    std::uint8_t opsel_hi = 0;
    bool clamp = false;
    // Output modifier: 1 x2, 2 x4, 3 /2.
    std::uint8_t omod = 0;
    std::optional<Sdwa> sdwa;
    std::optional<Dpp> dpp;
    std::string debug() const;
    friend bool operator==(const Valu&, const Valu&) = default;
};

namespace fields {

// SOP1, SOP2, SOPC, SOPK; `imm` is SOPK's 16-bit immediate.
struct Sop {
    std::optional<Operand> dst;
    std::vector<Operand> src;
    std::optional<std::uint16_t> imm;
    friend bool operator==(const Sop&, const Sop&) = default;
};
// The 16-bit immediate: branch offset in dwords, wait counts, message...
struct Sopp {
    std::uint16_t imm = 0;
    friend bool operator==(const Sopp&, const Sopp&) = default;
};
struct Smem {
    std::optional<Operand> data;
    Operand base;
    // Signed byte offset, added to `soffset`.
    std::int32_t offset = 0;
    Operand soffset;
    Cache cache;
    friend bool operator==(const Smem&, const Smem&) = default;
};
struct Vintrp {
    Operand dst;
    // The i/j VGPR, or for `v_interp_mov_f32` the parameter (0 p10, 1 p20,
    // 2 p0) as a Const.
    Operand src;
    Operand attr;
    friend bool operator==(const Vintrp&, const Vintrp&) = default;
};
struct Ds {
    std::optional<Operand> dst;
    std::optional<Operand> addr;
    std::vector<Operand> data;
    std::uint8_t offset0 = 0;
    std::uint8_t offset1 = 0;
    bool gds = false;
    friend bool operator==(const Ds&, const Ds&) = default;
};
// MUBUF, and MTBUF with `format` set.
struct Buffer {
    // Loaded, stored, or the atomic operand (and result with `glc`).
    std::optional<Operand> data;
    Operand addr;
    Operand rsrc;
    Operand soffset;
    std::uint16_t offset = 0;
    bool offen = false;
    bool idxen = false;
    std::optional<std::uint8_t> format;
    bool lds = false;
    bool tfe = false;
    Cache cache;
    friend bool operator==(const Buffer&, const Buffer&) = default;
};
struct Image {
    Operand data;
    // One range, or one VGPR per address with the NSA form.
    std::vector<Operand> addr;
    Operand rsrc;
    std::optional<Operand> sampler;
    std::uint8_t dmask = 0;
    std::uint8_t dim = 0;
    bool unorm = false;
    bool r128 = false;
    bool a16 = false;
    bool d16 = false;
    bool tfe = false;
    bool lwe = false;
    Cache cache;
    friend bool operator==(const Image&, const Image&) = default;
};
// FLAT, GLOBAL and SCRATCH.
struct Flat {
    std::optional<Operand> dst;
    std::optional<Operand> addr;
    std::optional<Operand> data;
    std::optional<Operand> saddr;
    std::int16_t offset = 0;
    bool lds = false;
    Cache cache;
    friend bool operator==(const Flat&, const Flat&) = default;
};
struct Exp {
    std::uint8_t target = 0;
    // Per channel; nothing when disabled.
    std::array<std::optional<Operand>, 4> src;
    bool compr = false;
    bool done = false;
    bool vm = false;
    friend bool operator==(const Exp&, const Exp&) = default;
};

} // namespace fields

// The Rust enum `Fields`.
using Fields = std::variant<fields::Sop, fields::Sopp, fields::Smem, Valu, fields::Vintrp, fields::Ds, fields::Buffer,
                            fields::Image, fields::Flat, fields::Exp>;
// `{:?}`.
std::string debug(const Fields& f);

struct Instruction {
    // Byte offset in the program.
    std::size_t offset = 0;
    Encoding encoding = Encoding::Sop2;
    std::uint16_t opcode = 0;
    // Every dword of the instruction, including literals and extra dwords.
    std::vector<std::uint32_t> words;

    // AMD's name for the opcode, if it is in our table.
    std::optional<std::string_view> name() const;
    // `name()` or "".
    std::string_view name_or_empty() const;
    // Decodes the operand fields. `wave64` sizes lane masks.
    Fields fields(bool wave64) const;
    // The instruction in SP3 syntax, e.g. `v_add_f32 v1, 0.5, v8`. Branch
    // targets are written `label_<byte offset>`.
    std::string text(bool wave64) const;
    // `{:?}`.
    std::string debug() const;

    friend bool operator==(const Instruction&, const Instruction&) = default;
};

// AMD's name for an opcode of an encoding.
std::optional<std::string_view> name(Encoding encoding, std::uint16_t opcode);

// Decodes every instruction reachable from offset 0, sorted by offset.
Result<std::vector<Instruction>> decode(Bytes code);

// Where execution goes after an instruction.
struct Flow {
    enum class Kind : std::uint8_t {
        Next,
        // End of the program, or an indirect jump that is not a far jump.
        Stop,
        Jump,
        // Conditional: to the target or the next instruction.
        Branch,
    };
    Kind kind = Kind::Next;
    std::size_t target = 0;
    friend bool operator==(const Flow&, const Flow&) = default;
};

// Control flow after `inst`, resolving far jumps. `before(at)` returns the
// decoded instruction with the highest offset below `at`, if any.
Result<Flow> control(const Instruction& inst, std::size_t len,
                     const std::function<const Instruction*(std::size_t)>& before);

// LDS opcodes on two addresses (`ds_read2_b32`...), with offset0/offset1.
bool ds_pair(std::string_view name);

} // namespace larp::shader::gfx10
