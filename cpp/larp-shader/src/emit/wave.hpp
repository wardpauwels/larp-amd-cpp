// Whole-wave sections (the Rust `emit::wave`): code between `s_or_saveexec -1`
// (or `s_nand_saveexec 0`) and the restore of the saved mask runs in every lane
// of the console's wave; each section is simulated on the console's lanes with
// symbolic values, and a value it leaves is lowered by what it turned out to be.
#pragma once

#include <cstdint>
#include <unordered_map>

#include "larp/shader/ir.hpp"

namespace larp::shader::emit::wave {

// An associative operation and its identity.
enum class Op : std::uint8_t { AddU, AddF, AddH, MinU, MaxU, MinI, MaxI, MinF, MaxF, Or, And, Xor };

// What a value a section leaves holds in every lane (the Rust enum `Shape`).
struct Shape {
    enum class Kind : std::uint8_t {
        K,          // k
        Value,      // a
        Masked,     // the lane's own `b ? a : k`
        Active,     // `op` over every lane of `b ? a : k`
        ActiveF64,  // low (!flag) or high (flag) 32 bits of the f64 sum of `c ? f64(a, b) : 0`
        Prefix,     // `op` over the lanes below (flag: and including) of `b ? a : k`
    };
    Kind kind = Kind::K;
    Op op = Op::AddU;
    ir::Value a{}, b{}, c{};
    std::uint32_t k = 0;
    bool flag = false;

    static Shape constant(std::uint32_t k) { return {Kind::K, Op::AddU, {}, {}, {}, k, false}; }
    static Shape value(ir::Value v) { return {Kind::Value, Op::AddU, v, {}, {}, 0, false}; }
    static Shape masked(ir::Value src, ir::Value mask, std::uint32_t ident) {
        return {Kind::Masked, Op::AddU, src, mask, {}, ident, false};
    }
    static Shape active(Op op, ir::Value src, ir::Value mask, std::uint32_t ident) {
        return {Kind::Active, op, src, mask, {}, ident, false};
    }
    static Shape active_f64(ir::Value lo, ir::Value hi, ir::Value mask, bool high) {
        return {Kind::ActiveF64, Op::AddU, lo, hi, mask, 0, high};
    }
    static Shape prefix(Op op, ir::Value src, ir::Value mask, std::uint32_t ident, bool inclusive) {
        return {Kind::Prefix, op, src, mask, {}, ident, inclusive};
    }
    friend bool operator==(const Shape&, const Shape&) = default;
};

// The section starting at an instruction of a block: its restore index and the
// shapes of the values it writes.
struct Section {
    std::size_t end = 0;
    std::unordered_map<ir::Value, Shape> shapes;
};

// Every whole-wave section of `block`, by start index.
std::unordered_map<std::size_t, Section> sections(const ir::Program& p, std::size_t block);

}  // namespace larp::shader::emit::wave
