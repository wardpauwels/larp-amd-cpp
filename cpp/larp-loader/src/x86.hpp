// x86-64 decoding for larp-loader: a thin layer over Zydis that reads as the
// iced-x86 decoder the Rust crate uses (`Decoder::with_ip(64, bytes, ip)`).
#pragma once

#include <Zydis/Zydis.h>

#include <cstddef>
#include <cstdint>
#include <span>

namespace larp::loader::x86 {

struct Insn {
    ZydisDecodedInstruction ins{};
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
    std::uint64_t ip = 0;

    std::size_t length() const { return ins.length; }
    std::uint64_t next_ip() const { return ip + ins.length; }
    ZydisMnemonic mnemonic() const { return ins.mnemonic; }
    // The operands the instruction's text shows.
    std::size_t explicit_count() const { return ins.operand_count_visible; }
    const ZydisDecodedOperand& op(std::size_t i) const { return ops[i]; }
};

// What `FlowControl` says in iced, for the cases larp-loader asks about.
enum class Flow : std::uint8_t { Next, Branch, ConditionalBranch, Call, Other };

class Decoder {
public:
    Decoder(std::span<const std::uint8_t> bytes, std::uint64_t ip) : bytes_(bytes), ip_(ip) {}

    bool can_decode() const { return pos_ < bytes_.size(); }
    // Bytes consumed by the instructions decoded so far.
    std::size_t position() const { return pos_; }
    // The status of the last `decode`.
    ZyanStatus last_status() const { return status_; }
    // The last `decode` stopped because the bytes ran out.
    bool no_more_bytes() const { return status_ == ZYDIS_STATUS_NO_MORE_DATA; }

    // Decodes the next instruction at the current position; false if the bytes
    // are no instruction (the position then stays).
    bool decode(Insn& out);

private:
    std::span<const std::uint8_t> bytes_;
    std::uint64_t ip_;
    std::size_t pos_ = 0;
    ZyanStatus status_ = ZYAN_STATUS_SUCCESS;
};

// `ins.flow_control()`.
Flow flow(const Insn& insn);
// `ins.is_ip_rel_memory_operand()` for an explicit memory operand.
const ZydisDecodedOperand* ip_relative_memory(const Insn& insn);
// The explicit memory operand, if there is one.
const ZydisDecodedOperand* memory_operand(const Insn& insn);
// The target of a relative branch or call.
std::uint64_t branch_target(const Insn& insn);
// The absolute address a RIP-relative memory operand forms.
std::uint64_t ip_relative_address(const Insn& insn, const ZydisDecodedOperand& operand);

}  // namespace larp::loader::x86
