// Instruction boundaries, encodings and opcode names (the Rust gfx10/mod.rs).
#include <algorithm>
#include <cstring>
#include <map>

#include "larp/shader/gfx10.hpp"
#include "opcodes.hpp"

namespace larp::shader::gfx10 {

namespace {

ShaderError isa(std::size_t offset, std::string_view reason) { return ShaderError::isa(offset, reason); }

std::optional<std::string_view> lookup(std::span<const opcodes::Op> table, std::uint16_t op) {
    auto it = std::lower_bound(table.begin(), table.end(), op,
                               [](const opcodes::Op& e, std::uint16_t o) { return e.opcode < o; });
    if (it != table.end() && it->opcode == op) {
        return it->name;
    }
    return std::nullopt;
}

bool one_of(std::string_view s, std::initializer_list<std::string_view> list) {
    return std::find(list.begin(), list.end(), s) != list.end();
}

// `next as i64 + delta`, if it is inside the code.
std::optional<std::size_t> inside(std::int64_t target, std::size_t len) {
    if (target < 0 || static_cast<std::uint64_t>(target) >= len) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(target);
}

Result<Flow> flow(const Instruction& inst, std::size_t next, std::size_t len) {
    auto target = [&]() -> Result<std::size_t> {
        std::int64_t delta = 4 * static_cast<std::int64_t>(static_cast<std::int16_t>(inst.words[0] & 0xFFFF));
        if (auto t = inside(static_cast<std::int64_t>(next) + delta, len)) {
            return *t;
        }
        return std::unexpected(isa(inst.offset, "branch target outside the code"));
    };
    std::string_view name = inst.name_or_empty();
    switch (inst.encoding) {
    case Encoding::Sopp:
        if (one_of(name, {"s_endpgm", "s_endpgm_saved", "s_endpgm_ordered_ps_done", "s_code_end"})) {
            return Flow{Flow::Kind::Stop};
        }
        if (name == "s_branch") {
            auto t = target();
            if (!t) {
                return std::unexpected(t.error());
            }
            return Flow{Flow::Kind::Jump, *t};
        }
        if (name.starts_with("s_cbranch_")) {
            auto t = target();
            if (!t) {
                return std::unexpected(t.error());
            }
            return Flow{Flow::Kind::Branch, *t};
        }
        break;
    case Encoding::Sopk:
        if (name == "s_call_b64") {
            auto t = target();
            if (!t) {
                return std::unexpected(t.error());
            }
            return Flow{Flow::Kind::Branch, *t};
        }
        break;
    case Encoding::Sop1:
        // Indirect jump; `decode` resolves the compiler's far-jump form.
        if (name == "s_setpc_b64") {
            return Flow{Flow::Kind::Stop};
        }
        break;
    default: break;
    }
    return Flow{Flow::Kind::Next};
}

// Resolves the far jump compilers emit beyond the reach of a branch offset:
// `s_getpc_b64 s[n:n+1]`, `s_add_u32|s_sub_u32 sn, sn, literal`, a carry into
// s(n+1), `s_setpc_b64 s[n:n+1]`, looking back over the straight-line run
// just decoded. Any other `s_setpc_b64` gives nothing.
Result<std::optional<std::size_t>> far_jump(const std::function<const Instruction*(std::size_t)>& before,
                                            const Instruction& setpc, std::size_t len) {
    std::uint32_t n = setpc.words[0] & 0xFF;
    std::optional<std::int64_t> delta;
    std::size_t at = setpc.offset;
    for (int k = 0; k < 4; ++k) {
        const Instruction* prev = before(at);
        if (!prev) {
            break;
        }
        if (prev->offset + 4 * prev->words.size() != at) {
            break;
        }
        std::uint32_t w = prev->words[0];
        std::uint32_t sdst = (w >> 16) & 0x7F, ssrc0 = w & 0xFF, ssrc1 = (w >> 8) & 0xFF;
        auto name = prev->name();
        if (prev->encoding == Encoding::Sop2 && name && (*name == "s_add_u32" || *name == "s_sub_u32") &&
            sdst == n && ssrc0 == n && ssrc1 == 0xFF && !delta) {
            // The low dword of a signed 64-bit offset: a backward jump adds a
            // negative one (its high dword is -1).
            std::int64_t literal = static_cast<std::int32_t>(prev->words[1]);
            delta = *name == "s_add_u32" ? literal : -literal;
        } else if (prev->encoding == Encoding::Sop1 && name && *name == "s_getpc_b64" && sdst == n) {
            if (!delta) {
                break;
            }
            // s_getpc_b64 yields the address of the instruction after it.
            if (auto t = inside(static_cast<std::int64_t>(prev->offset) + 4 + *delta, len)) {
                return std::optional<std::size_t>(*t);
            }
            return std::unexpected(isa(setpc.offset, "far jump target outside the code"));
        }
        at = prev->offset;
    }
    return std::optional<std::size_t>();
}

Result<Instruction> instruction(Bytes code, std::size_t offset) {
    auto word = [&](std::size_t i) -> Result<std::uint32_t> {
        std::size_t at = offset + 4 * i;
        if (at > code.size() || code.size() - at < 4) {
            return std::unexpected(isa(offset, "instruction runs past the end of the code"));
        }
        std::uint32_t v;
        std::memcpy(&v, code.data() + at, 4);
        return v;
    };
    auto w0 = word(0);
    if (!w0) {
        return std::unexpected(w0.error());
    }
    const std::uint32_t w = *w0;
    Encoding encoding;
    std::uint32_t opcode;
    std::size_t len;
    if (w >> 31 == 0) {
        std::uint32_t src0 = w & 0x1FF;
        // Literal constant, SDWA, DPP16, DPP8, DPP8 with fetch-inactive.
        std::size_t extra = (src0 == 0xFF || src0 == 0xF9 || src0 == 0xFA || src0 == 0xE9 || src0 == 0xEA) ? 1 : 0;
        std::uint32_t top = w >> 25;
        if (top == 0x3F) {
            opcode = (w >> 9) & 0xFF;
            // v_nop, v_pipeflush and v_clrexcp ignore SRC0.
            len = (opcode == 0x00 || opcode == 0x1b || opcode == 0x41) ? 1 : 1 + extra;
            encoding = Encoding::Vop1;
        } else if (top == 0x3E) {
            encoding = Encoding::Vopc, opcode = (w >> 17) & 0xFF, len = 1 + extra;
        } else {
            auto n = name(Encoding::Vop2, static_cast<std::uint16_t>(top));
            bool mk_ak = n && one_of(*n, {"v_madmk_f32", "v_madak_f32", "v_fmamk_f32", "v_fmaak_f32", "v_madmk_f16",
                                          "v_madak_f16", "v_fmamk_f16", "v_fmaak_f16"});
            encoding = Encoding::Vop2, opcode = top, len = 1 + std::max(extra, std::size_t{mk_ak});
        }
    } else if (w >> 30 == 0b10) {
        auto literal = [](std::initializer_list<std::uint32_t> srcs) {
            return 1 + (std::find(srcs.begin(), srcs.end(), 0xFFu) != srcs.end() ? 1u : 0u);
        };
        std::uint32_t top = w >> 23;
        if (top == 0x17D) {
            encoding = Encoding::Sop1, opcode = (w >> 8) & 0xFF, len = literal({w & 0xFF});
        } else if (top == 0x17E) {
            encoding = Encoding::Sopc, opcode = (w >> 16) & 0x7F, len = literal({w & 0xFF, (w >> 8) & 0xFF});
        } else if (top == 0x17F) {
            encoding = Encoding::Sopp, opcode = (w >> 16) & 0x7F, len = 1;
        } else if (w >> 28 == 0b1011) {
            std::uint32_t op = (w >> 23) & 0x1F;
            bool imm32 = name(Encoding::Sopk, static_cast<std::uint16_t>(op)) == "s_setreg_imm32_b32";
            encoding = Encoding::Sopk, opcode = op, len = 1 + (imm32 ? 1 : 0);
        } else {
            encoding = Encoding::Sop2, opcode = (w >> 23) & 0x7F, len = literal({w & 0xFF, (w >> 8) & 0xFF});
        }
    } else {
        auto vop3 = [](std::uint32_t w1) -> std::size_t {
            bool lit = (w1 & 0x1FF) == 0xFF || ((w1 >> 9) & 0x1FF) == 0xFF || ((w1 >> 18) & 0x1FF) == 0xFF;
            return 2 + (lit ? 1 : 0);
        };
        switch (w >> 26) {
        case 0x32: encoding = Encoding::Vintrp, opcode = (w >> 16) & 0x3, len = 1; break;
        case 0x33:
        case 0x35: {
            auto w1 = word(1);
            if (!w1) {
                return std::unexpected(w1.error());
            }
            if (w >> 26 == 0x33) {
                encoding = Encoding::Vop3p, opcode = (w >> 16) & 0x7F;
            } else {
                encoding = Encoding::Vop3, opcode = (w >> 16) & 0x3FF;
            }
            len = vop3(*w1);
            break;
        }
        case 0x36: encoding = Encoding::Ds, opcode = (w >> 18) & 0xFF, len = 2; break;
        case 0x37:
            switch ((w >> 14) & 3) {
            case 0: encoding = Encoding::Flat; break;
            case 1: encoding = Encoding::Scratch; break;
            case 2: encoding = Encoding::Global; break;
            default: return std::unexpected(isa(offset, "reserved FLAT segment"));
            }
            opcode = (w >> 18) & 0x7F, len = 2;
            break;
        case 0x38: encoding = Encoding::Mubuf, opcode = ((w >> 18) & 0x7F) | ((w >> 25 & 1) << 7), len = 2; break;
        case 0x3A: {
            auto w1 = word(1);
            if (!w1) {
                return std::unexpected(w1.error());
            }
            encoding = Encoding::Mtbuf, opcode = ((w >> 16) & 0x7) | ((*w1 >> 21 & 1) << 3), len = 2;
            break;
        }
        // Bits 2:1 count extra dwords of non-sequential address registers.
        case 0x3C:
            encoding = Encoding::Mimg, opcode = ((w >> 18) & 0x7F) | ((w & 1) << 7), len = 2 + ((w >> 1) & 3);
            break;
        case 0x3D: encoding = Encoding::Smem, opcode = (w >> 18) & 0xFF, len = 2; break;
        case 0x3E: encoding = Encoding::Exp, opcode = 0, len = 2; break;
        default: return std::unexpected(isa(offset, "unknown encoding"));
        }
    }
    Instruction inst;
    inst.offset = offset;
    inst.encoding = encoding;
    inst.opcode = static_cast<std::uint16_t>(opcode);
    inst.words.reserve(len);
    for (std::size_t i = 0; i < len; ++i) {
        auto v = word(i);
        if (!v) {
            return std::unexpected(v.error());
        }
        inst.words.push_back(*v);
    }
    return inst;
}

} // namespace

std::string_view debug(Encoding e) {
    static constexpr std::string_view NAMES[] = {
        "Sop2", "Sopk", "Sop1", "Sopc", "Sopp", "Smem", "Vop2", "Vop1",  "Vopc", "Vop3",
        "Vop3p", "Vintrp", "Ds", "Mubuf", "Mtbuf", "Mimg", "Exp", "Flat", "Global", "Scratch",
    };
    return NAMES[static_cast<std::size_t>(e)];
}

std::optional<std::string_view> name(Encoding encoding, std::uint16_t opcode) {
    namespace t = opcodes;
    switch (encoding) {
    case Encoding::Sop2: return lookup(t::SOP2, opcode);
    case Encoding::Sopk: return lookup(t::SOPK, opcode);
    case Encoding::Sop1: return lookup(t::SOP1, opcode);
    case Encoding::Sopc: return lookup(t::SOPC, opcode);
    case Encoding::Sopp: return lookup(t::SOPP, opcode);
    case Encoding::Smem: return lookup(t::SMEM, opcode);
    case Encoding::Vop2: return lookup(t::VOP2, opcode);
    case Encoding::Vop1: return lookup(t::VOP1, opcode);
    case Encoding::Vopc: return lookup(t::VOPC, opcode);
    // VOP3 also encodes the VOPC, VOP2 and VOP1 opcodes at fixed bases.
    case Encoding::Vop3:
        if (opcode < 0x100) {
            return lookup(t::VOPC, opcode);
        }
        if (opcode < 0x140) {
            return lookup(t::VOP2, static_cast<std::uint16_t>(opcode - 0x100));
        }
        if (opcode >= 0x180 && opcode < 0x200) {
            return lookup(t::VOP1, static_cast<std::uint16_t>(opcode - 0x180));
        }
        return lookup(t::VOP3, opcode);
    case Encoding::Vop3p: return lookup(t::VOP3P, opcode);
    case Encoding::Vintrp: return lookup(t::VINTRP, opcode);
    case Encoding::Ds: return lookup(t::DS, opcode);
    case Encoding::Mubuf: return lookup(t::MUBUF, opcode);
    case Encoding::Mtbuf: return lookup(t::MTBUF, opcode);
    case Encoding::Mimg: return lookup(t::MIMG, opcode);
    case Encoding::Exp: return std::string_view("exp");
    case Encoding::Flat: return lookup(t::FLAT, opcode);
    case Encoding::Global: return lookup(t::GLOBAL, opcode);
    case Encoding::Scratch: return lookup(t::SCRATCH, opcode);
    }
    return std::nullopt;
}

std::optional<std::string_view> Instruction::name() const { return gfx10::name(encoding, opcode); }

std::string_view Instruction::name_or_empty() const { return name().value_or(""); }

Result<Flow> control(const Instruction& inst, std::size_t len,
                     const std::function<const Instruction*(std::size_t)>& before) {
    auto f = flow(inst, inst.offset + 4 * inst.words.size(), len);
    if (!f) {
        return f;
    }
    if (f->kind == Flow::Kind::Stop && inst.name() == "s_setpc_b64") {
        auto far = far_jump(before, inst, len);
        if (!far) {
            return std::unexpected(far.error());
        }
        return *far ? Flow{Flow::Kind::Jump, **far} : Flow{Flow::Kind::Stop};
    }
    return f;
}

Result<std::vector<Instruction>> decode(Bytes code) {
    if (code.size() % 4 != 0) {
        return std::unexpected(isa(code.size(), "code size is not a multiple of 4"));
    }
    std::map<std::size_t, Instruction> found;
    std::vector<std::size_t> pending{0};
    auto before = [&](std::size_t at) -> const Instruction* {
        auto it = found.lower_bound(at);
        if (it == found.begin()) {
            return nullptr;
        }
        return &std::prev(it)->second;
    };
    while (!pending.empty()) {
        std::size_t offset = pending.back();
        pending.pop_back();
        while (!found.contains(offset)) {
            auto inst = instruction(code, offset);
            if (!inst) {
                return std::unexpected(inst.error());
            }
            std::size_t next = offset + 4 * inst->words.size();
            auto f = control(*inst, code.size(), before);
            if (!f) {
                return std::unexpected(f.error());
            }
            found.emplace(offset, std::move(*inst));
            if (f->kind == Flow::Kind::Next) {
                offset = next;
            } else if (f->kind == Flow::Kind::Stop) {
                break;
            } else if (f->kind == Flow::Kind::Jump) {
                offset = f->target;
            } else {
                pending.push_back(f->target);
                offset = next;
            }
        }
    }
    std::vector<Instruction> list;
    list.reserve(found.size());
    for (auto& [_, inst] : found) {
        list.push_back(std::move(inst));
    }
    for (std::size_t i = 0; i + 1 < list.size(); ++i) {
        if (list[i].offset + 4 * list[i].words.size() > list[i + 1].offset) {
            return std::unexpected(isa(list[i + 1].offset, "a branch lands inside an instruction"));
        }
    }
    return list;
}

} // namespace larp::shader::gfx10
