// Instruction text in AMD's SP3 assembly syntax (the Rust gfx10/sp3.rs), and
// the `{:?}` forms of the decoded types.
#include <format>

#include "larp/core/rust.hpp"
#include "larp/shader/gfx10.hpp"

namespace larp::shader::gfx10 {

namespace {

using core::rust::debug_str;

std::string scalar_name(std::uint8_t code) {
    if (code <= 105) {
        return std::format("s{}", code);
    }
    switch (code) {
    case 106: return "vcc_lo";
    case 107: return "vcc_hi";
    case 124: return "m0";
    case 125: return "null";
    case 126: return "exec_lo";
    default: break;
    }
    if (code >= 108 && code <= 123) {
        return std::format("ttmp{}", code - 108);
    }
    return "exec_hi";
}

std::string const_name(std::uint8_t code) {
    if (code >= 128 && code <= 192) {
        return std::to_string(int(code) - 128);
    }
    if (code >= 193 && code <= 208) {
        return std::to_string(192 - int(code));
    }
    switch (code) {
    case 240: return "0.5";
    case 241: return "-0.5";
    case 242: return "1.0";
    case 243: return "-1.0";
    case 244: return "2.0";
    case 245: return "-2.0";
    case 246: return "4.0";
    case 247: return "-4.0";
    case 248: return "0.15915494";
    case 235: return "src_shared_base";
    case 236: return "src_shared_limit";
    case 237: return "src_private_base";
    case 238: return "src_private_limit";
    case 239: return "src_pops_exiting_wave_id";
    case 251: return "src_vccz";
    case 252: return "src_execz";
    case 253: return "src_scc";
    case 254: return "src_lds_direct";
    default: return std::format("<src {}>", code);
    }
}

std::string join(const std::vector<std::string>& ops, std::string_view sep = ", ") {
    std::string out;
    for (std::size_t i = 0; i < ops.size(); ++i) {
        if (i) {
            out += sep;
        }
        out += ops[i];
    }
    return out;
}

// Rust's `{:04X}` of an i64: two's complement for a negative one.
std::string label(const Instruction& inst, std::uint16_t imm) {
    std::int64_t target = static_cast<std::int64_t>(inst.offset) + 4 * static_cast<std::int64_t>(inst.words.size()) +
                          4 * static_cast<std::int64_t>(static_cast<std::int16_t>(imm));
    return std::format("label_{:04X}", static_cast<std::uint64_t>(target));
}

std::string hwreg(std::uint16_t imm) {
    unsigned id = imm & 0x3F, offset = imm >> 6 & 0x1F, size = (imm >> 11 & 0x1F) + 1;
    std::string name;
    switch (id) {
    case 1: name = "HW_REG_MODE"; break;
    case 20: name = "HW_REG_SHADER_FLAT_SCRATCH_LO"; break;
    case 21: name = "HW_REG_SHADER_FLAT_SCRATCH_HI"; break;
    case 25: name = "HW_REG_POPS_PACKER"; break;
    default: name = std::to_string(id);
    }
    if (offset == 0 && size == 32) {
        return std::format("hwreg({})", name);
    }
    return std::format("hwreg({}, {}, {})", name, offset, size);
}

std::string waitcnt(std::uint16_t imm) {
    unsigned vm = (imm & 0xF) | (imm >> 14) << 4;
    unsigned exp = imm >> 4 & 7;
    unsigned lgkm = imm >> 8 & 0x3F;
    std::vector<std::string> parts;
    if (vm != 0x3F) {
        parts.push_back(std::format("vmcnt({})", vm));
    }
    if (exp != 7) {
        parts.push_back(std::format("expcnt({})", exp));
    }
    if (lgkm != 0x3F) {
        parts.push_back(std::format("lgkmcnt({})", lgkm));
    }
    if (parts.empty() || parts.size() == 3) {
        return std::format("0x{:04x}", imm);
    }
    return join(parts, " & ");
}

std::string sendmsg(std::uint16_t imm) {
    unsigned msg = imm & 0xF, op = imm >> 4 & 7, stream = imm >> 8 & 3;
    std::string msg_name;
    switch (msg) {
    case 2: msg_name = "MSG_GS"; break;
    case 3: msg_name = "MSG_GS_DONE"; break;
    case 7: msg_name = "MSG_ORDERED_PS_DONE"; break;
    case 9: msg_name = "MSG_GS_ALLOC_REQ"; break;
    default: msg_name = std::to_string(msg);
    }
    static constexpr const char* OPS[] = {"GS_OP_NOP", "GS_OP_CUT", "GS_OP_EMIT", "GS_OP_EMIT_CUT"};
    std::string op_name = op < 4 ? OPS[op] : std::to_string(op);
    if (msg == 3 && op == 0) {
        return std::format("sendmsg({}, {})", msg_name, op_name);
    }
    return std::format("sendmsg({}, {}, {})", msg_name, op_name, stream);
}

std::string buffer_format(std::uint8_t format) {
    static constexpr const char* NAMES[78] = {
        "INVALID", "8_UNORM", "8_SNORM", "8_USCALED", "8_SSCALED", "8_UINT", "8_SINT", "16_UNORM", "16_SNORM",
        "16_USCALED", "16_SSCALED", "16_UINT", "16_SINT", "16_FLOAT", "8_8_UNORM", "8_8_SNORM", "8_8_USCALED",
        "8_8_SSCALED", "8_8_UINT", "8_8_SINT", "32_UINT", "32_SINT", "32_FLOAT", "16_16_UNORM", "16_16_SNORM",
        "16_16_USCALED", "16_16_SSCALED", "16_16_UINT", "16_16_SINT", "16_16_FLOAT", "10_11_11_UNORM",
        "10_11_11_SNORM", "10_11_11_USCALED", "10_11_11_SSCALED", "10_11_11_UINT", "10_11_11_SINT",
        "10_11_11_FLOAT", "11_11_10_UNORM", "11_11_10_SNORM", "11_11_10_USCALED", "11_11_10_SSCALED",
        "11_11_10_UINT", "11_11_10_SINT", "11_11_10_FLOAT", "10_10_10_2_UNORM", "10_10_10_2_SNORM",
        "10_10_10_2_USCALED", "10_10_10_2_SSCALED", "10_10_10_2_UINT", "10_10_10_2_SINT", "2_10_10_10_UNORM",
        "2_10_10_10_SNORM", "2_10_10_10_USCALED", "2_10_10_10_SSCALED", "2_10_10_10_UINT", "2_10_10_10_SINT",
        "8_8_8_8_UNORM", "8_8_8_8_SNORM", "8_8_8_8_USCALED", "8_8_8_8_SSCALED", "8_8_8_8_UINT", "8_8_8_8_SINT",
        "32_32_UINT", "32_32_SINT", "32_32_FLOAT", "16_16_16_16_UNORM", "16_16_16_16_SNORM", "16_16_16_16_USCALED",
        "16_16_16_16_SSCALED", "16_16_16_16_UINT", "16_16_16_16_SINT", "16_16_16_16_FLOAT", "32_32_32_UINT",
        "32_32_32_SINT", "32_32_32_FLOAT", "32_32_32_32_UINT", "32_32_32_32_SINT", "32_32_32_32_FLOAT",
    };
    return format < 78 ? std::format("BUF_FMT_{}", NAMES[format]) : std::to_string(format);
}

// Cache flags; images write `dlc` first.
void flags(std::string& out, const Cache& cache, bool dlc_first) {
    if (dlc_first && cache.dlc) {
        out += " dlc";
    }
    if (cache.glc) {
        out += " glc";
    }
    if (cache.slc) {
        out += " slc";
    }
    if (!dlc_first && cache.dlc) {
        out += " dlc";
    }
    if (out.starts_with(' ')) {
        out.erase(0, 1);
    }
}

std::string valu(std::string_view name, const Valu& v, Encoding encoding) {
    auto bit = [](std::uint8_t mask, std::size_t i) { return (mask >> i & 1) != 0; };
    bool mix = name.starts_with("v_fma_mix");
    auto src = [&](std::size_t i) {
        std::string s = v.src[i].to_string();
        if (v.sdwa && bit(v.sdwa->sext, i)) {
            s = std::format("sext({})", s);
        }
        if (encoding == Encoding::Vop3p) {
            if (mix) {
                if (bit(v.opsel_hi, i)) {
                    s = std::format("{}({})", bit(v.opsel, i) ? "sel_hi" : "sel_lo", s);
                }
                if (bit(v.neg_hi, i)) {
                    s = std::format("abs({})", s);
                }
                if (bit(v.neg, i)) {
                    s = "-" + s;
                }
            } else {
                if (bit(v.neg, i) && bit(v.neg_hi, i)) {
                    s = "-" + s;
                }
                bool lo = bit(v.opsel, i), hi = bit(v.opsel_hi, i);
                if (!lo && !hi) {
                    s = std::format("sel_lo({})", s);
                } else if (lo && hi) {
                    s = std::format("sel_hi({})", s);
                } else if (lo && !hi) {
                    s = std::format("sel_hi_lo({})", s);
                }
            }
        } else {
            if (bit(v.abs, i)) {
                s = std::format("abs({})", s);
            }
            if (bit(v.neg, i)) {
                s = "-" + s;
            }
            // v_permlane*: the opsel bits are fi and bound_ctrl.
            if (bit(v.opsel, i) && !name.starts_with("v_permlane")) {
                s = std::format("sel_hi({})", s);
            }
        }
        return s;
    };
    std::vector<std::string> ops;
    if (v.dst) {
        ops.push_back(v.dst->to_string());
    }
    if (v.carry) {
        ops.push_back(v.carry->to_string());
    }
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < v.src.size(); ++i) {
        order.push_back(i);
    }
    if (name.starts_with("v_interp_") && order.size() > 1) {
        // dst, i/j, attribute, then the p1 result for p2.
        std::swap(order[0], order[1]);
    }
    for (std::size_t i : order) {
        ops.push_back(src(i));
    }
    std::string out = join(ops);
    auto suffix = [&](std::string_view s) {
        out += ' ';
        out += s;
    };
    if (!v.src.empty() && v.src[0].kind == Operand::Kind::Attr && v.src[0].high) {
        suffix("high");
    }
    static constexpr std::string_view OMOD[] = {"", "mul:2", "mul:4", "div:2"};
    std::string_view omod = OMOD[v.omod & 3];
    if (name.starts_with("v_permlane")) {
        if (v.opsel & 1) {
            suffix("fi:1");
        }
        if (v.opsel & 2) {
            suffix("bound_ctrl:1");
        }
    }
    if (v.sdwa) {
        const Sdwa& sdwa = *v.sdwa;
        if (v.clamp) {
            suffix("clamp");
        }
        if (!omod.empty()) {
            suffix(omod);
        }
        static constexpr std::string_view SEL[] = {"BYTE_0", "BYTE_1", "BYTE_2", "BYTE_3",
                                                   "WORD_0", "WORD_1", "DWORD",  "?"};
        if (sdwa.dst_sel != 6) {
            suffix(std::format("dst_sel:{}", SEL[sdwa.dst_sel & 7]));
        }
        if (sdwa.dst_unused != 0) {
            static constexpr std::string_view UNUSED[] = {"UNUSED_PAD", "UNUSED_SEXT", "UNUSED_PRESERVE", "?"};
            suffix(std::format("dst_unused:{}", UNUSED[sdwa.dst_unused & 3]));
        }
        for (std::size_t i = 0; i < 2; ++i) {
            if (sdwa.src_sel[i] != 6) {
                suffix(std::format("src{}_sel:{}", i, SEL[sdwa.src_sel[i] & 7]));
            }
        }
    } else {
        if (!omod.empty()) {
            suffix(omod);
        }
        if (v.clamp) {
            suffix("clamp");
        }
    }
    if (v.dpp && v.dpp->kind == Dpp::Kind::Row) {
        const Dpp& d = *v.dpp;
        unsigned ctrl = d.ctrl;
        std::string text;
        if (ctrl <= 0x0FF) {
            text = std::format("quad_perm:[{},{},{},{}]", ctrl & 3, ctrl >> 2 & 3, ctrl >> 4 & 3, ctrl >> 6 & 3);
        } else if (ctrl >= 0x101 && ctrl <= 0x10F) {
            text = std::format("row_shl:{}", ctrl & 0xF);
        } else if (ctrl >= 0x111 && ctrl <= 0x11F) {
            text = std::format("row_shr:{}", ctrl & 0xF);
        } else if (ctrl >= 0x121 && ctrl <= 0x12F) {
            text = std::format("row_ror:{}", ctrl & 0xF);
        } else if (ctrl == 0x140) {
            text = "row_mirror";
        } else if (ctrl == 0x141) {
            text = "row_half_mirror";
        } else if (ctrl >= 0x150 && ctrl <= 0x15F) {
            text = std::format("row_share:{}", ctrl & 0xF);
        } else if (ctrl >= 0x160 && ctrl <= 0x16F) {
            text = std::format("row_xmask:{}", ctrl & 0xF);
        } else {
            text = std::format("dpp_ctrl:0x{:x}", ctrl);
        }
        suffix(text);
        if (d.row_mask != 0xF) {
            suffix(std::format("row_mask:0x{:x}", d.row_mask));
        }
        if (d.bank_mask != 0xF) {
            suffix(std::format("bank_mask:0x{:x}", d.bank_mask));
        }
        if (d.bound_ctrl) {
            suffix("bound_ctrl:1");
        }
        if (d.fi) {
            suffix("fi:1");
        }
    } else if (v.dpp) {
        std::vector<std::string> lanes;
        for (unsigned i = 0; i < 8; ++i) {
            lanes.push_back(std::to_string(v.dpp->sel >> (3 * i) & 7));
        }
        suffix(std::format("dpp8:[{}]", join(lanes, ",")));
        if (v.dpp->fi) {
            suffix("fi:1");
        }
    }
    return out;
}

template <class... F>
struct overload : F... {
    using F::operator()...;
};

std::string operands(const Instruction& inst, std::string_view name, const Fields& fields) {
    return std::visit(
        overload{
            [&](const fields::Sop& f) -> std::string {
                std::vector<std::string> list;
                if (f.dst) {
                    list.push_back(f.dst->to_string());
                }
                for (const Operand& o : f.src) {
                    list.push_back(o.to_string());
                }
                std::string regs = join(list);
                if (!f.imm) {
                    return regs;
                }
                std::uint16_t imm = *f.imm;
                if (name == "s_getreg_b32") {
                    return std::format("{}, {}", regs, hwreg(imm));
                }
                if (name == "s_setreg_b32" || name == "s_setreg_imm32_b32") {
                    return std::format("{}, {}", hwreg(imm), regs);
                }
                if (name == "s_call_b64") {
                    return std::format("{}, {}", regs, label(inst, imm));
                }
                if (regs.empty()) {
                    return std::format("0x{:04x}", imm);
                }
                return std::format("{}, 0x{:04x}", regs, imm);
            },
            [&](const fields::Sopp& f) -> std::string {
                if (name == "s_endpgm" || name == "s_barrier" || name == "s_code_end" || name == "s_endpgm_saved" ||
                    name == "s_endpgm_ordered_ps_done" || name == "s_wakeup" || name == "s_icache_inv" ||
                    name == "s_ttracedata") {
                    return "";
                }
                if (name == "s_branch" || name.starts_with("s_cbranch_")) {
                    return label(inst, f.imm);
                }
                if (name == "s_waitcnt") {
                    return waitcnt(f.imm);
                }
                if (name == "s_sendmsg" || name == "s_sendmsghalt") {
                    return sendmsg(f.imm);
                }
                return std::format("0x{:04x}", f.imm);
            },
            [&](const fields::Smem& f) -> std::string {
                std::string out;
                if (f.data) {
                    bool null = f.soffset.kind == Operand::Kind::Scalar && f.soffset.code == NULL_CODE;
                    std::string off;
                    if (null && f.offset == 0) {
                        off = f.soffset.to_string();
                    } else if (null) {
                        off = std::format("0x{:06x}", f.offset & 0x1F'FFFF);
                    } else if (f.offset == 0) {
                        off = f.soffset.to_string();
                    } else {
                        off = std::format("{} offset:0x{:06x}", f.soffset.to_string(), f.offset & 0x1F'FFFF);
                    }
                    out = std::format("{}, {}, {}", f.data->to_string(), f.base.to_string(), off);
                }
                flags(out, f.cache, false);
                return out;
            },
            [&](const Valu& v) -> std::string { return valu(name, v, inst.encoding); },
            [&](const fields::Vintrp& f) -> std::string {
                std::string src;
                if (name == "v_interp_mov_f32" && f.src.kind == Operand::Kind::Const) {
                    static constexpr const char* P[] = {"p10", "p20", "p0"};
                    src = f.src.code < 3 ? P[f.src.code] : "p?";
                } else {
                    src = f.src.to_string();
                }
                return std::format("{}, {}, {}", f.dst.to_string(), src, f.attr.to_string());
            },
            [&](const fields::Ds& f) -> std::string {
                std::vector<std::string> list;
                if (f.dst) {
                    list.push_back(f.dst->to_string());
                }
                if (f.addr) {
                    list.push_back(f.addr->to_string());
                }
                for (const Operand& o : f.data) {
                    list.push_back(o.to_string());
                }
                std::string out = join(list);
                if (ds_pair(name)) {
                    if (f.offset0 != 0) {
                        out += std::format(" offset0:{}", f.offset0);
                    }
                    if (f.offset1 != 0) {
                        out += std::format(" offset1:{}", f.offset1);
                    }
                } else {
                    unsigned offset = unsigned(f.offset1) << 8 | f.offset0;
                    if (offset != 0) {
                        out += std::format(" offset:{}", offset);
                    }
                }
                if (f.gds) {
                    out += " gds";
                }
                return out;
            },
            [&](const fields::Buffer& f) -> std::string {
                std::string out;
                if (f.data) {
                    out = std::format("{}, {}, {}, {}", f.data->to_string(), f.addr.to_string(), f.rsrc.to_string(),
                                      f.soffset.to_string());
                    if (f.idxen) {
                        out += " idxen";
                    }
                    if (f.offen) {
                        out += " offen";
                    }
                    if (f.offset != 0) {
                        out += std::format(" offset:{}", f.offset);
                    }
                    if (f.format) {
                        out += std::format(" format:[{}]", buffer_format(*f.format));
                    }
                }
                flags(out, f.cache, false);
                if (f.lds) {
                    out += " lds";
                }
                if (f.tfe) {
                    out += " tfe";
                }
                return out;
            },
            [&](const fields::Image& f) -> std::string {
                std::string addr;
                if (f.addr.size() == 1) {
                    addr = f.addr[0].to_string();
                } else {
                    std::vector<std::string> many;
                    for (const Operand& o : f.addr) {
                        many.push_back(o.to_string());
                    }
                    addr = std::format("[{}]", join(many, ","));
                }
                std::vector<std::string> list{f.data.to_string(), addr, f.rsrc.to_string()};
                if (f.sampler) {
                    list.push_back(f.sampler->to_string());
                }
                std::string out = join(list);
                if (f.dmask != 1) {
                    out += std::format(" dmask:0x{:x}", f.dmask);
                }
                static constexpr const char* DIMS[] = {"1D",       "2D",       "3D",      "CUBE",
                                                       "1D_ARRAY", "2D_ARRAY", "2D_MSAA", "2D_MSAA_ARRAY"};
                out += std::format(" dim:SQ_RSRC_IMG_{}", DIMS[f.dim & 7]);
                if (f.r128) {
                    out += " r128";
                }
                if (f.unorm) {
                    out += " unorm";
                }
                flags(out, f.cache, true);
                if (f.a16) {
                    out += " a16";
                }
                if (f.d16) {
                    out += " d16";
                }
                if (f.tfe) {
                    out += " tfe";
                }
                if (f.lwe) {
                    out += " lwe";
                }
                return out;
            },
            [&](const fields::Flat& f) -> std::string {
                std::vector<std::string> list;
                if (f.dst) {
                    list.push_back(f.dst->to_string());
                }
                list.push_back(f.addr ? f.addr->to_string() : "off");
                if (f.data) {
                    list.push_back(f.data->to_string());
                }
                if (f.saddr) {
                    list.push_back(f.saddr->to_string());
                }
                std::string out = join(list);
                if (f.offset != 0) {
                    out += std::format(" inst_offset:{}", f.offset);
                }
                flags(out, f.cache, false);
                if (f.lds) {
                    out += " lds";
                }
                return out;
            },
            [&](const fields::Exp& f) -> std::string {
                unsigned t = f.target;
                std::string target;
                if (t <= 7) {
                    target = std::format("mrt{}", t);
                } else if (t == 8) {
                    target = "mrtz";
                } else if (t == 9) {
                    target = "null";
                } else if (t >= 12 && t <= 15) {
                    target = std::format("pos{}", t - 12);
                } else if (t == 20) {
                    target = "prim";
                } else if (t >= 32 && t <= 63) {
                    target = std::format("param{}", t - 32);
                } else {
                    target = std::format("<target {}>", t);
                }
                std::vector<std::string> list{target};
                for (const auto& s : f.src) {
                    list.push_back(s ? s->to_string() : "off");
                }
                std::string out = join(list);
                if (f.done) {
                    out += " done";
                }
                if (f.compr) {
                    out += " compr";
                }
                if (f.vm) {
                    out += " vm";
                }
                return out;
            },
        },
        fields);
}

std::string opt(const std::optional<Operand>& o) { return o ? std::format("Some({})", o->debug()) : "None"; }

std::string list(const std::vector<Operand>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) {
        out += (i ? ", " : "") + v[i].debug();
    }
    return out + "]";
}

} // namespace

std::string Operand::to_string() const {
    switch (kind) {
    case Kind::Scalar:
        if (dwords == 1) {
            return scalar_name(code);
        }
        if (code == 106 && dwords == 2) {
            return "vcc";
        }
        if (code == 126 && dwords == 2) {
            return "exec";
        }
        if (code < 106) {
            return std::format("s[{}:{}]", code, static_cast<std::uint8_t>(code + dwords - 1));
        }
        if (code >= 108 && code < 124) {
            return std::format("ttmp[{}:{}]", code - 108, static_cast<std::uint8_t>(code - 108 + dwords - 1));
        }
        return scalar_name(code);
    case Kind::Vector:
        if (dwords == 1) {
            return std::format("v{}", code);
        }
        return std::format("v[{}:{}]", code, static_cast<std::uint32_t>(std::uint32_t{code} + dwords - 1));
    case Kind::Const: return const_name(code);
    case Kind::Literal: return std::format("lit(0x{:08x})", value);
    case Kind::Attr: return std::format("attr{}.{}", code, "xyzw"[chan & 3]);
    }
    return {};
}

std::string Operand::debug() const {
    switch (kind) {
    case Kind::Scalar: return std::format("Scalar {{ code: {}, dwords: {} }}", code, dwords);
    case Kind::Vector: return std::format("Vector {{ reg: {}, dwords: {} }}", code, dwords);
    case Kind::Const: return std::format("Const({})", code);
    case Kind::Literal: return std::format("Literal({})", value);
    case Kind::Attr: return std::format("Attr {{ index: {}, chan: {}, high: {} }}", code, chan, high);
    }
    return {};
}

std::string Cache::debug() const {
    return std::format("Cache {{ glc: {}, slc: {}, dlc: {} }}", glc, slc, dlc);
}

std::string Sdwa::debug() const {
    return std::format("Sdwa {{ dst_sel: {}, dst_unused: {}, src_sel: [{}, {}], sext: {} }}", dst_sel, dst_unused,
                       src_sel[0], src_sel[1], sext);
}

std::string Dpp::debug() const {
    if (kind == Kind::Row) {
        return std::format("Row {{ ctrl: {}, row_mask: {}, bank_mask: {}, bound_ctrl: {}, fi: {} }}", ctrl, row_mask,
                           bank_mask, bound_ctrl, fi);
    }
    return std::format("Lanes {{ sel: {}, fi: {} }}", sel, fi);
}

std::string Valu::debug() const {
    return std::format("Valu {{ dst: {}, carry: {}, src: {}, neg: {}, abs: {}, neg_hi: {}, opsel: {}, opsel_hi: {}, "
                       "clamp: {}, omod: {}, sdwa: {}, dpp: {} }}",
                       opt(dst), opt(carry), list(src), neg, abs, neg_hi, opsel, opsel_hi, clamp, omod,
                       sdwa ? std::format("Some({})", sdwa->debug()) : "None",
                       dpp ? std::format("Some({})", dpp->debug()) : "None");
}

std::string debug(const Fields& fields) {
    return std::visit(
        overload{
            [](const fields::Sop& f) {
                return std::format("Sop {{ dst: {}, src: {}, imm: {} }}", opt(f.dst), list(f.src),
                                   f.imm ? std::format("Some({})", *f.imm) : "None");
            },
            [](const fields::Sopp& f) { return std::format("Sopp {{ imm: {} }}", f.imm); },
            [](const fields::Smem& f) {
                return std::format("Smem {{ data: {}, base: {}, offset: {}, soffset: {}, cache: {} }}", opt(f.data),
                                   f.base.debug(), f.offset, f.soffset.debug(), f.cache.debug());
            },
            [](const Valu& v) { return std::format("Valu({})", v.debug()); },
            [](const fields::Vintrp& f) {
                return std::format("Vintrp {{ dst: {}, src: {}, attr: {} }}", f.dst.debug(), f.src.debug(),
                                   f.attr.debug());
            },
            [](const fields::Ds& f) {
                return std::format("Ds {{ dst: {}, addr: {}, data: {}, offset0: {}, offset1: {}, gds: {} }}",
                                   opt(f.dst), opt(f.addr), list(f.data), f.offset0, f.offset1, f.gds);
            },
            [](const fields::Buffer& f) {
                return std::format("Buffer {{ data: {}, addr: {}, rsrc: {}, soffset: {}, offset: {}, offen: {}, "
                                   "idxen: {}, format: {}, lds: {}, tfe: {}, cache: {} }}",
                                   opt(f.data), f.addr.debug(), f.rsrc.debug(), f.soffset.debug(), f.offset, f.offen,
                                   f.idxen, f.format ? std::format("Some({})", *f.format) : "None", f.lds, f.tfe,
                                   f.cache.debug());
            },
            [](const fields::Image& f) {
                return std::format("Image {{ data: {}, addr: {}, rsrc: {}, sampler: {}, dmask: {}, dim: {}, "
                                   "unorm: {}, r128: {}, a16: {}, d16: {}, tfe: {}, lwe: {}, cache: {} }}",
                                   f.data.debug(), list(f.addr), f.rsrc.debug(), opt(f.sampler), f.dmask, f.dim,
                                   f.unorm, f.r128, f.a16, f.d16, f.tfe, f.lwe, f.cache.debug());
            },
            [](const fields::Flat& f) {
                return std::format("Flat {{ dst: {}, addr: {}, data: {}, saddr: {}, offset: {}, lds: {}, cache: {} }}",
                                   opt(f.dst), opt(f.addr), opt(f.data), opt(f.saddr), f.offset, f.lds,
                                   f.cache.debug());
            },
            [](const fields::Exp& f) {
                return std::format("Exp {{ target: {}, src: [{}, {}, {}, {}], compr: {}, done: {}, vm: {} }}",
                                   f.target, opt(f.src[0]), opt(f.src[1]), opt(f.src[2]), opt(f.src[3]), f.compr,
                                   f.done, f.vm);
            },
        },
        fields);
}

std::string Instruction::text(bool wave64) const {
    std::string_view n = name().value_or("?");
    std::string ops = operands(*this, n, fields(wave64));
    if (ops.empty()) {
        return std::string(n);
    }
    return std::format("{} {}", n, ops);
}

std::string Instruction::debug() const {
    std::string w = "[";
    for (std::size_t i = 0; i < words.size(); ++i) {
        w += std::format("{}{}", i ? ", " : "", words[i]);
    }
    return std::format("Instruction {{ offset: {}, encoding: {}, opcode: {}, words: {}] }}", offset,
                       gfx10::debug(encoding), opcode, w);
}

} // namespace larp::shader::gfx10
