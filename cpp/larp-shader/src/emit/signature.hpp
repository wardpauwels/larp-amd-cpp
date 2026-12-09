// Reading the signatures and pipeline state of a container (the parsing half
// of the Rust `emit::signature` and `emit::psv_interps`).
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

#include "emit/container.hpp"
#include "larp/shader/dxbc.hpp"

namespace larp::shader::emit {

// The rows of an `ISG1`/`OSG1` part.
Result<std::vector<container::SigElement>> signature(Bytes part);

// The interpolation modes a `PSV0` part gives the inputs (or outputs) it
// lists, keyed by (allocated, row, column, kind).
struct InterpKey {
    bool alloc = false;
    std::uint32_t row = 0;
    std::uint8_t col = 0;
    std::uint8_t kind = 0;
    friend auto operator<=>(const InterpKey&, const InterpKey&) = default;
};
std::optional<std::map<InterpKey, std::uint8_t>> psv_interps(Bytes d, bool inputs);

// The geometry shader that completes the console's rectangle lists.
Result<std::vector<std::uint8_t>> rect_list_gs(Bytes vs, std::optional<Bytes> ps);

}  // namespace larp::shader::emit
