#include "x86.hpp"

namespace larp::loader::x86 {
namespace {

const ZydisDecoder& decoder() {
    static const ZydisDecoder d = [] {
        ZydisDecoder out;
        ZydisDecoderInit(&out, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        return out;
    }();
    return d;
}

}  // namespace

bool Decoder::decode(Insn& out) {
    out.ip = ip_ + pos_;
    status_ = ZydisDecoderDecodeFull(&decoder(), bytes_.data() + pos_, bytes_.size() - pos_, &out.ins, out.ops);
    if (!ZYAN_SUCCESS(status_)) {
        return false;
    }
    pos_ += out.ins.length;
    return true;
}

Flow flow(const Insn& insn) {
    switch (insn.ins.mnemonic) {
        case ZYDIS_MNEMONIC_UD0:
        case ZYDIS_MNEMONIC_UD1:
        case ZYDIS_MNEMONIC_UD2:
        case ZYDIS_MNEMONIC_XBEGIN:
        case ZYDIS_MNEMONIC_XABORT:
        case ZYDIS_MNEMONIC_XEND:
            return Flow::Other;
        default:
            break;
    }
    switch (insn.ins.meta.category) {
        case ZYDIS_CATEGORY_CALL:
            return Flow::Call;
        case ZYDIS_CATEGORY_UNCOND_BR:
            return Flow::Branch;
        case ZYDIS_CATEGORY_COND_BR:
            return Flow::ConditionalBranch;
        case ZYDIS_CATEGORY_RET:
        case ZYDIS_CATEGORY_INTERRUPT:
        case ZYDIS_CATEGORY_SYSCALL:
        case ZYDIS_CATEGORY_SYSRET:
            return Flow::Other;
        default:
            return Flow::Next;
    }
}

const ZydisDecodedOperand* memory_operand(const Insn& insn) {
    for (std::size_t i = 0; i < insn.explicit_count(); ++i) {
        if (insn.ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            return &insn.ops[i];
        }
    }
    return nullptr;
}

const ZydisDecodedOperand* ip_relative_memory(const Insn& insn) {
    const ZydisDecodedOperand* m = memory_operand(insn);
    if (m && (m->mem.base == ZYDIS_REGISTER_RIP || m->mem.base == ZYDIS_REGISTER_EIP)) {
        return m;
    }
    return nullptr;
}

std::uint64_t branch_target(const Insn& insn) {
    ZyanU64 target = 0;
    for (std::size_t i = 0; i < insn.explicit_count(); ++i) {
        if (insn.ops[i].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && insn.ops[i].imm.is_relative) {
            ZydisCalcAbsoluteAddress(&insn.ins, &insn.ops[i], insn.ip, &target);
            return target;
        }
    }
    return 0;
}

std::uint64_t ip_relative_address(const Insn& insn, const ZydisDecodedOperand& operand) {
    ZyanU64 address = 0;
    ZydisCalcAbsoluteAddress(&insn.ins, &operand, insn.ip, &address);
    return address;
}

}  // namespace larp::loader::x86
